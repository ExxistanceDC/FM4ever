// The benchmark.
//
// PC GRAPHICS > RUN BENCHMARK (SAVE on that row, pc_settings_menu.cpp) plays a replay that ships with
// the port - the recording of the Amalfi Coast (Positano), about 75 s with a full grid,
// the heavier of the two he recorded (the Nurburgring's, needs ~20% less render-thread
// CPU; fm4_benchmark_replay picks another folder, for development only) - through the game's own
// replay theater, with the chase camera. It measures a fixed window frame by frame - every game
// frame drawn, the game loop paced by the FRAME RATE and VSYNC as in a
// race (until then the run forced UNLIMITED with VSYNC off) - pauses the
// replay the moment the window ends and shows the results over black (and writes them to files),
// and once they are closed leaves the replay and goes back to PC GRAPHICS. The player's saves are left as they were:
// the replay is read from the benchmark's own package folder (fm4_benchmark_replays, through the
// content manager's path override, SDK patch 70), and the save the game writes when the replay
// ends is put back byte for byte (it re-exports the same profile database: no statement writes a
// Profile0_* table during a run).
//
// The run, driven by a synthetic pad (app\scripted_input.cpp) where the game wants a button:
//   1. My Profile runs MY REPLAYS (item 0xF) from its own input: the replay theater lists the
//      benchmark's one replay; A opens FILE OPTIONS, A on LOAD <name> loads it. My Profile's
//      handler (sub_825620A8, dialog 3) goes to the replay's loading scene (0x62, CLoadingReplay)
//      in game mode 24; the replay HUD scene (0xD3) marks it playing.
//   2. The replay's TV cameras (types 12-14) are swapped for the chase camera (type 0) as the game
//      sets its active camera (CamMgr::SetActiveCamera sub_82687860, game\camera_cuts.cpp).
//   3. After the window the replay pauses (its own pause, HoldPaused) and the results page shows
//      over black; once it is closed,
//      B shows the replay's HUD bar, B on EXIT unloads the replay (scene 0xEC);
//      the game goes back to the replay theater (a CPopupLoadSaveReplay, sub_824B3FB0); B leaves it
//      for the screen My Profile was opened from; My Profile opens again the way it was opened
//      (game\benchmark_walk.h: A on the career home's MY PROFILE, or the mode select's
//      own opening), its focus put back on OPTIONS > PC GRAPHICS; and PC GRAPHICS (item 0x42)
//      opens again. A screen the walk does not know, or any other scene, stops it at once.
// The pad's presses make no sound: each one the menus take plays the menu's sound, so
// the player's one A on RUN BENCHMARK sounded three times (its own and the two As in the theater).
// From the pad's first press until the game's loading screen for the replay shows, and from leaving
// the replay to the run's end, the UI's sound events do not start (sub_8299BF28 below). The
// player's A plays its sound before the run starts; the game's loading screen, the music and the
// cars sound as before.
//
// Unattended (fm4_benchmark_autorun): from boot the
// benchmark's pad walks the splash screens, the title, its notice and the career menu to My Profile
// (AutorunWalk: each press once the screen takes input, until the next scene comes), the run then
// starts as above, writes its files without the page, puts the profile's files back and closes the
// window as the player's close does (benchmark_results::RequestQuit), so the process exits with 0.
// With fm4_benchmark_autorun_exit off the page shows instead and the run ends as from the menu.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis; traces in the doc):
//   [0x82DC3828]        the front end's game object: +0x10 the game mode (sub_8251BA08 returns
//                       &mode; 10 in the career's menus, 24 for a replay), +0x10 + 0x888 / 0x88C
//                       My Profile's menu focus (column, item).
//   Scenes              the index in the scene table built by sub_824E64F8 (+4 + 8 * id: factory,
//                       name); CUserInterface4 (sub_822B9418) vtable +0x40 = sub_8298E128 goes to
//                       one (manager, owner handle, id, name, -1).
//   CMyProfile          vtable 0x8203EB04: slot 9 (+0x24) sub_8255B018 its input, every frame;
//                       sub_8258F868 (this, item) runs a menu item.
//   CDatabase::Query    sub_8285E4F0 (out, db, const char* sql): every statement of the game's
//                       SQLite database, the profile's Profile0_* tables included.
//   UI sounds           a scene's vtable +0x7C (sub_8298A398, in CMyProfile's, CMainMenu's and
//                       CNotificationPopup's vtables) plays a sound event of ui4audio.xml by its
//                       name's hash: [0x82DC380C] (CUserInterface4) +0xF0, sub_82986BF0, hands it
//                       to the UI audio (+0x54) as sub_8299BF28 (audio, scene, hash, position or 0).
#include "game/benchmark.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>  // __cpuid: the CPU's name for the results
#else
#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <numeric>
#include <string>
#include <string_view>
#include <thread>

#include <fm4setup/install_layout.h>
#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "app/benchmark_results.h"
#include "app/host_input.h"
#include "app/next_start_label.h"
#include "app/user_settings.h"
#include "game/achievements_menu.h"
#include "game/benchmark_walk.h"
#include "game/block_deflate.h"
#include "game/guest_call.h"
#include "game/guest_debug.h"
#include "game/guide_game.h"
#include "game/loop_rate.h"
#include "game/mode_select_options.h"
#include "game/new_car_marks.h"
#include "game/rerate.h"
#include "game/sql_probe.h"
#include "game/title_skip.h"
#include "gpu/frame_stats.h"
#include "gpu/frame_timing.h"
#include "gpu/shadow_capture.h"
#include "app/path_text.h"
#if FM4_HAS_STREAMLINE
#include "gpu/framegen.h"
#endif

REXCVAR_DECLARE(int32_t, fm4_frame_rate);     // PC DISPLAY > FRAME RATE (gpu\render_rate.cpp)
REXCVAR_DECLARE(bool, d3d12_present_vsync);   // PC DISPLAY > VSYNC (SDK)
REXCVAR_DECLARE(bool, fm4_xbox360_scene_bands);  // the scene in the Xbox 360's bands (game\scene_tiling.cpp)

REXCVAR_DEFINE_STRING(fm4_benchmark_dir, "benchmarks", "FM4",
                      "PC GRAPHICS > RUN BENCHMARK writes its results here: <date> <time>.txt, "
                      "the frames as <date> <time> frames.csv, and a line per run in history.csv "
                      "(relative to the working directory)");
REXCVAR_DEFINE_INT32(fm4_benchmark_seconds, 70, "FM4",
                     "How long the benchmark measures, from the start of its replay (seconds; the "
                     "replays are one lap of about 75 s, then they start again)");
REXCVAR_DEFINE_BOOL(fm4_benchmark_row, true, "FM4",
                    "PC GRAPHICS shows the RUN BENCHMARK row (when its replay is there)");
REXCVAR_DEFINE_STRING(fm4_benchmark_replays, "benchmark", "FM4",
                      "Folder of the benchmark's replays: one replay package per subfolder (its "
                      "DatabaseReservedName4001 index and the replay's own folder), loaded in place "
                      "of the profile's MY REPLAYS while a run starts");
REXCVAR_DEFINE_STRING(fm4_benchmark_replay, "amalfi-stock", "FM4",
                      "The benchmark's replay, a subfolder of fm4_benchmark_replays: "
                      "amalfi-stock, the one the port ships (recorded with the game's own cars "
                      "only - disc 1 and Disc 2 - so every install draws the same field). "
                      "Development only: another replay package's folder (amalfi: the first "
                      "recording, whose field held DLC cars)");
FM4_DEV_CVAR_STRING(fm4_debug_benchmark_package, "", "FM4",
                    "Test runs: the profile's replay package (MY REPLAYS) is this folder for the "
                    "whole session, to make or check a benchmark replay package with the game's "
                    "own replay theater");
FM4_DEV_CVAR_STRING(fm4_debug_benchmark_keep, "", "FM4",
                    "Test runs: save files the game rewrote during a run here, as it wrote them, "
                    "before the run puts the originals back");
FM4_DEV_CVAR_INT32(fm4_debug_benchmark_results, 0, "FM4",
                   "Test runs: show the benchmark results page with made-up frames this many "
                   "seconds after the start, to check its layout (0 = off)");
FM4_DEV_CVAR_INT32(fm4_debug_benchmark_cover, 0, "FM4",
                   "Test runs: show the benchmark's loading screen for 8 s this many seconds "
                   "after the start, to check its look (0 = off)");
FM4_DEV_CVAR_INT32(fm4_debug_benchmark_runs, 1, "FM4",
                   "Test runs: fm4_benchmark_autorun runs the benchmark this many times in one "
                   "session - after each window the replay is left for My Profile and "
                   "loaded again, as a player's second RUN BENCHMARK does; the files of every "
                   "run are written, the game quits after the last")
    .range(1, 8);
FM4_DEV_CVAR_STRING(fm4_debug_benchmark_first_replays, "", "FM4",
                    "Test runs, with fm4_debug_benchmark_runs: the replay of every run but the "
                    "last (a folder of fm4_benchmark_replays, e.g. nurburgring), so the last "
                    "run loads its track after another one; empty: fm4_benchmark_replay "
                    "every time");
FM4_DEV_CVAR_BOOL(fm4_debug_benchmark_own_keys, false, "FM4",
                  "Test runs: the benchmark's replay package is read with the signed-in profile's "
                  "keys, not the default profile's - for a package that is a copy of that "
                  "profile's own MY REPLAYS (a replay saved in a race), played unattended "
                  "as fm4_benchmark_replay");

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_debug_benchmark_camera, -1, "FM4",
                     "Test aid: the camera the benchmark's replay swaps its TV cameras for - a "
                     "camera type of the factory sub_82691EF8 (2 = cockpit, 3 = hood, 4 = "
                     "bumper); -1 = the chase camera, as RUN BENCHMARK")
    .range(-1, 11)
    .debug_only();
REXCVAR_DEFINE_BOOL(fm4_debug_ui_sounds, false, "FM4",
                    "Test aid: log every UI sound event the game starts (its name's hash, "
                    "the benchmark's phase) and those a benchmark run keeps quiet")
    .debug_only();
REXCVAR_DEFINE_BOOL(fm4_debug_benchmark_hud, false, "FM4",
                    "Test aid: the benchmark's replay keeps its HUD (place, laps, the replay "
                    "bar) until the game hides it, about 8 s after it is made, for frame "
                    "captures of the race HUD over a replay; false = hidden from the start, as "
                    "RUN BENCHMARK")
    .debug_only();
#endif
REXCVAR_DEFINE_BOOL(fm4_benchmark_uncapped, true, "FM4",
                    "The benchmark's replay rate: true draws the replay every game frame "
                    "while its window is measured, the game loop paced by PC DISPLAY > FRAME "
                    "RATE and VSYNC as in a race (DEFAULT and 60: 60; 120; UNLIMITED: the "
                    "display's refresh with VSYNC ON, else as fast as the PC draws). "
                    "false (development only): the replay at the Xbox 360's 30 whatever FRAME "
                    "RATE says, as runs were earlier; history.csv's every_frame column tells them apart");
FM4_DEV_CVAR_INT32(fm4_debug_profile_item, 0, "FM4",
                   "Test aid, with fm4_benchmark_autorun: the walk to My Profile then runs "
                   "this menu item (e.g. 17 = 0x11, OPTIONS > CONTROLLER) instead of the "
                   "benchmark and leaves the game there (0 = the benchmark)");
FM4_DEV_CVAR_STRING(fm4_debug_menu_walk, "", "FM4",
                    "Test aid, with fm4_benchmark_autorun: once the career menu takes input, "
                    "these presses instead of the walk to My Profile, then the game is left "
                    "there: 'BUTTON[:seconds after],...' (A B X Y START BACK LB RB UP DOWN LEFT "
                    "RIGHT; 1.5 s after each by default; DUMP writes a frame as F10 does); the scene "
                    "after each press is logged");
FM4_DEV_CVAR_BOOL(fm4_debug_benchmark_mode_select, false, "FM4",
                  "Test aid, with fm4_benchmark_autorun: the walk goes from the career menu back to "
                  "the mode select (B) and opens My Profile with its SELECT shortcut (BACK), so "
                  "the run starts from the mode select's My Profile; with fm4_debug_benchmark_runs "
                  "2 the way back between the runs is the mode select's");
REXCVAR_DEFINE_BOOL(fm4_benchmark_autorun, false, "FM4",
                    "Unattended benchmark: the game skips its movies, walks the opening screens "
                    "and menus with its own pad, runs the benchmark replay, writes the "
                    "results as usual and (fm4_benchmark_autorun_exit) quits");
REXCVAR_DEFINE_BOOL(fm4_benchmark_autorun_exit, true, "FM4",
                    "With fm4_benchmark_autorun: quit the game cleanly once the results are written "
                    "(false: show the results page; closing it goes back to PC GRAPHICS, as from "
                    "the menu)");
REXCVAR_DEFINE_INT32(fm4_benchmark_autorun_timeout, 150, "FM4",
                     "With fm4_benchmark_autorun: give up (and quit, no results) when the replay is "
                     "not playing this many seconds after the game started");

REX_EXTERN(sub_8258F868);  // CMyProfile: run a menu item (this, item)
REX_EXTERN(__imp__sub_825A0180);
REX_EXTERN(__imp__sub_82645BA0);
REX_EXTERN(__imp__sub_82648E98);
REX_EXTERN(__imp__sub_8285E4F0);
REX_EXTERN(__imp__sub_8298E128);
REX_EXTERN(__imp__sub_8255B018);
REX_EXTERN(__imp__sub_824B3FB0);
REX_EXTERN(__imp__sub_825C8688);
REX_EXTERN(__imp__sub_8299BF28);
REX_EXTERN(sub_822B1C88);  // a UI scene: send an event (this, event id)
REX_EXTERN(sub_82406580);  // the game's play state: set (this, state); 0 pauses, 1 plays

namespace fm4::benchmark {
void StartRun(uint8_t* base, uint32_t profile_screen);  // Start without the guest context
namespace {
void EndAutorun();

namespace fs = std::filesystem;

// The replays' and results' folders: a relative one is the exe's (the release ships
// benchmark\ beside FM4ever.exe), not the working folder a shortcut may set.
fs::path ExeRelative(const std::string& value) {
  return fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), value);
}

