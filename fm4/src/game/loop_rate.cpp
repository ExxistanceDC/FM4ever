#include "game/loop_rate.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#else
#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>

#include "app/user_settings.h"
#if !defined(_WIN32)
#include "app/display_sdl.h"
#endif
#include "game/aspect.h"

#include "game/benchmark.h"
#include "game/frame_probe.h"
#include "game/gameplay_rules.h"
#include "game/power_units.h"
#include "game/render_wait.h"
#include "game/stutter_log.h"
#if FM4EVER_DEV_TOOLS
#include "game/state_dump.h"
#endif
#include "gpu/display_pacing.h"  // the display's cadence
#include "gpu/render_rate.h"
#include "gpu/screenshot.h"
#include "gpu/shadow_capture.h"  // PipelinesPending, HoldForPipelines: the hand-over's hold
#include "gpu/low_latency.h"

// PC DISPLAY > FRAME RATE (gpu\render_rate.cpp): 0 DEFAULT, 60, 120, -1 UNLIMITED.
REXCVAR_DECLARE(int32_t, fm4_frame_rate);
REXCVAR_DECLARE(bool, d3d12_present_vsync);  // PC DISPLAY > VSYNC (SDK)
FM4_DEV_CVAR_INT32(fm4_debug_loop_rate, 0, "FM4",
                   "Test: the game loop's rate instead of FRAME RATE's - N game frames a second "
                   "paced by our timer, -1 unlimited (as UNLIMITED), 0 = FRAME RATE's. Same "
                   "scenes as FRAME RATE above 60 (menus and races)")
    .range(-1, 1000);
REXCVAR_DEFINE_BOOL(fm4_frame_dt_even, true, "FM4",
                    "Frame pacing: every game frame advances the loop's average frame time, the "
                    "difference to the measured time given back a little a frame (the game's "
                    "speed is unchanged) - even steps for evenly shown frames, so a camera pan "
                    "does not judder. false: the time each frame measured, as before");
REXCVAR_DEFINE_BOOL(fm4_frame_cap_backpressure, true, "FM4",
                    "Frame pacing: at a frame rate cap above 60 (FRAME RATE 120, UNLIMITED "
                    "with VSYNC ON) the next game frame also waits until the render thread "
                    "has taken the last one, as UNLIMITED with VSYNC OFF does - below the cap "
                    "the game steps at the rate frames are shown, each by its measured time "
                    "(the game's speed is unchanged), so every shown frame is one step. false: the "
                    "cap's timer alone, as before (below the cap the render thread draws the newest "
                    "step and skips the rest: some frames move two or three steps)");
FM4_DEV_CVAR_BOOL(fm4_debug_loop_rate_replays, false, "FM4",
                  "Test, measurement only: FRAME RATE above 60 also in replays, which "
                  "otherwise stay at 60 (not checked above it)");
FM4_DEV_CVAR_BOOL(fm4_debug_loop_rate_immediate, true, "FM4",
                  "Debug: while the game loop runs above 60, its render thread "
                  "presents without waiting for the vblank (false: it waits, and draws at "
                  "most 60 frames a second)");
FM4_DEV_CVAR_BOOL(fm4_debug_loop_fixed_steps, true, "FM4",
                  "Debug: while the game loop runs above 60, the code that advances by a "
                  "fixed 1/60 s a frame (the menu scenes' slide show among it) gets the "
                  "frame's dt instead (false: it runs fast)");
FM4_DEV_CVAR_INT32(fm4_debug_loop_cost_seconds, 0, "FM4",
                   "Log what the game loop costs every N seconds ([loop] lines): its iterations, "
                   "the work of each (wall and CPU time of the game thread, without its wait for "
                   "the vblank), dt, game time against wall time, and the render thread's frames "
                   "and CPU time (0 = off)")
    .range(0, 600);
FM4_DEV_CVAR_INT32(fm4_debug_loop_slow_ms, 0, "FM4",
                   "Log every game loop iteration and render thread frame slower than this many "
                   "ms ([loop-slow]; 0 = off)")
    .range(0, 10000);
FM4_DEV_CVAR_STRING(fm4_debug_burst, "", "FM4",
                    "Test aid: '<from seconds>,<count>,<every ms>' - after each scripted "
                    "press at or after <from seconds>, <count> screenshots <every ms> apart "
                    "(fm4_screenshot_dir), each logged ([burst]). Empty = off");
FM4_DEV_CVAR_BOOL(fm4_debug_loop_race_log, false, "FM4",
                  "Log the race camera every 0.1 s ([loop-race]: time, the main view's eye and "
                  "its speed) - a car's path and speed over time, to compare physics and lap "
                  "times at 60 and above");
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_present_per_iteration, false, "FM4",
                    "Test: above 60, one immediate present a game loop iteration as "
                    "counted at the iteration's end (whose frames now and then waited "
                    "for the vblank) instead of one a game frame");
REXCVAR_DEFINE_INT32(fm4_debug_fixed_dt_us, 0, "FM4",
                     "Test aid: every game frame advances this many microseconds, whatever "
                     "the clock says (16667 = 1/60 s), so a replay plays the same game frames "
                     "on every run - with FM4_DEBUG_STATE_DUMP, a comparison of two builds of "
                     "the game code (game\\state_dump.h). The game no longer runs at real-time "
                     "speed. 0 = off")
    .range(0, 1000000)
    .debug_only();
REXCVAR_DEFINE_INT32(fm4_debug_freeze_replay_step, 0, "FM4",
                     "Test aid: with fm4_debug_fixed_dt_us, the benchmark's replay stands still "
                     "this many game frames after it starts (each frame then advances 1 us), "
                     "so two runs show the same moment for comparison pictures. 0 = off")
    .range(0, 1000000)
    .debug_only();
#endif
FM4_DEV_CVAR_BOOL(fm4_debug_loop_record_every_frame, false, "FM4",
                  "Debug: above 60 the replay recorder still runs every game frame "
                  "(false, the default: about 60 times a second, as on the Xbox 360)");
FM4_DEV_CVAR_BOOL(fm4_debug_loop_camera_log, false, "FM4",
                  "Log the menus' 3D camera shots ([loop-camera]): each shot's length and the "
                  "camera's speed, to compare a scene's speed at 60 and above");
FM4_DEV_CVAR_BOOL(fm4_debug_loop_loading_vblank, true, "FM4",
                  "Debug: while the game loads a race or other session (the loading screen), "
                  "the game loop stays on the vblank as on the Xbox 360 (false: FRAME RATE's "
                  "rate, which loads faster and cuts the loading screen's last picture "
                  "short)");
FM4_DEV_CVAR_BOOL(fm4_debug_loading_screen_hold, true, "FM4",
                  "Debug: a session that has loaded while its loading screen's page has not "
                  "had its minimum time yet (the scene's seconds per slide, 4 s), or a page "
                  "is still queued, is handed over once it has - every page shows its full "
                  "time, as with the Xbox 360's slower loads (false: the screen leaves as "
                  "soon as the session has loaded, cutting the last page short)");
FM4_DEV_CVAR_BOOL(fm4_debug_loading_hold_pipelines, true, "FM4",
                  "Debug: a race's or replay's loading screen also stays up until the graphics "
                  "pipelines the settings draw are built - the shipped list's and the "
                  "install's own, for the shaders the game has created (at most 30 s more), "
                  "so none is compiled during the race (false: handed over when the page has had "
                  "its time, the rest built while the race runs)");
FM4_DEV_CVAR_BOOL(fm4_debug_display_pacing_above_60, false, "FM4",
                  "Test aid: FRAME RATE 120 (or UNLIMITED with VSYNC ON) paced by the display's "
                  "refreshes too where the refresh is a whole multiple of it - 120 on a 120 Hz screen is "
                  "one refresh a frame, the case of 60 on a 60 Hz screen (false: our timer, as shipped)");
FM4_DEV_CVAR_INT32(fm4_debug_loading_hold_test_ms, 0, "FM4",
                   "Test: a race's loading screen is held for this long (ms) as if graphics "
                   "pipelines were left to build, to see the hold (its last page staying up) "
                   "without a cold graphics driver; 0 = off");

