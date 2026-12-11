// ENHANCEMENTS > SKIP LOGOS AND TITLE. OFF (the default) is the Xbox 360: the
// warning, the Turn 10 / Microsoft and Dolby logos, then "Press A to start the
// game". ON, from the next start: the game's own short start-up screen (the chrome
// FORZA logo and its turning loading ring, about 4 s) while it starts, then the
// title's A is given for the player as soon as the title takes input with its
// background up - its first frames, still black but for the outline of its "4"
// panel - so the profile loads under the game's "SAVING CONTENT" popup and the
// mode select comes up. A profile with no career gets the brightness check, the
// welcome video and the opening race as after a press. The profile's load is the
// wait (about 27 s from the start-up screen on the development PC): with the logos
// playing it starts later and is shorter, ending at about the same time.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   CForzaCommandLineParameters (static 0x82DC4570, constructor sub_823EA4A0, parser sub_82403A80):
//               the dev flag "disablesplashintro" (+0xB5C, parsed at 0x82404F9C) is read only by the
//               start-up sub_826D6F58 (four reads, from 0x826D7128 on): set, the
//               start-up hands the splash player (+0x208, vtable +0x68) the list of sub_826D5060 -
//               Forza_Text.tga and Loading_Halo_White.tga, both with no length (-1) - in place of
//               sub_826D51A0's warning picture (6 s), T10_MS_Combined.wmv (15 s, skippable after 12 s)
//               and Dolby_Corona_Intro.wmv (9 s), and preloads those two textures instead of the
//               warning's. Retail never sets it (no command line).
//   CSplash     (vtable 0x82046AD4, scene 0xDD; game\quit_game.cpp): its input sub_82617698 with
//               nobody signed in is the title. The title's A: the controllers [0x82DC3818] give the
//               pad last pressed (+0x6E20, sub_822ABE58; pad i at +0x10 + 0x1600 * i), the A test
//               sub_822D0AC8(pad, 8, 0x42, 0), then CUserInterface4 ([0x82DC380C], sub_822B9418)
//               vtable +0x48 (sub_82986C60: its +0x38 object's +0x14 = the pad) takes the pad, and
//               sub_825EA598(screen) starts the game: the wait popup (sub_824EBA80, scene 0xDA), the
//               start sound, the screen's start event (sub_822B1C88, [0x82DDEDF8]) - the sign-in and
//               the profile's load follow from the game's own code. The skip makes the same two calls
//               with user 0's pad, the first time the title takes input, and first sets the pad last
//               pressed (+0x6E20) to 0: with nothing pressed yet it holds 255, and the sign-in (other
//               CSplash code reads it through sub_822ABE58) then asked for a profile nobody has - the
//               game's "No Gamer Profiles" box (seen in the first test).
//   The header  sub_824B2350 = the UI's (CUserInterface4) vtable +0x88 sub_82986840: the front scene
//               of its layer 0 (layers at [ui + 0x38], 0x94 bytes each; the scene list's first
//               entry +0xC, sub_8299B278), dynamic_cast to ForzaUI::CBackgroundMain (type
//               descriptor 0x82D65DD4): the front end's header, the title's background scene
//               0xE. The title first takes input in the frame its scene 0xE is asked for (the
//               go-to-scene, sub_8298E128 -> sub_8299BA70, only starts the change), so the
//               header is not there yet. After the profile's load, CSplash's event handler
//               (vtable slot 0 sub_826013D8, the event's +4 = 0) runs sub_826007C0(screen, 0);
//               unless sub_824061A8 says otherwise it ends with sub_8251BA18 (= sub_824B2350,
//               at 0x82600D0C) and sub_824FFF68 = sub_824FFA48(header, 0, 1) (0x82600D10),
//               whose first load is header +0xBC8 - no check for a missing header. The skip's
//               A in the title's first frame raced the header's arrival: the player's start
//               (an earlier build's crash report) faulted reading guest
//               0x00000BC8 there, with r3 = 0, called from 0x82600D10. The title's A - the
//               skip's and the player's - is taken only once the header is up (TitleReady).
// The controller: user 0 follows the controller pressed (SDK patch 96, as on the title)
// from the skip until the first press anywhere, so the pad used first is the player's whatever its
// connection order; the keyboard is user 0's throughout. The profile is the one the
// install signs in as user 0, as after a press.
// Left as they are: the benchmark's unattended run walks the title itself (fm4_benchmark_autorun);
// the title later in a session (signing out from the mode select) waits for A as ever.
// The arcade-car codes are typed on the title, so the skip stands down for a start in
// which a direction (d-pad, left stick past half way, the keyboard's arrows) is pressed before the
// title takes input - on the start-up screen: the title then waits for A as on the Xbox 360, and a
// code can be entered (work with the skip on).
#include "game/title_skip.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/host_input.h"
#include "game/benchmark.h"
#include "game/guest_call.h"
#include "game/stutter_log.h"