using fm4::guest::Guest;
using fm4::guest::Load32;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kGameObject = 0x82DC3828;  // +0x10: the game mode (24 while a replay plays)
constexpr uint32_t kModeOffset = 0x10;
constexpr uint32_t kMyReplaysItem = 0xF;          // My Profile > MEDIA > MY REPLAYS
constexpr uint32_t kMyProfileVtable = 0x8203EB04;  // ForzaUI::CMyProfile (RTTI), its screen part
constexpr uint32_t kReplayLoadingScene = 0x62;    // CLoadingReplay (factory sub_824E4888)
constexpr uint32_t kReplayHudScene = 0xD3;        // 926_REPLAY_HUD ("InGameCommon"): it plays
constexpr uint32_t kUnloadingScene = 0xEC;        // 6_C_INI_UNLOADING: leaving the replay
constexpr uint32_t kPcGraphicsItem = 0x42;        // My Profile > OPTIONS > PC GRAPHICS
constexpr uint32_t kReplayMode = 24;              // the game mode while a replay loads and plays
constexpr uint32_t kFrontEndScene = 0x0E;         // 100_P_PRE_BACKGROUNDMAIN: back in the menus
constexpr uint32_t kMyProfileScene = 0x7D;        // 801_C_PROFILE_MAIN: My Profile
// The unattended run's way there (scene table sub_824E64F8: +4 + 8 * id factory, name; classes by
// the vtables their constructors store): the title is 0x0E (100_P_PRE_BACKGROUNDMAIN,
// CBackgroundMain, factory sub_824DBFC0), A on it loads the profile and shows a notice, 0x8E
// (032_D_POP_MESSAGE, CNotificationPopup, vtable 0x820411B4, input slot 9 sub_825A0180), whose A
// goes to the career menu, 0x6B (102_H_CAR_HOME, CMainMenu, vtable 0x8203E9C4, input slot 9
// sub_82554410: GO RACE focused, MY PROFILE four down).
constexpr uint32_t kSplashScene = 0xDD;           // 120_P_PRE_SPLASH (CSplash): the splash screens
constexpr uint32_t kNoticeScene = 0x8E;
constexpr uint32_t kCareerMenuScene = 0x6B;
// CMainMenu's list: [menu + 0x174] + 0x6C, whose vtable (0x82051DFC) has prev (+0x1C,
// sub_82645C30), next (+0x20, sub_82645BA0: DPAD DOWN) and activate (+0x24, sub_82648E98: A) -
// what the menu's input (sub_82554410) calls for the presses it takes. The walk counts those calls
// on this list, so each press is known to have been taken (a menu that is still coming in drops
// them: seen, four DOWNs and an A lost 0.2 s after the menu's scene).
constexpr uint32_t kMainMenuListOffset = 0x174;
// The loading screen's line (the game's Main.str): on the way to the replay, and back to the menus.
constexpr const char* kLoadingText = "LOADING... PLEASE WAIT";
constexpr const char* kLoadingMenusText = "LOADING MENUS. PLEASE WAIT...";
// The game mode's struct (sub_8251BA08 = [0x82DC3828] + 0x10) keeps My Profile's focus, the menu's
// column and item, at +0x888 / +0x88C: sub_8258F868 stores them (0x8258F8D8 / 0x8258F8E4) before it
// leaves for an item's scene, and My Profile puts its focus back from them.
constexpr uint32_t kMenuColumnOffset = 0x10 + 0x888, kMenuItemOffset = 0x10 + 0x88C;
constexpr double kStartWindowSeconds = 15.0;      // the first seconds (the grid in view), apart
constexpr double kSettleSeconds = 1.5;            // from the replay HUD to the window's start
// CReplayHud (sub_825C8688 below): +0x1E0 set while hidden; [0x82DDED24] its "hide" event.
constexpr uint32_t kHudHiddenOffset = 0x1E0;
constexpr uint32_t kHudHideEvent = 0x82DDED24;
constexpr uint32_t kChaseCamera = 0;              // FollowCam
// The replay's own pause (FM4ever's analysis): [0x82DC3830] + 4 is the game's play state, the
// object CReplayDVRControls' input (sub_82658490) pauses and plays: its A (action 0x4C) calls
// sub_82406AA0, which toggles through sub_82406580 (this, state) - 0 pauses, 1 plays - and
// CReplayHud's photo-mode callback (sub_825C8728) calls it with 0 before its scene. sub_823EE138,
// called from it, keeps the paused flag at +0xC.
constexpr uint32_t kGameState = 0x82DC3830;
constexpr uint32_t kPlayStateOffset = 4;
constexpr uint32_t kPausedOffset = 0xC;

enum class Phase { kIdle, kOpening, kLoading, kRunning, kLeaving, kResults };

std::atomic<Phase> g_phase{Phase::kIdle};
std::atomic<uint16_t> g_buttons{0};
std::atomic<uint8_t> g_trigger{0};
std::atomic<bool> g_package_active{false};  // the replay package is the benchmark's
std::atomic<bool> g_scene_loading{false};   // the replay's loading scene came
std::atomic<bool> g_playing{false};         // and its HUD: the replay plays
std::atomic<uint32_t> g_pending_item{0};  // a My Profile item to run from its input (sub_8255B018)
std::atomic<bool> g_theater_opened{false};
std::atomic<int> g_theater_scenes{0};   // replay theaters made since the start (sub_824B3FB0)
std::atomic<bool> g_unloading{false};   // the replay's unloading scene came (0xEC)
std::atomic<bool> g_page_opened{false};
std::atomic<bool> g_front_end{false};   // the front end's background scene (0x0E) came back
std::atomic<int> g_profile_inputs{0};   // My Profile input calls since the start
std::atomic<bool> g_cancelled{false};   // the player cancelled the run (CancelPressed)
std::atomic<bool> g_watch_cancel{false};  // WatchCancel runs
std::atomic<bool> g_return_focus{false};  // PC GRAPHICS reopened: RUN BENCHMARK takes the focus
std::atomic<uint32_t> g_hud{0};            // the replay's CReplayHud (its update, sub_825C8688)
std::atomic<bool> g_profile_scene{false};  // My Profile's scene (0x7D) came after the replay
// The way back into My Profile goes the way the run came (game\benchmark_walk.h).
std::atomic<int> g_route{0};             // Route, by the game mode at the run's start
std::atomic<int> g_scenes{0};            // scenes the UI went to while a run is under way
std::atomic<uint32_t> g_scene_now{0};    // the last of them
std::atomic<int64_t> g_home_input_ms{0};  // the career home's input (CMainMenu) last ran (SteadyMs)
// The benchmark's pad presses under the cover, the UI's sound events do not start
// (sub_8299BF28); how many it kept quiet in this run.
std::atomic<bool> g_quiet{false};
std::atomic<int> g_quieted{0};
// Autorun (fm4_benchmark_autorun): the walk from boot to My Profile, by the game's own signs - the
// scene the UI goes to (sub_8298E128) and the screen's per-frame input running (it takes presses).
std::atomic<bool> g_autorun{false};     // autorun is under way, to the end of the run
std::atomic<bool> g_walking{false};     // the benchmark's pad is connected for the walk
std::atomic<uint32_t> g_last_scene{0xFFFF};  // the last scene the UI went to
std::atomic<uint32_t> g_my_profile{0};  // the CMyProfile whose input ran last
std::atomic<int> g_my_profile_runs{0};  // runs of any CMyProfile's input since the start
std::atomic<int> g_popup_inputs{0};     // CNotificationPopup input runs since its scene came
std::atomic<int> g_menu_inputs{0};      // CMainMenu input runs since its scene came
std::atomic<uint32_t> g_menu_list{0};   // the career menu's list (kMainMenuListOffset)
std::atomic<int> g_menu_nexts{0};       // its "next" (DOWN taken) since the start
std::atomic<int> g_menu_activates{0};   // its "activate" (A taken) since the start
std::atomic<bool> g_autorun_ended{false};  // EndAutorun has run (once)
std::string g_last_replay;  // fm4_debug_benchmark_first_replays: the last run's replay
std::atomic<int> g_replay_fps{30};         // the measured window's replay rate
// This run draws its replay every game frame (fm4_benchmark_uncapped at its start), and
// that is in effect now (DrawEveryFrame .. StopEveryFrame).
std::atomic<bool> g_run_every_frame{true};
std::atomic<bool> g_every_frame{false};
// The most game frames a second the loop allowed at the window's end
// (fm4::game::GameLoopCapFps: 0 no limit), -1 not known.
std::atomic<int> g_window_cap{-1};
// Frame generation over the window (gpu\framegen.h ImageCounts): the images sent to the
// display and the generated ones among them, and the window's seconds.
uint64_t g_window_images = 0, g_window_generated = 0;
double g_window_image_seconds = 0;

// Seconds since the process started (the unattended run's log lines: where the time goes).
double AutorunSeconds() {
  FILETIME creation, exit, kernel, user, now;
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) return 0;
  GetSystemTimeAsFileTime(&now);
  auto value = [](const FILETIME& t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
  return double(value(now) - value(creation)) / 1e7;
}
int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}
// The career home's input ran within the last 150 ms: it is the screen that has the controller (as
// mode_select_options::Up says of the mode select).
bool CareerHomeUp() { return SteadyMs() - g_home_input_ms.load() < 150; }
uint32_t g_menu_column = 0, g_menu_item = 0;  // My Profile's focus to come back to (mode +0x888/+0x88C)
uint8_t* g_base = nullptr;
fs::path g_profile;  // the signed-in profile's saves (SetProfileFolder)
const char* PhaseName(Phase p) {
  switch (p) {
    case Phase::kIdle: return "idle";
    case Phase::kOpening: return "opening";
    case Phase::kLoading: return "loading";
    case Phase::kRunning: return "running";
    case Phase::kLeaving: return "leaving";
    case Phase::kResults: return "results";
  }
  return "?";
}

uint32_t Mode() {
  const uint32_t game = Load32(g_base, kGameObject);
  return game ? Load32(g_base, game + kModeOffset) : 0;
}

// The game's play state (kGameState), 0 when there is none.
uint32_t PlayState(const uint8_t* base) {
  const uint32_t game = base ? Load32(base, kGameState) : 0;
  return game ? Load32(base, game + kPlayStateOffset) : 0;
}

void SetPhase(Phase p) {
  g_phase = p;
  REXLOG_INFO("[benchmark] {} (mode {}, present interval {})", PhaseName(p), Mode(),
              fm4::gpu::GamePresentInterval());
}

// Every game frame of the replay drawn for the measurement (render_rate.cpp), the game
// loop paced as in a race (loop_rate.cpp). By the FRAME RATE and VSYNC -
// nothing of theirs is changed for the run (until then it ran as UNLIMITED with VSYNC off). Ended
// at the window's end, on a cancel, and in every way a run ends (Restore).
void DrawEveryFrame() {
  if (!g_run_every_frame || g_every_frame) return;
  g_every_frame = true;
  REXLOG_INFO("[benchmark] every frame drawn, the game loop paced by FRAME RATE {} and VSYNC {}",
              REXCVAR_GET(fm4_frame_rate), REXCVAR_GET(d3d12_present_vsync) ? "ON" : "OFF");
}

void StopEveryFrame() {
  if (!g_every_frame.exchange(false)) return;
  REXLOG_INFO("[benchmark] the replay at its own rate again");
}

// ---------------------------------------------------------------------------------------------
// The recorder: one record per game frame (swap) of the window.

struct Record {
  int64_t time_ns = 0;
  uint32_t presents = 0;
  FrameCost cost;
  bool has_cost = false;
};

std::mutex g_record_mutex;
std::atomic<bool> g_recording{false};
std::vector<Record> g_records;
std::vector<int64_t> g_present_times;
uint64_t g_process_cpu_start = 0;
std::string g_settings_text;  // the settings in effect, one "NAME: VALUE" per line

uint64_t ProcessCpu100ns() {
  FILETIME creation, exit, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) return 0;
  auto value = [](const FILETIME& t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
  return value(kernel) + value(user);
}

// ---------------------------------------------------------------------------------------------
// The profile: its files as they were at the start, put back byte for byte if the run changed any.
// Only a whole snapshot is ever written back: every file of the folder listed and read in full.
// Anything less (a file another program holds, a folder that cannot be listed) leaves the saves as
// the game wrote them. A file is put back through a temporary file and a rename, so it is the old
// file or the new one whole, never a short one. No file is ever deleted.

struct ProfileSnapshot {
  std::map<fs::path, std::string> files;  // relative path -> bytes
  bool complete = false;                  // every file listed and read in full
  std::string problem;                    // why not, for the log
};

ProfileSnapshot g_snapshot;
bool g_snapshot_taken = false;

// The whole file, or false. A file that changes size while it is read is not a copy to trust.
bool ReadWholeFile(const fs::path& path, std::string* out) {
  std::error_code ec;
  const uintmax_t size = fs::file_size(path, ec);
  if (ec || size > (uintmax_t(1) << 31)) return false;
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out->resize(size_t(size));
  if (size && !in.read(out->data(), std::streamsize(size))) return false;
  return in.peek() == std::ifstream::traits_type::eof();
}

ProfileSnapshot ReadTree(const fs::path& root) {
  ProfileSnapshot s;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::end(it); it.increment(ec)) {
    const bool regular = it->is_regular_file(ec);
    if (ec) break;
    if (!regular) continue;
    const fs::path rel = it->path().lexically_relative(root);
    std::string bytes;
    if (rel.empty() || !ReadWholeFile(it->path(), &bytes)) {
      s.problem = "could not read " + fm4::GenericPathText(rel);
      return s;
    }
    s.files[rel] = std::move(bytes);
  }
  if (ec) {
    s.problem = "could not list the folder whole (" + ec.message() + ")";
    return s;
  }
  s.complete = true;
  return s;
}

// Writes `bytes` to `path` through a temporary file beside it, flushed to the disk, then renamed over
// it. False (with the reason) leaves `path` as it was.
bool ReplaceFileWhole(const fs::path& path, const std::string& bytes, std::string* why) {
  fs::path temp = path;
  temp += ".fm4ever-restore";
#if defined(_WIN32)
  HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    *why = fmt::format("cannot make a temporary file (error {})", GetLastError());
    return false;
  }
  bool ok = true;
  for (size_t done = 0; ok && done < bytes.size();) {
    const DWORD chunk = DWORD(std::min<size_t>(bytes.size() - done, size_t(1) << 24));
    DWORD written = 0;
    ok = WriteFile(file, bytes.data() + done, chunk, &written, nullptr) && written == chunk;
    done += written;
  }
  ok = ok && FlushFileBuffers(file);
  const DWORD error = ok ? 0 : GetLastError();
  CloseHandle(file);
  if (ok && !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    *why = fmt::format("cannot replace the file (error {})", GetLastError());
    DeleteFileW(temp.c_str());
    return false;
  }
  if (!ok) {
    *why = fmt::format("cannot write a temporary file (error {})", error);
    DeleteFileW(temp.c_str());
    return false;
  }
  return true;