namespace {

// The main loop, sub_822F74A0 (the game thread; FM4ever's
// disassembly). Per iteration, from the loop head at 0x822F7628:
//   0x822F7654  lbz r11, 0xAF8(r28)     options (sub_8237CFD8, kept in r28) `unlockframerate`
//   0x822F765C  bne 0x822F76C4          set: no wait
//   0x822F7660  lwz r11, 0x554(r28)     `framesperrender`; != 1: no wait
//   0x822F767C  lwz r3, 0x1AA0(r11)     the vblank event (0x82DE1AA0), signalled by the vblank
//   0x822F7680  bl 0x8238C178           callback sub_826D1938; the wait
//   0x822F76C4  addi r3, r1, 0x1A0      both paths join; the game's own stopwatch (r1+0x1A0) is
//                                       reset here and read at the iteration's end (0x822F812C)
//   0x822F7724  ... bctrl at 0x822F7734 the time now in ms (kernel tick), then
//   0x822F7738  subf r30, r27, r3       ms = now - previous; > 4000 -> 16 (0x822F7744)
//   0x822F7764  fmuls f31, f0, f26      dt = ms * 0.001; a 16 or 17 ms frame then snaps to
//                                       1/59.94 with the error carried (0x822F7790-0x822F77CC)
//   0x822F77E8  stfs f31, 0x198(r31)    dt kept in the loop object (r31) and passed in f1 to the
//                                       game's updates (0x822F7830, 0x822F7848, 0x822F7858,
//                                       sub_824107E8, sub_826D4380, ...)
// The mid-asm hooks (fm4\config\hooks.toml): FM4LoopPace after the `unlockframerate` load (it
// sets r11 to skip the wait when FM4ever paces the loop), FM4LoopWorkStart at the join, FM4LoopDt after
// the dt multiply.
constexpr uint32_t kLoopDtOffset = 0x198;  // `stfs f31, 0x198(r31)` at 0x822F77E8

// The game session, [loop+4] (the main loop's `lwz r3, 4(r31)` at 0x822F79FC, 0x822F7A2C,
// 0x822F7A74; 0 in the front end), is loaded once its byte +0xE is set: sub_822AE7E0 (called at
// 0x822F7A08, 0x822F7A78 and 0x82410918) returns 1 at once when it is, else asks the session's
// parts (sub_822ACEA8 on [session+4], then slot 3 of each part in the vector +0x34..+0x38) and sets
// it (`stb r11, 0xE(r30)` at 0x822AE86C) when all are loaded. Until then the game update
// sub_824107E8 runs CGame::LoadingUpdate (sub_826E35F0, the `bl` at 0x82410AE8; named by the RTTI
// of its functor `InitAudioFunctor@?BI@??LoadingUpdate@CGame@@QAAXMM@Z`, vtable 0x82067400 stored
// at 0x826E3810) instead of the world update, and the loading screen's state machine
// (sub_8258EB10, state 4) waits on the same test (0x8258ECD0) before it leaves.
constexpr uint32_t kSessionOffset = 4;
constexpr uint32_t kSessionLoadedOffset = 0xE;

int64_t QpcFrequency() {
  static const int64_t f = [] {
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    return int64_t(v.QuadPart);
  }();
  return f;
}

int64_t QpcNow() {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return int64_t(v.QuadPart);
}

double QpcMs(int64_t ticks) { return double(ticks) * 1000.0 / double(QpcFrequency()); }

uint64_t ThreadCycles() {
  ULONG64 cycles = 0;
  QueryThreadCycleTime(GetCurrentThread(), &cycles);
  return cycles;
}

// QueryThreadCycleTime counts TSC ticks: their rate from the TSC against QPC since the first probe.
// Started by the game thread, read by the render thread too.
struct TscClock {
  std::atomic<int64_t> qpc0{0};
  std::atomic<uint64_t> tsc0{0};
  void Start() {
    if (qpc0.load(std::memory_order_relaxed)) return;
    tsc0.store(__rdtsc(), std::memory_order_relaxed);
    qpc0.store(QpcNow(), std::memory_order_release);
  }
  double TicksPerMs() const {
    const int64_t q0 = qpc0.load(std::memory_order_acquire);
    if (!q0) return 0.0;
    const int64_t dq = QpcNow() - q0;
    if (dq <= 0) return 0.0;
    return double(__rdtsc() - tsc0.load(std::memory_order_relaxed)) / QpcMs(dq);
  }
};
TscClock g_tsc;

// The refresh rate of the display the game is on (fm4::settings::GameDisplayName, the window's),
// as the exact fraction Windows drives it at (119.88 and 120 differ by a frame every 8 s); asked
// again every 2 s (the window can move). Game thread.
double DisplayHz() {
  static double hz = 60.0;
  static int64_t asked = 0;
  const int64_t now = QpcNow();
  if (asked && now - asked < 2 * QpcFrequency()) return hz;
  asked = now;
#if !defined(_WIN32)
  // The Linux build: SDL's rate for the game's display (app\display_sdl.h; read on the UI thread, asked for again
  // here), e.g. 90 Hz on the Steam Deck OLED; 60 until it is known.
  fm4::display_sdl::RequestRefresh();
  const double found = fm4::display_sdl::Current().refresh_hz;
  if (found > 1.0 && std::abs(found - hz) > 0.001) {
    REXLOG_INFO("[loop] the display's refresh rate: {:.3f} Hz", found);
    hz = found;
  }
  return hz;
#else
  const std::wstring device = fm4::settings::GameDisplayName();
  UINT32 paths = 0, modes = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return hz;
  std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
  std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(),
                         nullptr) != ERROR_SUCCESS) {
    return hz;
  }
  double found = 0.0;
  for (UINT32 i = 0; i < paths; ++i) {
    const DISPLAYCONFIG_RATIONAL r = path[i].targetInfo.refreshRate;
    if (!r.Denominator) continue;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path[i].sourceInfo.adapterId;
    source.header.id = path[i].sourceInfo.id;
    const bool named = DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS;
    const double rate = double(r.Numerator) / double(r.Denominator);
    if (found == 0.0) found = rate;  // the first, unless the game's display is found
    if (named && device == source.viewGdiDeviceName) {
      found = rate;
      break;
    }
  }
  if (found > 1.0 && std::abs(found - hz) > 0.001) {
    REXLOG_INFO("[loop] the display's refresh rate: {:.3f} Hz", found);
    hz = found;
  }
  return hz;
#endif
}

// How the loop is paced now.
struct Pacing {
  enum Kind { kVblank, kTimer, kUnlimited, kDisplay } kind = kVblank;
  double hz = 0.0;  // kTimer's rate, kDisplay's (the display's refresh / n)
  // kDisplay: the display's vblank grid (QPC of a vblank, ticks between two), the refreshes a frame
  // and the start's offset after a vblank.
  double origin = 0.0, period = 0.0, offset = 0.0;
  uint32_t n = 0;
  int slip = 0;  // kDisplay: whole refreshes the start moves from now on (+ later; the present path's plan)
  // kDisplay: the rate the settings ask for (60, or FRAME RATE's), the one the frame period reports: the present
  // paths' cadence (refresh / frame rate) is then decided from it, not from the fitted grid's own noise (a grid
  // 0.8 % off, measured, flipped the cadence on and off every frame).
  double nominal_hz = 0.0;
};

// DEFAULT and 60: the display's refreshes instead of the guest vblank while VSYNC ON gives each
// frame a whole number N (1-4) of them (gpu\display_pacing.h, GetLoopCadence: 60 on a 59.94 / 60 / 119.98 /
// 120 / 180 / 240 Hz display, no VRR, no frame generation; Direct3D 12 and Vulkan). The guest vblank ticks
// at 60.000 Hz on the host's clock; a display at 119.982 Hz shows 59.991 frames a second at sync interval
// 2, and the frame the game gained on it every 111 s was lost (GitHub issue 50: one 33 ms frame every
// 90-140 s); a 59.94 Hz display lost one every 17 s at interval 1. Paced by the display,
// the loop makes the frames it shows; each iteration advances its measured time (FM4LoopDt), so the
// game's speed is unchanged, only its frames a second follow the display (59.991 there, 60.000 at an
// exact 120 Hz). The vblank stays while a session loads and while the game draws every
// other frame (DEFAULT's 30 fps screens).
Pacing DisplayPacing(bool loading) {
  if (loading && REXCVAR_GET(fm4_debug_loop_loading_vblank)) return {};
  if (fm4::gpu::GamePresentInterval() != 1) return {};
  fm4::display_pacing::LoopCadence c;
  if (!fm4::display_pacing::GetLoopCadence(&c) || c.n < 1 || c.period <= 0.0) return {};
  Pacing p;
  p.kind = Pacing::kDisplay;
  p.hz = double(QpcFrequency()) / (c.period * double(c.n));
  p.origin = c.origin;
  p.period = c.period;
  p.offset = c.offset;
  p.n = c.n;
  p.slip = c.slip;
  p.nominal_hz = 60.0;
  return p;
}

// FRAME RATE (or fm4_debug_loop_rate): 120 paces the loop at 120; UNLIMITED at the display's
// refresh with VSYNC ON (more frames would never be shown), else as fast as the render thread
// draws them (kUnlimited). DEFAULT and 60 keep the vblank, or follow the display's refreshes (above),
// and a session's load keeps the vblank (`loading`).
Pacing CurrentPacing(bool loading) {
  // The benchmark's measured replay (game\benchmark.cpp) is paced as
  // a race is, by the FRAME RATE and VSYNC (what they play at; until
  // then it ran as UNLIMITED with VSYNC OFF whatever they said),
  // above 60 too (below). The replay's time is the loop's measured
  // dt, so it plays at its own speed; the vblank stays at 60.
  const bool benchmark = fm4::benchmark::DrawsEveryFrame();
  const int32_t debug = REXCVAR_GET(fm4_debug_loop_rate);
  const int32_t rate = debug ? debug : REXCVAR_GET(fm4_frame_rate);
  if (rate == 0 || (rate > 0 && rate <= 60 && !debug)) return DisplayPacing(loading);
  // Loading a session (a race; its loading screen) stays on the vblank, as on the
  // Xbox 360. The screen's pictures each show for a minimum of wall-clock time (the
  // slide show's hook below), but the load's last part advances per game frame and
  // the screen leaves when it is done: at 120 the load took 13.7-15.3 s against
  // 16.6 s at 60, and the last picture, the track's, showed 1.1-1.2 s against 2.4
  // s. Held here, 16.6-16.8 s and 2.4 s at 120 and UNLIMITED (measured).
  if (loading && REXCVAR_GET(fm4_debug_loop_loading_vblank)) return {};
  // Only while every game frame is drawn (FRAME RATE above DEFAULT; races draw every frame
  // anyway). That also leaves the benchmark's replay at 30 while it pins it, and photo mode with
  // fm4_debug_photo_mode_30 (render_rate.cpp keeps it at 2). Photo mode (world mode 5) is paced as
  // a race.
  if (fm4::gpu::GamePresentInterval() != 1) return {};
  const int32_t mode = fm4::gpu::GameWorldMode();
  // Replays stay at 60: not checked above it. The
  // benchmark's replay excepted: it measures what a race at that FRAME RATE would get.
  if (mode == 4 && !REXCVAR_GET(fm4_debug_loop_rate_replays) && !benchmark) return {};
  // The front end (no world, mode -1) and races (every other mode: the pre-race scenes, driving).
  // Online races would stay at 60, but the recomp has none (Xbox LIVE is gone).
  // Test aid: the display's cadence above 60 too (FRAME RATE 120 on a 120 Hz display is 1 refresh a frame), to
  // see the one-refresh case on a 120 Hz screen.
  if (REXCVAR_GET(fm4_debug_display_pacing_above_60) && REXCVAR_GET(d3d12_present_vsync)) {
    Pacing d = DisplayPacing(loading);
    if (d.kind == Pacing::kDisplay && (rate <= 0 || std::abs(d.hz - double(rate)) < 0.01 * double(rate))) {
      d.nominal_hz = rate > 0 ? double(rate) : DisplayHz();
      return d;
    }
  }
  if (rate > 0) return {Pacing::kTimer, double(rate)};
  if (REXCVAR_GET(d3d12_present_vsync)) return {Pacing::kTimer, DisplayHz()};
  return {Pacing::kUnlimited, 0.0};
}

