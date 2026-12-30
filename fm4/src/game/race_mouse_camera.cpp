// The race's mouse camera (GitHub issue 81; see race_mouse_camera.h).
//
// FM4's race look:
//   sub_82386D78  the look's read (r3 = the look): LOOK STRAIGHT BACK (action 13) sets +0x10; the target +0x14 =
//                 atan2(LOOK RIGHT - LOOK LEFT, LOOK FORWARD - LOOK BACK) (actions 12, 11, 9, 10), 0 with the stick
//                 let go or in a game mode without looking round. Called by the camera manager's update
//                 (sub_82689198) for its active camera only (vtable slot 5), when a player owns it.
//   sub_822BBCC0  the look's update (r3 the look, f1 dt, r5 snap): back held -> pi; the cockpit-style look (+0x00
//                 set) follows the target inside 45 degrees and jumps to 45-degree steps past it; the chase cameras'
//                 springs inside 60 degrees and jumps past it. Returns 1 when a cockpit-style look looks away.
// The mouse's angle is written into the target after the read and into the angle the camera has after each update,
// so the camera has exactly the mouse's angle at every frame. Let go, nothing is written: the game's read sets the
// target back to the stick's (centred: 0) and its own update brings the camera round, as after the right stick.
#include "game/race_mouse_camera.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "game/race_mouse_camera_rules.h"
#include "gpu/screenshot.h"

FM4_DEV_CVAR_STRING(fm4_debug_mouse_camera, "", "FM4",
                    "Test aid (development build): the race's mouse camera held at scripted angles, "
                    "'seconds:degrees' or 'seconds:off' entries (seconds from the start, + = turned right), e.g. "
                    "'52:90,55:off'; a screenshot 1.5 s after each entry. Empty = off");

REX_EXTERN(__imp__sub_82386D78);  // a race camera's look: its read of the right stick (r3 = the look)
REX_EXTERN(__imp__sub_822BBCC0);  // a race camera's look: its update (r3 = the look, f1 = dt, r5 = snap)

namespace fm4::race_mouse_camera {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kGameObject = 0x82DC3828;  // the game: its mode at +0x10
constexpr uint32_t kGameMode = 0x10;
constexpr uint32_t kCameraManager = 0x82DDF458;  // the camera manager being updated
constexpr uint32_t kStillFrames = 0x7C;  // its int: the camera's velocity reads 0 for so many updates (sub_823897D0)
// The object whose flags turn the look's left / right off (sub_822A4518 and the byte +0x1139, in sub_82386D78).
constexpr uint32_t kSidewaysObject = 0x82DC3878;
constexpr int64_t kStaleMs = 250;

uint32_t Load32(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); }
void Store32(uint8_t* base, uint32_t a, uint32_t v) { rex::memory::store_and_swap<uint32_t>(base + a, v); }
float LoadF(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<float>(base + a); }
void StoreF(uint8_t* base, uint32_t a, float v) { rex::memory::store_and_swap<float>(base + a, v); }
bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// The keyboard's state (FromMouse).
std::atomic<bool> g_held{false};
std::atomic<float> g_yaw{0.0f};
std::atomic<int64_t> g_stamp_ms{0};
// The look the angle went into at its last read (0: none) - the update writes the angle into that one only.
std::atomic<uint32_t> g_driven{0};
std::atomic<bool> g_used{false};  // the first hold is logged

// The scripted angles (development build): fixed once StartDebugTrigger has run.
std::vector<Step> g_steps;
Clock::time_point g_start = Clock::now();  // the program's start, as fm4_input_script's times (within a second)
std::atomic<bool> g_steps_ready{false};
#if FM4EVER_DEV_TOOLS
std::atomic<float> g_last_angle{0.0f};
std::atomic<uint32_t> g_last_look{0};
std::atomic<bool> g_last_snap{false};
#endif

// The angle to hold now (radians), or false: let go.
bool Wanted(float* yaw) {
  if (g_steps_ready.load(std::memory_order_acquire) && !g_steps.empty()) {
    const double seconds = std::chrono::duration<double>(Clock::now() - g_start).count();
    const int at = StepAt(g_steps, seconds);
    if (at >= 0) {
      if (!g_steps[size_t(at)].degrees) return false;
      *yaw = *g_steps[size_t(at)].degrees * (kPi / 180.0f);
      return true;
    }
  }
  if (!g_held.load(std::memory_order_acquire)) return false;
  if (NowMs() - g_stamp_ms.load(std::memory_order_relaxed) > kStaleMs) return false;
  *yaw = g_yaw.load(std::memory_order_relaxed);
  return true;
}

// The game lets the player look round now: not a game mode without it, not split screen, and the look's left / right
// not turned off.
bool GameAllowsLook(const uint8_t* base) {
  const uint32_t game = Load32(base, kGameObject);
  if (Plausible(game)) {
    const uint32_t mode = Load32(base, game + kGameMode);
    if (!ModeHasLook(mode) || mode == kSplitScreenMode) return false;
  }
  const uint32_t sideways = Load32(base, kSidewaysObject);
  if (Plausible(sideways) && Load32(base, sideways + 0x423C) != 0 && base[sideways + 0x4270] != 0 &&
      base[sideways + 0x1139] != 0) {
    return false;
  }
  return true;
}

