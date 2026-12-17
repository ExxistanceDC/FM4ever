// The driving map the game builds from the CONTROLLER
// page's layout (see controller_layout.h).
//
// Guest pieces used (default.xex 0.0.4.8, all from FM4ever's own analysis):
//   sub_824347D0(this): a guest user's controller options applied (this+0x1C the user, 0-3). It reads the user's
//     device type (byte +0x16 of the user's block at [0x82DC3818] + user * 0x1600: 0 controller, 1 wheel, 2 Bristol),
//     the profile's <Controller|Wheel|Bristol>Options/Layout and its swaps DPad, InvertGearUpDown,
//     InvertHandbrakeClutch, InvertCameraLookBack, RewindOnBack (bytes 0-4 at r1+0x50), has sub_824098E0 build a
//     fresh input map and copies it to the user's (sub_828D3C10, block + 0x10). Its callers: sub_82434D68 (from
//     the profile's load and from the CONTROLLER page's SAVE: sub_8250E520 -> sub_82435128 -> sub_82434D68) and
//     a device change (sub_82441F80).
//   sub_824098E0(map, layout, type, swaps): "SELECT * FROM ControllerLayouts WHERE LayoutId=" (or WheelLayouts /
//     BristolLayouts), each of the 20 columns (table 0x8200ED28: name, control id) bound through sub_828D3B88 in
//     context 0, the swaps applied; Back gets SwitchCamera (or LookStraightBack / Rewind by the swaps); with DPad
//     the D-pad's columns are skipped and steering also goes on the D-pad's X; then sub_823E6388(map, wheel) binds
//     the fixed contexts (steering on the left stick's X in context 0; the menus' context 8, photo mode's 4 ...).
//   sub_828D3B88(map, context, action, control, ...): one bind.
// The hooks keep the context 0 binds made inside sub_824347D0 (on the thread that runs it) and publish them for
// the user when it returns. The default maps the game builds elsewhere (sub_82434670, layout 0 per device type) are
// not a user's and are left alone.
#include "game/controller_layout.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "app/key_prompt_art.h"
#include "game/guest_call.h"

REX_EXTERN(__imp__sub_824347D0);
REX_EXTERN(__imp__sub_824098E0);
REX_EXTERN(__imp__sub_828D3B88);

// Test aids: the game builds another layout or other swaps than the profile's, for a controller (the CONTROLLER
// page still shows the profile's). The game itself drives by them, a pad too.
FM4_DEV_CVAR_INT32(fm4_debug_controller_layout, -1, "FM4",
                   "Test aid: the game builds controller layout id N (0-12, the page's LAYOUT N+1) for "
                   "a controller instead of the profile's; -1 off")
    .range(-1, 12);
FM4_DEV_CVAR_INT32(fm4_debug_controller_swaps, -1, "FM4",
                   "Test aid: the CONTROLLER page's swaps instead of the profile's, as bits: 1 D-pad "
                   "steering, 2 gears up / down, 4 handbrake / clutch, 8 camera / look back, 16 rewind "
                   "on Back; -1 off")
    .range(-1, 31);

namespace {

namespace kp = fm4::keyboard_pad;
using fm4::guest::Load32;

constexpr uint32_t kMaxUsers = 4;

// One build of a user's map, on the thread running sub_824347D0.
struct Build {
  std::vector<kp::DriveBind> binds;
  int layout = -1;  // the row sub_824098E0 read
  int type = -1;    // 0 controller, 1 wheel, 2 Bristol
  std::array<uint8_t, 5> swaps{};
};
thread_local Build* t_build = nullptr;

struct Published {
  std::vector<kp::DriveBind> binds;
  std::shared_ptr<const kp::RaceLayout> race;
};
std::mutex g_mutex;
std::array<Published, kMaxUsers> g_users;

const char* TypeName(int type) {
  switch (type) {
    case 0: return "controller";
    case 1: return "wheel";
    case 2: return "Bristol wheel";
    default: return "device";
  }
}

std::string SwapNames(const std::array<uint8_t, 5>& swaps) {
  static constexpr const char* kNames[] = {"D-pad steering", "gears up / down", "handbrake / clutch",
                                           "camera / look back", "rewind on Back"};
  std::string out;
  for (size_t i = 0; i < swaps.size(); ++i) {
    if (swaps[i]) out += std::string(out.empty() ? "" : ", ") + kNames[i];
  }
  return out.empty() ? "none" : out;
}

bool SameBinds(const std::vector<kp::DriveBind>& a, const std::vector<kp::DriveBind>& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) {
           return x.action == y.action && x.control == y.control;
         });
}