std::atomic<bool> g_above_vblank{false};
std::atomic<bool> g_display_paced{false};  // the loop is paced by the display's refreshes (kDisplay)
std::atomic<int> g_cap_fps{60};  // the loop's rate now: 60 the vblank, a timer's Hz, 0 unlimited
std::atomic<double> g_timer_hz{0.0};  // the pacing timer's exact rate while it paces the loop, else 0
std::atomic<uint32_t> g_loop_object{0};      // the main loop's object (r31; dt at +0x198)
std::atomic<uint32_t> g_game_thread{0};      // its thread id
std::atomic<uint64_t> g_loop_iterations{0};  // iterations so far

// The fixed per-frame steps (hooks.toml, "Fixed per-frame steps"): calls, and calls from the game
// thread, by site.
struct StepSite {
  uint32_t address;
  const char* what;
  std::atomic<uint64_t> calls{0}, game_thread{0};
  uint64_t window_calls = 0;  // at the report window's start
};
StepSite g_steps[] = {
    {0x822A48DC, "sub_822A47B0 (main loop, [0x82DC3824])"},
    {0x823BC430, "sub_823BC3D8 -> sub_824DB470"},
    {0x824BDCE0, "CUI4AnimatedCamera::Update (menu slide show)"},
    {0x828E238C, "sub_828E2218 -> vtable +0x50"},
    {0x828F1074, "sub_828F0F88 -> sub_828F0958"},
    {0x8294E998, "sub_8294E990 -> sub_828EC9B0"},
    {0x824BE624, "CUI4CarTargetCamera::Update (car view turntable, 0.1 degree a frame)"},
    {0x824BE0C8, "CUI4CarTargetCamera input (car view stick, 0.025 rad a frame; 5 loads)"},
};

// ---- The main loop's state (its thread only) ----
int64_t g_next = 0;           // QPC: when the next paced iteration starts
double g_margin_ms = 0.6;     // woken this early by the timer, the rest spun (adapted)
HANDLE g_timer = nullptr;
bool g_paced = false;         // this iteration was paced by FM4ever
int64_t g_work_start = 0;     // QPC at the iteration's work start (0 none)
uint64_t g_work_cycles = 0;   // the thread's cycles then
int64_t g_iteration_end = 0;  // QPC at the last iteration's end
int64_t g_last_tick = 0;      // QPC at the last dt measurement
int g_pacing_key = -2;        // for the log: changes of pacing (0 vblank, -1 unlimited, Hz x 100,
                              // -10 - n the display's refreshes)
// kDisplay: the display's vblank (its index on the grid) the next iteration starts after, and whether
// it is set.
int64_t g_display_j = 0;
bool g_display_anchored = false;
bool g_loading = false;       // the session is loading (kSessionLoadedOffset)
std::atomic<bool> g_loading_shared{false};  // g_loading for other threads (SessionLoading)
// QPC when the session's load started (0 none); the loading screen's pages log against it. Read by
// the slide show's hook (game thread too).
std::atomic<int64_t> g_load_start{0};
// The loading screen's hold of the "loaded" hand-over (the hooks of sub_822AE7E0, sub_8258EEA0,
// sub_82545E68 below): the screen seen last in its update and when, its current page and when that
// page came up (QPC), and the hold (QPC at its start, 0 none; its total for the log).
std::atomic<uint32_t> g_screen{0};
std::atomic<int64_t> g_screen_seen{0};
std::atomic<uint32_t> g_page_screen{0};
std::atomic<int64_t> g_page_start{0};
std::atomic<int64_t> g_hold_start{0};
std::atomic<int64_t> g_held_ticks{0};
// The hold's wait for the graphics pipelines: the native renderer's swap when the hold
// began, and when (QPC) the page had had its time and only the pipelines held it (0 not yet).
std::atomic<uint32_t> g_hold_swap{0};
std::atomic<int64_t> g_pipeline_hold_start{0};
// The render thread's backpressure (WaitForRenderThread): until when (QPC) it is left out after a
// wait timed out - UNLIMITED then falls back to the display's rate, a timer cap to its timer alone.
int64_t g_render_wait_off_until = 0;
// The render thread's deferred queue (rt+0x9A8): its FIFO of submitted frames is
// the list at +0x1C, whose count at +0x20 is what AcquireFrame (sub_822C0370)
// tests and copies to +0x80 when it pops one - +0x80 is only that copy, stale
// while the game thread pushes (measured: a wait on it held nothing back).
constexpr uint32_t kQueueDepthOffset = 0x20;
std::atomic<uint32_t> g_rt_queue{0};
// The queue's frame counter (+0x78: the index the frame being recorded gets, frame +8), read at the
// start of an iteration's work: the game step that iteration simulates - the frame's identity for
// the latency markers (gpu\streamline.h; checked against the steps the render thread
// executes, RenderExecuteBegin).
constexpr uint32_t kQueueFrameCounterOffset = 0x78;
uint32_t g_sim_step = 0;  // the game thread's
constexpr size_t kSimSteps = 32;
std::atomic<uint32_t> g_sim_steps[kSimSteps];  // the last steps simulated
std::atomic<uint32_t> g_sim_step_next{0};

uint32_t QueueFrameCounter() {
  const uint32_t queue = g_rt_queue.load(std::memory_order_relaxed);
  if (!queue) return 0;
  uint32_t v;
  std::memcpy(&v, rex::system::kernel_state()->memory()->virtual_membase() + queue +
                      kQueueFrameCounterOffset,
              4);
  return __builtin_bswap32(v);
}

// The report window.
struct Window {
  int64_t start = 0;
  uint32_t iterations = 0, paced = 0;
  std::vector<float> work_ms, cpu_ms, dt_ms;
  double wait_ms = 0.0, game_time_s = 0.0;
  int32_t mode = -2;
  bool mixed = false;
  double target = 0.0;
  // The render thread's counters at the window's start.
  uint64_t rt_drawn = 0, rt_skipped = 0, rt_cycles = 0;
};
Window g_window;

// ---- The render thread's counters (its thread writes; the report reads) ----
std::atomic<uint64_t> g_rt_drawn{0}, g_rt_skipped{0}, g_rt_cycles{0};  // cycles: its total so far
std::atomic<int64_t> g_rt_last_drawn{0};  // QPC at its last drawn frame's end
std::mutex g_rt_mutex;
std::vector<float> g_rt_exec_ms, g_rt_exec_cpu_ms;  // per drawn frame, this window
thread_local int64_t t_exec_start = 0;
thread_local uint64_t t_exec_cycles = 0;
thread_local bool t_in_execute = false;  // inside the render thread's frame execution
thread_local uint32_t t_exec_step = 0;   // the game step of the frame it executes (0 none)

// Signalled at each drawn frame (UNLIMITED's backpressure). Auto-reset.
HANDLE DrawnEvent() {
  static const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return event;
}

void WaitUntil(int64_t deadline) {
  const int64_t now = QpcNow();
  const double remaining = QpcMs(deadline - now);
  if (remaining > g_margin_ms + 0.2) {
    if (!g_timer) {
      g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS);
    }
    LARGE_INTEGER due;
    due.QuadPart = -int64_t((remaining - g_margin_ms) * 1e4);  // 100 ns units, relative
    if (g_timer && SetWaitableTimerEx(g_timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
      WaitForSingleObject(g_timer, 100);
    } else {
      Sleep(DWORD(std::max(0.0, remaining - 1.5)));
    }
    // How late the timer woke the loop: the margin follows its lateness (0.3 - 2 ms).
    const double late = QpcMs(QpcNow() - (deadline - int64_t(g_margin_ms * double(QpcFrequency()) / 1000.0)));
    g_margin_ms = std::clamp(g_margin_ms + 0.05 * (late + 0.25 - g_margin_ms), 0.3, 2.0);
  }
  while (QpcNow() < deadline) _mm_pause();
}

// The render thread's backpressure: the next game frame starts once the render thread has taken
// everything from its queue (the FIFO's count 0; a game frame queues two entries - 240 executions a
// second for 120 iterations - so "at most 1" still let the loop run two iterations a drawn frame).
// Without it the render thread, when behind, draws only the newest step and skips the rest (depth >
// 1 at present interval 1). When it takes
// nothing for `timeout` (QPC ticks; the title screen, loading pages: frames that are not the render
// thread's) the wait is left out for a second. Returns whether the render thread was still behind
// (the queue not empty at the first look).
bool WaitForRenderThread(int64_t now, int64_t timeout) {
  const uint32_t queue = g_rt_queue.load(std::memory_order_relaxed);
  if (!queue) return false;
  const uint8_t* base = rex::system::kernel_state()->memory()->virtual_membase();
  const int64_t deadline = now + timeout;
  bool behind = false;
  for (;;) {
    uint32_t depth;
    std::memcpy(&depth, base + queue + kQueueDepthOffset, 4);
    if (__builtin_bswap32(depth) == 0) break;
    behind = true;
    const int64_t left = deadline - QpcNow();
    if (left <= 0) {
      g_render_wait_off_until = QpcNow() + QpcFrequency();
      break;
    }
    WaitForSingleObject(DrawnEvent(), DWORD(std::max<int64_t>(1, left * 1000 / QpcFrequency())));
  }
  return behind;
}

float Percentile(std::vector<float> v, double p) {
  if (v.empty()) return 0.0f;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))];
}

float Average(const std::vector<float>& v) {
  if (v.empty()) return 0.0f;
  double s = 0.0;
  for (float x : v) s += x;
  return float(s / double(v.size()));
}

std::string Stats(const std::vector<float>& v) {
  if (v.empty()) return "-";
  return fmt::format("avg {:.2f} p50 {:.2f} p95 {:.2f} max {:.2f}", Average(v), Percentile(v, 0.5),
                     Percentile(v, 0.95), *std::max_element(v.begin(), v.end()));
}

