#include "gpu/render_rate.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "game/benchmark.h"

// PC DISPLAY > FRAME RATE (game\loop_rate.cpp runs the
// game loop above 60). 60 by the choice (shipped 60
// FPS OUTSIDE RACES ON); 0 = DEFAULT is the Xbox 360.
REXCVAR_DEFINE_INT32(fm4_frame_rate, 60, "FM4",
                     "PC DISPLAY > FRAME RATE: 0 = DEFAULT (as on the Xbox 360: races 60, replays, "
                     "photo mode, the pre-race intro and the menus' 3D scenes 30); 60 = everything "
                     "at 60; 120 = the game itself runs at 120 in the menus, races and photo mode "
                     "(replays 60); -1 = UNLIMITED (the display's refresh rate with VSYNC ON, else "
                     "as fast as the PC draws)")
    .range(-1, 1000);
FM4_DEV_CVAR_BOOL(fm4_debug_photo_mode_30, false, "FM4",
                  "Test: photo mode (in a race or replay, and the showroom's) stays at the "
                  "Xbox 360's 30 whatever FRAME RATE says, as earlier (false: it "
                  "follows FRAME RATE as the menus do)");
// Retired: ENHANCEMENTS > 60 FPS OUTSIDE RACES. Read once from an older
// fm4.user.toml (ON -> FRAME RATE 60, OFF -> DEFAULT; app\user_settings.cpp), else unused.
REXCVAR_DEFINE_BOOL(fm4_60fps_outside_races, true, "FM4",
                    "Retired: replaced by fm4_frame_rate (true -> 60, false -> 0); an older "
                    "fm4.user.toml's value is moved over once");

namespace {

// CRenderThread::SetPresentInterval, slot 20 of vtable 0x8200728C: `stw r4, 0xB4C(r3)`, `blr`
// (sub_82439980, size 8). The game thread does not call it: its callers go through the proxy
// sub_822A5A48 (`lwz r11, 0xAC8(r3)`, `addi r3, r11, 8`, slot 20 by `bctr`), which records the call
// for the render thread; the render thread runs it from its frame execution (sub_822E50F8: the
// return address in the hook is 0x822E52C4, measured), a frame or so later, skipped
// frames included. The callers (FM4ever's disassembly):
// - the world update sub_826E2B20 (r3 = the world: `mr r26, r3` at 0x826E2B48): `lwz r11,
//   0x174(r26)`, `li r4, 2`, `cmpwi cr6, r11, 2`, `bne`, `li r4, 1`, `bl 0x822A5A48` at 0x826E2F64 -
//   1 in mode 2, else 2, every game frame;
// - the paused world update sub_826E3498 (r3 = the world: `mr r31, r3` at 0x826E34B4): the same
//   test on r31, the call at 0x826E35D8;
// - the world's destructor sub_826E39A0 (r3 = the world: stores the vtable 0x82001F88 at +0, frees
//   its parts, decrements the world count at 0x82DE1AE0): `li r4, 1`, the call at 0x826E3AB8;
// - sub_824BF560 (UI scenes, 20 callers): 2 when its r4 is 0, else 1, the call at 0x824BF5E0.
// So the world's mode is noted where the game thread updates it (the two updates), and read when
// the render thread sets the interval.
constexpr uint32_t kPresentIntervalOffset = 0xB4C;  // CRenderThread +0xB4C (the setter's stw)
// The world's mode, world+0x174 (the world update's `lwz r11, 0x174(r26)` at 0x826E2F4C): 2 live
// driving, 4 replay, 5 photo mode (sub_826DEF58).
constexpr uint32_t kWorldModeOffset = 0x174;
constexpr int32_t kModeReplay = 4;
constexpr int32_t kModePhoto = 5;

std::mutex g_mutex;  // the setter's hook and RefreshPresentInterval
std::atomic<uint8_t*> g_base{nullptr};
std::atomic<uint32_t> g_render_thread{0};   // the CRenderThread the game last set (guest)
std::atomic<uint32_t> g_requested{1};       // what the game asked for
std::atomic<uint32_t> g_present_interval{1};  // what its render thread runs at (FM4ever's applied)
std::atomic<uint32_t> g_world{0};           // the world last updated (guest), 0 none
// The garage (showroom) photo mode's camera, CUI4PhotoModeCamera (vtable 0x82027170): its slot 4,
// sub_824CCBE0 (the data word at 0x82027180), runs the camera and calls its collision sub_824C7EE8
// (`bl` at 0x824CCC28). Its last run (steady clock, ns): the menus have
// no world, so this is how their photo mode is told apart.
std::atomic<int64_t> g_garage_photo_ns{0};
constexpr int64_t kGaragePhotoHoldNs = 250'000'000;  // still "in photo mode" this long after

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool GaragePhoto() {
  const int64_t last = g_garage_photo_ns.load(std::memory_order_relaxed);
  return last && NowNs() - last < kGaragePhotoHoldNs;
}

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

int32_t WorldMode() {
  const uint8_t* base = g_base.load(std::memory_order_relaxed);
  const uint32_t world = g_world.load(std::memory_order_relaxed);
  return base && world ? int32_t(Load32(base, world + kWorldModeOffset)) : -1;
}

// The interval the render thread gets for the game's request.
uint32_t Effective(uint32_t requested, int32_t mode) {
  // The benchmark's measured replay: every game frame drawn, FRAME RATE DEFAULT too
  // (game\loop_rate.cpp paces the loop by FRAME RATE and VSYNC then, as in a race).
  if (fm4::benchmark::DrawsEveryFrame()) return 1;
  // FRAME RATE DEFAULT (0): the game's own interval.
  if (requested != 2 || REXCVAR_GET(fm4_frame_rate) == 0) return requested;
  // Photo mode follows FRAME RATE too: its
  // cameras move by the frame's time, and its picture is a fixed count of samples, one a drawn
  // frame, so it builds up sooner and comes out the same. fm4_debug_photo_mode_30 keeps it at 30.
  if ((mode == kModePhoto || GaragePhoto()) && REXCVAR_GET(fm4_debug_photo_mode_30)) {
    return requested;
  }
  // A capped benchmark run (fm4_benchmark_uncapped off: as earlier) keeps the Xbox 360's
  // 30, so it compares with the runs made before.
  if (fm4::benchmark::PinsReplayRate()) return requested;
  return 1;
}

// The changes into the log (scene changes only: the world updates ask for the same every frame).
void LogChange(const char* what, uint32_t requested, int32_t mode, uint32_t effective) {
  static uint32_t last_key = ~0u;
  static int lines = 0;
  const uint32_t key = (uint32_t(mode) & 0xFF) << 16 | requested << 8 | effective;
  if (key == last_key || lines >= 400) return;
  last_key = key;
  ++lines;
  REXLOG_INFO("[render-rate] {}: world mode {}, the game asks for interval {}, drawn at {} ({}){}",
              what, mode, requested, effective,
              effective == 1 ? "every game frame" : "every other vblank, 30 fps",
              fm4::benchmark::DrawsEveryFrame() ? ", every frame for the benchmark" : "");
}

// The world being updated (r3 of either update), noted before the update runs.
void NoteWorld(uint8_t* base, uint32_t world) {
  g_base.store(base, std::memory_order_relaxed);
  g_world.store(world, std::memory_order_relaxed);
}

}  // namespace

