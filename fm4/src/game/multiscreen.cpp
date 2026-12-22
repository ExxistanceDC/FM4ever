// MULTISCREEN stays off (GitHub issue 184). On the Xbox 360 the option joins three consoles over
// system link, each drawing one screen: a console set as a side screen draws a side view of the center one's race
// and drives nothing. FM4ever has no system link, so the option only broke things: the player's car drawn wrong, no
// cars in the menus, no gears in a test drive.
//
// Where the setting is and who reads it
// (default.xex 0.0.4.8, FM4ever's own analysis):
//   Saved       in a package of its own, apart from the profile and the career (sub_82A6F0D0: user 0xFE; the runtime
//               keeps it as <profile>\4D530910\00000001\ForzaMultiscreenSettings beside them), an XML <multiscreen>
//               with mode, channel, view (the screen: left / center / right) and the angles.
//   Config      0x82D99B78 (sub_82A6A810 returns it): +0x19 on, +0x1A changed, +0x1B needs a restart, +0x1C
//               channel, +0x20 / +0x2C degrees hidden / between, +0x24 view, +0x28 mode.
//   Start       sub_82A73AA8 (one caller, the game's start-up at 0x826D7540, before the title): the constructor of
//               the state every other part asks (0x82D99B20, sub_822D3EA8 returns it) with all of it off,
//               sub_82A716C8(config, start options) to load the setting, and only with +0x19 set the host or
//               client objects (sub_82A71BB0 / sub_82A71E20) and the global switch [0x82DC4338] (sub_823E7A80, its
//               only writer).
//   sub_82A716C8 takes the start options (MultiscreenServer, MultiscreenClient, ...) if given, else the saved
//               setting, and copies the view and the mode into the state. With no package saved it returns 0 and
//               changes nothing: FM4ever's hook answers that always, so the mode, the role and the angles are never
//               read, and the state stays as its constructor left it.
//   Others      the package is opened for reading by that function and the MULTISCREEN page alone (sub_82A6F330,
//               from the page and its status page), and written or deleted by those pages alone (sub_82A6F9B8,
//               sub_82A6F458). The page has one way in, My Profile > OPTIONS (item 0x15 -> scene 0x76), whose row
//               is left out: a saved setting stays on the disk as it is, unread.
#include "game/multiscreen.h"

#include <atomic>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"

FM4_DEV_CVAR_INT32(fm4_debug_multiscreen, 0, "FM4",
                   "Test aid: 1 = the game reads its MULTISCREEN setting and OPTIONS shows the row, as on the "
                   "Xbox 360; 2 = the title screen saves the setting as on (host, center screen) once, for a "
                   "later start to find");
FM4_DEV_CVAR_INT32(fm4_debug_title_restart, 0, "FM4",
                   "Test aid: the title screen asks for a restart once, 1 = as the MULTISCREEN page does, 2 = "
                   "back to the Xbox 360's dashboard, as after a disc read error");

REX_EXTERN(__imp__sub_82A716C8);
REX_EXTERN(sub_82A6F9B8);  // the setting: save (config, storage device)
REX_EXTERN(sub_826D2250);  // restart the title (the application [0x82DC3830], launch flags)
REX_EXTERN(sub_8275E590);  // XLaunchNewImage (path, launch flags; no path = the dashboard)

namespace fm4::multiscreen {
namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kConfig = 0x82D99B78;
constexpr uint32_t kConfigOn = 0x19, kConfigChanged = 0x1A, kConfigChannel = 0x1C, kConfigView = 0x24,
                   kConfigMode = 0x28;
constexpr uint32_t kHardDrive = 1;  // the runtime's storage device id (xam_content_device.cpp)
constexpr uint32_t kApplication = 0x82DC3830;
constexpr uint32_t kSwitch = 0x82DC4338;  // nonzero while multiscreen runs

// The one place to change to give the option back (with something in system link's place).
constexpr bool kAvailable = false;

}  // namespace

bool Available() { return kAvailable || REXCVAR_GET(fm4_debug_multiscreen) == 1; }

void OnTitle([[maybe_unused]] PPCContext& ctx, [[maybe_unused]] uint8_t* base) {
#if FM4EVER_DEV_TOOLS
  static std::atomic<bool> done{false};
  if (done.exchange(true)) return;
  REXLOG_INFO("[multiscreen] title: on {}, switch {}", base[kConfig + kConfigOn], Load32(base, kSwitch));
  Guest g(ctx, base);
  if (REXCVAR_GET(fm4_debug_multiscreen) == 2) {
    base[kConfig + kConfigChanged] = 1;
    Store32(base, kConfig + kConfigChannel, 1);
    Store32(base, kConfig + kConfigView, 0);
    Store32(base, kConfig + kConfigMode, 0);
    const uint32_t saved = g.Call(sub_82A6F9B8, {kConfig, kHardDrive}) & 0xFF;
    REXLOG_INFO("[multiscreen] test: the setting saved as on: {}", saved ? "done" : "FAILED");
  }
  if (const int restart = REXCVAR_GET(fm4_debug_title_restart)) {
    REXLOG_INFO("[multiscreen] test: the title asks for a restart ({})", restart);
    if (restart == 2) {
      g.Call(sub_8275E590, {0, 0x10000});
    } else {
      g.Call(sub_826D2250, {Load32(base, kApplication), 0x10000});
    }
    REXLOG_ERROR("[multiscreen] test: the restart returned");
  }
#endif
}

}  // namespace fm4::multiscreen

// The setting's load at start-up (config, start options) -> 1 with multiscreen on.
REX_HOOK_RAW(sub_82A716C8) {
  using namespace fm4::multiscreen;
  if (Available()) {
    const uint32_t config = ctx.r3.u32;
    __imp__sub_82A716C8(ctx, base);
    REXLOG_INFO("[multiscreen] the game's setting read: on {}, view {}, mode {}", base[config + kConfigOn],
                Load32(base, config + kConfigView), Load32(base, config + kConfigMode));
    return;
  }
  base[ctx.r3.u32 + kConfigOn] = 0;
  ctx.r3.u64 = 0;
}