void ResetWindow(int64_t now) {
  g_window = Window{};
  g_window.start = now;
  g_window.rt_drawn = g_rt_drawn.load(std::memory_order_relaxed);
  g_window.rt_skipped = g_rt_skipped.load(std::memory_order_relaxed);
  g_window.rt_cycles = g_rt_cycles.load(std::memory_order_relaxed);
  std::lock_guard lock(g_rt_mutex);
  g_rt_exec_ms.clear();
  g_rt_exec_cpu_ms.clear();
}

void Report(int64_t now) {
  const int32_t seconds = REXCVAR_GET(fm4_debug_loop_cost_seconds);
  if (seconds <= 0) return;
  if (!g_window.start) {
    ResetWindow(now);
    return;
  }
  const double wall_s = QpcMs(now - g_window.start) / 1000.0;
  if (wall_s < double(seconds)) return;
  const double tpm = g_tsc.TicksPerMs();
  const uint64_t drawn = g_rt_drawn.load(std::memory_order_relaxed) - g_window.rt_drawn;
  const uint64_t skipped = g_rt_skipped.load(std::memory_order_relaxed) - g_window.rt_skipped;
  const double rt_cpu_ms =
      tpm > 0 ? double(g_rt_cycles.load(std::memory_order_relaxed) - g_window.rt_cycles) / tpm : 0.0;
  std::vector<float> exec_ms, exec_cpu_ms;
  {
    std::lock_guard lock(g_rt_mutex);
    exec_ms.swap(g_rt_exec_ms);
    exec_cpu_ms.swap(g_rt_exec_cpu_ms);
  }
  const char* scene = g_window.mixed            ? "mixed scenes"
                      : g_window.mode == -1     ? "front end (no world)"
                      : g_window.mode == 2      ? "race (world mode 2)"
                      : g_window.mode == 4      ? "replay (world mode 4)"
                      : g_window.mode == 5      ? "photo mode (world mode 5)"
                                                : "world";
  REXLOG_INFO("[loop] {:.1f} s, {} (mode {}): {:.1f} game frames/s, {} of them paced by us{}; "
              "game time / wall time {:.4f}",
              wall_s, scene, g_window.mode, double(g_window.iterations) / wall_s, g_window.paced,
              g_window.target > 0 ? fmt::format(" at {:.2f} Hz", g_window.target) : std::string(),
              g_window.game_time_s / wall_s);
  REXLOG_INFO("[loop]   game thread work (wall ms) {}; its CPU (ms) {}; waiting between "
              "iterations {:.2f} ms a frame; dt (ms) {}",
              Stats(g_window.work_ms), Stats(g_window.cpu_ms),
              g_window.iterations ? g_window.wait_ms / g_window.iterations : 0.0,
              Stats(g_window.dt_ms));
  REXLOG_INFO("[loop]   render thread: {:.1f} drawn + {:.1f} skipped frames/s, CPU {:.1f} ms/s "
              "({:.2f} ms a drawn frame); a drawn frame's execution (wall ms) {}, its CPU (ms) {}",
              double(drawn) / wall_s, double(skipped) / wall_s, rt_cpu_ms / wall_s,
              drawn ? rt_cpu_ms / double(drawn) : 0.0, Stats(exec_ms), Stats(exec_cpu_ms));
  std::string steps;
  for (StepSite& s : g_steps) {
    const uint64_t calls = s.calls.load(std::memory_order_relaxed);
    if (calls != s.window_calls) {
      steps += fmt::format("{}{:08X} {:.1f}/s", steps.empty() ? "" : ", ", s.address,
                           double(calls - s.window_calls) / wall_s);
    }
    s.window_calls = calls;
  }
  if (!steps.empty()) REXLOG_INFO("[loop]   fixed per-frame steps: {}", steps);
  ResetWindow(now);
}

}  // namespace

// 0x822F7654 (after `lbz r11, 0xAF8(r28)`): the end of an iteration's work - the next one starts
// with the vblank wait. r11 = `unlockframerate`; set to 1, the wait is skipped (as the option does,
// 0x822F765C) and FM4ever paces the loop instead. r31 = the loop object (dt of the last iteration at
// +0x198).
void FM4LoopPace(PPCRegister& r11, PPCRegister& r31) {
  // The iteration's simulation ends here (its frame is submitted).
  if (g_sim_step) fm4::low_latency::SimulationEnd(g_sim_step);
  const int64_t now = QpcNow();
  const uint64_t cycles = ThreadCycles();
  g_tsc.Start();
  g_loop_object.store(r31.u32, std::memory_order_relaxed);
  g_game_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  g_loop_iterations.fetch_add(1, std::memory_order_relaxed);
  // The iteration that ends here.
  if (g_work_start) {
    const double tpm = g_tsc.TicksPerMs();
    fm4::game::probe::GameIteration(g_iteration_end, g_work_start, now,
                                    tpm > 0 ? double(cycles - g_work_cycles) / tpm : 0.0);
    // The [stutter] line's game thread figures, every build.
    fm4::stutter::NoteGameIteration(g_iteration_end ? QpcMs(now - g_iteration_end) : 0.0,
                                    QpcMs(now - g_work_start),
                                    tpm > 0 ? double(cycles - g_work_cycles) / tpm : 0.0);
    // The per-frame samples only feed the [loop] report (Report): kept only while it is on, as
    // nothing else ever empties them.
    const bool reporting = REXCVAR_GET(fm4_debug_loop_cost_seconds) > 0;
    if (reporting) {
      g_window.work_ms.push_back(float(QpcMs(now - g_work_start)));
      if (tpm > 0) g_window.cpu_ms.push_back(float(double(cycles - g_work_cycles) / tpm));
    }
    if (const int32_t slow = REXCVAR_GET(fm4_debug_loop_slow_ms);
        slow > 0 && g_iteration_end && QpcMs(now - g_iteration_end) > slow) {
      REXLOG_INFO("[loop-slow] game loop iteration {:.1f} ms: waited {:.1f} ms, worked {:.1f} ms "
                  "(CPU {:.1f} ms), world mode {}",
                  QpcMs(now - g_iteration_end), QpcMs(g_work_start - g_iteration_end),
                  QpcMs(now - g_work_start),
                  tpm > 0 ? double(cycles - g_work_cycles) / tpm : 0.0, fm4::gpu::GameWorldMode());
    }
    ++g_window.iterations;
    if (g_paced) ++g_window.paced;
    uint8_t* base = rex::system::kernel_state()->memory()->virtual_membase();
    uint32_t bits;
    std::memcpy(&bits, base + r31.u32 + kLoopDtOffset, 4);
    bits = __builtin_bswap32(bits);
    float dt;
    std::memcpy(&dt, &bits, 4);
    if (reporting) g_window.dt_ms.push_back(dt * 1000.0f);
    g_window.game_time_s += dt;
    const int32_t mode = fm4::gpu::GameWorldMode();
    if (g_window.mode == -2) {
      g_window.mode = mode;
    } else if (mode != g_window.mode) {
      g_window.mixed = true;
      g_window.mode = mode;
    }
  }
  g_iteration_end = now;
  Report(now);
  g_work_start = 0;

  // The session's load: from its first iteration not loaded to the one that finds it loaded.
  {
    const uint8_t* base = rex::system::kernel_state()->memory()->virtual_membase();
    uint32_t session;
    std::memcpy(&session, base + r31.u32 + kSessionOffset, 4);
    session = __builtin_bswap32(session);
    const bool loading = session && base[session + kSessionLoadedOffset] == 0;
    if (loading != g_loading) {
      g_loading = loading;
      g_loading_shared.store(loading, std::memory_order_relaxed);
      if (loading) {
        g_load_start.store(now, std::memory_order_relaxed);
        if (g_hold_start.exchange(0, std::memory_order_relaxed)) {  // one left by a load given up
          fm4::gpu::HoldForPipelines(false);
        }

        g_pipeline_hold_start.store(0, std::memory_order_relaxed);
        g_held_ticks.store(0, std::memory_order_relaxed);
        REXLOG_INFO("[loop] a session is loading (its loading screen; session {:08X})", session);
      } else {
        const int64_t held = g_held_ticks.exchange(0, std::memory_order_relaxed);
        REXLOG_INFO("[loop] the session loaded in {:.2f} s{}",
                    QpcMs(now - g_load_start.load(std::memory_order_relaxed)) / 1000.0,
                    held ? fmt::format(" (handed over {:.2f} s after its parts had loaded, for "
                                       "the loading screen's last page and the graphics pipelines)",
                                       QpcMs(held) / 1000.0)
                         : std::string());
      }
    }
  }

  Pacing pacing = CurrentPacing(g_loading);
  // While the frames are not the render thread's (the title screen, loading screens: the
  // backpressure below timed out): UNLIMITED at the display's rate for a second, a timer cap on its
  // timer alone.
  const bool render_wait = now >= g_render_wait_off_until;
  if (pacing.kind == Pacing::kUnlimited && !render_wait) {
    pacing = {Pacing::kTimer, DisplayHz()};
  }
  g_paced = pacing.kind != Pacing::kVblank;
  const bool display = pacing.kind == Pacing::kDisplay;
  g_cap_fps.store(pacing.kind == Pacing::kUnlimited                ? 0
                  : pacing.kind == Pacing::kTimer || display ? int(std::lround(pacing.hz))
                                                                   : 60,
                  std::memory_order_relaxed);
  g_timer_hz.store(pacing.kind == Pacing::kTimer ? pacing.hz : display ? pacing.nominal_hz : 0.0,
                   std::memory_order_relaxed);
  g_above_vblank.store(pacing.kind == Pacing::kUnlimited || pacing.hz > 61.0,
                       std::memory_order_relaxed);
  g_display_paced.store(display, std::memory_order_relaxed);
  const int key = pacing.kind == Pacing::kVblank      ? 0
                  : pacing.kind == Pacing::kUnlimited ? -1
                  : display                           ? -10 - int(pacing.n)
                                                      : int(pacing.hz * 100.0);
  if (key != g_pacing_key) {
    g_pacing_key = key;
    REXLOG_INFO("[loop] the game loop is now paced {} (world mode {}{})",
                pacing.kind == Pacing::kVblank ? std::string("by the vblank (the Xbox 360's 60)")
                : pacing.kind == Pacing::kUnlimited
                    ? std::string("by the render thread (unlimited)")
                : display ? fmt::format("by the display, every {} refreshes ({:.3f} Hz; each frame advances its "
                                        "measured time)",
                                        pacing.n, pacing.hz)
                          : fmt::format("by our timer at {:.2f} Hz", pacing.hz),
                fm4::gpu::GameWorldMode(), g_loading ? ", loading" : "");
    g_next = 0;
    g_display_anchored = false;
  }
  if (!g_paced) return;
  if (display) {
    // The display's refreshes (DisplayPacing): each iteration starts `offset` after every
    // n-th vblank of the display's grid (gpu\framegen.cpp's VblankClock), the render thread's
    // backpressure first as with a timer cap. A start late by less than half a frame keeps the schedule
    // (the next starts that much early); later than that, or the grid renumbered (a display change), it
    // starts again at the next vblank: two frames close together would only make the older give way at
    // the present. Where in a refresh the presents land is steered by the present path (`offset`).
    g_window.target = pacing.hz;
    const bool behind =
        render_wait && REXCVAR_GET(fm4_frame_cap_backpressure) &&
        now - g_rt_last_drawn.load(std::memory_order_relaxed) < QpcFrequency() / 4 &&
        WaitForRenderThread(now, QpcFrequency() / 10);  // 100 ms
    const int64_t start = behind ? QpcNow() : now;
    const double frame = pacing.period * double(pacing.n);
    auto at = [&](int64_t j) { return pacing.origin + double(j) * pacing.period + pacing.offset; };
    // The present path's steering slipped the starts by whole refreshes (the frames a refresh or more off the plan's
    // target two frames in a row: a start, a late frame that moved the plan; gpu\display_pacing_plan.h PhaseSteer).
    if (g_display_anchored) g_display_j += pacing.slip;
    if (g_display_anchored) {
      const double due = at(g_display_j);
      if (double(start) - due > 0.5 * frame || due - double(start) > frame + pacing.period) {
        g_display_anchored = false;
      }
    }
    if (!g_display_anchored) {
      g_display_j = int64_t(std::ceil((double(start) - pacing.origin - pacing.offset) / pacing.period));
      g_display_anchored = true;
    }
    const int64_t due = int64_t(at(g_display_j));
    if (due > start) WaitUntil(due);
    g_display_j += int64_t(pacing.n);
    r11.u64 = 1;  // as `unlockframerate`: no guest vblank wait
    return;
  }
  if (pacing.kind == Pacing::kUnlimited) {
    // No limiter: the render thread's backpressure alone. Unpaced, the loop ran 500-660 iterations
    // a second for 100-180 drawn (measured): the render thread skips the frames it is
    // behind on.
    g_window.target = -1.0;
    WaitForRenderThread(now, QpcFrequency() / 40);  // 25 ms
    r11.u64 = 1;
    return;
  }
  g_window.target = pacing.hz;
  // A timer cap waits for the render thread too: when the PC holds the cap the queue is
  // empty before the deadline and nothing changes; when it falls behind, the loop slows to the frames
  // shown instead of running at the cap and having the render thread skip steps (the player's
  // homespace at 92 fps on 120: frames of one, two and three steps, a moving camera juddering).
  // Each step then advances its measured time (FM4LoopDt): the game's speed does not change. Only
  // while the render thread draws the loop's frames (one drawn in the last 250 ms; the title
  // screen's are its own), and with a longer timeout than UNLIMITED's, which has no timer to fall
  // back on between: a heavy scene's frames take more than 25 ms (measured 33 ms at 28 fps).
  const bool behind =
      render_wait && REXCVAR_GET(fm4_frame_cap_backpressure) &&
      now - g_rt_last_drawn.load(std::memory_order_relaxed) < QpcFrequency() / 4 &&
      WaitForRenderThread(now, QpcFrequency() / 10);  // 100 ms
  // The timer's schedule is kept: a frame the render thread took late is made up by the next one
  // starting early (at once if it took that one too), so a PC at the edge of the cap still averages
  // it (starting again from each late frame instead measured 119.0 against 119.5 fps in the
  // benchmark replay at the edge of 120; kept, 119.7). Measured with the player's
  // settings: at 120 one step in every shown frame (0.4 % of frames two before), the
  // same fps and lows; at ~105 fps (Vulkan) 14 % of frames held two steps before, none after.
  const int64_t start = behind ? QpcNow() : now;
  const int64_t period = int64_t(double(QpcFrequency()) / pacing.hz);
  if (!g_next || start - g_next > period) {
    g_next = start;  // first, or more than a frame late: start again from now
  } else {
    WaitUntil(g_next);
  }
  g_next += period;
  r11.u64 = 1;  // as `unlockframerate`: no vblank wait
}