void Publish(uint32_t user, Build&& build) {
  auto race = std::make_shared<const kp::RaceLayout>(kp::BuildRaceLayout(build.binds));
  bool changed;
  {
    std::lock_guard lock(g_mutex);
    Published& p = g_users[user];
    changed = !p.race || !SameBinds(p.binds, build.binds);
    p.binds = std::move(build.binds);
    p.race = race;
  }
  if (!changed) return;
  // The keyboard's race prompts show the keys of the actions the layout puts on each button.
  if (user == 0) fm4::key_prompt_art::NoteLayoutChanged();
  // The page numbers its layouts from 1 (IDS_ControllerLayoutFormat "DEFAULT LAYOUT {0}").
  REXLOG_INFO("[controller layout] user {}: {} layout {} (id {}; swaps: {}); the keyboard's race keys: {}", user,
              TypeName(build.type), build.layout + 1, build.layout, SwapNames(build.swaps),
              kp::DescribeRaceLayout(*race));
}

}  // namespace

namespace fm4::controller_layout {

std::shared_ptr<const keyboard_pad::RaceLayout> RaceLayoutFor(uint32_t user) {
  if (user >= kMaxUsers) return nullptr;
  std::lock_guard lock(g_mutex);
  return g_users[user].race;
}

}  // namespace fm4::controller_layout

// A guest user's controller options applied (the map built from the profile's layout): its driving binds kept.
REX_HOOK_RAW(sub_824347D0) {
  const uint32_t user = Load32(base, ctx.r3.u32 + 0x1C);
  Build build;
  Build* const outer = t_build;
  t_build = &build;
  __imp__sub_824347D0(ctx, base);
  t_build = outer;
  if (user < kMaxUsers && build.layout >= 0) Publish(user, std::move(build));
}

// The layout's binds (r4 the layout, r5 the device type, r6 the five swaps): which row, and the test aids.
REX_HOOK_RAW(sub_824098E0) {
  if (Build* b = t_build) {
    const uint32_t swaps = ctx.r6.u32;
    const int type = int(ctx.r5.u32 & 0xFF);
    if (type == 0) {
      const int32_t layout = REXCVAR_GET(fm4_debug_controller_layout);
      if (layout >= 0 && layout <= 12 && uint32_t(layout) != ctx.r4.u32) {
        REXLOG_INFO("[controller layout] test aid: controller layout id {} instead of the profile's {}", layout,
                    ctx.r4.u32);
        ctx.r4.u64 = uint32_t(layout);
      }
      const int32_t bits = REXCVAR_GET(fm4_debug_controller_swaps);
      if (bits >= 0 && swaps) {
        for (uint32_t i = 0; i < 5; ++i) base[swaps + i] = uint8_t((bits >> i) & 1);
        REXLOG_INFO("[controller layout] test aid: the CONTROLLER page's swaps {}", bits);
      }
    }
    b->layout = int(ctx.r4.u32);
    b->type = type;
    if (swaps) {
      for (uint32_t i = 0; i < 5; ++i) b->swaps[i] = base[swaps + i];
    }
  }
  __imp__sub_824098E0(ctx, base);
}

// One bind (r4 the context, r5 the action, r6 the control): context 0's kept while a user's map is built.
REX_HOOK_RAW(sub_828D3B88) {
  if (Build* b = t_build; b && ctx.r4.u32 == 0) {
    b->binds.push_back({uint8_t(ctx.r5.u32), uint8_t(ctx.r6.u32)});
  }
  __imp__sub_828D3B88(ctx, base);
}
