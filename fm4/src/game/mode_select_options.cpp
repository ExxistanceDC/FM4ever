// SELECT on the mode select opens FM4's OPTIONS; see mode_select_options.h. The target is My
// Profile with its OPTIONS column open; a prompt drawn by FM4ever beside the game's button bar,
// "OPTIONS" with the button of the device in use (app\options_prompt.cpp); built in for everyone,
// no ENHANCEMENTS row; B from OPTIONS goes back the way the game does. "actually, for 319 change
// options to the "select" key" - SELECT (the pad's Back / View, the keyboard's C), no longer START.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   CSplash     (vtable 0x82046AD4, scene 0xDD; game\quit_game.cpp): its input sub_82617698 (r3 the screen, r4 its
//               input) with a player signed in is the mode select's (and Free Play's sub list's). It reads the
//               list moves, A, B and X through the screen's vtable +0xAC, then the shared tail sub_8252F1A0 (LT, B,
//               SELECT). +0x160 its tile list, whose part at +0x6C keeps the levels open at +0xC0 (a stack of
//               0x14-byte entries: one at the top, two in Free Play's sub list). +0x114 the screen's handle.
//   SELECT      menu action 0x4B (the keyboard's C in the menus, app\keyboard_pad.cpp). On the mode select the game's
//               own does nothing: the tail runs the home handler (Home below), which does nothing in the mode
//               select's game mode 0 (the screen unchanged by it). It is read here first, every
//               frame, and taken, so the game's tail never sees it on the mode select.
//   Tile focus  sub_82607FF0 (a tile activated) first keeps the list's focus, sub_826401D8(list, &column, &item),
//               in the game mode's struct (sub_8251BA08) at +0x870 / +0x874, which the screen's init puts back:
//               SELECT keeps it the same way, so B from OPTIONS returns to the tile that had the focus.
//   Go to scene CUserInterface4 (sub_822B9418) vtable +0x40 (manager, owner handle, scene, 0, 0xFFFF), as the career
//               menu's MY PROFILE (sub_82591398 at 0x82591410: scene 0x7D after +0x888 = -1) and CSplash's own
//               tiles do. The owner's handle makes B on My Profile come back to the mode select. The game mode
//               stays the mode select's (0): My Profile, its OPTIONS pages (PC DISPLAY seen) and B back work in it
//               (test runs), so PLAY CAREER's setup (mode 10, its background) is not needed.
//   Read        sub_822D0AC8(input, context 8 = the menus, action, consume).
//   Sound       the screen's vtable +0x7C plays a UI sound by its name's hash: "Accept" at [0x82E02620], as A does.
//   Home        a menu screen's SELECT (read in the shared tail sub_8252F1A0) runs sub_82520400 when sub_8252BC80
//               allows it; that goes to the career home (UI vtable +0x64, scene 0x6B) only in a career game mode
//               (9-0x11, 0x16), back to where the career home is on the stack - which on the career's route PLAY
//               CAREER put there (sub_825E1AD8: game mode 10, scene 0x6B "PreGame", the header's event). PLAY CAREER
//               is the mode select's tile 1, run by sub_82607FF0(screen, 1).
#include "game/mode_select_options.h"
#include "app/dev_tools.h"

#include <atomic>
#include <chrono>
#include <thread>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/host_input.h"
#include "app/options_prompt.h"
#include "app/quit_dialog.h"
#include "app/update_notice.h"
#include "game/guest_call.h"
#include "game/mode_select_options_gate.h"

FM4_DEV_CVAR_BOOL(fm4_debug_mode_select_options_off, false, "FM4",
                  "Test aid: the mode select without its OPTIONS shortcut (no prompt, SELECT not read), to "
                  "compare the game's own screen with it");

REX_EXTERN(sub_822D0AC8);  // a menu action read (input, context, action, consume)
REX_EXTERN(sub_826401D8);  // a menu list's focus (list, &column, &item)
REX_EXTERN(sub_8251BA08);  // the game mode's struct (screen)
REX_EXTERN(sub_8252B580);  // the game mode: set (screen, mode)
REX_EXTERN(sub_822B9418);  // the UI (CUserInterface4)
REX_EXTERN(sub_82607FF0);  // CSplash: a tile activated (screen, item)
REX_EXTERN(__imp__sub_82520400);