#else
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), std::streamsize(bytes.size()));
    out.flush();
    if (!out) {
      *why = "cannot write a temporary file";
      std::error_code ignored;
      fs::remove(temp, ignored);
      return false;
    }
  }
  std::error_code ec;
  fs::rename(temp, path, ec);
  if (ec) {
    *why = "cannot replace the file (" + ec.message() + ")";
    std::error_code ignored;
    fs::remove(temp, ignored);
    return false;
  }
  return true;
#endif
}

// The snapshot at a run's start (RUN BENCHMARK, or the unattended run's walk).
void TakeSnapshot() {
  g_snapshot = g_profile.empty() ? ProfileSnapshot{} : ReadTree(g_profile);
  g_snapshot_taken = !g_profile.empty();
  if (g_snapshot_taken && !g_snapshot.complete) {
    REXLOG_WARN("[benchmark] the profile's files were not all read ({}): the run will leave them as the "
                "game writes them",
                g_snapshot.problem);
  }
}

// Puts the profile's files back as they were at the start; returns how many it had to. The snapshot
// is let go either way.
int RestoreProfile(std::string* report) {
  if (g_profile.empty() || !g_snapshot_taken) return 0;
  const ProfileSnapshot before = std::move(g_snapshot);
  g_snapshot = {};
  g_snapshot_taken = false;
  if (!before.complete) {
    *report = "not put back: the start's copy of the profile was not whole (" + before.problem + ")";
    REXLOG_WARN("[benchmark] profile {}", *report);
    return 0;
  }
  const ProfileSnapshot now = ReadTree(g_profile);
  int restored = 0;
  std::error_code ec;
  for (const auto& [rel, bytes] : before.files) {
    const auto it = now.files.find(rel);
    if (it != now.files.end() && it->second == bytes) continue;
    if (it != now.files.end()) {
      // What the game wrote: how many bytes differ, and where the first do.
      size_t differ = 0;
      std::string where;
      for (size_t i = 0; i < std::min(bytes.size(), it->second.size()); ++i) {
        if (bytes[i] == it->second[i]) continue;
        if (differ++ < 6) where += fmt::format(" {:X}", i);
      }
      REXLOG_INFO("[benchmark] the game rewrote {}: {} -> {} bytes, {} differ (at{})",
                  fm4::GenericPathText(rel), bytes.size(), it->second.size(), differ, where);
      if (const std::string keep = REXCVAR_GET(fm4_debug_benchmark_keep); !keep.empty()) {
        fs::create_directories(keep, ec);
        std::ofstream(fs::path(keep) / rel.filename(), std::ios::binary)
            .write(it->second.data(), std::streamsize(it->second.size()));
      }
    }
    const fs::path target = g_profile / rel;
    fs::create_directories(target.parent_path(), ec);
    std::string why;
    if (!ReplaceFileWhole(target, bytes, &why)) {
      REXLOG_ERROR("[benchmark] could not put back {}: {}; left as the game wrote it", fm4::GenericPathText(rel),
                   why);
      *report += fmt::format("{}NOT put back {}", report->empty() ? "" : ", ", fm4::GenericPathText(rel));
      continue;
    }
    ++restored;
    *report += fmt::format("{}{} {}", report->empty() ? "" : ", ",
                           it == now.files.end() ? "recreated" : "restored", fm4::GenericPathText(rel));
  }
  // Files the run added are left where they are (never a deleted save); the log names them.
  for (const auto& [rel, bytes] : now.files) {
    if (before.files.count(rel)) continue;
    *report += fmt::format("{}new {} kept", report->empty() ? "" : ", ", fm4::GenericPathText(rel));
  }
  return restored;
}

// ---------------------------------------------------------------------------------------------
// The statistics.

double Mean(const std::vector<double>& v) {
  return v.empty() ? 0.0 : std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
}

double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))];
}

// The "x% low": the average frame rate of the slowest x% of the frames (gpu\frame_stats.h, the
// performance overlay's too).
double Low(std::vector<double> frame_ms, double fraction) {
  return fm4::gpu::LowFps(std::move(frame_ms), fraction);
}

struct Window {
  std::vector<double> frame_ms, gpu_ms, cpu_ms;
  double seconds = 0;
};

// The records from `first` up to `end`: frame i's time is its swap's interval from swap i - 1.
Window Frames(const std::vector<Record>& records, size_t first, size_t end) {
  Window w;
  for (size_t i = std::max<size_t>(first, 1); i < end; ++i) {
    w.frame_ms.push_back(double(records[i].time_ns - records[i - 1].time_ns) / 1e6);
    if (records[i].has_cost) {
      w.gpu_ms.push_back(records[i].cost.gpu_ms);
      w.cpu_ms.push_back(records[i].cost.cpu_ms);
    }
  }
  if (end > first + 1) w.seconds = double(records[end - 1].time_ns - records[first].time_ns) / 1e9;
  return w;
}

std::string Hardware() {
  std::string cpu;
  int regs[4];
  char brand[49] = {};
  __cpuid(regs, int(0x80000000));
  if (unsigned(regs[0]) >= 0x80000004u) {
    for (int i = 0; i < 3; ++i) {
      __cpuid(regs, int(0x80000002 + i));
      std::memcpy(brand + 16 * i, regs, 16);
    }
    cpu = brand;
    cpu.erase(0, cpu.find_first_not_of(' '));
    cpu.erase(cpu.find_last_not_of(' ') + 1);
  }
  std::string gpu;
#if defined(_WIN32)
  // The adapter the renderer uses is the first hardware one (the SDK's D3D12 provider).
  DISPLAY_DEVICEA device{};
  device.cb = sizeof(device);
  for (DWORD i = 0; EnumDisplayDevicesA(nullptr, i, &device, 0); ++i) {
    if (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
      gpu = device.DeviceString;
      break;
    }
  }
#endif
  return fmt::format("{}{}{}", gpu, !gpu.empty() && !cpu.empty() ? ", " : "", cpu);
}

// The replay's track, for the page.
std::string TrackName() {
  const std::string replay = REXCVAR_GET(fm4_benchmark_replay);
  // (amalfi-stock: the shipped recording, base content only; amalfi: the first one.)
  return replay.rfind("amalfi", 0) == 0 ? "the Amalfi Coast"
         : replay == "nurburgring"      ? "the Nürburgring"
                                        : replay;
}

// The run's FRAME RATE and VSYNC as the page words them: "FRAME RATE 60, VSYNC ON".
// DEFAULT, and UNLIMITED with VSYNC ON, limit at a rate of their own, said beside them.
std::string RateLine(const fm4::benchmark_results::Results& r) {
  std::string rate = r.frame_rate.empty() ? std::string("?") : r.frame_rate;
  if (r.cap_fps > 0 && r.frame_rate == "DEFAULT") {
    rate += fmt::format(" ({})", r.cap_fps);
  } else if (r.cap_fps > 0 && r.frame_rate == "UNLIMITED") {
    rate += fmt::format(" (UP TO {})", r.cap_fps);
  }
  return fmt::format("FRAME RATE {}, VSYNC {}", rate, r.vsync ? "ON" : "OFF");
}

// The run had a limit: FRAME RATE other than UNLIMITED, or VSYNC ON.
bool Limited(const fm4::benchmark_results::Results& r) {
  return r.frame_rate != "UNLIMITED" || r.vsync;
}

// Under a limit, how to measure the most this PC can do; else empty.
std::string MaxPerformanceNote(const fm4::benchmark_results::Results& r) {
  if (!Limited(r)) return {};
  const bool rate = r.frame_rate != "UNLIMITED";
  return fmt::format("To test this PC's maximum performance, set {}{}{} in PC DISPLAY, then run the "
                     "benchmark again.",
                     rate ? "FRAME RATE to UNLIMITED" : "", rate && r.vsync ? " and " : "",
                     r.vsync ? "VSYNC to OFF" : "");
}

// The line under the results page's title: which replay ran, for how long, and at what rate.
std::string Summary(const fm4::benchmark_results::Results& r) {
  const std::string what = fmt::format("A replay of {} with a full grid: {} seconds", r.replay,
                                        r.window_seconds);
  if (!r.every_frame) {
    return what + ", which the game plays at 30 frames a second.";
  }
  // (Every setting is the player's)
  if (!Limited(r)) {
    return what + " at your current settings, drawn as fast as this PC can (frame rate unlimited, "
                  "VSync off).";
  }
  if (r.cap_fps > 0) {
    return fmt::format("{} at your current settings (at most {} frames a second, VSync {}).", what,
                       r.cap_fps, r.vsync ? "on" : "off");
  }
  return fmt::format("{} at your current settings (frame rate {}, VSync {}).", what, r.frame_rate,
                     r.vsync ? "on" : "off");
}

fm4::benchmark_results::Results Compute(const std::vector<Record>& records,
                                       const std::vector<int64_t>& present_times,
                                       uint64_t process_cpu_100ns, bool complete) {
  fm4::benchmark_results::Results r;
  r.complete = complete;
  r.replay_fps = g_replay_fps;
  const Window all = Frames(records, 0, records.size());
  r.seconds = all.seconds;
  r.frames = all.frame_ms.size();
  if (all.seconds > 0) r.fps = double(r.frames) / all.seconds;
  r.frame_ms_mean = Mean(all.frame_ms);
  r.low1_fps = Low(all.frame_ms, 0.01);
  r.low1_ms = r.low1_fps > 0 ? 1000.0 / r.low1_fps : 0.0;
  r.low01_fps = Low(all.frame_ms, 0.001);
  r.p50_ms = Percentile(all.frame_ms, 0.50);
  r.p95_ms = Percentile(all.frame_ms, 0.95);
  r.p99_ms = Percentile(all.frame_ms, 0.99);
  r.max_ms = all.frame_ms.empty() ? 0 : *std::max_element(all.frame_ms.begin(), all.frame_ms.end());
  r.gpu_ms = Mean(all.gpu_ms);
  r.gpu_p95_ms = Percentile(all.gpu_ms, 0.95);
  r.cpu_ms = Mean(all.cpu_ms);
  r.cpu_p95_ms = Percentile(all.cpu_ms, 0.95);
  if (r.frames) r.process_cpu_ms = double(process_cpu_100ns) / 1e4 / double(r.frames);
  const double slower = std::max(r.gpu_ms, r.cpu_ms);
  r.possible_fps = slower > 0 ? 1000.0 / slower : 0.0;
  r.every_frame = r.replay_fps < 0;
  r.cap_fps = g_window_cap;
  if (r.every_frame) {
    // Every frame drawn: the frame is what this PC took at the FRAME RATE and
    // VSYNC, so LOAD is the busier of GPU and render-thread CPU (means) as a share of
    // the measured frame - near 100 % for the part that holds the frame rate back when nothing
    // limits it, the room left under a limit (60: 16.7 ms frames). A slow frame is a hitch, twice
    // the median. The graph's lines: under a limit, its frame time and twice it (60: 60 and 30
    // fps); without one, 60 and 120 fps.
    r.budget_ms = r.frame_ms_mean;
    r.slow_ms = r.p50_ms * 2.0;
    if (r.cap_fps > 0) {
      r.graph_line_ms[0] = 1000.0 / r.cap_fps;
      r.graph_line_ms[1] = 2000.0 / r.cap_fps;
    } else {
      r.graph_line_ms[0] = 1000.0 / 60.0;
      r.graph_line_ms[1] = 1000.0 / 120.0;
    }
    const bool gpu_busier = r.gpu_ms >= r.cpu_ms;
    r.load_by = gpu_busier ? "GPU" : "CPU";
    r.load_pct = r.budget_ms > 0 ? 100.0 * slower / r.budget_ms : 0.0;
  } else {
    // The game's own rate: 60 driving, 30 in replays (present interval 2); the median frame says
    // which. LOAD: the busier of the two at the 95th percentile, against that frame time.
    r.budget_ms = r.p50_ms > 25.0 ? 1000.0 / 30.0 : 1000.0 / 60.0;
    r.slow_ms = r.budget_ms * 1.5;
    r.graph_line_ms[0] = r.budget_ms;
    r.graph_line_ms[1] = r.budget_ms * 2.0;
    const bool gpu_busier = r.gpu_p95_ms >= r.cpu_p95_ms;
    r.load_by = gpu_busier ? "GPU" : "CPU";
    r.load_pct = 100.0 * (gpu_busier ? r.gpu_p95_ms : r.cpu_p95_ms) / r.budget_ms;
  }
  r.slow_frames = size_t(std::count_if(all.frame_ms.begin(), all.frame_ms.end(),
                                       [&r](double ms) { return ms > r.slow_ms; }));
  if (present_times.size() > 1) {
    r.present_rate = double(present_times.size() - 1) /
                     (double(present_times.back() - present_times.front()) / 1e9);
  }
  size_t start_end = 0;
  while (start_end < records.size() &&
         double(records[start_end].time_ns - records[0].time_ns) / 1e9 < kStartWindowSeconds) {
    ++start_end;
  }
  const Window start = Frames(records, 0, start_end);
  if (start.seconds > 0) r.start_fps = double(start.frame_ms.size()) / start.seconds;
  r.start_low1_fps = Low(start.frame_ms, 0.01);
  r.start_gpu_ms = Mean(start.gpu_ms);
  r.start_cpu_ms = Mean(start.cpu_ms);
  for (double ms : all.frame_ms) r.frame_ms.push_back(float(ms));
  std::map<std::string, std::string, std::less<>> by_name;
  for (std::string_view text = g_settings_text; !text.empty();) {
    const size_t eol = text.find('\n');
    const std::string_view line = text.substr(0, eol);
    if (const size_t colon = line.find(": "); colon != std::string_view::npos) {
      r.settings.push_back({std::string(line.substr(0, colon)), std::string(line.substr(colon + 2))});
      by_name[r.settings.back().first] = r.settings.back().second;
    }
    if (eol == std::string_view::npos) break;
    text.remove_prefix(eol + 1);
  }
  // Frame generation: whether it ran in the window, as the images that went to the
  // display say - the setting alone does not (it needs DLSS upscaling, the window in front, ...).
  for (auto& [name, setting] : r.settings) {
    if (name != "FRAME GENERATION" || setting != "ON") continue;
    r.framegen_on = true;
    if (g_window_image_seconds > 0 && g_window_generated > 0) {
      r.shown_rate = double(g_window_images) / g_window_image_seconds;
      r.generated_rate = double(g_window_generated) / g_window_image_seconds;
    }
    setting = r.generated_rate > 0 ? "ON (RAN)" : "ON (DID NOT RUN)";
    by_name[name] = setting;
  }
  // The settings that matter most for the figures, in one line.
  auto value = [&by_name](std::string_view name) {
    const auto it = by_name.find(name);
    return it == by_name.end() ? std::string() : it->second;
  };
  const std::string upscaling = value("UPSCALING");
  const bool upscaled = !upscaling.empty() && upscaling != "OFF";
  r.settings_line = fmt::format("{} {}, UPSCALING {}",
                                upscaled ? "BASE RESOLUTION" : "INTERNAL RESOLUTION",
                                value(upscaled ? "BASE RESOLUTION" : "INTERNAL RESOLUTION"),
                                upscaling.empty() ? "OFF" : upscaling);
  // What it ran at: the FRAME RATE and VSYNC; or, with fm4_benchmark_uncapped
  // off (development), the replay at the Xbox 360's 30.
  r.frame_rate = value("FRAME RATE");
  r.vsync = value("VSYNC") == "ON";
  r.replay = TrackName();
  r.window_seconds = REXCVAR_GET(fm4_benchmark_seconds);
  if (r.every_frame) {
    r.rate_line = RateLine(r);
    r.settings_line += ", " + r.rate_line;
    r.max_note = MaxPerformanceNote(r);
  } else {
    r.settings.push_back({"REPLAY FRAME RATE", r.replay_fps == 60 ? "60 FPS" : "30 FPS (XBOX 360)"});
    r.rate_line = fmt::format("REPLAY AT {} FPS, VSYNC {}", r.replay_fps == 60 ? 60 : 30,
                              r.vsync ? "ON" : "OFF");
    r.settings_line += ", " + r.rate_line;
  }
  r.summary = Summary(r);
  // What the GPU time holds besides the game's frame: only what was on.
  if (upscaled) r.gpu_extra = upscaling + " included";
  // (NVIDIA's frame generation runs at the present, outside the frame's measured GPU time.)
  if (r.generated_rate > 0) {
    r.gpu_extra += std::string(r.gpu_extra.empty() ? "" : "; ") + "frame generation's own work not included";
  }
  r.hardware = Hardware();
  return r;
}