REXCVAR_DEFINE_BOOL(fm4_skip_opening_screens, false, "FM4",
                    "ENHANCEMENTS > SKIP LOGOS AND TITLE: no opening logos and no title screen, "
                    "the game opens on the mode select (a new profile still gets its first "
                    "race); false = as on the Xbox 360. Read at the start");

REX_EXTERN(sub_825EA598);  // CSplash: the title's A starts the game (this); hooked in quit_game.cpp
REX_EXTERN(sub_824B2350);  // the front end's header (CBackgroundMain) if it is the front scene, or 0

namespace fm4::title_skip {
namespace {

using Clock = std::chrono::steady_clock;
using fm4::guest::Guest;
using fm4::guest::Load32;

constexpr uint32_t kDisableSplashIntro = 0xB5C;  // CForzaCommandLineParameters: disablesplashintro
constexpr uint32_t kControllers = 0x82DC3818;   // the controllers; pad i at +0x10 + 0x1600 * i
constexpr uint32_t kFirstPad = 0x10;
constexpr uint32_t kLastPressed = 0x6E20;  // byte: the pad last pressed (255 before any press)
constexpr uint32_t kUserInterface = 0x82DC380C;  // CUserInterface4 (sub_822B9418)
constexpr uint32_t kSetActivePad = 0x48;         // its vtable slot: the pad the UI follows
constexpr uint32_t kLayers = 0x38;               // its layers: a vector (begin, end)
constexpr uint32_t kLayerBytes = 0x94;           // a layer's size
constexpr uint32_t kFrontEnd = 0x82DC3828;       // the front end's game object
constexpr double kHeaderWaitLimit = 5.0;         // s: the title takes input then, header or not
constexpr int kScenesLogged = 16;

const Clock::time_point g_process_start = Clock::now();  // (static initialisation: the start)
std::atomic<bool> g_active{false};    // the setting as the session started
std::atomic<bool> g_started{false};   // the title's A given (once a session)
std::atomic<bool> g_follows{false};   // user 0 follows the controller pressed
std::atomic<bool> g_keep_title{false};  // a direction pressed at start-up: the title waits
std::atomic<int> g_scenes{0};
// TitleReady's wait (the guest's UI thread only): when it began (< 0: not waiting) and last held the
// title back, the frames it held back, and what has been logged (once a session each).
double g_wait_since = -1.0, g_wait_last = -1.0;
int g_wait_frames = 0;
bool g_wait_logged = false, g_limit_logged = false;

double Seconds() { return std::chrono::duration<double>(Clock::now() - g_process_start).count(); }

// The front end's header (ForzaUI::CBackgroundMain) is the front scene of the UI's layer 0. The
// layer is checked first: sub_824B2350 reads through a missing layer 0 (sub_82999F78 gives 0).
bool HeaderUp(PPCContext& ctx, uint8_t* base) {
  const uint32_t ui = Load32(base, kUserInterface);
  const uint32_t layers = ui ? Load32(base, ui + kLayers) : 0;
  if (!layers) return false;
  const uint32_t begin = Load32(base, layers), end = Load32(base, layers + 4);
  if (!begin || end < begin + kLayerBytes) return false;
  Guest g(ctx, base);
  return g.Call(sub_824B2350, {Load32(base, kFrontEnd)}) != 0;
}

// Until the first press of any controller (the keyboard's included) has been let go - long enough
// for the game's own reads of user 0 to have made that controller user 0 - user 0 follows the press.
void WatchFirstPress() {
  using namespace std::chrono_literals;
  bool seen = false;
  for (;;) {
    std::this_thread::sleep_for(10ms);
    fm4::host_input::PadState pad;
    fm4::host_input::ReadPads(&pad);
    if (pad.buttons) {
      seen = true;
    } else if (seen) {
      break;
    }
  }
  g_follows = false;
  fm4::host_input::FirstPadFollowsPress(false);
  REXLOG_INFO("[title skip] {:.1f} s: first press let go; controller 1 stays as it is", Seconds());
}

// Until the skip's moment (the title taking input), a direction on any controller keeps the title for
// this start, for the arcade codes (see the top).
void WatchStartUpDirections() {
  using namespace std::chrono_literals;
  constexpr uint16_t kDpad = 0x000F;  // up, down, left, right
  constexpr int kStickPress = 16384;  // half way, as the codes' reader (app\arcade_code.cpp)
  while (!g_started.load()) {
    std::this_thread::sleep_for(10ms);
    fm4::host_input::PadState pad;
    if (!fm4::host_input::ReadPads(&pad)) continue;
    if ((pad.buttons & kDpad) || std::abs(int(pad.left_x)) >= kStickPress ||
        std::abs(int(pad.left_y)) >= kStickPress) {
      g_keep_title = true;
      REXLOG_INFO("[title skip] {:.1f} s: a direction pressed at start-up: the title will wait", Seconds());
      return;
    }
  }
}

}  // namespace

void OnParams(uint8_t* base, uint32_t params) {
  g_active = REXCVAR_GET(fm4_skip_opening_screens);
  if (!g_active) return;
  base[params + kDisableSplashIntro] = 1;
  REXLOG_INFO("[title skip] {:.1f} s: on - the game's short start-up screen, no logos", Seconds());
  if (!fm4::benchmark::AutorunMovies()) std::thread(WatchStartUpDirections).detach();
}

bool TitleReady(PPCContext& ctx, uint8_t* base) {
  if (HeaderUp(ctx, base)) {
    if (g_wait_since >= 0.0 && !g_wait_logged) {
      g_wait_logged = true;
      REXLOG_INFO("[title] {:.1f} s: the title's background is up; its A is taken from now ({} "
                  "frames, {:.0f} ms after the title first took input)",
                  Seconds(), g_wait_frames, (Seconds() - g_wait_since) * 1000.0);
    }
    g_wait_since = -1.0;
    g_wait_frames = 0;
    return true;
  }
  const double now = Seconds();
  // (A title that took no input for a while - it left, or an attract movie ran - starts a new wait.)
  if (g_wait_since < 0.0 || now - g_wait_last > 0.5) {
    g_wait_since = now;
    g_wait_frames = 0;
  }
  g_wait_last = now;
  ++g_wait_frames;
  if (now - g_wait_since < kHeaderWaitLimit) return false;
  if (!g_limit_logged) {
    g_limit_logged = true;
    REXLOG_WARN("[title] {:.1f} s: no title background after {:.0f} s; the title takes input as it is",
                now, kHeaderWaitLimit);
  }
  return true;
}

bool StartFromTitle(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  if (!g_active || g_started || !screen) return false;
  // The benchmark's unattended run presses through the title on its own (benchmark.cpp AutorunWalk).
  if (fm4::benchmark::AutorunMovies()) return false;
  if (g_keep_title) {
    g_started = true;
    REXLOG_INFO("[title skip] {:.1f} s: the title waits for the player's A (a direction was pressed "
                "at start-up)",
                Seconds());
    return false;
  }
  const uint32_t controllers = Load32(base, kControllers);
  const uint32_t ui = Load32(base, kUserInterface);
  if (!controllers || !ui) return false;
  // TitleReady gave up waiting for the header: an A now would end the same way, so the title is
  // left to the player.
  if (!HeaderUp(ctx, base)) {
    g_started = true;
    REXLOG_WARN("[title skip] {:.1f} s: the title's background never came up; the title waits for "
                "the player's A",
                Seconds());
    return false;
  }
  g_started = true;
  g_follows = true;
  fm4::host_input::FirstPadFollowsPress(true);
  const uint8_t last_pressed = base[controllers + kLastPressed];
  REXLOG_INFO("[title skip] {:.1f} s: the title takes input; starting the game for the player "
              "(controller last pressed: {})",
              Seconds(), last_pressed);
  base[controllers + kLastPressed] = 0;  // user 0: the one the profile is signed in on
  Guest g(ctx, base);
  g.CallVirtual(ui, kSetActivePad, {ui, controllers + kFirstPad});
  g.Call(sub_825EA598, {screen});
  std::thread(WatchFirstPress).detach();
  return true;
}

bool PadFollows() { return g_follows.load(std::memory_order_relaxed); }

void OnScene(uint32_t scene) {
  fm4::stutter::NoteScene(scene);  // the [slow screen] line's scene
  if (g_scenes.fetch_add(1, std::memory_order_relaxed) >= kScenesLogged) return;
  REXLOG_INFO("[start] {:.1f} s: scene {:X}", Seconds(), scene);
}

}  // namespace fm4::title_skip