REX_EXTERN(__imp__sub_826E2B20);
REX_HOOK_RAW(sub_826E2B20) {
  NoteWorld(base, ctx.r3.u32);
  __imp__sub_826E2B20(ctx, base);
}

REX_EXTERN(__imp__sub_826E3498);
REX_HOOK_RAW(sub_826E3498) {
  NoteWorld(base, ctx.r3.u32);
  __imp__sub_826E3498(ctx, base);
}

REX_EXTERN(__imp__sub_826E39A0);
REX_HOOK_RAW(sub_826E39A0) {
  uint32_t world = ctx.r3.u32;
  g_world.compare_exchange_strong(world, 0, std::memory_order_relaxed);
  __imp__sub_826E39A0(ctx, base);
}

REX_EXTERN(__imp__sub_824CCBE0);
REX_HOOK_RAW(sub_824CCBE0) {
  if (!g_garage_photo_ns.load(std::memory_order_relaxed)) {
    REXLOG_INFO("[render-rate] the garage photo mode's camera runs{}",
                REXCVAR_GET(fm4_debug_photo_mode_30) ? ": photo mode stays at 30 fps" : "");
  }
  g_garage_photo_ns.store(NowNs(), std::memory_order_relaxed);
  __imp__sub_824CCBE0(ctx, base);
}

REX_EXTERN(__imp__sub_82439980);
REX_HOOK_RAW(sub_82439980) {
  const uint32_t requested = ctx.r4.u32;
  {
    std::lock_guard lock(g_mutex);
    g_base.store(base, std::memory_order_relaxed);
    g_render_thread.store(ctx.r3.u32, std::memory_order_relaxed);
    const int32_t mode = WorldMode();
    const uint32_t effective = Effective(requested, mode);
    g_requested.store(requested, std::memory_order_relaxed);
    g_present_interval.store(effective, std::memory_order_relaxed);
    LogChange("set", requested, mode, effective);
    ctx.r4.u32 = effective;
    __imp__sub_82439980(ctx, base);
  }
  ctx.r4.u32 = requested;
}
namespace fm4::gpu {

uint32_t GamePresentInterval() {
  return std::max<uint32_t>(1, g_present_interval.load(std::memory_order_relaxed));
}

uint32_t GameRequestedPresentInterval() {
  return std::max<uint32_t>(1, g_requested.load(std::memory_order_relaxed));
}

int32_t GameWorldMode() { return WorldMode(); }

bool GameIsReplay() { return GameWorldMode() == kModeReplay; }

bool GaragePhotoCameraRan(int64_t within_ms) {
  const int64_t last = g_garage_photo_ns.load(std::memory_order_relaxed);
  return last && NowNs() - last < within_ms * 1'000'000;
}

void RefreshPresentInterval() {
  std::lock_guard lock(g_mutex);
  uint8_t* base = g_base.load(std::memory_order_relaxed);
  const uint32_t rt = g_render_thread.load(std::memory_order_relaxed);
  if (!base || !rt) return;
  const int32_t mode = WorldMode();
  const uint32_t requested = g_requested.load(std::memory_order_relaxed);
  const uint32_t effective = Effective(requested, mode);
  if (effective == g_present_interval.load(std::memory_order_relaxed)) return;
  // What the setter would store (its `stw r4, 0xB4C(r3)`), big-endian.
  const uint32_t value = __builtin_bswap32(effective);
  std::memcpy(base + rt + kPresentIntervalOffset, &value, 4);
  g_present_interval.store(effective, std::memory_order_relaxed);
  LogChange("changed (setting or mode)", requested, mode, effective);
}

}  // namespace fm4::gpu