// The DETAILS view's lines (the results file has the same and more).
void DetailLines(fm4::benchmark_results::Results& r) {
  r.details.clear();
  r.details.push_back(fmt::format("Frame time: median {:.1f} ms, 95% {:.1f}, 99% {:.1f}, slowest "
                                  "{:.1f}; {} of {} frames over {:.0f} ms.",
                                  r.p50_ms, r.p95_ms, r.p99_ms, r.max_ms, r.slow_frames, r.frames,
                                  r.slow_ms));
  r.details.push_back(fmt::format("Frame rate: {:.1f} fps, 1% low {:.1f}, 0.1% low {:.1f}.", r.fps,
                                  r.low1_fps, r.low01_fps));
  if (r.every_frame) {
    // (Under a limit the 1% and 0.1% lows show the drops below it - what the player feels.)
    r.details.push_back(Limited(r) && r.cap_fps > 0
                            ? fmt::format("Ran at {}: at most {} frames a second.", r.rate_line,
                                          r.cap_fps)
                            : fmt::format("Ran at {}.", r.rate_line));
  }
  r.details.push_back(fmt::format("GPU: {:.1f} ms a frame (95%: {:.1f} ms){}.", r.gpu_ms,
                                  r.gpu_p95_ms, r.gpu_extra.empty() ? "" : ", " + r.gpu_extra));
  r.details.push_back(fmt::format("CPU: render thread {:.1f} ms a frame (95%: {:.1f} ms); every "
                                  "thread of the game {:.1f} ms.",
                                  r.cpu_ms, r.cpu_p95_ms, r.process_cpu_ms));
  // With frame generation, the images that went to the display are the drawn frames and the
  // generated ones.
  const std::string images =
      r.generated_rate > 0
          ? fmt::format("{:.0f} images a second went to the display ({:.0f} drawn, {:.0f} made by "
                        "frame generation)",
                        r.shown_rate, r.shown_rate - r.generated_rate, r.generated_rate)
          : fmt::format("{:.0f} images a second went to the display", r.present_rate);
  if (r.every_frame) {
    r.details.push_back(fmt::format(
        "Of the {:.1f} ms frame the GPU was busy {:.0f} %, the render thread {:.0f} %; {}.",
        r.frame_ms_mean, r.frame_ms_mean > 0 ? 100.0 * r.gpu_ms / r.frame_ms_mean : 0.0,
        r.frame_ms_mean > 0 ? 100.0 * r.cpu_ms / r.frame_ms_mean : 0.0, images));
  } else {
    r.details.push_back(fmt::format("This PC could draw about {:.0f} frames a second (the slower "
                                    "of GPU and CPU); {}.",
                                    r.possible_fps, images));
  }
  if (r.framegen_on && r.generated_rate <= 0) {
    r.details.push_back("Frame generation is on but did not run: it needs NVIDIA DLSS upscaling and "
                        "the game's window in front.");
  }
  r.details.push_back(fmt::format("First 15 s: {:.1f} fps, 1% low {:.1f}, GPU {:.1f} ms, CPU {:.1f} "
                                  "ms.",
                                  r.start_fps, r.start_low1_fps, r.start_gpu_ms, r.start_cpu_ms));
  if (r.has_previous) {
    r.details.push_back(fmt::format("Previous run ({}): {:.1f} ms ({:.1f} fps), 1% low {:.1f} fps, "
                                    "GPU {:.1f} ms, CPU {:.1f} ms.",
                                    r.previous_when, r.previous_frame_ms, r.previous_fps,
                                    r.previous_low1_fps, r.previous_gpu_ms, r.previous_cpu_ms));
  }
  if (!r.previous_note.empty()) r.details.push_back(r.previous_note);
  if (!r.max_note.empty()) r.details.push_back(r.max_note);
  if (!r.hardware.empty()) r.details.push_back(r.hardware + ".");
  r.details.push_back(r.profile);
  if (!r.file.empty()) r.details.push_back("Saved to " + r.file);
}

// ---------------------------------------------------------------------------------------------
// The files: <date> <time>.txt (the summary and the settings), <date> <time> frames.csv (every
// frame) and a line in history.csv; the last line of history.csv before this run is the previous
// run the page compares with.

constexpr std::string_view kHistoryHeader =
    "date,time,seconds,frames,fps,frame_ms,low1_fps,low01_fps,p50_ms,p99_ms,max_ms,gpu_ms,cpu_ms,"
    "process_cpu_ms,start_fps,possible_fps,present_rate,complete,replay_fps,every_frame,replay,"
    "cap_fps,frame_rate,vsync";
// (every_frame was "uncapped" earlier: the same column, 1 for a replay drawn every game
// frame; cap_fps, frame_rate and vsync are the run's limit and the player's two settings.)

void WriteFiles(fm4::benchmark_results::Results& r, const std::vector<Record>& records) {
  std::error_code ec;
  fs::path dir = ExeRelative(REXCVAR_GET(fm4_benchmark_dir));
  if (dir.empty()) return;
  fs::create_directories(dir, ec);
  const std::time_t now = std::time(nullptr);
  std::tm local = {};
  localtime_s(&local, &now);
  char stamp[32], when[32];
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", &local);
  std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &local);
  r.when = when;

  const fs::path history = dir / "history.csv";
  {
    auto fields = [](const std::string& line) {
      std::vector<std::string> f;
      for (size_t pos = 0; !line.empty() && pos <= line.size();) {
        const size_t comma = line.find(',', pos);
        f.push_back(line.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos));
        if (comma == std::string::npos) break;
        pos = comma + 1;
      }
      return f;
    };
    // The previous run is the last one measured the same way: the replay drawn every game frame or
    // at 30 (lines before the column were all at 30), at the same limit with the same
    // VSYNC (lines before those columns drawn every frame ran unlimited with VSYNC off,
    // the ones at 30 did not record VSYNC), and of the same replay.
    std::ifstream in(history);
    std::string line;
    std::vector<std::string> f;
    size_t other_kind = 0;
    const std::string vsync = r.vsync ? "ON" : "OFF";
    while (std::getline(in, line)) {
      // (Not a header: this one, or the ones before the later columns.)
      if (line.empty() || line.rfind("date,", 0) == 0) continue;
      std::vector<std::string> g = fields(line);
      if (g.size() < 13) continue;
      const bool every_frame = g.size() >= 20 && g[19] == "1";
      // (the stock-field recording; lines before the column: amalfi.)
      const std::string replay = g.size() >= 21 ? g[20] : std::string("amalfi");
      int cap = every_frame ? 0 : 30;
      std::string line_vsync = every_frame ? std::string("OFF") : vsync;
      if (g.size() >= 24) {
        cap = std::atoi(g[21].c_str());
        line_vsync = g[23];
      }
      if (every_frame != r.every_frame || replay != REXCVAR_GET(fm4_benchmark_replay) ||
          (r.every_frame && (cap != r.cap_fps || line_vsync != vsync))) {
        ++other_kind;
        continue;
      }
      f = std::move(g);
    }
    if (other_kind) {
      r.previous_note = fmt::format("{} earlier run{} {} not compared: measured at another frame "
                                    "rate or VSync, or with another replay.",
                                    other_kind, other_kind == 1 ? "" : "s",
                                    other_kind == 1 ? "is" : "are");
    }
    if (f.size() >= 13) {
      r.has_previous = true;
      r.previous_when = f[0] + " " + f[1].substr(0, 5);
      r.previous_fps = std::atof(f[4].c_str());
      r.previous_frame_ms = std::atof(f[5].c_str());
      r.previous_low1_fps = std::atof(f[6].c_str());
      r.previous_gpu_ms = std::atof(f[11].c_str());
      r.previous_cpu_ms = std::atof(f[12].c_str());
      // A capped run at the other replay rate (lines before replay_fps were at 30).
      const int previous_fps = f.size() >= 19 ? std::atoi(f[18].c_str()) : 30;
      if (!r.every_frame && previous_fps != r.replay_fps) {
        r.previous_when += fmt::format(", replay at {} fps", previous_fps);
      }
    }
  }
  const bool new_history = !fs::exists(history, ec);
  {
    std::ofstream out(history, std::ios::app);
    if (new_history) out << kHistoryHeader << '\n';
    out << fmt::format("{},{},{:.1f},{},{:.2f},{:.3f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},"
                       "{:.2f},{:.2f},{:.0f},{:.1f},{},{},{},{},{},{},{}\n",
                       std::string(when).substr(0, 10), std::string(when).substr(11), r.seconds,
                       r.frames, r.fps, r.frame_ms_mean, r.low1_fps, r.low01_fps, r.p50_ms, r.p99_ms,
                       r.max_ms, r.gpu_ms, r.cpu_ms, r.process_cpu_ms, r.start_fps, r.possible_fps,
                       r.present_rate, r.complete ? 1 : 0, r.replay_fps, r.every_frame ? 1 : 0,
                       REXCVAR_GET(fm4_benchmark_replay), r.cap_fps, r.frame_rate,
                       r.vsync ? "ON" : "OFF");
  }
  {
    std::ofstream out(dir / (std::string(stamp) + " frames.csv"));
    out << "frame,time_ms,frame_ms,presents,gpu_ms,cpu_ms,record_ms,submit_ms,draws\n";
    for (size_t i = 0; i < records.size(); ++i) {
      const Record& rec = records[i];
      out << fmt::format("{},{:.3f},{:.3f},{},", i, double(rec.time_ns - records[0].time_ns) / 1e6,
                         i ? double(rec.time_ns - records[i - 1].time_ns) / 1e6 : 0.0, rec.presents);
      if (rec.has_cost) {
        out << fmt::format("{:.3f},{:.3f},{:.3f},{:.3f},{:.0f}\n", rec.cost.gpu_ms, rec.cost.cpu_ms,
                           rec.cost.record_ms, rec.cost.submit_ms, rec.cost.draws);
      } else {
        out << ",,,,\n";
      }
    }
  }
  const fs::path summary = dir / (std::string(stamp) + ".txt");
  r.file = fm4::PathText(summary.lexically_normal());
  DetailLines(r);
  {
    std::ofstream out(summary);
    out << fmt::format("FM4ever benchmark, {}\n{}\n\n", when, r.summary);
    out << fmt::format("Average           {:.1f} fps, {:.2f} ms a frame ({} frames in {:.1f} s)\n",
                       r.fps, r.frame_ms_mean, r.frames, r.seconds);
    out << fmt::format("1% low            {:.1f} fps, {:.2f} ms; 0.1% low {:.1f} fps\n", r.low1_fps,
                       r.low1_ms, r.low01_fps);
    out << fmt::format("Worst frame       {:.2f} ms\n", r.max_ms);
    if (r.every_frame) {
      out << fmt::format("Load              the {} is busy {:.0f}% of the {:.1f} ms frame it took "
                         "(means)\n\n",
                         r.load_by, r.load_pct, r.budget_ms);
    } else {
      out << fmt::format("Load              the {} is busy {:.0f}% of the game's {:.1f} ms frame "
                         "(95th percentile)\n\n",
                         r.load_by, r.load_pct, r.budget_ms);
    }
    for (const std::string& line : r.details) out << line << '\n';
    out << "\nSettings\n";
    for (const auto& [name, value] : r.settings) out << fmt::format("  {}: {}\n", name, value);
    out.close();
    if (!out) {
      // (A folder that can't be written: the page then claims no file.)
      REXLOG_ERROR("[benchmark] could not write {}", r.file);
      if (!r.details.empty() && r.details.back() == "Saved to " + r.file) r.details.pop_back();
      r.file.clear();
      return;
    }
  }
  REXLOG_INFO("[benchmark] results written to {}", r.file);
}