// 0x822F76C4 (before `addi r3, r1, 0x1A0`): after the wait (or past it), the iteration's work
// starts.
void FM4LoopWorkStart() {
  // The latency markers (gpu\low_latency.h): the game step this iteration simulates; LOW
  // LATENCY's sleep first while it is on - after the vblank wait or the pacing timer, so the loop's rate
  // stays, only where in the frame its work starts may move.
  g_sim_step = QueueFrameCounter();
  if (g_sim_step) {
    g_sim_steps[g_sim_step_next.fetch_add(1, std::memory_order_relaxed) % kSimSteps].store(
        g_sim_step, std::memory_order_relaxed);
  }
  if (g_sim_step) fm4::low_latency::SimulationStart(g_sim_step);
  const int64_t now = QpcNow();
  if (g_iteration_end) g_window.wait_ms += QpcMs(now - g_iteration_end);
  g_work_start = now;
  g_work_cycles = ThreadCycles();
  fm4::stutter::GameWorkStarted();
}

// 0x822F7764 (after `fmuls f31, f0, f26`): f31 = the measured ms * 0.001, r30 those ms. While FM4ever
// paces the loop it gets the time since the last iteration's measurement from QPC instead: whole
// milliseconds would make 8.33 ms frames 8 or 9 (8 % jitter). Not when the game's own reading
// differs by more than 4 ms (its > 4 s clamp to 16 ms, 0x822F7744). The snap of a 16-17 ms frame
// to 1/59.94 that follows keeps working (its error is carried from this value).
//
// Even steps (fm4_frame_dt_even): a frame is shown an even interval after the last
// (the presents are paced, renderer\live\shadow_renderer.cpp PaceSwap), but the time it advanced
// was what its loop iteration happened to measure: at 60 the vblank's wake-up jitter read in whole
// ms - the snap to 1/59.94 takes the 16s and 17s, the 15s and 18s went through as they were, and
// the snap's error, the vblank being 60.000 Hz here, was folded back as a 1 ms step about once a
// second; uncapped ±2 ms of varying work. So a camera pan stepped unevenly across evenly shown
// frames: the distant mountains' judder. Now every iteration advances the loop's average interval,
// the difference to the measured time carried and a tenth of it given back a frame (at most a
// tenth of one): game time follows wall time (within a few ms; the game's speed does not
// change), and a hitch (over twice the average) is taken at once, as before. The snap is left
// out (r30 = 0: the game then takes dt as it is, its error cleared), at 60 on the vblank too.
// While the frames are uneven (uncapped) the steps still follow their average, not each one.
void FM4LoopDt(PPCRegister& f31, PPCRegister& r30) {
  const int64_t now = QpcNow();
  const int64_t last = g_last_tick;
  g_last_tick = now;
  // GAMEPLAY > TIRE GRIP MORE's AI cap into the game's settings object (nothing with it ORIGINAL).
  fm4::gameplay_rules::OnGameLoop(rex::system::kernel_state()->memory()->virtual_membase());
  // HUD > POWER UNITS into the game's unit table (nothing with it DEFAULT).
  fm4::power_units::OnGameLoop(rex::system::kernel_state()->memory()->virtual_membase());
#if FM4EVER_DEV_TOOLS
  // Test aids: the cars as the last iteration left them, and a fixed step.
  fm4::state_dump::OnIteration(rex::system::kernel_state()->memory()->virtual_membase());
  if (const int32_t fixed_us = REXCVAR_GET(fm4_debug_fixed_dt_us); fixed_us > 0) {
    // fm4_debug_freeze_replay_step: game frames counted from the replay's start.
    static uint32_t replay_steps = 0;
    replay_steps = fm4::benchmark::DrawsEveryFrame() ? replay_steps + 1 : 0;
    const int32_t freeze = REXCVAR_GET(fm4_debug_freeze_replay_step);
    if (freeze > 0 && replay_steps > uint32_t(freeze)) {
      f31.f64 = double(float(1e-6));
      r30.u64 = 0;
      return;
    }
    f31.f64 = double(float(double(fixed_us) * 1e-6));
    r30.u64 = 0;  // not 16 or 17: no snap
    return;
  }
#endif
  // FM4_DEBUG_LOOP_DT_CSV=<file> (test aid): every iteration's time (QPC, ms) and the dt
  // it hands on (before the game's snap, which even steps leave out), against the shown frames
  // (FM4_DEBUG_CAMERA_CSV).
  static std::FILE* csv = [] {
    const char* path = FM4_DEV_GETENV("FM4_DEBUG_LOOP_DT_CSV");
    std::FILE* f = path ? std::fopen(path, "w") : nullptr;
    if (f) std::fprintf(f, "time_ms,dt_ms,game_ms,paced,snap\n");
    return f;
  }();
  auto log = [&] {
    if (csv) {
      std::fprintf(csv, "%.4f,%.4f,%.4f,%d,%d\n", QpcMs(now), f31.f64 * 1000.0,
                   last ? QpcMs(now - last) : 0.0, int(g_paced),
                   int(r30.u32 == 16 || r30.u32 == 17));
    }
  };
  static double average_ms = 0.0, carry_ms = 0.0;
  const bool even = REXCVAR_GET(fm4_frame_dt_even);
  if (!last || (!g_paced && !even)) {
    log();
    return;
  }
  const double measured_ms = QpcMs(now - last);
  if (std::abs(measured_ms * 0.001 - f31.f64) > 0.004) {
    // The game's own value (a load's clamp, a long pause): as it is; the averages start again.
    average_ms = carry_ms = 0.0;
    log();
    return;
  }
  if (!even) {
    f31.f64 = double(float(measured_ms * 0.001));
    log();
    return;
  }
  if (average_ms <= 0.0) average_ms = measured_ms;
  average_ms += (measured_ms - average_ms) * 0.02;
  carry_ms += measured_ms;
  double step_ms;
  if (measured_ms > 2.0 * average_ms || std::abs(carry_ms - average_ms) > 2.0 * average_ms) {
    step_ms = carry_ms;  // a hitch: all of it now
  } else {
    // A tenth of what is owed, at most a tenth of a frame.
    const double owed = carry_ms - average_ms;
    step_ms = average_ms + std::clamp(owed * 0.1, -0.1 * average_ms, 0.1 * average_ms);
  }
  // As the game keeps it (a float); what it loses there is carried too.
  const float step = float(step_ms * 0.001);
  carry_ms -= double(step) * 1000.0;
  f31.f64 = double(step);
  r30.u64 = 0;  // not 16 or 17: no snap
  log();
}
// 0x823849A4 (after `lwz r5, 0xB4C(r31)` in the render thread's Present, sub_82384940):
// r5 = the present interval it hands to D3D (render state 0x178). At 1 the swap waits for
// the next vblank: measured in Autovista with the loop at 120, the render thread drew 60
// frames a second and skipped the rest, spinning in D3D's wait for the GPU (sub_822B06B8
// under the swap sub_8237F598) while the command processor waited (WAIT_REG_MEM, info
// 0x13) on guest memory at physical 0x1FCA4004 that the vblank side writes. Above 60 the
// frames go out at once instead (D3DPRESENT_INTERVAL_IMMEDIATE, 0x80000000); the pacing
// is the game loop's (FM4LoopPace). Only the game loop's frames (presented from the
// render thread's frame execution, sub_822E50F8), at most one a game frame: the frames
// the render thread presents on its own (the title screen's; 350 swaps a second unpaced,
// ~130 with one a loop iteration) keep waiting for the vblank, as on the Xbox 360.
//
// A game frame is the one being executed - the game step its queue entry carries (frame_timing.cpp:
// *(queue+0x38)+8), which advances once a loop iteration. Earlier the rule counted the loop's
// iterations, which advance at an iteration's end (FM4LoopPace), after the iteration has queued its
// frame: when the render thread presented that frame before the game thread had finished the
// iteration, the frame kept interval 1 and its swap waited for the next vblank (up to 16.7 ms). In the
// benchmark replay at 4K, unlimited: 104 of 8,598 frames (1.2 %), all 36 frames with such a stall over
// 14 ms - the 0.1 % low.
void FM4PresentInterval(PPCRegister& r5) {
  constexpr uint32_t kPresentImmediate = 0x80000000u;
  static uint32_t last_step = 0;  // the render thread's
  // Paced by the display's refreshes too: a swap waiting for the guest vblank's 60.000 Hz would
  // drift against the display's and wait a whole frame once each beat.
  const bool own_pacing =
      g_above_vblank.load(std::memory_order_relaxed) || g_display_paced.load(std::memory_order_relaxed);
  if (r5.u32 != 1 || !t_in_execute || !own_pacing || !REXCVAR_GET(fm4_debug_loop_rate_immediate)) {
    if (t_in_execute) fm4::game::probe::Present(r5.u32, false);
    return;
  }
  bool fresh = t_exec_step && t_exec_step != last_step;
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_present_per_iteration)) {
    // The rule earlier, for A/B measurements.
    static uint64_t last_iteration = 0;
    const uint64_t iteration = g_loop_iterations.load(std::memory_order_relaxed);
    fresh = iteration != last_iteration;
    last_iteration = iteration;
  }