namespace fm4::mode_select_options {
namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kMenus = 8, kActionSelect = 0x4B;
constexpr uint32_t kSplashList = 0x160, kListPart = 0x6C, kListLevels = 0xC0, kLevelBytes = 0x14;
constexpr uint32_t kHandle = 0x114;
constexpr uint32_t kTileColumn = 0x870, kTileItem = 0x874;  // in the game mode's struct
constexpr uint32_t kGoToScene = 0x40;
constexpr uint32_t kMyProfileScene = 0x7D, kNoName = 0, kAnyLayer = 0xFFFF;
constexpr uint32_t kPlaySound = 0x7C, kAcceptSound = 0x82E02620;
constexpr uint32_t kCareerMode = 10;
constexpr uint32_t kPlayCareerTile = 1;  // the mode select's PLAY CAREER (game\mode_select.cpp)

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }
int64_t Ticks() { return Clock::now().time_since_epoch().count(); }
int64_t Ms(int ms) {
  return std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(ms)).count();
}

std::atomic<int64_t> g_offered_at{0};  // ticks: the prompt was last offered
std::atomic<int64_t> g_guide_asked{0};  // ticks: the guide asked for OPTIONS
std::atomic<int64_t> g_profile_asked{0};  // ticks: the benchmark asked for My Profile back
std::atomic<int64_t> g_seen_any{0};     // ticks: the mode select's input last ran (any thread)
std::atomic<bool> g_open_options{false};
std::atomic<int> g_levels_now{0};       // the tile list's open levels at its last input (Levels)
// The SELECT that opened OPTIONS is still down (WatchRelease).
std::atomic<bool> g_opening_held{false};
std::atomic<uint32_t> g_watch_serial{0};
// Guest UI thread only.
PressGate g_gate;
int g_levels_logged = -1;
OptionsRoute g_route;
int64_t g_seen = 0;  // ticks: the mode select's input last ran

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// Until the SELECT that opened OPTIONS is let go (every controller and the keyboard, as the host reads them; 10 s at
// most), SELECT inside OPTIONS does not count as the next press.
void WatchRelease(uint32_t serial) {
  using namespace std::chrono_literals;
  for (int i = 0; i < 1000 && g_watch_serial.load() == serial; ++i) {
    std::this_thread::sleep_for(10ms);
    fm4::host_input::PadState pad;
    fm4::host_input::ReadPads(&pad);
    if (!(pad.buttons & rex::input::X_INPUT_GAMEPAD_BACK)) break;
  }
  if (g_watch_serial.load() == serial) g_opening_held = false;
}

// The tile list's open levels: 1 at the top, 2 in Free Play's sub list; 0 when unknown.
int Levels(const uint8_t* base, uint32_t screen) {
  const uint32_t list = Load32(base, screen + kSplashList);
  if (!Plausible(list)) return 0;
  const uint32_t first = Load32(base, list + kListPart + kListLevels);
  const uint32_t last = Load32(base, list + kListPart + kListLevels + 4);
  if (!Plausible(first) || last < first || (last - first) % kLevelBytes || last - first > 16 * kLevelBytes) return 0;
  return int((last - first) / kLevelBytes);
}

}  // namespace