// ---------------------------------------------------------------------------------------------
// The run, on its own thread: loads the replay, measures the window, leaves the replay.

void Press(uint16_t buttons, double hold, double after) {
  g_buttons = buttons;
  std::this_thread::sleep_for(std::chrono::duration<double>(hold));
  g_buttons = 0;
  std::this_thread::sleep_for(std::chrono::duration<double>(after));
}


// PC DISPLAY's and PC GRAPHICS' settings as shown, the HUD page's COCKPIT FOV (PC GRAPHICS's row
// earlier), and ENHANCEMENTS' that change what is drawn (REAL WHEELS; the others are the
// career's and the camera's; PRE-RACE VIGNETTE, changes nothing in a replay, nor GRID SIZE, in
// the benchmark's 12-car replay: its look applies to fields over 12 cars only). PC GRAPHICS'
// SMOOTH MIRROR is left out: it changes nothing in the replay, whose chase camera has no mirror.
// A row that applies from the next start (GRAPHICS API, the menus' RESTART REQUIRED rows) shows
// the value the game started with, the one that runs, and the saved one after it when they
// differ: "OFF (ON AFTER A RESTART)" (the player's run with FAST SCENE switched on in the same
// session read ON and ran OFF). The scene in the Xbox 360's bands (fm4_xbox360_scene_bands, a
// config line only) is listed after PC GRAPHICS' rows, only when on.
std::string SettingsText() {
  std::string text;
  for (fm4::settings::Page page : {fm4::settings::Page::kDisplay, fm4::settings::Page::kGraphics,
                                   fm4::settings::Page::kHud, fm4::settings::Page::kEnhancements}) {
    if (page == fm4::settings::Page::kHud && REXCVAR_GET(fm4_xbox360_scene_bands)) text += "SCENE: XBOX 360 BANDS\n";
    const std::vector<fm4::settings::Setting> started = fm4::settings::StartSnapshot(page);
    const std::vector<fm4::settings::Setting> rows = fm4::settings::Snapshot(page);
    std::vector<int> choices;
    for (const auto& row : rows) choices.push_back(row.current);
    const std::vector<bool> hidden = fm4::settings::HiddenRows(page, choices);
    for (size_t k = 0; k < rows.size(); ++k) {
      if ((k < hidden.size() && hidden[k]) || rows[k].choices.size() < 2) continue;
      if (page == fm4::settings::Page::kEnhancements && rows[k].label != "REAL WHEELS") continue;
      if (rows[k].label == "SMOOTH MIRROR") continue;
      if (rows[k].label == "POWER UNITS") continue;  // No power readout in the replay
      if (rows[k].label == "PRESET") continue;  // The rows below it say what it set
      // A run always draws the motion blur (gpu\shadow_capture.cpp), whatever the row says.
      if (rows[k].label == "MOTION BLUR") continue;
      auto value_of = [](const fm4::settings::Setting& row) {
        return row.current >= 0 && size_t(row.current) < row.choices.size() ? row.choices[size_t(row.current)]
                                                                             : std::string("?");
      };
      const auto& row = rows[k];
      // (Row k of both lists is the same row, a page's rows being fixed; the label only guards that.)
      const std::string running =
          k < started.size() && started[k].label == row.label ? value_of(started[k]) : std::string();
      text += fmt::format("{}: {}\n", row.label,
                          fm4::settings::ResultValue(value_of(row), running, row.description));
    }
  }
  return text;
}