#endif
  if (!fresh) {
    fm4::game::probe::Present(r5.u32, true);
    return;
  }
  last_step = t_exec_step;
  r5.u64 = kPresentImmediate;
  fm4::game::probe::Present(r5.u32, false);
}

namespace {

// A fixed step's hook: counted; above the vblank (and with the debug switch on) the step becomes
// this game frame's dt (the loop object's +0x198, set at 0x822F77E8 before the updates run) times
// 59.94/60, which is what 1/60 a frame comes to at the Xbox 360's 59.94 frames a second. A step
// that is not 1/60 (`per_frame`, what the game adds each frame) is scaled the same way.
void FixedStep(size_t site, PPCRegister& f, double per_frame = 1.0 / 60.0) {
  StepSite& s = g_steps[site];
  s.calls.fetch_add(1, std::memory_order_relaxed);
  const bool game_thread = GetCurrentThreadId() == g_game_thread.load(std::memory_order_relaxed);
  if (game_thread) s.game_thread.fetch_add(1, std::memory_order_relaxed);
  if (!g_above_vblank.load(std::memory_order_relaxed) || !REXCVAR_GET(fm4_debug_loop_fixed_steps)) {
    return;
  }
  const uint32_t loop = g_loop_object.load(std::memory_order_relaxed);
  if (!loop) return;
  uint32_t bits;
  std::memcpy(&bits, rex::system::kernel_state()->memory()->virtual_membase() + loop + kLoopDtOffset,
              4);
  bits = __builtin_bswap32(bits);
  float dt;
  std::memcpy(&dt, &bits, 4);
  if (!(dt > 0.0f && dt < 0.25f)) return;
  f.f64 = double(float(double(dt) * (59.94 / 60.0) * (per_frame * 60.0)));
}

}  // namespace

// The replay recorder: a car's history sampler sub_823C08D0(r3 = the recorder, r4 = the
// frame's time in ms), called per car every game frame from sub_82374690 (0x82374708;
// through sub_8235AC18 from the world update) and from sub_823D0458 (0x823D04D0). It
// stores the time (`stw r20, 0x60(r31)`), smooths the samples with fixed per-call
// weights (0.7692 at 0x8200A564) and makes every Nth call a keyframe by a counter
// (this+0x24 modulo this+0x28): a game frame count, not time. Above 60 it runs on a 60 a
// second schedule of the given time (each recorder's next run due 1/60 s after the last
// one's due time, within half a ms) - as on the Xbox 360 - so the replay holds the same
// samples at any frame rate. A time going back (a restart, rewind) records at once.
REX_EXTERN(__imp__sub_823C08D0);
REX_HOOK_RAW(sub_823C08D0) {
  if (g_above_vblank.load(std::memory_order_relaxed) &&
      !REXCVAR_GET(fm4_debug_loop_record_every_frame)) {
    constexpr double kStep = 1000.0 / 60.0;
    static std::mutex mutex;
    static std::unordered_map<uint32_t, double> due;  // recorder -> when it runs next (ms)
    std::lock_guard lock(mutex);
    const double time = double(ctx.r4.u32);
    auto [it, fresh] = due.try_emplace(ctx.r3.u32, time);
    if (!fresh && time >= it->second - kStep && time + 0.5 < it->second) return;  // not yet
    // Runs: the next is due a step later (from now if it fell behind or the time went back).
    it->second = time >= it->second - kStep && time < it->second + kStep ? it->second + kStep
                                                                          : time + kStep;
  }
  __imp__sub_823C08D0(ctx, base);
}

// The loading screen's slide show (ForzaUI::CLoadingDynamic, vtable 0x8202E9C4, and the screens
// built on it: CLoadingFreeplay 0x8202EE34, CLoadingCareer, ...). Its update (slot 2,
// sub_8258EEA0) runs the screen's state machine (sub_8258EB10), then, while pages are left
// (+0x1A0), moves to the next (sub_82545E68: PAGE_%d_HIDE, PAGE_%d_SHOW with the index +0x19C
// counted up, the page's start +0x194, one fewer left) once the kernel's ms tick (sub_8234B888:
// KeTimeStampBundle's TickCount) is more than +0x198 ms past the page's start. +0x198 is the
// scene's FLOAT_MIN_SECONDS_PER_SLIDE x 1000 (sub_825955E0, 0x82595724-0x82595758). So each
// page shows a minimum of wall-clock time whatever the frame rate; the screen leaves when the
// session has loaded, whichever page is up. Each page into the log, against the load's start.
REX_EXTERN(__imp__sub_82545E68);
REX_HOOK_RAW(sub_82545E68) {
  const uint32_t screen = ctx.r3.u32;
  auto load32 = [base](uint32_t a) {
    uint32_t v;
    std::memcpy(&v, base + a, 4);
    return __builtin_bswap32(v);
  };
  const uint32_t page = load32(screen + 0x19C);
  __imp__sub_82545E68(ctx, base);
  if (load32(screen + 0x19C) == page) return;  // no pages left
  const int64_t now = QpcNow();
  g_page_start.store(now, std::memory_order_relaxed);
  g_page_screen.store(screen, std::memory_order_relaxed);
  const int64_t start = g_load_start.load(std::memory_order_relaxed);
  REXLOG_INFO("[loop] loading screen: page {} up ({} more, each at least {} ms), {:.2f} s into the "
              "load", load32(screen + 0x19C), base[screen + 0x1A0], load32(screen + 0x198),
              start ? QpcMs(now - start) / 1000.0 : -1.0);
}

// The loading screen's update (CLoadingDynamic slot 2, sub_8258EEA0, above): which screen is up,
// for the hand-over's hold below.
REX_EXTERN(__imp__sub_8258EEA0);
REX_HOOK_RAW(sub_8258EEA0) {
  g_screen.store(ctx.r3.u32, std::memory_order_relaxed);
  g_screen_seen.store(QpcNow(), std::memory_order_relaxed);
  __imp__sub_8258EEA0(ctx, base);
}

