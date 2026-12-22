// Quitting with a controller. On the
// Xbox 360 the Guide button left the
// game; FM4 has no quit of its own.
//
//   - The title screen ("Press A to start the game"): B (or Escape) opens the confirm,
//     "QUIT GAME?" (app\quit_dialog.cpp). The title's own B does nothing there. No B prompt:
//     the title draws no button bar (its one prompt is the scene's "Press A to start the game"
//     line; the front end's HELP_BUTTON_BAR, which CSplash's vtable +0xB0 sub_82520500 returns,
//     is empty and hidden there - a B item put in it never showed, and at the
//     title's first frame the front end's header, sub_824B2350([0x82DC3828]), is not there yet,
//     so sub_82520500 would read through a null pointer).
//   - The career menu (PLAY CAREER: GO RACE, CARS, UPGRADE, PAINT, MY PROFILE): a sixth entry,
//     QUIT GAME, below MY PROFILE, opening the same confirm.
//   - A yes closes the window as the player's close does (benchmark_results::RequestQuit, the
//     unattended benchmark's quit), once the game is not saving (Saving below).
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   CSplash     ForzaUI::CSplash (vtable 0x82046AD4; scene 0xDD 120_P_PRE_SPLASH: the title and the
//               mode select). Slot 9 (+0x24) sub_82617698 is its input, every frame (r3 the
//               screen). It does nothing while +0x23C is set; it then asks sub_8241C1A0(+0x234)
//               how many players are signed in: none is the title, where it reads the pad itself
//               (the controllers [0x82DC3818]: A starts, sub_825EA598; B returns at once, taken
//               and unused), any is the mode select's list (B there goes back).
//   CMainMenu   ForzaUI::CMainMenu (vtable 0x8203E9C4; scene 0x6B 102_H_CAR_HOME), the career menu.
//               sub_825896B8 builds its menu tree once (root list at +0x1DC: the sub-lists
//               GO RACE 0, CARS 1, UPGRADE 2, PAINT 3 by sub_826756B0, then item 4 MY PROFILE by
//               sub_82675768(list, TRef* label (consumed), item, enabled, 0)) and, every call, its
//               item -> action map at +0x164 (sub_82588FE8(map, item, &{1, scene}, 0); scene
//               0xFFFF for the items its code handles itself). sub_82591398(this, item) runs an
//               activated item (reached from the list's A through the screen's event handler,
//               vtable slot 0 sub_82593220); unknown items take its default path.
//   Saves       The profile, its database, replays and liveries are files of content packages
//               (XContentCreateEx sub_8275D538, XContentFlush sub_8275D5D0, XContentClose
//               sub_8275D5C8: the XDK's wrappers of the Xam imports), which the SDK mounts as
//               \Device\Content\<n>\ devices; a save opens their files for writing. Seen on the
//               test profile (fm4_debug_quit_trace): the profile's package (B13E...:, ForzaProfile,
//               opened at the sign-in) and the DLC packages stay open the whole session, so an
//               open package is no sign of a save; a save writes its files - ForzaProfile (20 KB,
//               a few ms), PlayerDatabase - and commits each with XContentFlush (asynchronous:
//               0x3E5), the sign-in's two 20 ms apart. The guard (Saving) counts a content call
//               under way, a content file open for writing, and the 1.5 s after either.
#include "game/quit_game.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>  // GetAsyncKeyState: Escape on the title screen
#else
#include "app/win32_shim.h"
#endif

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/device.h>
#include <rex/filesystem/entry.h>
#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xfile.h>

#include "app/first_run_resolution.h"
#include "app/host_input.h"
#include "app/keyboard_input.h"
#include "app/quit_dialog.h"
#include "app/title_version.h"
#include "game/arcade_cars.h"
#include "game/guest_call.h"
#include "game/guest_debug.h"
#include "game/mode_select_options.h"
#include "game/multiscreen.h"



#include "game/title_skip.h"

FM4_DEV_CVAR_BOOL(fm4_debug_quit_trace, false, "FM4",
                  "Test aid: log the game's content packages being opened, flushed and closed, "
                  "and its content files open for writing, as the quit's save guard sees "
                  "them");
FM4_DEV_CVAR_BOOL(fm4_debug_quit_during_save, false, "FM4",
                  "Test aid: the first time the game commits a save (XContentFlush), the "
                  "quit's confirm opens and answers yes by itself - the game must quit only "
                  "once the save is done");

REX_EXTERN(sub_82675768);  // a menu list: add an item (list, TRef* label (consumed), item, enabled, 0)
REX_EXTERN(sub_82588FE8);  // item -> action map: insert (map, item, &{kind, scene}, 0)
REX_EXTERN(sub_8241C1A0);  // CSplash: signed-in players (users object)

REX_EXTERN(__imp__sub_82617698);
REX_EXTERN(__imp__sub_825EA598);
REX_EXTERN(__imp__sub_825896B8);
REX_EXTERN(__imp__sub_82591398);
REX_EXTERN(__imp__sub_8275D538);
REX_EXTERN(__imp__sub_8275D5C8);
REX_EXTERN(__imp__sub_8275D5D0);

namespace fm4::quit_game {
namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kSplashBusy = 0x23C;    // CSplash: set while it takes no input
constexpr uint32_t kSplashUsers = 0x234;   // CSplash: what sub_8241C1A0 counts
constexpr uint32_t kMenuRoot = 0x1DC;      // CMainMenu: the menu tree's top list
constexpr uint32_t kMenuActions = 0x164;   // CMainMenu: item -> action map
constexpr uint32_t kQuitItem = 0x40;       // after the game's items (0x00..0x1A)
constexpr uint32_t kActionByCode = 0xFFFF;  // an action with no scene: the item's code acts
constexpr const char* kQuitLabel = "QUIT GAME";  // the pick

// A save closes its files and then its package; the guard waits this long after the last of it.
constexpr auto kQuiet = std::chrono::milliseconds(1500);

int64_t Ticks() { return Clock::now().time_since_epoch().count(); }

// ---------------------------------------------------------------------------------------------
// The save guard.

std::atomic<int> g_content_calls{0};      // XContentCreateEx / Flush / Close under way
std::atomic<int64_t> g_last_activity{0};  // when one ended, or a file open for writing was seen

uint32_t WriteAccess() {
  using rex::filesystem::FileAccess;
  return FileAccess::kGenericWrite | FileAccess::kGenericAll | FileAccess::kFileWriteData |
         FileAccess::kFileAppendData;
}

// The content files open for writing (their devices' paths), at most `limit` of them.
std::vector<std::string> WriteOpenContentFiles(size_t limit) {
  std::vector<std::string> open;
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel) return open;
  for (const auto& file : kernel->object_table()->GetObjectsByType<rex::system::XFile>()) {
    if (!file || !(file->file_access() & WriteAccess())) continue;
    const rex::filesystem::Entry* entry = file->entry();
    const rex::filesystem::Device* device = entry ? entry->device() : nullptr;
    if (!device || device->mount_path().rfind("\\Device\\Content\\", 0) != 0) continue;
    open.push_back(device->mount_path() + file->path());
    if (open.size() >= limit) break;
  }
  return open;
}

std::string GuestText(uint8_t* base, uint32_t address) {
  return address ? fm4::GuestString(base, address, 64) : std::string();
}

void Trace(const std::string& line) {
  if (REXCVAR_GET(fm4_debug_quit_trace)) REXLOG_INFO("[quit] {}", line);
}

// fm4_debug_quit_trace: the content files open for writing, logged as they change (polled, so a
// write of a few milliseconds - the 20 KB ForzaProfile - can pass unseen).
void WatchFiles() {
  std::string last;
  while (REXCVAR_GET(fm4_debug_quit_trace)) {
    std::string now;
    for (const std::string& f : WriteOpenContentFiles(16)) now += (now.empty() ? "" : ", ") + f;
    if (now != last) {
      REXLOG_INFO("[quit] content files open for writing: {}", now.empty() ? "none" : now);
      last = now;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

void StartWatch() {
  static std::once_flag once;
  if (!REXCVAR_GET(fm4_debug_quit_trace)) return;
  std::call_once(once, [] { std::thread(WatchFiles).detach(); });
}

// A content call (create, flush, close) under way: counted while it runs, stamped when it ends.
struct ContentCall {
  ContentCall() { ++g_content_calls; }
  ~ContentCall() {
    g_last_activity = Ticks();
    --g_content_calls;
  }
};

// ---------------------------------------------------------------------------------------------
// The title screen: B (or Escape) opens the confirm.

std::atomic<bool> g_title{false};  // the title's state, as last seen (set on the guest's UI thread)
bool g_cancel_down = true;   // B or Escape held at the last look (a press held in is not one)

bool CancelDown() {
  // A page of FM4ever's owns the controller (the in-game guide's Esc / B): counted as held, so it is
  // no press on the title, now or once the page has gone.
  if (host_input::GuestBlocked()) return true;
  host_input::PadState pad;
  host_input::ReadPads(&pad);
  if (pad.buttons & rex::input::X_INPUT_GAMEPAD_B) return true;
  // Escape as such only without the keyboard's pad: with it, B's keys (Esc, Backspace and the right mouse button by
  // default) are the pad's B above, by the player's bindings.
  if (fm4::keyboard_input::KeyboardIsPad()) return false;
  if (!(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

std::atomic<int64_t> g_title_seen{0}, g_title_since{0};  // ticks: title's input last ran, came up
// A on the title started the game (sub_825EA598): the title counts as
// gone at once - the game's A line goes in that frame, with no fade
// (frame 3567 full, 3568 gone) - until its input runs in another state.
std::atomic<bool> g_title_started{false};
// A on the title has started the game once this session (before that, the warning screens).
std::atomic<bool> g_title_left_once{false};

void OnTitle(bool title) {
  const int64_t now = Ticks();
  if (g_title_started) {
    if (!title) g_title_started = false;
    title = false;
  }
  // (Gone for a moment counts as gone: the title came up again.)
  const bool was_up = now - g_title_seen.load() <
                      std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(150)).count();
  if (title) {
    if (!was_up) {
      g_title_since = now;
      quit_dialog::ShowTitlePrompt();  // (again after an attract movie that stopped the input)
      title_version::Show();           // FM4ever's version in the corner
    }
    g_title_seen = now;
  }
  if (title != g_title) {
    g_title = title;
    REXLOG_INFO("[quit] title screen {}", title ? "up: B quits" : "left");
    StartWatch();
  }
  const bool down = CancelDown();
  const bool pressed = down && !g_cancel_down;
  g_cancel_down = down;
  // (The B or Escape that answered the confirm's NO is still that press here.)
  if (!title || !pressed || quit_dialog::Active()) return;
  REXLOG_INFO("[quit] B on the title screen");
  quit_dialog::Open();
}

}  // namespace

bool TitleUp(double* seconds) {
  const int64_t now = Ticks();
  const auto ms = [](int64_t ticks) {
    return double(std::chrono::duration_cast<std::chrono::microseconds>(Clock::duration(ticks)).count()) /
           1000.0;
  };
  if (!g_title || g_title_started || ms(now - g_title_seen.load()) > 150.0) return false;
  *seconds = ms(now - g_title_since.load()) / 1000.0;
  return true;
}

bool StartScreens() {
  double seconds = 0.0;
  return !g_title_left_once.load(std::memory_order_relaxed) || TitleUp(&seconds);
}

bool Saving() {
  if (g_content_calls > 0) return true;
  if (!WriteOpenContentFiles(1).empty()) {
    g_last_activity = Ticks();
    return true;
  }
  return Ticks() - g_last_activity.load() <
         std::chrono::duration_cast<Clock::duration>(kQuiet).count();
}

}  // namespace fm4::quit_game

using namespace fm4::quit_game;

// CSplash's input (vtable 0x82046AD4 slot 9): the title screen is where it takes input with nobody
// signed in.
REX_HOOK_RAW(sub_82617698) {
  const uint32_t screen = ctx.r3.u32;
  bool title = false, known = false;
  if (screen && base[screen + kSplashBusy] == 0) {
    if (const uint32_t users = Load32(base, screen + kSplashUsers)) {
      Guest g(ctx, base);
      title = (g.Call(sub_8241C1A0, {users}) & 0xFF) == 0;
      known = true;
    }
  }
  // The title takes its A (the skip's or the player's) only once its background, the
  // front end's header, is up: the game's handler of the profile's load reads the header without a
  // check (title_skip.cpp). Until then the game's input does not run (a few frames).
  const bool ready = !title || fm4::title_skip::TitleReady(ctx, base);
  // (ENHANCEMENTS > SKIP LOGOS AND TITLE): the title's A, given for the player the first
  // time the title takes input; the game's own input does not run in that frame.
  const bool skipped = title && ready && fm4::title_skip::StartFromTitle(ctx, base, screen);
  // SELECT on the mode select (a player signed in) opens My Profile > OPTIONS; the game's own input does
  // not run in that frame.
  const bool options = known && !title && fm4::mode_select_options::OnModeSelectInput(ctx, base, screen, ctx.r4.u32);
  // The mode select reached - a profile with a career, which has no opening race.
  if (known && !title) fm4::first_run::OnModeSelect();
  const bool run = ready && !skipped && !options;
  if (title && ready) fm4::multiscreen::OnTitle(ctx, base);  // the development build's test aids
  if (run) __imp__sub_82617698(ctx, base);
  OnTitle(title);
  // The title signs in the controller whose press it reads - the controllers object
  // ([0x82DC3818]) keeps the index of the last one with a button down (+0x6E20, written by its
  // update sub_822B58E8 polling users 0-3 in order), and this input takes A from that one. Only
  // user 0 has a profile, so a press on a second pad asked for another and showed "No Gamer
  // Profiles". While the title waits, the pad pressed is user 0 (SDK patch 96); kept as it is
  // while the screen takes no input, and released with the A that starts the game (g_title) - or,
  // after the skip, with the first press.
  if (known) fm4::host_input::FirstPadFollowsPress(g_title || fm4::title_skip::PadFollows());
  if (run) fm4::arcade_cars::OnTitleFrame(ctx, base, screen);  // unlock codes
}

// CSplash: A on the title starts the game (the sign-in and the profile's load). The game's A line
// goes in this frame; the B prompt goes with it.
REX_HOOK_RAW(sub_825EA598) {
  fm4::quit_game::g_title_started = true;
  fm4::quit_game::g_title_left_once = true;
  REXLOG_INFO("[quit] A on the title screen: the B prompt goes with the A line");
  __imp__sub_825EA598(ctx, base);
}

// CMainMenu: its menu tree (built once) gets QUIT GAME last, below MY PROFILE; its item ->
// action map (filled every call) an action the item's code takes.
REX_HOOK_RAW(sub_825896B8) {
  const uint32_t menu = ctx.r3.u32;
  const bool built = menu && Load32(base, menu + kMenuRoot) != 0;
  __imp__sub_825896B8(ctx, base);
  if (!menu) return;
  Guest g(ctx, base);
  const uint32_t root = Load32(base, menu + kMenuRoot);
  if (!built && root) {
    const uint32_t label = g.String(kQuitLabel);  // the item takes this reference
    g.Call(sub_82675768, {root, g.Slot(label), kQuitItem, 1, 0});
    g.Reset();
    REXLOG_INFO("[quit] career menu {:08X}: {} added", menu, kQuitLabel);
  }
  const uint32_t action = g.Alloc(8);
  Store32(base, action, 1);
  Store32(base, action + 4, kActionByCode);
  g.Call(sub_82588FE8, {menu + kMenuActions, kQuitItem, action, 0});



}

// CMainMenu: an item was activated; QUIT GAME opens the confirm and leaves the menu as it is.
REX_HOOK_RAW(sub_82591398) {



  if (ctx.r4.u32 == kQuitItem) {
    REXLOG_INFO("[quit] {} on the career menu", kQuitLabel);
    StartWatch();
    fm4::quit_dialog::Open();
    return;
  }
  __imp__sub_82591398(ctx, base);
}

// XContentCreateEx (user, root name, XCONTENT_DATA*, flags, ...): a package opened or created.
REX_HOOK_RAW(sub_8275D538) {
  const std::string root = GuestText(base, ctx.r4.u32);
  const std::string file = ctx.r5.u32 ? GuestText(base, ctx.r5.u32 + 0x108) : std::string();
  const uint32_t flags = ctx.r6.u32;
  {
    ContentCall call;
    __imp__sub_8275D538(ctx, base);
  }
  if (REXCVAR_GET(fm4_debug_quit_trace)) {
    REXLOG_INFO("[quit] XContentCreateEx {}: '{}' flags {:X} -> {:X}", root, file, flags, ctx.r3.u32);
  }
}

// XContentClose (root name, overlapped).
REX_HOOK_RAW(sub_8275D5C8) {
  const std::string root = GuestText(base, ctx.r3.u32);
  {
    ContentCall call;
    __imp__sub_8275D5C8(ctx, base);
  }
  if (REXCVAR_GET(fm4_debug_quit_trace)) {
    REXLOG_INFO("[quit] XContentClose {} -> {:X}", root, ctx.r3.u32);
  }
}

// XContentFlush (root name, overlapped).
REX_HOOK_RAW(sub_8275D5D0) {
  const std::string root = GuestText(base, ctx.r3.u32);
  {
    ContentCall call;
    // fm4_debug_quit_during_save: the confirm answers yes while the save is being committed.
    static std::atomic<bool> asked{false};
    if (REXCVAR_GET(fm4_debug_quit_during_save) && !asked.exchange(true)) {
      REXLOG_INFO("[quit] test: the game is saving ({}); quitting through the confirm", root);
      fm4::quit_dialog::Open(true);
    }
    __imp__sub_8275D5D0(ctx, base);
  }
  if (REXCVAR_GET(fm4_debug_quit_trace)) {
    REXLOG_INFO("[quit] XContentFlush {} -> {:X}", root, ctx.r3.u32);
  }
}