// Waits up to `limit` for `done`; false on timeout.
template <typename F>
bool WaitFor(F done, std::chrono::milliseconds limit) {
  const auto until = Clock::now() + limit;
  while (!done()) {
    if (Clock::now() > until) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

// The run's end, whatever happened: the profile's files as they were, the replay package the
// profile's own again.
void Restore(const std::string& problem) {
  StopEveryFrame();
  if (!problem.empty()) REXLOG_WARN("[benchmark] {}", problem);
  std::string report;
  const int restored = RestoreProfile(&report);
  REXLOG_INFO("[benchmark] profile: {}", restored     ? fmt::format("{} files put back: {}", restored, report)
                                         : !report.empty() ? report
                                                           : std::string("unchanged"));
  g_package_active = false;
  std::lock_guard lock(g_record_mutex);
  g_records.clear();
  g_present_times.clear();
}

// The window has been measured: the results, written and shown at once, over black; the replay
// pauses under them as the phase turns to results (HoldPaused, from its HUD's update).
void ShowResults(uint64_t process_cpu, bool show) {
  std::vector<Record> records;
  std::vector<int64_t> present_times;
  {
    std::lock_guard lock(g_record_mutex);
    records = std::move(g_records);
    present_times = std::move(g_present_times);
    g_records.clear();
    g_present_times.clear();
  }
  if (records.size() < 2) return;
  if (g_unloading || Mode() != kReplayMode) {
    // The page belongs over the replay: never over whatever came after
    // it (from before the player's input was kept from the game: B had
    // left the replay and the page then opened over the menus).
    REXLOG_WARN("[benchmark] the replay was left before the window ended (mode {}): no results",
                Mode());
    return;
  }
  // First, so the replay stops at once (the figures and files take a frame or two).
  if (show) SetPhase(Phase::kResults);
  fm4::benchmark_results::Results results = Compute(records, present_times, process_cpu, true);
  results.profile =
      "Your career is not changed: the save the game writes as the replay ends is put back as it "
      "was.";
  WriteFiles(results, records);
  REXLOG_INFO("[benchmark] {:.1f} s, {} frames: {:.2f} fps ({:.2f} ms), 1% low {:.2f} fps, 0.1% "
              "low {:.2f}; frame time p50 {:.2f} p99 {:.2f} max {:.2f} ms; GPU {:.2f} ms (p95 "
              "{:.2f}), GPU thread CPU {:.2f} ms (p95 {:.2f}), process CPU {:.2f} ms a frame; {} "
              "busy {:.0f}% of {:.1f} ms; presents {:.1f}/s",
              results.seconds, results.frames, results.fps, results.frame_ms_mean, results.low1_fps,
              results.low01_fps, results.p50_ms, results.p99_ms, results.max_ms, results.gpu_ms,
              results.gpu_p95_ms, results.cpu_ms, results.cpu_p95_ms, results.process_cpu_ms,
              results.load_by, results.load_pct, results.budget_ms, results.present_rate);
  if (show) fm4::benchmark_results::Show(std::move(results));
}

// The replay HUD (CReplayHud, recorded by its update hook below) is hidden: +0x1E0 set.
bool HudHidden() {
  const uint32_t hud = g_hud;
  return !hud || g_base[hud + kHudHiddenOffset] != 0;
}

// Presses `button` until `done`, waiting `between` after each press for it; false after `limit`.
template <typename F>
bool PressUntil(uint16_t button, F done, std::chrono::milliseconds between,
                std::chrono::milliseconds limit, const char* what) {
  const auto until = Clock::now() + limit;
  int presses = 0;
  while (!done()) {
    if (Clock::now() > until) {
      REXLOG_WARN("[benchmark] {}: no result after {} presses", what, presses);
      return false;
    }
    Press(button, 0.15, 0.05);
    ++presses;
    WaitFor(done, between);
  }
  if (presses > 1) REXLOG_INFO("[benchmark] {}: {} presses", what, presses);
  return true;
}

// Leaves the replay and goes back to PC GRAPHICS; an empty string, or what went wrong. Each step
// waits for the game's own sign that it is done (a scene, the game mode, a screen's input) and
// presses again until it comes: the game takes a press only when the screen is ready for it, and
// the replay, once at its end, starts over (a few seconds in which B does nothing; after the
// results it is paused, and B and EXIT leave it as from the game's own pause). The player
// stays under the LOADING screen with the game on the benchmark's pad throughout.
// to_page false (fm4_debug_benchmark_runs): back to My Profile only, its input running, without
// opening PC GRAPHICS - the next run starts from there.
std::string Leave(bool to_page = true) {
  using namespace std::chrono_literals;
  using namespace rex::input;
  SetPhase(Phase::kLeaving);
  g_quiet = true;  // every press from here is under the cover, to Finish
  if (g_unloading || Mode() != kReplayMode) return "the replay had already been left";
  // 1. Out of the replay: with the HUD hidden B shows its bar, whose B is EXIT; the game unloads
  // the replay (scene 0xEC) and goes back to the replay theater.
  const int theaters = g_theater_scenes;
  const auto until = Clock::now() + 120s;
  int presses = 0;
  while (!g_unloading) {
    if (Clock::now() > until) return fmt::format("the replay was not left ({} presses of B)", presses);
    const bool hidden = HudHidden();
    Press(X_INPUT_GAMEPAD_B, 0.15, 0.05);
    ++presses;
    if (hidden) {
      WaitFor([] { return !HudHidden() || g_unloading; }, 1500ms);
      std::this_thread::sleep_for(300ms);
    } else {
      WaitFor([] { return g_unloading.load(); }, 4000ms);
    }
  }
  if (presses > 2) REXLOG_INFO("[benchmark] the replay left after {} presses of B", presses);
  if (!WaitFor([theaters] { return g_theater_scenes > theaters; }, 60s)) {
    return "the replay theater did not come back";
  }
  // 2. The theater is on a black page (still the benchmark's package): B leaves it, out of the
  // replay's game mode, for the screen My Profile was opened from - the career home (PLAY CAREER),
  // MY PROFILE focused, or the mode select (its SELECT shortcut).
  std::this_thread::sleep_for(1500ms);
  if (!PressUntil(X_INPUT_GAMEPAD_B, [] { return Mode() != kReplayMode; }, 2500ms, 60s,
                  "leaving the replay theater")) {
    return "the replay theater was not left";
  }
  // 3. Into My Profile (scene 0x7D) the way the run came (game\benchmark_walk.h), its focus
  // put back where it was (OPTIONS > PC GRAPHICS), and its input then runs. From the career home (its
  // MY PROFILE still focused) A, as earlier; from the mode select (SELECT's OPTIONS shortcut, the
  // guide's OPTIONS) the mode select's own opening, no press. Any other screen, or any other scene
  // after the press: the walk stops at once, and Finish lifts the cover.
  std::this_thread::sleep_for(1500ms);
  if (const uint32_t game = Load32(g_base, kGameObject)) {
    fm4::guest::Store32(g_base, game + kMenuColumnOffset, g_menu_column);
    fm4::guest::Store32(g_base, game + kMenuItemOffset, g_menu_item);
  }
  {
    ProfileReturn walk(Route(g_route.load()), SteadyMs());
    int scenes_at = -1;  // the scene count at the first press or request
    for (bool arrived = false; !arrived;) {
      ReturnView view;
      view.now_ms = SteadyMs();
      const int scenes = g_scenes.load();  // (before the flag: My Profile's scene sets it first)
      view.profile_scene = g_profile_scene.load();
      view.other_scene = scenes_at >= 0 && scenes != scenes_at;
      view.career_home_up = CareerHomeUp();
      view.mode_select_up = fm4::mode_select_options::Up();
      switch (walk.Next(view)) {
        case ReturnAction::kWait:
          std::this_thread::sleep_for(5ms);
          break;
        case ReturnAction::kPressA:
          if (scenes_at < 0) scenes_at = scenes;
          Press(X_INPUT_GAMEPAD_A, 0.15, 0.05);
          break;
        case ReturnAction::kAskModeSelect:
          if (scenes_at < 0) scenes_at = scenes;
          REXLOG_INFO("[benchmark] back on the mode select: it opens My Profile ({})", walk.Tries());
          fm4::mode_select_options::RequestProfile();
          break;
        case ReturnAction::kArrived:
          arrived = true;
          break;
        case ReturnAction::kStop:
          return fmt::format("entering My Profile (the run came from {}; on {}, {} tries, scene {:X}): {}",
                             RouteName(Route(g_route.load())),
                             view.career_home_up   ? "the career home"
                             : view.mode_select_up ? "the mode select"
                                                   : "no screen it knows",
                             walk.Tries(), g_scene_now.load(), walk.Why());
      }
    }
    if (walk.Tries() > 1) REXLOG_INFO("[benchmark] entering My Profile: {} presses", walk.Tries());
  }
  const int inputs = g_profile_inputs;
  if (!WaitFor([inputs] { return g_profile_inputs > inputs + 10; }, 30s)) {
    return "My Profile's input did not run";
  }
  if (!to_page) return {};
  // 4. PC GRAPHICS opens as its item does, from My Profile's input.
  std::this_thread::sleep_for(1000ms);
  g_return_focus = true;
  for (int i = 0; i < 3 && !g_page_opened; ++i) {
    g_pending_item = kPcGraphicsItem;
    WaitFor([] { return g_page_opened.load(); }, 10s);
  }
  if (!g_page_opened) {
    g_pending_item = 0;
    g_return_focus = false;
    return "PC GRAPHICS did not open again";
  }
  std::this_thread::sleep_for(500ms);
  return {};
}

// The player's cancel: B on a pad, or Escape in the game's window, at any
// time from SAVE until the window has been measured. The guest never sees
// it (only the benchmark's pad drives the game): a watcher reads the
// player's own input and only flags the run, which goes on to the replay
// if it is still on its way there, and leaves it at once. Edge triggered,
// so a button held since the SAVE that started the run does not count.
bool CancelDown() {
  // A page of FM4ever's owns the controller (the in-game guide's Esc / B): held, not a cancel.
  if (host_input::GuestBlocked()) return true;
  host_input::PadState pad;
  host_input::ReadPads(&pad);
  if (pad.buttons & rex::input::X_INPUT_GAMEPAD_B) return true;
  if (!(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

void WatchCancel() {
  bool was_down = true;
  while (g_watch_cancel) {
    const bool down = CancelDown();
    if (down && !was_down && !g_cancelled.exchange(true)) {
      REXLOG_INFO("[benchmark] cancelled by the player ({})", PhaseName(g_phase));
      fm4::benchmark_results::ShowCover(kLoadingMenusText);  // the way back starts now
    }
    was_down = down;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

// The run is over: the menus as the player left them, the player's input back.
void Finish(const std::string& problem) {
  g_quiet = false;
  REXLOG_INFO("[benchmark] menu sounds of its own presses kept quiet: {}", g_quieted.exchange(0));
  Restore(problem);
  if (const uint32_t state = PlayState(g_base)) {
    // (The results pause the replay: logged to show the way back left nothing paused.)
    REXLOG_INFO("[benchmark] the game's play state: {}", g_base[state + kPausedOffset] ? "paused" : "playing");
  }
  SetPhase(Phase::kIdle);
  fm4::benchmark_results::HideCover();
  host_input::GuestReadsAll();
}

// The unattended run is over (results written, or it failed): quit cleanly if asked to. The
// benchmark's pad lets go and disconnects first (nothing pressed or queued), a few frames pass, and
// the window then closes as the player's close does (benchmark_results::RequestQuit).
void EndAutorun() {
  if (g_autorun_ended.exchange(true)) return;
  g_buttons = 0;
  g_trigger = 0;
  g_walking = false;
  g_autorun = false;
  if (REXCVAR_GET(fm4_benchmark_autorun_exit)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REXLOG_INFO("[benchmark] autorun: done after {:.1f} s, quitting", AutorunSeconds());
    fm4::benchmark_results::RequestQuit();
  } else {
    REXLOG_INFO("[benchmark] autorun: done after {:.1f} s", AutorunSeconds());
  }
}

void Run() {
  using namespace std::chrono_literals;
  using namespace rex::input;
  g_watch_cancel = true;
  std::thread watcher(WatchCancel);
  auto stop_watching = [&watcher] {
    g_watch_cancel = false;
    if (watcher.joinable()) watcher.join();
  };
  // The replay theater lists the benchmark's one replay, selected: A on it opens FILE OPTIONS,
  // whose first entry is LOAD <name>; A loads it, and My Profile starts the replay's loading
  // scene (0x62). All of it under the cover. A cancel on the way does not stop the walk (the menus
  // between are not a place to leave the player in): the replay is left as soon as it plays.
  // The presses make no sound until the game's loading screen shows: LOAD's A plays
  // its sound just after it has gone to that scene (seen, in the same frame).
  std::string problem;
  if (!WaitFor([] { return g_theater_opened.load(); }, 10s)) {
    g_pending_item = 0;
    problem = "My Profile did not open the replay theater";
  } else {
    std::this_thread::sleep_for(1500ms);
    g_quiet = true;
    Press(X_INPUT_GAMEPAD_A, 0.15, 1.2);
    Press(X_INPUT_GAMEPAD_A, 0.15, 0.2);
    bool loading = WaitFor([] { return g_scene_loading.load(); }, 15s);
    // A cold driver cache (the first start after an install, a move or a driver update) holds the
    // frames up while the theater's pipelines compile, and a press shorter than such a frame is
    // missed: one A at a time again until the loading scene comes - A on
    // the list opens FILE OPTIONS, A there is LOAD.
    for (int again = 1; !loading && again <= 4; ++again) {
      REXLOG_INFO("[benchmark] no loading scene yet: A again ({})", again);
      Press(X_INPUT_GAMEPAD_A, 0.15, 0.2);
      loading = WaitFor([] { return g_scene_loading.load(); }, 6s);
    }
    if (!loading) {
      problem = "the replay did not load (no loading scene)";
    } else {
      SetPhase(Phase::kLoading);
      // The game's own loading screen for the replay is up: it shows instead of the benchmark's (a cancel
      // keeps the benchmark's, as the run goes straight back).
      std::this_thread::sleep_for(800ms);
      g_quiet = false;
      if (!g_cancelled) fm4::benchmark_results::HideCover();
      if (!WaitFor([] { return g_playing.load(); }, 120s)) problem = "the replay did not start";
    }
  }
  if (!problem.empty()) {
    // Somewhere in the menus or the theater: the cover goes and the player takes over.
    stop_watching();
    Finish(problem);
    if (g_autorun) EndAutorun();
    return;
  }
  // Every frame drawn from here, so the settle also covers the change of rate.
  if (!g_cancelled) DrawEveryFrame();
  // Settle: the first frames after the loading screen are the HUD coming in.
  WaitFor([] { return g_cancelled.load(); }, std::chrono::milliseconds(int(kSettleSeconds * 1000)));
  if (!g_cancelled) {
    {
      std::lock_guard lock(g_record_mutex);
      g_records.clear();
      g_records.reserve(size_t(REXCVAR_GET(fm4_benchmark_seconds)) * 130 + 256);
      g_present_times.clear();
      g_process_cpu_start = ProcessCpu100ns();
    }
    fm4::benchmark_results::HideCover();
    SetPhase(Phase::kRunning);
    // The rate the replay is drawn at: every game frame (-1), else the Xbox 360's 30.
    g_replay_fps = g_every_frame ? -1 : fm4::gpu::GamePresentInterval() == 1 ? 60 : 30;
    g_window_cap = -1;
    uint64_t images_start = 0, generated_start = 0;
#if FM4_HAS_STREAMLINE
    fm4::framegen::ImageCounts(&images_start, &generated_start);
#endif
    const auto images_from = Clock::now();
    g_recording = true;
    WaitFor([] { return g_cancelled.load(); },
            std::chrono::seconds(std::max(5, REXCVAR_GET(fm4_benchmark_seconds))));
    // The limit the loop ran at, read while the replay still plays: at the window's
    // end, well past the loading screen's own pacing.
    g_window_cap = fm4::game::GameLoopCapFps();
    g_recording = false;
    {
      uint64_t images = 0, generated = 0;
#if FM4_HAS_STREAMLINE
      fm4::framegen::ImageCounts(&images, &generated);
#endif
      g_window_images = images - images_start;
      g_window_generated = generated - generated_start;
      g_window_image_seconds = std::chrono::duration<double>(Clock::now() - images_from).count();
    }
    REXLOG_INFO("[benchmark] the window ran at FRAME RATE {}, VSYNC {}: limit {} fps (0 none)",
                REXCVAR_GET(fm4_frame_rate), REXCVAR_GET(d3d12_present_vsync) ? "ON" : "OFF",
                g_window_cap.load());
  }
  // The replay at its own rate again as soon as the window is measured (or cancelled).
  StopEveryFrame();
  stop_watching();
  if (g_cancelled) {
    // Nothing measured is kept: no results page, no files.
    fm4::benchmark_results::ShowCover(kLoadingMenusText);
    std::lock_guard lock(g_record_mutex);
    g_records.clear();
    g_present_times.clear();
  } else if (g_autorun && REXCVAR_GET(fm4_benchmark_autorun_exit)) {
    // Unattended: the files are written, and the game quits.
    ShowResults(ProcessCpu100ns() - g_process_cpu_start, false);
    static int runs = 0;
    if (++runs < REXCVAR_GET(fm4_debug_benchmark_runs)) {
      // fm4_debug_benchmark_runs: out to My Profile, and the same run again from there.
      const std::string left = Leave(false);
      Finish(left);
      if (left.empty()) {
        REXLOG_INFO("[benchmark] autorun: run {} of {} done, the next one starts", runs,
                    REXCVAR_GET(fm4_debug_benchmark_runs));
        if (runs + 1 == REXCVAR_GET(fm4_debug_benchmark_runs) && !g_last_replay.empty()) {
          rex::cvar::SetFlagByName("fm4_benchmark_replay", g_last_replay);
        }
        std::this_thread::sleep_for(2s);
        StartRun(g_base, g_my_profile);
        return;
      }
      EndAutorun();
      return;
    }
    Finish("");
    EndAutorun();
    return;
  } else {
    // The results at once, over black, the replay paused
    // under them: it can neither reach its end nor start
    // over, however long the page stays up. Only the
    // benchmark's pad moves the game. (An unattended run
    // that stays up ends here as one from the menu.)
    ShowResults(ProcessCpu100ns() - g_process_cpu_start, true);
    if (g_autorun) EndAutorun();
    WaitFor([] { return !fm4::benchmark_results::Showing(); }, std::chrono::hours(12));
    fm4::benchmark_results::ShowCover(kLoadingMenusText);
  }
  if (g_autorun) {  // cancelled
    Finish("cancelled");
    EndAutorun();
    return;
  }
  // Back to PC GRAPHICS under the cover.
  Finish(Leave());
}
}  // namespace

bool Available() {
  std::error_code ec;
  return REXCVAR_GET(fm4_benchmark_row) &&
         fs::exists(ExeRelative(REXCVAR_GET(fm4_benchmark_replays)) / REXCVAR_GET(fm4_benchmark_replay) /
                        "DatabaseReservedName4001",
                    ec);
}

fs::path ReplayPackagePath(uint32_t content_type, const std::string& file_name) {
  // FM4 keeps its replays in one saved-game package (XContentType 1) named "replay": a folder per
  // replay (completed, initdata, replaydata_<track>_<car>_User) and the DatabaseReservedName4001
  // index the replay theater lists.
  if (content_type != 1 || file_name != "replay") return {};
  if (const std::string debug = REXCVAR_GET(fm4_debug_benchmark_package); !debug.empty()) {
    return fs::path(debug);
  }
  if (!g_package_active) return {};
  return ExeRelative(REXCVAR_GET(fm4_benchmark_replays)) / REXCVAR_GET(fm4_benchmark_replay);
}

// The unattended run's walk from boot to My Profile (fm4_benchmark_autorun), on its own thread. Each
// press waits for the game's sign that the screen takes it (its scene, its input running) and for
// the sign that it was taken (the next scene), so no press is left over for the next screen; then
// the run starts as RUN BENCHMARK's does, and a watchdog gives up if the replay does not play.
void AutorunWalk() {
  using namespace std::chrono_literals;
  using namespace rex::input;
  const double limit = std::max(30, REXCVAR_GET(fm4_benchmark_autorun_timeout));
  TakeSnapshot();
  host_input::GuestReadsOnly("fm4-benchmark");
  g_walking = true;
  REXLOG_INFO("[benchmark] autorun {:.1f} s: walking to My Profile ({} profile files)",
              AutorunSeconds(), g_snapshot.files.size());
  auto give_up = [](const std::string& what) {
    REXLOG_WARN("[benchmark] autorun {:.1f} s: {} (last scene {:X}): no results", AutorunSeconds(),
                what, g_last_scene.load());
    g_walking = false;
    host_input::GuestReadsAll();
    Restore("");
    EndAutorun();
  };
  auto timed_out = [limit] { return AutorunSeconds() > limit; };
  auto scene_is = [](uint32_t scene) { return g_last_scene == scene; };
  // A press (held 5 frames at 60 fps) that the screen showing `scene` takes; true once the UI has
  // gone to another scene, false if it has not after `wait`.
  auto press_off = [](uint32_t scene, uint16_t button, std::chrono::milliseconds wait) {
    Press(button, 0.083, 0.0);
    return WaitFor([scene] { return g_last_scene != scene; }, wait);
  };
  // 1. The splash screens (0xDD): a timed list, not the movies' ends (sub_826D51A0: the disclaimer
  // picture 6 s, T10_MS_Combined.wmv 15 s - skippable after 12 s - and Dolby_Corona_Intro.wmv 9 s),
  // so skipping a movie's stream does not shorten them; A / START skips each entry once it may be.
  int presses = 0;
  while (!scene_is(kFrontEndScene)) {
    if (timed_out()) return give_up("the title did not come");
    if (scene_is(kSplashScene)) {
      ++presses;
      Press(X_INPUT_GAMEPAD_A | X_INPUT_GAMEPAD_START, 0.083, 0.4);
    } else {
      std::this_thread::sleep_for(20ms);
    }
  }
  REXLOG_INFO("[benchmark] autorun {:.1f} s: title ({} presses on the splash screens)",
              AutorunSeconds(), presses);
  // 2. The title (0x0E): A until the game takes it; it then loads the profile under a wait popup
  // (about 7 s) and shows a notice (0x8E). Each press waits long enough for that notice (0.17 s
  // after the profile has loaded) to come first.
  presses = 0;
  while (scene_is(kFrontEndScene)) {
    if (timed_out()) return give_up("the title did not take A");
    ++presses;
    press_off(kFrontEndScene, X_INPUT_GAMEPAD_A, 400ms);
  }
  REXLOG_INFO("[benchmark] autorun {:.1f} s: title left ({} presses of A)", AutorunSeconds(), presses);
  // 3. The notice (0x8E): A once its input runs.
  if (WaitFor([] { return g_last_scene == kNoticeScene || g_last_scene == kCareerMenuScene; }, 10s) &&
      scene_is(kNoticeScene)) {
    presses = 0;
    while (scene_is(kNoticeScene)) {
      if (timed_out()) return give_up("the notice stayed");
      if (g_popup_inputs < 6) {
        std::this_thread::sleep_for(10ms);
        continue;
      }
      ++presses;
      press_off(kNoticeScene, X_INPUT_GAMEPAD_A, 1000ms);
    }
    REXLOG_INFO("[benchmark] autorun {:.1f} s: notice closed ({} presses of A)", AutorunSeconds(),
                presses);
  }
  // 4. The career menu (0x6B; GO RACE focused): four DOWNs to MY PROFILE and A, each pressed again
  // until the menu's list has taken it (its next / activate ran).
  if (!WaitFor([&] { return scene_is(kCareerMenuScene) || timed_out(); }, 60s) || timed_out()) {
    return give_up("the career menu did not come");
  }
  if (!WaitFor([&] { return (g_menu_inputs >= 2 && g_menu_list) || timed_out(); }, 60s) ||
      timed_out()) {
    return give_up("the career menu took no input");
  }
  REXLOG_INFO("[benchmark] autorun {:.1f} s: career menu", AutorunSeconds());
  // fm4_debug_menu_walk (test aid): presses of its own from here, and the walk ends.
  if (const std::string walk = REXCVAR_GET(fm4_debug_menu_walk); !walk.empty()) {
    static const std::map<std::string, uint16_t> kButtons = {
        {"A", X_INPUT_GAMEPAD_A},        {"B", X_INPUT_GAMEPAD_B},
        {"X", X_INPUT_GAMEPAD_X},        {"Y", X_INPUT_GAMEPAD_Y},
        {"START", X_INPUT_GAMEPAD_START}, {"BACK", X_INPUT_GAMEPAD_BACK},
        {"LB", X_INPUT_GAMEPAD_LEFT_SHOULDER}, {"RB", X_INPUT_GAMEPAD_RIGHT_SHOULDER},
        {"UP", X_INPUT_GAMEPAD_DPAD_UP}, {"DOWN", X_INPUT_GAMEPAD_DPAD_DOWN},
        {"LEFT", X_INPUT_GAMEPAD_DPAD_LEFT}, {"RIGHT", X_INPUT_GAMEPAD_DPAD_RIGHT}};
    std::this_thread::sleep_for(1s);
    size_t at = 0;
    int step = 0;
    while (at <= walk.size()) {
      const size_t comma = std::min(walk.find(',', at), walk.size());
      const std::string token = walk.substr(at, comma - at);
      at = comma + 1;
      if (token.empty()) continue;
      const size_t colon = token.find(':');
      const std::string name = token.substr(0, colon);
      const double after = colon == std::string::npos ? 1.5 : std::atof(token.c_str() + colon + 1);
      if (name == "DUMP") {  // a frame written as F10 does
#if FM4EVER_DEV_TOOLS
        fm4::gpu::RequestFrameDump();
#endif
        std::this_thread::sleep_for(std::chrono::duration<double>(after));
        REXLOG_INFO("[benchmark] menu walk {:.1f} s: frame dump requested", AutorunSeconds());
        continue;
      }
      const auto it = kButtons.find(name);
      if (it == kButtons.end()) {
        REXLOG_WARN("[benchmark] menu walk: '{}' is no button", name);
        continue;
      }
      ++step;
      Press(it->second, 0.083, after);
      REXLOG_INFO("[benchmark] menu walk {:.1f} s: step {} {}: scene {:X}", AutorunSeconds(), step, name,
                  g_last_scene.load());
    }
    g_buttons = 0;
    g_trigger = 0;
    g_walking = false;
    g_autorun = false;
    g_autorun_ended = true;
    host_input::GuestReadsAll();
    REXLOG_INFO("[benchmark] menu walk done: {} presses", step);
    return;
  }
  if (REXCVAR_GET(fm4_debug_benchmark_mode_select)) {
    // fm4_debug_benchmark_mode_select (test aid): My Profile from the mode select, as the
    // player's run - B on the career menu back to the mode select, then its SELECT
    // shortcut (BACK) - so the run, and with fm4_debug_benchmark_runs the way back, start
    // there. (After a second: the notice's A can pass through the mode select on its way to the
    // career menu, its input seen 60 ms before the career menu's scene.)
    std::this_thread::sleep_for(1000ms);
    presses = 0;
    while (!fm4::mode_select_options::Up()) {
      if (timed_out() || presses >= 5) return give_up("B did not bring the mode select back");
      ++presses;
      Press(X_INPUT_GAMEPAD_B, 0.083, 0.0);
      WaitFor([] { return fm4::mode_select_options::Up(); }, 3000ms);
    }
    REXLOG_INFO("[benchmark] autorun {:.1f} s: the mode select ({} presses of B)", AutorunSeconds(), presses);
    std::this_thread::sleep_for(1500ms);  // (its tiles come in; the shortcut is offered at the top list)
    presses = 0;
    while (!scene_is(kMyProfileScene)) {
      if (timed_out() || presses >= 5) return give_up("SELECT on the mode select did not open My Profile");
      if (!fm4::mode_select_options::Up()) {
        if (presses == 0) return give_up("the mode select left before its SELECT");
        std::this_thread::sleep_for(20ms);  // (leaving for My Profile)
        continue;
      }
      ++presses;
      Press(X_INPUT_GAMEPAD_BACK, 0.083, 0.0);
      WaitFor([&] { return scene_is(kMyProfileScene); }, 2000ms);
    }
    REXLOG_INFO("[benchmark] autorun {:.1f} s: My Profile by SELECT on the mode select ({} presses of BACK)",
                AutorunSeconds(), presses);
  } else {
    const int nexts = g_menu_nexts, activates = g_menu_activates;
    int downs = 0;
    presses = 0;
    while (g_menu_nexts - nexts < 4) {
      if (timed_out() || !scene_is(kCareerMenuScene)) return give_up("the career menu took no DOWN");
      ++presses;
      const int before = g_menu_nexts;
      Press(X_INPUT_GAMEPAD_DPAD_DOWN, 0.083, 0.0);
      // (Long enough for a press taken late, in a hitch of the menu coming in: a second press would
      // go one item too far.)
      WaitFor([before] { return g_menu_nexts > before; }, 400ms);
      std::this_thread::sleep_for(30ms);
    }
    downs = g_menu_nexts - nexts;
    int a_presses = 0;
    while (g_menu_activates == activates) {
      if (timed_out() || !scene_is(kCareerMenuScene)) return give_up("the career menu took no A");
      ++a_presses;
      Press(X_INPUT_GAMEPAD_A, 0.083, 0.0);
      WaitFor([activates] { return g_menu_activates > activates; }, 400ms);
    }
    REXLOG_INFO("[benchmark] autorun {:.1f} s: MY PROFILE ({} presses of DOWN for {}, {} of A)",
                AutorunSeconds(), presses, downs, a_presses);
    if (!WaitFor([] { return g_last_scene != kCareerMenuScene; }, 5000ms) ||
        !scene_is(kMyProfileScene)) {
      return give_up("MY PROFILE did not open");
    }
  }
  // 5. My Profile: the run starts from its input (MY REPLAYS), once that has run a few frames.
  if (!WaitFor([&] { return g_my_profile_runs >= 10 || timed_out(); }, 60s) || timed_out()) {
    return give_up("My Profile took no input");
  }
  REXLOG_INFO("[benchmark] autorun {:.1f} s: My Profile takes input", AutorunSeconds());
  // fm4_debug_profile_item (test aid): that My Profile item instead of the benchmark (e.g. 0x11, the
  // CONTROLLER page), and the game is left there for the run's own keys and settings.
  if (const int item = REXCVAR_GET(fm4_debug_profile_item); item > 0) {
    g_pending_item = uint32_t(item);
    WaitFor([] { return g_pending_item.load() == 0; }, 10s);
    std::this_thread::sleep_for(2s);
    g_buttons = 0;
    g_trigger = 0;
    g_walking = false;
    g_autorun = false;
    g_autorun_ended = true;
    host_input::GuestReadsAll();
    REXLOG_INFO("[benchmark] autorun {:.1f} s: My Profile item {:X} opened; the walk ends there",
                AutorunSeconds(), item);
    return;
  }
  // (The pad stays connected - g_walking - until EndAutorun: no disconnect for the game to see.)
  StartRun(g_base, g_my_profile);
  // The watchdog: the replay plays in time, or the run gives up.
  WaitFor([&] { return g_playing.load() || g_autorun_ended.load() || timed_out(); },
          std::chrono::hours(1));
  if (!g_playing && !g_autorun_ended) give_up("the replay did not play in time");
}

void SetProfileFolder(const fs::path& folder) {
  g_profile = folder;
  if (REXCVAR_GET(fm4_benchmark_autorun)) {
    g_autorun = true;
    // fm4_debug_benchmark_first_replays: the runs before the last play another replay.
    if (REXCVAR_GET(fm4_debug_benchmark_runs) > 1 &&
        !REXCVAR_GET(fm4_debug_benchmark_first_replays).empty()) {
      g_last_replay = REXCVAR_GET(fm4_benchmark_replay);
      rex::cvar::SetFlagByName("fm4_benchmark_replay", REXCVAR_GET(fm4_debug_benchmark_first_replays));
    }
    std::thread(AutorunWalk).detach();
  }
  // fm4_debug_benchmark_cover: the loading cover for 8 s, to check its look.
  if (const int32_t seconds = REXCVAR_GET(fm4_debug_benchmark_cover); seconds > 0) {
    std::thread([seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      fm4::benchmark_results::ShowCover(kLoadingMenusText);
      std::this_thread::sleep_for(std::chrono::seconds(8));
      fm4::benchmark_results::HideCover();
    }).detach();
  }
  // fm4_debug_benchmark_results: the results page with made-up frames, to check its layout.
  if (const int32_t seconds = REXCVAR_GET(fm4_debug_benchmark_results); seconds > 0) {
    std::thread([seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      std::vector<Record> records;
      int64_t t = 0;
      const bool uncapped = REXCVAR_GET(fm4_benchmark_uncapped);
      g_replay_fps = uncapped ? -1 : 30;
      for (int i = 0; i < (uncapped ? 6400 : 2250); ++i) {
        Record r;
        const double ms = (uncapped ? 10.9 + 1.2 * std::sin(i * 0.01) : 33.3 + 0.4 * std::sin(i * 0.05)) +
                          (i % 400 == 17 ? 21.0 : 0.0);
        t += int64_t(ms * 1e6);
        r.time_ns = t;
        r.presents = 2;
        r.cost = {ms, 6.1 + 0.8 * std::sin(i * 0.01), 3.9, 0.4, 7.2 + std::sin(i * 0.02), 2400};
        r.has_cost = true;
        records.push_back(r);
      }
      g_settings_text = SettingsText();
      g_window_cap = fm4::game::GameLoopCapFps();  // (the menus' limit: the settings' as near as may be)
      fm4::benchmark_results::Results results = Compute(records, {}, uint64_t(2250) * 220000, true);
      results.profile = "Your career is not changed: the save the game writes as the replay ends "
                        "is put back as it was.";
      results.has_previous = true;
      results.previous_when = "2026-10-08 10:00";
      results.previous_frame_ms = results.frame_ms_mean * 1.04;
      results.previous_fps = 1000.0 / results.previous_frame_ms;
      results.previous_low1_fps = results.low1_fps * 0.97;
      results.previous_gpu_ms = results.gpu_ms * 1.02;
      results.previous_cpu_ms = results.cpu_ms * 1.03;
      if (uncapped) {
        results.previous_note = "3 earlier runs are not compared: measured at another frame rate "
                                "or VSync, or with another replay.";
      }
      results.when = "2026-10-08 10:12";
      results.file = "benchmarks\\YYYY-MM-DD HH-MM-SS.txt";
      DetailLines(results);
      fm4::benchmark_results::Show(std::move(results));
    }).detach();
  }
}

void Start(PPCContext& ctx, uint8_t* base, uint32_t profile_screen) {
  (void)ctx;
  StartRun(base, profile_screen);
}

void StartRun(uint8_t* base, uint32_t profile_screen) {
  if (g_phase != Phase::kIdle || !profile_screen) return;
  g_base = base;
  // (An unattended run took the profile's files before it walked anywhere.)
  if (!g_autorun || !g_snapshot_taken) TakeSnapshot();
  g_run_every_frame = REXCVAR_GET(fm4_benchmark_uncapped);
  g_settings_text = SettingsText();
  REXLOG_INFO("[benchmark] start: replay {}; profile {} ({} files)",
              fm4::PathText(ExeRelative(REXCVAR_GET(fm4_benchmark_replays)) / REXCVAR_GET(fm4_benchmark_replay)),
              fm4::PathText(g_profile), g_snapshot.files.size());
  g_scene_loading = false;
  g_playing = false;
  g_package_active = true;
  // My Profile opens the replay theater from its own input handler, once the page has gone
  // (sub_8255B018 below): from inside the page's SAVE the theater's popup would free the page
  // under its running input code.
  g_theater_opened = false;
  g_theater_scenes = 0;
  g_unloading = false;
  g_page_opened = false;
  g_front_end = false;
  g_profile_inputs = 0;
  g_cancelled = false;
  g_hud = 0;
  g_profile_scene = false;
  // From here until the run is over, only the benchmark's pad moves the game, under a loading
  // screen while it walks the menus.
  host_input::GuestReadsOnly("fm4-benchmark");
  fm4::benchmark_results::ShowCover(kLoadingText);
  if (const uint32_t game = Load32(base, kGameObject)) {
    g_menu_column = Load32(base, game + kMenuColumnOffset);
    g_menu_item = Load32(base, game + kMenuItemOffset);
  }
  REXLOG_INFO("[benchmark] My Profile focus: column {} item {}", int32_t(g_menu_column), int32_t(g_menu_item));
  // The screen My Profile was opened from, by the game mode: the way back goes the same way.
  g_route = int(RouteOfMode(Mode()));
  REXLOG_INFO("[benchmark] My Profile opened from {} (game mode {})", RouteName(Route(g_route.load())), Mode());
  g_pending_item = kMyReplaysItem;
  SetPhase(Phase::kOpening);
  std::thread(Run).detach();
}

bool AutorunMovies() { return REXCVAR_GET(fm4_benchmark_autorun); }

void OnMainMenuInput(uint8_t* base, uint32_t screen) {
  g_home_input_ms.store(SteadyMs(), std::memory_order_relaxed);  // the way back
  if (!g_autorun || !screen || g_last_scene != kCareerMenuScene) return;
  if (const uint32_t list = Load32(base, screen + kMainMenuListOffset)) g_menu_list = list + 0x6C;
  ++g_menu_inputs;
}

bool Active() { return g_phase != Phase::kIdle; }

bool DrawsEveryFrame() { return g_every_frame.load(std::memory_order_relaxed); }

bool PinsReplayRate() { return Active() && !g_run_every_frame; }

bool TakeReturnFocus() { return g_return_focus.exchange(false); }

bool PadState(uint16_t* buttons, uint8_t* right_trigger) {
  const Phase p = g_phase;
  if (p == Phase::kIdle && !g_walking) return false;
  *buttons = g_buttons;
  *right_trigger = g_trigger;
  return true;
}

bool Recording() { return g_recording; }

uint32_t ReplayCamera(uint32_t type) {
  // Types (camera factory sub_82691EF8): 0 FollowCam (chase near),
  // 12-14 TrackSeg, TrackSeg2, CarRelativeCams (CTSCCamera, the replay's TV cameras).
  const Phase p = g_phase;
  const bool run = p == Phase::kLoading || p == Phase::kRunning || p == Phase::kResults;
  static std::atomic<int> logged{0};
#if FM4EVER_DEV_TOOLS
  // The test aid's camera replaces every camera the replay sets, the chase camera included.
  if (const int32_t forced = REXCVAR_GET(fm4_debug_benchmark_camera); run && forced >= 0) {
    if (logged++ < 3) REXLOG_INFO("[benchmark] replay camera {} -> {} (test aid)", type, forced);
    return uint32_t(forced);
  }
#endif
  if (!run || type < 12 || type > 14) return type;
  if (logged++ < 3) REXLOG_INFO("[benchmark] replay camera {} -> chase", type);
  return kChaseCamera;
}

void OnSwap(int64_t time_ns, const std::vector<int64_t>& present_times_ns) {
  std::lock_guard lock(g_record_mutex);
  Record r;
  r.time_ns = time_ns;
  r.presents = uint32_t(present_times_ns.size());
  g_records.push_back(r);
  g_present_times.insert(g_present_times.end(), present_times_ns.begin(), present_times_ns.end());
}

void OnFrameCost(const FrameCost& cost) {
  std::lock_guard lock(g_record_mutex);
  if (g_records.empty() || g_records.back().has_cost) return;
  g_records.back().cost = cost;
  g_records.back().has_cost = true;
}

}  // namespace fm4::benchmark

using namespace fm4::benchmark;

// CDatabase::Query (out, db, const char* sql): every statement that writes while a run is under
// way is logged - the profile's tables (Profile0_*) are in the same database - as evidence of what
// the run did, next to the before / after comparison of the save files. The development build's
// fm4_debug_sql_timing times every statement (game\sql_probe.h). A statement that may write
// drops the make tiles' kept "new car" answers (game\new_car_marks.h).
REX_HOOK_RAW(sub_8285E4F0) {
  if (Active()) {
    const std::string sql = fm4::GuestString(base, ctx.r5.u32, 300);
    if (!sql.starts_with("SELECT") && !sql.starts_with("select")) {
      REXLOG_INFO("[benchmark] sql write: {}", sql);
    }
  }
  fm4::new_car_marks::Statement marks(ctx, base);
  fm4::sql_probe::Statement timed(ctx, base);
  fm4::rerate::Scope rerate_timed(fm4::rerate::Stage::kSql);  // The fm4_debug_rerate_timing
  __imp__sub_8285E4F0(ctx, base);
}

// CUserInterface4 go-to-scene (vtable +0x40: manager, owner handle, scene id, name, -1): while a
// run starts, the replay's loading scene (0x62, 17_DYNAMIC_LOADING_FREEPLAY / CLoadingReplay) and
// then the replay's HUD (0xD3, "InGameCommon") mark the replay loading and playing.
REX_HOOK_RAW(sub_8298E128) {
  fm4::title_skip::OnScene(ctx.r5.u32 & 0xFFFF);  // the session's first scenes
  fm4::sql_probe::OnScene(ctx.r5.u32 & 0xFFFF);    // the statements since the last scene (development)
  fm4::new_car_marks::OnScene();                    // the make tiles' kept answers dropped
  fm4::block_deflate::LogSummary();                 // the race-time database blocks packed natively
  fm4::rerate::OnScene();                           // the storage screen's percentage ends with its load
  if (g_autorun) {
    g_base = base;
    g_popup_inputs = 0;
    g_menu_inputs = 0;
    g_last_scene = ctx.r5.u32 & 0xFFFF;
    if (!Active()) {
      REXLOG_INFO("[benchmark] autorun {:.1f} s: scene {:X} (mode {})", AutorunSeconds(),
                  g_last_scene.load(), Mode());
    }
  }
  if (Active()) {
    const uint32_t scene = ctx.r5.u32 & 0xFFFF;
    REXLOG_INFO("[benchmark] scene {:X}", scene);
    if (scene == kReplayLoadingScene) g_scene_loading = true;
    if (scene == kReplayHudScene && g_scene_loading) g_playing = true;
    if (scene == kUnloadingScene && g_playing) g_unloading = true;
    if (scene == kFrontEndScene && g_unloading) g_front_end = true;
    if (scene == kMyProfileScene && g_unloading) g_profile_scene = true;
    // (After the flags: the way back reads the count first)
    g_scene_now = scene;
    ++g_scenes;
  }
  __imp__sub_8298E128(ctx, base);
}

// The UI audio's play (sub_8299BF28: r3 the UI audio, r4 the scene, r5 the event name's hash, r6
// a position or 0; FM4ever's analysis). A scene plays a sound event of ui4audio.xml through its
// vtable +0x7C, sub_8298A398 (the same slot in CMyProfile's 0x8203EB04, CMainMenu's 0x8203E9C4
// and CNotificationPopup's 0x820411B4): from the scene up its parents (+0xB8) to the top one, it
// calls CUserInterface4 ([0x82DC380C], vtable 0x820078DC) +0xF0, sub_82986BF0, which hands the
// top scene's +0x2C and the hash to this with the UI audio at +0x54 and no position. The hash is
// sub_822EAC80's (name, 0x20, 0), kept in globals by the static initialisers: "Accept" at
// [0x82E02620] (sub_82D3CE28), "Cancel" at [0x82E02528] (0x82D3CF14). CHudOptions' input
// (sub_8253D878), PC GRAPHICS' too, plays "Accept" at 0x8253DA9C and then calls its SAVE
// (sub_82523DA0, which starts a run) at 0x8253DAAC: the player's A has sounded before the run
// starts, and the first press of the run's own comes 1.5 s after the theater. It looks the event
// up (sub_8299B680) and starts it (the event's vtable +0x18, +0x1C with a position); r3 0 when
// there is no such event. The other starts of the UI audio's events (sub_8299BFF0, sub_8299C058)
// come here too; its stop (sub_8299C0C8, the event's +0x20) is left alone, so no loop is left
// playing. While the benchmark's pad presses under the cover (g_quiet), the event does not
// start, as when the event is not there. The same while the in-game guide's walk runs under its
// black cover (no clicks from the screens it passes; music is not the UI audio's).
REX_HOOK_RAW(sub_8299BF28) {
  const bool quiet = g_quiet || fm4::guide_game::WalkQuiet();
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_ui_sounds)) {
    const uint32_t hash = ctx.r5.u32;
    const char* name = hash == Load32(base, 0x82E02620)   ? " (Accept)"
                       : hash == Load32(base, 0x82E02528) ? " (Cancel)"
                                                          : "";
    REXLOG_INFO("[benchmark] UI sound {:08X}{} (phase {}){}", hash, name, PhaseName(g_phase),
                quiet ? ": kept quiet" : "");
  }
#endif
  if (quiet) {
    ++g_quieted;
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_8299BF28(ctx, base);
}

// CNotificationPopup's input (vtable 0x820411B4 slot 9, +0x24): the unattended run's walk closes
// the notice after the title only once it takes input.
REX_HOOK_RAW(sub_825A0180) {
  if (g_autorun && g_last_scene == kNoticeScene) ++g_popup_inputs;
  __imp__sub_825A0180(ctx, base);
}

// A menu list's next and activate (vtable 0x82051DFC +0x20, +0x24; kMainMenuListOffset): the
// unattended walk counts the career menu's, to know its DOWN and A were taken.
REX_HOOK_RAW(sub_82645BA0) {
  if (g_autorun && g_menu_list && ctx.r3.u32 == g_menu_list) ++g_menu_nexts;
  __imp__sub_82645BA0(ctx, base);
}
namespace fm4::pc_settings_menu {
void OnMenuActivate(PPCContext& ctx, uint8_t* base);  // game\pc_settings_menu.cpp
}
REX_HOOK_RAW(sub_82648E98) {
  // My Profile's ACHIEVEMENTS column has no row to activate: the game's activate would read through null.
  if (!fm4::achievements_menu::OnMenuActivate(base, ctx.r3.u32)) return;
  if (g_autorun && g_menu_list && ctx.r3.u32 == g_menu_list) ++g_menu_activates;
  fm4::pc_settings_menu::OnMenuActivate(ctx, base);  // My Profile's KEYBOARD + MOUSE row
  __imp__sub_82648E98(ctx, base);
}

// CMyProfile's input (vtable 0x8203EB04 slot 9, +0x24; the slot of CHudOptions' sub_8253D878): a
// run that is starting opens MY REPLAYS here, as the menu item would (sub_8258F868, item 0xF:
// CPopupLoadSaveReplay, scene 0xA3, on the replay package).
REX_HOOK_RAW(sub_8255B018) {
  const uint32_t screen = ctx.r3.u32;
  fm4::achievements_menu::OnProfileInput(screen);  // My Profile > ACHIEVEMENTS
  __imp__sub_8255B018(ctx, base);
  if (Active()) ++g_profile_inputs;
  if (g_autorun && screen && Load32(base, screen) == kMyProfileVtable) {
    g_base = base;
    g_my_profile = screen;
    ++g_my_profile_runs;
  }
  // (The screen whose input runs: the CMyProfile that ran the PC GRAPHICS item is not always the
  // same object.)
  if (screen && Load32(base, screen) == kMyProfileVtable && g_pending_item) {
    if (const uint32_t item = g_pending_item.exchange(0)) {
      fm4::guest::Guest g(ctx, base);
      g.Call(sub_8258F868, {screen, item});
      (item == kMyReplaysItem ? g_theater_opened : g_page_opened) = true;
      REXLOG_INFO("[benchmark] My Profile {:08X}: item {:X} run", screen, item);
    }
  }
}
// CReplayHud's update (vtable 0x8204416C slot 2, +0x08; the class of scene 0xD3, made by
// sub_825C65A0): the HUD - the race HUD, the replay controls and the button bar - shows when it is
// made and again at any input, and the update hides it once its timer (+0x188, sub_822D8DF8
// returns the seconds) passes 8.0 s (the double at 0x82001780): it sets +0x1E0 and sends the event
// at [0x82DDED24] (sub_822B1C88). Its input handler (slot 9, sub_825C5B78) clears +0x1E0 and sends
// [0x82DDEC80] to show it. In the benchmark's replay the HUD is hidden at its first update, under
// the loading cover, so it never shows (unless fm4_debug_benchmark_hud, a test aid: the game's own
// timer hides it then); while the run leaves, the benchmark's own B shows its bar (EXIT) as before.
//
// While the results show, the same update keeps the replay paused, as its own pause does (A in
// the replay, kGameState): it pauses it at the first update of the results phase and again if
// anything plays it, so it never reaches its end and starts over behind the page. The way back
// leaves it from the pause (B shows the bar, EXIT), as the player can after pausing it.
static void HoldPaused(PPCContext& ctx, uint8_t* base) {
  const uint32_t state = PlayState(base);
  if (!state || base[state + kPausedOffset]) return;
  fm4::guest::Guest g(ctx, base);
  g.Call(sub_82406580, {state, 0});
  static std::atomic<int> logged{0};
  if (logged++ < 4) {
    REXLOG_INFO("[benchmark] replay paused ({})", base[state + kPausedOffset] ? "held" : "not taken");
  }
}

REX_HOOK_RAW(sub_825C8688) {
  const uint32_t hud = ctx.r3.u32;
  const Phase p = g_phase;
  if (hud && p != Phase::kIdle) g_hud = hud;
  bool keep = false;
#if FM4EVER_DEV_TOOLS
  keep = REXCVAR_GET(fm4_debug_benchmark_hud);
#endif
  if (hud && !keep && p != Phase::kIdle && p != Phase::kLeaving && base[hud + kHudHiddenOffset] == 0) {
    base[hud + kHudHiddenOffset] = 1;
    fm4::guest::Guest g(ctx, base);
    g.Call(sub_822B1C88, {hud, Load32(base, kHudHideEvent)});
    REXLOG_INFO("[benchmark] replay HUD {:08X} hidden", hud);
  }
  __imp__sub_825C8688(ctx, base);
  if (hud && g_phase == Phase::kResults) HoldPaused(ctx, base);
}

// CPopupLoadSaveReplay's constructor (made by scene 0xA3's factory sub_824B8798): the replay
// theater. After a run's replay, My Profile opens it again on its own; the run closes it.
REX_HOOK_RAW(sub_824B3FB0) {
  __imp__sub_824B3FB0(ctx, base);
  if (Active()) ++g_theater_scenes;
}

// The benchmark's replay package is read with the default profile's keys, whoever is signed
// in. A replay's initdata and the theater's index (DatabaseReservedName4001) are security
// streams whose keys are a table XOR the XUID of the volume they are on (initdata: 0x82043E04
// / 0x82043E24; the index: PlayerDatabase's 0x8200EC30 / 0x8200EC50), so the shipped replay,
// recorded with the default XUID B13EBABEBABEBABE, would not open for a player signed in with
// another (user_xuid: a 360 career). The save-volume mount sub_8296C5B8 (r3 the volume;
// FM4ever's disassembly) fills the content's XCONTENT_DATA from the volume (sub_8296AA10:
// type 1, file name = the std::string at +0x8C - its size at +0x9C, capacity at +0xA0, inline
// below 16), creates it, and on success (r3 = 0) stores the signed-in profile's offline XUID
// at +0x48 (`std r11, 0x48(r31)` at 0x8296C6E8), which sub_829686C0 returns to every key
// builder. When the content is the "replay" package and ReplayPackagePath hands it the
// benchmark's folder (a run, or fm4_debug_benchmark_package while one is recorded), the
// volume gets the default XUID instead: its files decrypt - and are written - with the keys
// every install has. The player's own MY REPLAYS mount as before, with their own XUID.
constexpr uint64_t kDefaultXuid = 0xB13EBABEBABEBABEull;  // SDK patch 0065's user_xuid default

REX_EXTERN(__imp__sub_8296C5B8);
REX_HOOK_RAW(sub_8296C5B8) {
  const uint32_t volume = ctx.r3.u32;
  __imp__sub_8296C5B8(ctx, base);
  if (ctx.r3.u32 != 0 || !volume) return;
  const uint32_t size = Load32(base, volume + 0x9C), capacity = Load32(base, volume + 0xA0);
  if (size == 0 || size > 64) return;
  const uint32_t text = capacity >= 16 ? Load32(base, volume + 0x8C) : volume + 0x8C;
  const std::string name(reinterpret_cast<const char*>(base + text), size);
  if (ReplayPackagePath(1, name).empty()) return;
  // fm4_debug_benchmark_own_keys (a test aid): the package is the signed-in profile's own.
  if (REXCVAR_GET(fm4_debug_benchmark_own_keys)) {
    REXLOG_INFO("[benchmark] the benchmark's replay package is read with the signed-in profile's keys "
                "(fm4_debug_benchmark_own_keys)");
    return;
  }
  uint64_t xuid;
  std::memcpy(&xuid, base + volume + 0x48, 8);
  xuid = __builtin_bswap64(xuid);
  if (xuid == kDefaultXuid) return;
  const uint64_t value = __builtin_bswap64(kDefaultXuid);
  std::memcpy(base + volume + 0x48, &value, 8);
  REXLOG_INFO("[benchmark] the benchmark's replay package is read with the default profile's keys "
              "(signed in: {:016X})", xuid);
}