// The session's "loaded" test, sub_822AE7E0 (r3 = the session; the comment at kSessionOffset): the
// main loop, the game update (world update instead of CGame::LoadingUpdate) and the loading
// screen's state machine (state 4 -> 5, the screen leaves; 0x8258ECD0) all ask it. The screen's
// pages each show at least the scene's FLOAT_MIN_SECONDS_PER_SLIDE (4 s), but the screen leaves as
// soon as the session has loaded, whatever page is up. On the Xbox 360 the load from disc outlasts
// the pages; on the PC the load got faster (7.3-8.5 s after the renderer work against 16.6
// s, the vblank kept while loading) and the last page, the track's picture, showed
// 0.4 s. So while that screen is up with a
// page queued, or its current page younger than its minimum, a session whose parts have all loaded
// still reads "not loaded" to every caller: the flag (+0xE) the test has just set is cleared again
// and the next call asks the parts once more (as every call does until they are all loaded). Once
// the page has had its time the test is left alone: the hand-over, and everything after it, runs
// exactly as it would have at the load's end. Nothing loads slower and the game's speed is
// unchanged; only the hand-over waits, as a slower load would make it.
//
// The same hold waits for the graphics pipelines: the precompile workers build the
// shipped list's and the install's keys for the shaders the game creates while it loads,
// but on a graphics driver that has not compiled them yet (a first race on a track, a new
// install, an update of the driver) a build takes 50-200 ms, and the workers were still
// at it when the race began - its first draws then built them themselves, a stutter each.
// So the screen also stays up until none of the keys the settings draw is left
// (PipelinesPending, counted at a swap after the hold began, so the shaders created until
// then are in it), the workers at normal priority meanwhile, at most kMaxPipelineHoldMs.
namespace {

// The longest hold: three pages' worth of the minimum, should the screen's pages never run out.
constexpr double kMaxHoldMs = 3 * 4000.0 + 1000.0;
// The longest the pipelines hold it (from the hold's start): a cold driver cache builds a race's
// ~1,300 keys in about 13 s on 4 threads, most of it during the load.
constexpr double kMaxPipelineHoldMs = 30000.0;

bool HoldHandOver(const uint8_t* base, uint32_t session) {
  auto load32 = [base](uint32_t a) {
    uint32_t v;
    std::memcpy(&v, base + a, 4);
    return __builtin_bswap32(v);
  };
  const int64_t now = QpcNow();
  // The main loop's session only (the race's), with its loading screen updating now.
  const uint32_t loop = g_loop_object.load(std::memory_order_relaxed);
  const uint32_t screen = g_screen.load(std::memory_order_relaxed);
  const bool applies = REXCVAR_GET(fm4_debug_loading_screen_hold) && loop &&
                       load32(loop + kSessionOffset) == session && screen &&
                       g_page_screen.load(std::memory_order_relaxed) == screen &&
                       now - g_screen_seen.load(std::memory_order_relaxed) < QpcFrequency() / 4;
  const uint32_t queued = applies ? base[screen + 0x1A0] : 0;
  const uint32_t min_ms = applies ? std::min<uint32_t>(load32(screen + 0x198), 10000) : 0;
  const double shown_ms = QpcMs(now - g_page_start.load(std::memory_order_relaxed));
  const bool page_hold = applies && (queued || shown_ms < double(min_ms));
  const int64_t hold_start = g_hold_start.load(std::memory_order_relaxed);
  // The graphics pipelines (above): keys left, or no swap yet since the hold began. Without the
  // native renderer presenting there is no count (swap 0) and nothing to wait for.
  fm4::gpu::PendingPipelines pipes = applies && REXCVAR_GET(fm4_debug_loading_hold_pipelines)
                                         ? fm4::gpu::PipelinesPending()
                                         : fm4::gpu::PendingPipelines{};
  // fm4_debug_loading_hold_test_ms: one key counted as left for that long from the hold's start.
  if (const int32_t test_ms = REXCVAR_GET(fm4_debug_loading_hold_test_ms);
      test_ms > 0 && pipes.swap && !pipes.keys &&
      (!hold_start || QpcMs(now - hold_start) < double(test_ms))) {
    pipes.keys = 1;
  }
  const bool pipe_hold =
      pipes.swap != 0 &&
      (pipes.keys != 0 || !hold_start || pipes.swap <= g_hold_swap.load(std::memory_order_relaxed));
  if ((page_hold || pipe_hold) && !hold_start) {
    g_hold_start.store(now, std::memory_order_relaxed);
    g_hold_swap.store(pipes.swap, std::memory_order_relaxed);
    g_pipeline_hold_start.store(0, std::memory_order_relaxed);
    if (pipes.swap) fm4::gpu::HoldForPipelines(true);
    const int64_t start = g_load_start.load(std::memory_order_relaxed);
    const std::string page =
        queued ? fmt::format("and shows the {} queued after it, each for its {} ms", queued, min_ms)
        : page_hold ? fmt::format("for its {} ms ({:.0f} ms more)", min_ms, double(min_ms) - shown_ms)
                    : std::string();
    const std::string built =
        pipes.swap ? fmt::format("{}until the graphics pipelines are built ({} left)",
                                 page.empty() ? "" : ", and ", pipes.keys)
                   : std::string();
    REXLOG_INFO("[loop] the session's parts have loaded ({:.2f} s into the load); its loading "
                "screen keeps page {} up {}{}",
                start ? QpcMs(now - start) / 1000.0 : -1.0, load32(screen + 0x19C), page, built);
    return true;
  }
  if (!hold_start) return false;
  const double held_ms = QpcMs(now - hold_start);
  const bool pipes_keep = pipe_hold && held_ms < kMaxPipelineHoldMs;
  if (page_hold && held_ms < kMaxHoldMs) return true;
  if (pipes_keep) {
    // (Not for the one swap waited for with none left.)
    if (pipes.keys && !g_pipeline_hold_start.load(std::memory_order_relaxed)) {
      g_pipeline_hold_start.store(now, std::memory_order_relaxed);
      REXLOG_INFO("[loop] loading screen: page {} has had its {:.0f} ms; it stays up for the "
                  "graphics pipelines ({} left to build)",
                  load32(screen + 0x19C), shown_ms, pipes.keys);
    }
    return true;
  }
  g_hold_start.store(0, std::memory_order_relaxed);
  g_held_ticks.store(now - hold_start, std::memory_order_relaxed);
  fm4::gpu::HoldForPipelines(false);
  const int64_t pipeline_start = g_pipeline_hold_start.exchange(0, std::memory_order_relaxed);
  std::string pipelines;
  if (pipeline_start) {
    pipelines = fmt::format(", {:.2f} s of it for the graphics pipelines", QpcMs(now - pipeline_start) / 1000.0);
  }
  if (pipe_hold) {
    pipelines += fmt::format(" ({} still building after the longest wait)", pipes.keys);
  }
  REXLOG_INFO("[loop] loading screen: page {} {} {:.0f} ms; the session is handed over after "
              "{:.2f} s held{}{}",
              screen ? load32(screen + 0x19C) : 0, page_hold ? "still short of its time after" : "up",
              shown_ms, held_ms / 1000.0, pipelines,
              applies ? "" : " (the screen is gone or the hold is off)");
  return false;
}

}  // namespace

REX_EXTERN(__imp__sub_822AE7E0);
REX_HOOK_RAW(sub_822AE7E0) {
  const uint32_t session = ctx.r3.u32;
  const bool was_loaded = base[session + kSessionLoadedOffset] != 0;
  __imp__sub_822AE7E0(ctx, base);
  if (was_loaded || !(ctx.r3.u32 & 0xFF)) return;
  if (HoldHandOver(base, session)) {
    base[session + kSessionLoadedOffset] = 0;
    ctx.r3.u64 = 0;
    return;
  }
  // The hand-over itself (the first call that finds the session
  // loaded and lets it be), for the main loop's session: the race's
  // camera may widen from the next camera sync on (game\aspect.cpp).
  if (const uint32_t loop = g_loop_object.load(std::memory_order_relaxed)) {
    uint32_t loop_session;
    std::memcpy(&loop_session, base + loop + kSessionOffset, 4);
    if (__builtin_bswap32(loop_session) == session) fm4::aspect::OnSessionHandedOver();
  }
}

void FM4Step822A48DC(PPCRegister& f31) { FixedStep(0, f31); }
void FM4Step823BC430(PPCRegister& f1) { FixedStep(1, f1); }
void FM4Step824BDCE0(PPCRegister& f1) { FixedStep(2, f1); }
void FM4Step828E238C(PPCRegister& f1) { FixedStep(3, f1); }
void FM4Step828F1074(PPCRegister& f28) { FixedStep(4, f28); }
void FM4Step8294E998(PPCRegister& f1) { FixedStep(5, f1); }
void FM4Step824BE624(PPCRegister& f0) { FixedStep(6, f0, f0.f64); }
void FM4Step824BE1B4(PPCRegister& f0) { FixedStep(7, f0, f0.f64); }
void FM4Step824BE1CC(PPCRegister& f0) { FixedStep(7, f0, f0.f64); }
void FM4Step824BE1E4(PPCRegister& f0) { FixedStep(7, f0, f0.f64); }
void FM4Step824BE200(PPCRegister& f0) { FixedStep(7, f0, f0.f64); }
void FM4Step824BE218(PPCRegister& f0) { FixedStep(7, f0, f0.f64); }

