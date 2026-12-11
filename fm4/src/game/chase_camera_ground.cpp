// The chase cameras under a bridge (GitHub issue 47).
//
// Both chase cameras' update (sub_823650B8, vtable slot 3 of CCamFollowLow / CCamFollowHigh) runs a ground probe
// every frame at 0x82365390: sub_822B5E58(world r3, out r4, &camera position r5, f1 = 2.5, f2 = 0.5) gathers the
// collision triangles on a vertical segment 2.5 m under to 2.5 m over the camera and returns the one with normal
// height >= 0.5 nearest to the camera's height (out+4 = its height there), or 0. If that height is above the
// camera minus 0.3 m, the update puts the camera 0.3 m over it (0x8236539C-0x823653BC): it keeps the camera out of
// rising ground. A bridge deck is an upward road surface too, so when it is the nearest surface the camera is put
// on top of the bridge until it leaves it - a jump up to the bridge's guard rail, looking down. FM4 holds CHASE FAR
// 2.5 m and CHASE NEAR 2.08 m over the road, so a deck less than 5.0 m (far) / 4.16 m (near) over the road catches
// them. FM4's own crossovers are 5.2 m or more; Sidewinder's (an FM3 port, layouts I, E, H) is 4.70 m, and Rally di
// Positano's upper road overhangs its lower one by 3.9-4.4 m.
//
// The fix, for the chase cameras' call only (the probe's five other callers, car code and another camera, are left
// alone): when the surface found would lift the camera, probe again 2.5 m lower; a road at least 3 m under that
// surface means the camera is in an open underpass, and the road is returned instead (the game then keeps the
// camera 0.3 m over the road only if it sank into it). Rising ground with nothing under it lifts the camera as
// before. A base-port bug fix with no setting; FM4's own tracks have no crossover in reach, so they are unchanged.
#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

#include "game/chase_camera_ground_rules.h"

REX_EXTERN(__imp__sub_822B5E58);  // the camera ground probe (world, out, position, f1 reach, f2 min normal height)

namespace {

// The return address of the chase cameras' probe call (bl at 0x82365390 in sub_823650B8).
constexpr uint32_t kChaseProbeReturn = 0x82365394;

float LoadF(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<float>(base + a); }

#if FM4EVER_DEV_TOOLS
// One line when the camera first meets a bridge and one when it leaves it (game thread only).
std::atomic<uint32_t> g_under_frames{0};
#endif

}  // namespace

REX_HOOK_RAW(sub_822B5E58) {
  const uint32_t lr = uint32_t(ctx.lr);
  const uint32_t world = ctx.r3.u32, out = ctx.r4.u32, pos = ctx.r5.u32;
  const double reach = ctx.f1.f64, min_normal = ctx.f2.f64;
  __imp__sub_822B5E58(ctx, base);
  if (lr != kChaseProbeReturn) return;
  namespace cg = fm4::chase_ground;
  const uint32_t hit = ctx.r3.u32;
  const float cam_y = LoadF(base, pos + 4);
  bool underpass = false;
  float hit_y = 0.0f, road_y = 0.0f;
  if (hit != 0) hit_y = LoadF(base, out + 4);
  if (hit != 0 && cg::WouldLift(cam_y, hit_y)) {
    // The second probe on a guest stack area of its own, well under the caller's frame: the position copied with
    // its height kProbeDrop lower (16-byte aligned: the probe loads it with lvx128), and its own out vector.
    PPCContext g{};
    g.r13 = ctx.r13;
    g.fpscr = ctx.fpscr;
    const uint32_t area = (ctx.r1.u32 - 0x200) & ~0xFu;
    std::memcpy(base + area, base + pos, 16);
    rex::memory::store_and_swap<float>(base + area + 4, cam_y - cg::kProbeDrop);
    std::memset(base + area + 0x10, 0, 16);
    g.r1.u32 = area - 0x200;
    g.r3.u64 = world;
    g.r4.u64 = area + 0x10;
    g.r5.u64 = area;
    g.f1.f64 = reach;
    g.f2.f64 = min_normal;
    __imp__sub_822B5E58(g, base);
    const uint32_t below = g.r3.u32;
    road_y = below != 0 ? LoadF(base, area + 0x14) : 0.0f;
    if (cg::IsUnderpass(cam_y, hit_y, below != 0, road_y)) {
      underpass = true;
      std::memcpy(base + out, base + area + 0x10, 16);  // the caller reads out+4, the road's height
      ctx.r3.u64 = below;
    }
  }
#if FM4EVER_DEV_TOOLS
  if (underpass) {
    if (g_under_frames.fetch_add(1, std::memory_order_relaxed) == 0) {
      REXLOG_INFO("[chase camera] under a bridge: camera {:.2f} m, deck {:.2f} m, road {:.2f} m: kept on the road "
                  "side (the game would have lifted it to {:.2f} m)",
                  cam_y, hit_y, road_y, hit_y + cg::kLift);
    }
  } else if (const uint32_t n = g_under_frames.exchange(0, std::memory_order_relaxed); n != 0) {
    REXLOG_INFO("[chase camera] out from under the bridge after {} frame(s)", n);
  }
#else
  (void)underpass;
#endif
}