bool OnModeSelectInput(PPCContext& ctx, uint8_t* base, uint32_t screen, uint32_t input) {
  if (!Plausible(screen) || !Plausible(input) || REXCVAR_GET(fm4_debug_mode_select_options_off)) return false;
  const int64_t now = Ticks();
  // Back on the mode select (its input away for a moment; or 3 s on if the screen never went): the OPTIONS route is
  // over. SELECT (home) ended it: on to the career home, as the PLAY CAREER tile goes there (its own handler, in this
  // frame instead of the screen's input).
  const bool returned = now - g_seen > Ms(int(PressGate::kGapMs));
  g_seen = now;
  g_seen_any = now;
  const int64_t ms = NowMs();
  if (g_route.ModeSelect(ms, returned)) {
    REXLOG_INFO("[mode select] SELECT (home) in OPTIONS: on to the career home (PLAY CAREER)");
    Guest g(ctx, base);
    g.Call(sub_82607FF0, {screen, kPlayCareerTile});
    return true;
  }
  const int levels = Levels(base, screen);
  g_levels_now.store(levels, std::memory_order_relaxed);
  if (levels != g_levels_logged) {
    g_levels_logged = levels;
    REXLOG_INFO("[mode select] list levels {}: the OPTIONS shortcut {}", levels,
                levels == 1 ? "offered" : "not offered");
  }
  Guest g(ctx, base);
  // Read every frame here (and taken, so nothing else sees it), so a SELECT held from another screen counts as
  // held, not as a new press (mode_select_options_gate.h).
  const bool down = (g.Call(sub_822D0AC8, {input, kMenus, kActionSelect, 1}) & 0xFF) != 0;
  bool offered = false;
  bool fire = g_gate.Frame(ms, down, levels == 1 && !fm4::quit_dialog::Active(), &offered);
  if (offered) {
    g_offered_at = now;
    fm4::options_prompt::Show();
    fm4::update_notice::OnModeSelect();  // a new version's notice, when there is one
  }
  // The guide's OPTIONS.
  const int64_t asked = g_guide_asked.exchange(0);
  if (asked && now - asked < Ms(3000) && levels == 1 && !fm4::quit_dialog::Active()) {
    REXLOG_INFO("[mode select] the guide's OPTIONS");
    fire = true;
  }
  // The benchmark's way back: My Profile as the run found it, its focus put back by the run.
  const int64_t profile_asked = g_profile_asked.exchange(0);
  const bool profile = profile_asked && now - profile_asked < Ms(3000) && levels == 1 && !fm4::quit_dialog::Active();
  if (profile) {
    REXLOG_INFO("[mode select] the benchmark's way back: My Profile");
    fire = true;
  } else if (profile_asked) {
    REXLOG_WARN("[mode select] the benchmark's way back: not now (list levels {}{})", levels,
                fm4::quit_dialog::Active() ? ", QUIT GAME? open" : "");
  }
  if (!fire) return false;
  // The tiles' focus kept for the way back, as a tile's own action keeps it.
  const uint32_t mode = g.Call(sub_8251BA08, {screen});
  const uint32_t list = Load32(base, screen + kSplashList);
  if (Plausible(mode) && Plausible(list)) {
    const uint32_t out = g.Alloc(8);
    Store32(base, out, 0xFFFFFFFFu);
    Store32(base, out + 4, 0xFFFFFFFFu);
    g.Call(sub_826401D8, {list, out, out + 4});
    Store32(base, mode + kTileColumn, Load32(base, out));
    Store32(base, mode + kTileItem, Load32(base, out + 4));
    g.Reset();
  }
  g.CallVirtual(screen, kPlaySound, {screen, Load32(base, kAcceptSound)});
  // (The benchmark's way back: the focus the run put back, and no SELECT of the player's to watch.)
  g_open_options = !profile;
  g_route.Opened(ms);
  g_offered_at = 0;
  if (!profile) {
    g_opening_held = true;
    std::thread(WatchRelease, ++g_watch_serial).detach();
  }
  const uint32_t ui = g.Call(sub_822B9418, {});
  REXLOG_INFO("[mode select] SELECT: OPTIONS opens (tile focus {} {}, game mode {})",
              Plausible(mode) ? int32_t(Load32(base, mode + kTileColumn)) : -1,
              Plausible(mode) ? int32_t(Load32(base, mode + kTileItem)) : -1,
              Plausible(mode) ? int32_t(Load32(base, mode)) : -1);
  g.CallVirtual(ui, kGoToScene, {ui, Load32(base, screen + kHandle), kMyProfileScene, kNoName, kAnyLayer});
  return true;
}

bool TakeOpenOptions() { return g_open_options.exchange(false); }

bool Offered() { return Ticks() - g_offered_at.load(std::memory_order_relaxed) < Ms(100); }

bool Up() { return Ticks() - g_seen_any.load(std::memory_order_relaxed) < Ms(150); }

int OpenLevels() { return g_levels_now.load(std::memory_order_relaxed); }

void RequestOptions() { g_guide_asked = Ticks(); }

void RequestProfile() { g_profile_asked = Ticks(); }

}  // namespace fm4::mode_select_options

// A screen's SELECT (home; r3 the screen): on the career's route it goes back to the
// career home that PLAY CAREER opened under the screens, in a career game mode only. On
// the OPTIONS route no career home is under My Profile and the game mode is the mode
// select's: the career's mode is set, so the game's own handler takes its career branch
// (its sound, the career home's focus reset, back to the career home's place - the mode
// select, as nothing is under it); the mode select then opens the career home in its
// first frame as PLAY CAREER. The SELECT that opened OPTIONS is not a second press:
// until it is let go the handler runs as it is (in game mode 0 it does nothing).
REX_HOOK_RAW(sub_82520400) {
  using namespace fm4::mode_select_options;
  switch (g_route.OnHome(NowMs(), g_opening_held.load())) {
    case OptionsRoute::Home::kHome: {
      REXLOG_INFO("[mode select] SELECT (home) in OPTIONS: back to the mode select, then the career home");
      Guest g(ctx, base);
      g.Call(sub_8252B580, {ctx.r3.u32, kCareerMode});
      break;
    }
    case OptionsRoute::Home::kHeld: {
      static uint32_t logged = 0;  // (once per opening)
      if (logged != g_watch_serial.load()) {
        logged = g_watch_serial.load();
        REXLOG_INFO("[mode select] SELECT (home) in OPTIONS: still the press that opened it - nothing");
      }
      break;
    }
    case OptionsRoute::Home::kNotOurs:
      break;
  }
  __imp__sub_82520400(ctx, base);
}