namespace {

float LoadFloat(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  v = __builtin_bswap32(v);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

// One camera shot of a menu scene (between two cuts).
struct Shot {
  int64_t start = 0, last = 0;  // QPC
  float eye[3] = {}, fwd[3] = {};
  double path_m = 0.0, turn_deg = 0.0;
  uint32_t frames = 0;
};
Shot g_shot;  // the render thread's

}  // namespace

namespace fm4::game {

void NoteMenuCamera(const uint8_t* base, uint32_t params) {
  if (!REXCVAR_GET(fm4_debug_loop_camera_log)) return;
  // The full-screen view only (its viewport {x, y, w, h} at +0x60), as debug_camera.cpp.
  uint32_t w, h;
  std::memcpy(&w, base + params + 0x68, 4);
  std::memcpy(&h, base + params + 0x6C, 4);
  if (__builtin_bswap32(w) != 1280 || __builtin_bswap32(h) != 720) return;
  float m[16];
  for (int i = 0; i < 16; ++i) m[i] = LoadFloat(base, params + 0x10 + 4 * i);
  // The world-to-view matrix's rows give the camera's axes; the eye is -(R^T t).
  const float x[3] = {m[0], m[4], m[8]}, y[3] = {m[1], m[5], m[9]}, z[3] = {m[2], m[6], m[10]};
  float eye[3];
  for (int i = 0; i < 3; ++i) eye[i] = -(x[i] * m[12] + y[i] * m[13] + z[i] * m[14]);
  const int64_t now = QpcNow();
  Shot& s = g_shot;
  if (s.frames) {
    const double dx = eye[0] - s.eye[0], dy = eye[1] - s.eye[1], dz = eye[2] - s.eye[2];
    const double step = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double dot = std::clamp(double(z[0] * s.fwd[0] + z[1] * s.fwd[1] + z[2] * s.fwd[2]), -1.0, 1.0);
    const double turn = std::acos(dot) * 57.29578;
    // A cut: a jump no camera move makes in one frame (the moves are a few cm a frame).
    if (step > 0.5 || turn > 15.0) {
      const double seconds = QpcMs(s.last - s.start) / 1000.0;
      if (s.frames > 2 && seconds > 0.05) {
        REXLOG_INFO("[loop-camera] shot of {:.3f} s ({} frames, {:.1f}/s): moved {:.3f} m ({:.3f} "
                    "m/s), turned {:.2f} deg ({:.2f} deg/s); game loop {}",
                    seconds, s.frames, double(s.frames - 1) / seconds, s.path_m, s.path_m / seconds,
                    s.turn_deg, s.turn_deg / seconds,
                    GameLoopAboveVblank() ? "above 60" : "on the vblank");
      }
      s = Shot{};
    } else {
      s.path_m += step;
      s.turn_deg += std::isfinite(turn) ? turn : 0.0;
    }
  }
  if (!s.frames) s.start = now;
  s.last = now;
  std::memcpy(s.eye, eye, sizeof(eye));
  std::memcpy(s.fwd, z, sizeof(z));
  ++s.frames;
}

void OnScriptedPress(double at_seconds) {
  const std::string spec = REXCVAR_GET(fm4_debug_burst);
  if (spec.empty()) return;
  double from = 0.0, every_ms = 0.0;
  int count = 0;
  if (std::sscanf(spec.c_str(), "%lf,%d,%lf", &from, &count, &every_ms) != 3 || at_seconds < from ||
      count <= 0 || every_ms <= 0.0) {
    return;
  }
  std::thread([at_seconds, count, every_ms] {
    const auto start = std::chrono::steady_clock::now();
    for (int k = 1; k <= count; ++k) {
      std::this_thread::sleep_until(start + std::chrono::microseconds(int64_t(every_ms * 1000.0 * k)));
      fm4::gpu::RequestScreenshot();
      REXLOG_INFO("[burst] press at {:.1f} s: screenshot {} of {} at +{:.0f} ms", at_seconds, k,
                  count, every_ms * k);
    }
  }).detach();
}

bool GameLoopAboveVblank() { return g_above_vblank.load(std::memory_order_relaxed); }
bool GameLoopDisplayPaced() { return g_display_paced.load(std::memory_order_relaxed); }

uint64_t GameLoopIterations() { return g_loop_iterations.load(std::memory_order_relaxed); }
uint32_t GameLoopThreadId() { return g_game_thread.load(std::memory_order_relaxed); }
bool SessionLoading() { return g_loading_shared.load(std::memory_order_relaxed); }

int GameLoopCapFps() {
  const int loop = g_cap_fps.load(std::memory_order_relaxed);
  // On the vblank the render thread may draw every other game frame (present interval 2).
  return loop == 60 ? 60 / int(fm4::gpu::GamePresentInterval()) : loop;
}

double GameLoopFramePeriodMs() {
  const int loop = g_cap_fps.load(std::memory_order_relaxed);
  if (loop <= 0) return 0.0;
  const double hz = g_timer_hz.load(std::memory_order_relaxed);
  if (hz > 0.0) return 1000.0 / hz;
  // The vblank's 60, or 30 while the render thread draws every other game frame.
  return 1000.0 / 60.0 * double(std::max<uint32_t>(fm4::gpu::GamePresentInterval(), 1));
}

// CCarPresentation::SetTireTransform (sub_822E4DC8, render side; game\debug_camera.cpp): the
// body's world matrix at presentation+0x50, its position row at +0x80. Each car's position five
// times a second while the world is in a race mode.
void NoteCarTransform(const uint8_t* base, uint32_t presentation, uint32_t wheel) {
  if (!REXCVAR_GET(fm4_debug_loop_race_log) || wheel != 0 || !presentation ||
      presentation >= 0xE0000000u) {
    return;
  }
  const int32_t mode = fm4::gpu::GameWorldMode();
  if (mode != 2 && mode != 4) return;  // driving, and replays / rewind
  static std::mutex mutex;
  static std::unordered_map<uint32_t, int64_t> last;
  static int64_t race_start = 0;  // the first car line of the race
  const int64_t now = QpcNow();
  {
    std::lock_guard lock(mutex);
    if (!race_start) race_start = now;
    int64_t& at = last[presentation];
    // Every drawn frame for the race's first 15 s (the start), then five times a second.
    if (at && now - race_start > 15 * QpcFrequency() && now - at < QpcFrequency() / 5) return;
    at = now;
  }
  REXLOG_INFO("[loop-car] {:08X} {:.3f} {:.3f} {:.3f} mode {}", presentation,
              LoadFloat(base, presentation + 0x80), LoadFloat(base, presentation + 0x84),
              LoadFloat(base, presentation + 0x88), mode);
}

// The per-view camera sync (sub_822CA758, r3 = the view's record: its CamMgr at +4, viewport
// {x, y, w, h} at +8; game\panorama.cpp): the CamMgr keeps the eye at +0x80 and its velocity at
// +0x90. The full-screen view only (1280x720).
void NoteRaceCamera(const uint8_t* base, uint32_t view) {
  if (!REXCVAR_GET(fm4_debug_loop_race_log)) return;
  auto load32 = [base](uint32_t a) {
    uint32_t v;
    std::memcpy(&v, base + a, 4);
    return __builtin_bswap32(v);
  };
  if (load32(view + 0x10) != 1280 || load32(view + 0x14) != 720) return;
  const uint32_t manager = load32(view + 4);
  if (!manager || manager >= 0xE0000000u) return;
  const int32_t mode = fm4::gpu::GameWorldMode();
  static int64_t last = 0, start = 0;
  static int32_t last_mode = -2;
  const int64_t now = QpcNow();
  if (mode != last_mode) {
    last_mode = mode;
    start = now;
    last = 0;
  }
  // Every frame for the race's first 20 s (the launch), then ten times a second.
  if (last && now - start > 20 * QpcFrequency() && now - last < QpcFrequency() / 10) return;
  last = now;
  float eye[3], vel[3];
  for (int i = 0; i < 3; ++i) {
    eye[i] = LoadFloat(base, manager + 0x80 + 4 * i);
    vel[i] = LoadFloat(base, manager + 0x90 + 4 * i);
  }
  REXLOG_INFO("[loop-race] mode {} t {:.3f} eye {:.3f} {:.3f} {:.3f} speed {:.3f} m/s", mode,
              QpcMs(now - start) / 1000.0, eye[0], eye[1], eye[2],
              std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]));
}

void RenderExecuteBegin(uint32_t queue, uint32_t index) {
  // The frame was taken from the queue (AcquireFrame sub_822C0370, before the execution): a game
  // loop held back by UNLIMITED's backpressure may go on.
  if (queue) g_rt_queue.store(queue, std::memory_order_relaxed);
  SetEvent(DrawnEvent());
  t_in_execute = true;
  t_exec_step = index;  // FM4PresentInterval's game frame
  fm4::low_latency::RenderSubmitStart(index);  // (Vulkan's latency marker)
  // The latency markers' identity check: the steps executed against the steps the game
  // thread started simulating recently (QueueFrameCounter at FM4LoopWorkStart) - logged once.
  static thread_local uint32_t checked = 0, same = 0;
  if (index && checked < 600) {
    bool found = false;
    for (const auto& s : g_sim_steps) found |= s.load(std::memory_order_relaxed) == index;
    same += found;
    if (++checked == 600) {
      REXLOG_INFO("[latency] of 600 game steps executed, {} were among the last {} the game thread "
                  "started",
                  same, kSimSteps);
    }
  }
  t_exec_start = QpcNow();
  t_exec_cycles = ThreadCycles();
  fm4::game::render_wait::FrameWaitsBegin();  // the frame's waits, for the [stutter] line
  // The thread's total: the render loop's cycles between two executions belong to it too.
  static thread_local uint64_t last = 0;
  if (last) g_rt_cycles.fetch_add(t_exec_cycles - last, std::memory_order_relaxed);
  last = t_exec_cycles;
}

void RenderExecuteEnd(bool drawn) {
  t_in_execute = false;
  if (!t_exec_start) return;
  if (!drawn) {
    g_rt_skipped.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  g_rt_drawn.fetch_add(1, std::memory_order_relaxed);
  g_rt_last_drawn.store(QpcNow(), std::memory_order_relaxed);
  const double tpm = g_tsc.TicksPerMs();
  const float wall = float(QpcMs(QpcNow() - t_exec_start));
  const float cpu = tpm > 0 ? float(double(ThreadCycles() - t_exec_cycles) / tpm) : 0.0f;
  const fm4::game::render_wait::FrameWaits waits = fm4::game::render_wait::FrameWaitsTake();
  // The [stutter] line's, every build.
  fm4::stutter::NoteRenderFrame(wall, cpu, waits.swap_ms, waits.fence_ms, waits.poll_ms);
  const int32_t slow = REXCVAR_GET(fm4_debug_loop_slow_ms);
  if (REXCVAR_GET(fm4_debug_loop_cost_seconds) <= 0 && slow <= 0) return;
  if (slow > 0 && wall > float(slow)) {
    REXLOG_INFO("[loop-slow] render thread frame {:.1f} ms (CPU {:.1f} ms)", wall, cpu);
  }
  if (REXCVAR_GET(fm4_debug_loop_cost_seconds) <= 0) return;
  std::lock_guard lock(g_rt_mutex);
  if (g_rt_exec_ms.size() < 100000) {
    g_rt_exec_ms.push_back(wall);
    g_rt_exec_cpu_ms.push_back(cpu);
  }
}

}  // namespace fm4::game