void NoteHold(bool now_driven, uint32_t look, const uint8_t* base) {
  static std::atomic<bool> was{false};
  if (was.exchange(now_driven) == now_driven) return;
  if (now_driven && !g_used.exchange(true)) {
    REXLOG_INFO("[mouse camera] first hold: the mouse turns the race camera round the car ({} look)",
                base[look + look::kSnap] ? "cockpit-style" : "chase");
  }
#if FM4EVER_DEV_TOOLS
  if (now_driven) {
    REXLOG_INFO("[mouse camera] held (look {:08X}, {} look)", look, base[look + look::kSnap] ? "cockpit-style" : "chase");
  } else {
    REXLOG_INFO("[mouse camera] let go at {:.1f} degrees: the game's look recentres",
                g_last_angle.load() * (180.0f / kPi));
  }
#endif
}

}  // namespace

void FromMouse(bool held, float yaw) {
  g_yaw.store(yaw, std::memory_order_relaxed);
  g_stamp_ms.store(NowMs(), std::memory_order_relaxed);
  g_held.store(held, std::memory_order_release);
}

void StartDebugTrigger() {
  const std::string text = REXCVAR_GET(fm4_debug_mouse_camera);
  if (text.empty()) return;
  g_steps = ParseSchedule(text);
  g_steps_ready.store(true, std::memory_order_release);
  REXLOG_INFO("[mouse camera] test: {} scripted step(s) from '{}'", g_steps.size(), text);
#if FM4EVER_DEV_TOOLS
  std::thread([] {
    for (size_t i = 0; i < g_steps.size(); ++i) {
      std::this_thread::sleep_until(g_start + std::chrono::milliseconds(int64_t((g_steps[i].at + 1.5) * 1000.0)));
      const Step& s = g_steps[i];
      REXLOG_INFO("[mouse camera] test: step {} at {:.1f} s ({}): screenshot; the look {:08X} ({} look) at {:.1f} "
                  "degrees",
                  i + 1, s.at, s.degrees ? fmt::format("{:.1f} degrees", *s.degrees) : std::string("let go"),
                  g_last_look.load(), g_last_snap.load() ? "cockpit-style" : "chase",
                  g_last_angle.load() * (180.0f / kPi));
      fm4::gpu::RequestScreenshot();
    }
  }).detach();
#endif
}

}  // namespace fm4::race_mouse_camera

namespace rmc = fm4::race_mouse_camera;

// The look's read: the mouse's angle as its target.
REX_HOOK_RAW(sub_82386D78) {
  const uint32_t look = ctx.r3.u32;
  const uint32_t manager = rmc::Load32(base, rmc::kCameraManager);
  const uint32_t still = rmc::Plausible(manager) ? rmc::Load32(base, manager + rmc::kStillFrames) : 0;
  const bool was_driven = look != 0 && look == rmc::g_driven.load(std::memory_order_relaxed);
  const bool was_back = rmc::Plausible(look) && base[look + rmc::look::kBack] != 0;
  __imp__sub_82386D78(ctx, base);
  float yaw = 0.0f;
  const bool driven = rmc::Plausible(look) && rmc::Wanted(&yaw) && rmc::GameAllowsLook(base) &&
                      base[look + rmc::look::kBack] == 0;
  if (driven) rmc::StoreF(base, look + rmc::look::kTarget, rmc::GameAngle(yaw));
  // The read takes the centred stick for a look just ended, every frame, and stops the road's speed blur:
  // only a real start or end does, as with the pad.
  if (rmc::Plausible(manager) &&
      rmc::FalseLookEnd(was_driven, driven, was_back, driven && base[look + rmc::look::kBack] != 0)) {
    rmc::Store32(base, manager + rmc::kStillFrames, still);
  }
  rmc::g_driven.store(driven ? look : 0, std::memory_order_relaxed);
  rmc::NoteHold(driven, look, base);
}

// The look's update: the camera has the target outright, no spring, no steps.
REX_HOOK_RAW(sub_822BBCC0) {
  const uint32_t look = ctx.r3.u32;
  __imp__sub_822BBCC0(ctx, base);
  if (look == 0 || look != rmc::g_driven.load(std::memory_order_relaxed)) return;
  float yaw = 0.0f;
  if (!rmc::Wanted(&yaw) || base[look + rmc::look::kBack] != 0) return;
  const float angle = rmc::LoadF(base, look + rmc::look::kTarget);
  rmc::StoreF(base, look + rmc::look::kCurrent, angle);
  rmc::StoreF(base, look + rmc::look::kVelocity, 0.0f);
  const bool snap = base[look + rmc::look::kSnap] != 0;
  ctx.r3.u64 = rmc::LookingAway(snap, angle) ? 1 : 0;
#if FM4EVER_DEV_TOOLS
  rmc::g_last_angle.store(angle, std::memory_order_relaxed);
  rmc::g_last_look.store(look, std::memory_order_relaxed);
  rmc::g_last_snap.store(snap, std::memory_order_relaxed);
#endif
}
