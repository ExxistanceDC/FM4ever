// Dev-only probe of the AI's target-speed solver: logs, per
// waypoint, the inputs and result of the corner-speed formula and the per-waypoint factor the solver
// multiplies it by, so a ported track's AI data can be compared with an FM4 track's. Off by default
// (fm4_debug_ai_speed_probe); with it off every hook only calls the original - behaviour unchanged.
//
// The solver sub_82A9F438 walks a ring of 15 racing-line points (waypoint + lateral vector * fChiOptimal)
// and for each waypoint:
//   - 0x82A9F594: bl sub_8235D0A8(table *(0x82E11488), waypoint r5, r6 = 2) -> f1, a per-waypoint factor
//     (its sign picks the 2- or 7-waypoint curvature spacing, |f1| scales the speed);
//   - 0x82A9F6B0: bl sub_82AA7908(r3, waypoint r4, f1, f2 = plan curvature, f3 = vertical curvature,
//     f4) -> f1, the corner speed (1000 when both curvatures are 0);
//   - 0x82A9F724: bl sub_82A9F160(r3, waypoint r4, r5 = &speed): stores the capped speed.
// Each hook logs only the calls from those sites (the link register), at most kMaxLines each.
#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"
#include "app/dev_tools.h"

FM4_DEV_CVAR_BOOL(fm4_debug_ai_speed_probe, false, "FM4",
                  "Dev: log the AI target-speed solver's inputs and results per waypoint");

REX_EXTERN(__imp__sub_8235D0A8);  // per-waypoint factor (table, waypoint, ?, 2) -> f1
REX_EXTERN(__imp__sub_82AA7908);  // corner speed (.., waypoint, f1, f2 curvature, f3 vertical, f4) -> f1
REX_EXTERN(__imp__sub_82A9F160);  // store the solver's speed (.., waypoint, &speed)

namespace {

constexpr int kMaxLines = 4000;
std::atomic<int> g_factor{0}, g_corner{0}, g_store{0};

float LoadF32(const uint8_t* base, uint32_t a) {
  const uint32_t u = fm4::guest::Load32(base, a);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}

bool Take(std::atomic<int>& n) { return n.fetch_add(1) < kMaxLines; }

}  // namespace

REX_HOOK_RAW(sub_8235D0A8) {
  const uint32_t lr = uint32_t(ctx.lr), wp = ctx.r5.u32, arg = ctx.r6.u32;
  __imp__sub_8235D0A8(ctx, base);
  if (REXCVAR_GET(fm4_debug_ai_speed_probe) && lr == 0x82A9F598 && Take(g_factor)) {
    REXLOG_INFO("[aiprobe] factor wp {} arg {} -> {:.5f}", wp, arg, ctx.f1.f64);
  }
}

REX_HOOK_RAW(sub_82AA7908) {
  const uint32_t lr = uint32_t(ctx.lr), wp = ctx.r4.u32;
  const double f1 = ctx.f1.f64, f2 = ctx.f2.f64, f3 = ctx.f3.f64, f4 = ctx.f4.f64;
  __imp__sub_82AA7908(ctx, base);
  if (REXCVAR_GET(fm4_debug_ai_speed_probe) && lr == 0x82A9F6B4 && Take(g_corner)) {
    REXLOG_INFO("[aiprobe] corner wp {} f1 {:.5f} curv {:.6f} vcurv {:.6f} f4 {:.5f} -> {:.3f}", wp, f1, f2, f3,
                f4, ctx.f1.f64);
  }
}

REX_HOOK_RAW(sub_82A9F160) {
  const uint32_t lr = uint32_t(ctx.lr), wp = ctx.r4.u32, p = ctx.r5.u32;
  if (REXCVAR_GET(fm4_debug_ai_speed_probe) && lr == 0x82A9F728 && Take(g_store)) {
    REXLOG_INFO("[aiprobe] speed wp {} -> {:.3f}", wp, LoadF32(base, p));
  }
  __imp__sub_82A9F160(ctx, base);
}
