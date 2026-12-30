// Diagnostic for the cars' sun shadows (development build only, fm4_debug_car_shadow).
//
// How FM4 draws them (default.xex 0.0.4.8, traced):
//   - Each frame the render (sub_822ED820, r3 = the renderer, its scene at +4) draws the sun shadow
//     maps through sub_823543E0 (r3 = the scene): every car it draws into them - the followed car's
//     own 512x512 map and the nearby cars' maps - gets a byte set in the scene's per-car list
//     (scene+864, 48-byte entries). At its end it sets scene+6208 when the maps were drawn; its
//     SkipShadowMapUnlessCockpit branch (render setting ID 34, getter sub_828E1080, set only by
//     Splitscreen_Race.xml) clears it instead.
//   - The render calls that pass only when scene+7779 or scene+7888 is set (defaults 1 and 200 from
//     the scene's constructor, sub_828D4978 at scene+7680) and its frame cache does not skip it: the
//     cache is on when scene+7656 is set and skips a frame when the scene is not ready (scene vtable
//     +0xD0: the world at scene+36 ready, no car still loading) or nothing changed.
//   - The flat sun shadow on the ground (sub_8235FE18 -> sub_82350738) then draws only the cars
//     without that byte, each through its shadow view (sub_82312F60 with view+588 bit 0x08). For the
//     car the camera follows (presentation+0x6F8) FM4 has no body recorded at its LOD there, only its
//     separately drawn parts (mirrors from the cockpit model, wings, bumpers, exhausts), so when it
//     reaches that pass it shows a shadow of those parts alone.
//   - The world (scene+36, vtable +0x18 sub_822F8B10) becomes ready once at track load
//     (+2549), when sub_82927A38 says the streamed world is complete; it then queues a one-time
//     message (type 10).
// The log says, every few seconds and at every change, whether the maps were drawn and which of these
// gates stopped them, and names the followed car's parts when they reach the flat shadow pass.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/car_detail.h"
#include "game/driver_view.h"
#include "game/wheel_fix.h"




#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_car_shadow, false, "FM4",
                    "Debug: log whether the sun shadow maps are drawn and what stops them, and "
                    "the followed car's parts that reach the flat sun shadow")
    .debug_only();
#endif

REX_EXTERN(__imp__sub_822ED820);  // the frame's 3D render (renderer)
REX_EXTERN(__imp__sub_823543E0);  // the sun shadow maps (scene, ?, renderer)
REX_EXTERN(__imp__sub_82312F60);  // a car's playback into one view (presentation, ctx, view)
REX_EXTERN(__imp__sub_82312888);  // a car model's part by index (model, index) -> part
REX_EXTERN(__imp__sub_822F8B10);  // the world's ready check (world) -> ready
REX_EXTERN(__imp__sub_828E1080);  // SkipShadowMapUnlessCockpit (settings, stack) -> bool

#if FM4EVER_DEV_TOOLS
namespace {
// The return address of the shadow pass's SkipShadowMapUnlessCockpit read (bl at 0x823544AC).
constexpr uint32_t kShadowPassSettingReturn = 0x823544B0;
}  // namespace
#endif

#if FM4EVER_DEV_TOOLS
namespace {

using Clock = std::chrono::steady_clock;
// The return address of the part lookup in a separately drawn part's playback (sub_8230FE18).
constexpr uint32_t kPartPlaybackReturn = 0x8230FE48;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// On while fm4_debug_car_shadow is: read once a frame by the render, so every other hook pays one
// relaxed load.
std::atomic<bool> g_on{false};

// The render thread's own state.
uint32_t g_scene = 0;
bool g_pass_entered = false;    // this frame
std::atomic<bool> g_skip_setting{false};       // SkipShadowMapUnlessCockpit as the shadow pass read it
std::string g_state;            // the last frame's outcome and gates
std::string g_last_logged_state;
Clock::time_point g_next_summary{};
uint64_t g_frames = 0, g_drawn = 0, g_cached = 0, g_gate_off = 0, g_entered_empty = 0;
std::atomic<uint64_t> g_focus_in_flat_pass{0};

// Parts of the followed car seen in its shadow view (any thread).
std::mutex g_parts_mutex;
std::set<std::string> g_parts_seen, g_parts_window;
thread_local bool t_focus_shadow_view = false;

std::string PartName(const uint8_t* base, uint32_t part) {
  // The name is an MSVC std::string at part+4: inline under 16 bytes, else a pointer.
  const uint32_t s = part + 4, size = Load32(base, s + 16), capacity = Load32(base, s + 20);
  const uint32_t text = capacity < 16 ? s : Load32(base, s);
  if (!text || size == 0 || size > 64) return "?";
  return std::string(reinterpret_cast<const char*>(base + text), size);
}

// The render settings (manager [0x82DC3890]; layout read off its getters, e.g. sub_828E1080): a
// setting's value offset is the word at kSettingOffsets + 4 * id; the manager's override mask is
// +96 (IDs 0-31) / +100 (32-63), its override value at manager + offset + 64 and its default at
// + 456; stack n is a vector of layers at manager + 16 * n, searched from the top. A layer
// (one RenderScenarios\*.xml) has its name (MSVC string) at +8, its masks at +36 / +40 and its
// values at layer + offset + 4.
constexpr uint32_t kSettingOffsets = 0x82D59FE0;

bool SettingBit(const uint8_t* base, uint32_t masks, uint32_t id) {
  return (Load32(base, masks + 4 * (id / 32)) >> (id % 32)) & 1;
}

std::string LayerName(const uint8_t* base, uint32_t layer) {
  const uint32_t s = layer + 8, size = Load32(base, s + 16), capacity = Load32(base, s + 20);
  const uint32_t text = capacity < 16 ? s : Load32(base, s);
  if (!text || size == 0 || size > 64) return "?";
  return std::string(reinterpret_cast<const char*>(base + text), size);
}

std::string DescribeStack(const uint8_t* base, uint32_t settings, uint32_t stack) {
  constexpr uint32_t kSkip = 34, kEnvMap = 29;
  const uint32_t skip_off = Load32(base, kSettingOffsets + 4 * kSkip);
  const uint32_t env_off = Load32(base, kSettingOffsets + 4 * kEnvMap);
  auto env = [&](uint32_t at) {
    const uint32_t bits = Load32(base, at);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
  };
  std::string text = fmt::format("stack {}:", stack);
  const uint32_t begin = Load32(base, settings + 16 * stack), end = Load32(base, settings + 16 * stack + 4);
  for (uint32_t p = begin; p < end && p - begin < 32 * 4; p += 4) {
    const uint32_t layer = Load32(base, p);
    if (!layer) continue;
    text += " " + LayerName(base, layer);
    if (SettingBit(base, layer + 36, kSkip)) text += fmt::format(" (SkipShadowMapUnlessCockpit {})", base[layer + skip_off + 4]);
    if (SettingBit(base, layer + 36, kEnvMap)) text += fmt::format(" (EnvMapFrequencyScale {:.2f})", env(layer + env_off + 4));
  }
  text += fmt::format("; overrides: SkipShadowMapUnlessCockpit {}, EnvMapFrequencyScale {}; defaults {} / {:.2f}",
                      SettingBit(base, settings + 96, kSkip) ? std::to_string(base[settings + skip_off + 64]) : "off",
                      SettingBit(base, settings + 96, kEnvMap) ? fmt::format("{:.2f}", env(settings + env_off + 64)) : "off",
                      base[settings + skip_off + 456], env(settings + env_off + 456));
  // The other stacks' layers, by name (the game thread's is 0).
  for (uint32_t n = 0; n < 4; ++n) {
    if (n == stack) continue;
    const uint32_t b = Load32(base, settings + 16 * n), e = Load32(base, settings + 16 * n + 4);
    if (!b || e < b) continue;
    text += fmt::format("; stack {}:", n);
    for (uint32_t p = b; p < e && p - b < 32 * 4; p += 4) {
      if (const uint32_t layer = Load32(base, p)) text += " " + LayerName(base, layer);
    }
  }
  return text;
}

void AfterFrame(const uint8_t* base) {
  const uint32_t x = g_scene;
  if (!x) return;
  const uint32_t world = Load32(base, x + 36);
  uint32_t cars = 0, loading = 0;
  for (uint32_t p = Load32(base, x + 40), e = Load32(base, x + 44); p < e && cars < 64; p += 4, ++cars) {
    const uint32_t c = Load32(base, p);
    if (c && base[c + 5516] && !base[c + 5517]) ++loading;
  }
  const bool drawn = g_pass_entered && base[x + 6208];
  const bool gate_off = !base[x + 7779] && !Load32(base, x + 7888);
  const char* outcome = drawn                ? "drawn"
                         : g_pass_entered     ? "pass entered, nothing drawn"
                         : gate_off           ? "not entered: scene+7779 and +7888 both 0"
                                              : "not entered: the frame cache skipped it";
  ++g_frames;
  (drawn ? g_drawn : g_pass_entered ? g_entered_empty : gate_off ? g_gate_off : g_cached)++;
  g_state = fmt::format("sun shadow maps {}; SkipShadowMapUnlessCockpit {}; world ready {}; cars {} ({} still "
                        "loading); scene+7656 {} +7779 {} +7888 {}",
                        outcome, g_skip_setting.load(std::memory_order_relaxed) ? 1 : 0, world ? int(base[world + 2549]) : -1, cars, loading,
                        base[x + 7656], base[x + 7779], Load32(base, x + 7888));
  if (g_state != g_last_logged_state) {
    g_last_logged_state = g_state;
    REXLOG_INFO("[car shadow] now: {}", g_state);
  }
  const auto now = Clock::now();
  if (now < g_next_summary) return;
  g_next_summary = now + std::chrono::seconds(5);
  std::string parts;
  {
    std::lock_guard lock(g_parts_mutex);
    for (const std::string& p : g_parts_window) parts += (parts.empty() ? "" : ", ") + p;
    g_parts_window.clear();
  }
  REXLOG_INFO("[car shadow] last 5 s: {} frames - maps drawn {}, frame cache skipped {}, gate off {}, entered "
              "but not drawn {}; the followed car in the flat sun shadow pass {} times{}{}",
              g_frames, g_drawn, g_cached, g_gate_off, g_entered_empty, g_focus_in_flat_pass.load(),
              parts.empty() ? "" : ", its parts there: ", parts);
  g_frames = g_drawn = g_cached = g_gate_off = g_entered_empty = 0;
  g_focus_in_flat_pass.store(0);
}

}  // namespace
#endif

REX_HOOK_RAW(sub_822ED820) {
#if FM4EVER_DEV_TOOLS
  const bool on = REXCVAR_GET(fm4_debug_car_shadow);
  g_on.store(on, std::memory_order_relaxed);
  if (on) {
    g_scene = Load32(base, ctx.r3.u32 + 4);
    g_pass_entered = false;
  }
  __imp__sub_822ED820(ctx, base);
  if (on) AfterFrame(base);
#else
  __imp__sub_822ED820(ctx, base);
#endif
}

REX_HOOK_RAW(sub_823543E0) {
#if FM4EVER_DEV_TOOLS
  if (g_on.load(std::memory_order_relaxed)) g_pass_entered = true;
#endif
  __imp__sub_823543E0(ctx, base);
}

REX_HOOK_RAW(sub_828E1080) {







  constexpr bool night = false;

#if FM4EVER_DEV_TOOLS
  const bool watch = g_on.load(std::memory_order_relaxed) && ctx.lr == kShadowPassSettingReturn;
  const uint32_t settings = ctx.r3.u32, stack = ctx.r4.u32, thread_block = ctx.r13.u32;
  __imp__sub_828E1080(ctx, base);
  if (night) ctx.r3.u32 = 1;
  if (watch) {
    const bool skip = (ctx.r3.u32 & 0xFF) != 0;
    g_skip_setting.store(skip, std::memory_order_relaxed);
    // Where the value comes from, at every change of it or of the layers: the render thread's
    // settings stack (sub_82335950: the guest thread's id -> a stack), its layers and which of them
    // set SkipShadowMapUnlessCockpit (ID 34) and EnvMapFrequencyScale (ID 29).
    static std::string last;
    const std::string stack_text = DescribeStack(base, settings, stack);
    const std::string key = std::to_string(skip) + stack_text;
    if (key != last) {
      last = key;
      const uint32_t thread = Load32(base, Load32(base, thread_block + 256) + 332);
      REXLOG_INFO("[car shadow] SkipShadowMapUnlessCockpit {} on the render thread (guest thread {:X}): {}",
                  skip ? 1 : 0, thread, stack_text);
    }
  }
#else
  __imp__sub_828E1080(ctx, base);
  if (night) ctx.r3.u32 = 1;
#endif
}

namespace {

// Tokyo Circuit: the flat sun shadow knows nothing of the track, and
// at this track's 12 degree sun a far car's reaches several metres, in the tunnel and in the buildings' shade
// too. The road there shows the maps' shadows only where the sun reaches, so the flat one is left out; the
// soft blob under each car is drawn elsewhere and stays.
constexpr uint32_t kRaceSettings = 0x82DC383C;  // -> +0x1BC + 4: the race's track id
constexpr uint32_t kRaceTrackId = 0x1BC + 4;
constexpr uint32_t kTokyoCircuit = 656;

bool NoFlatSunShadow(const uint8_t* base) {





  uint32_t settings;
  std::memcpy(&settings, base + kRaceSettings, 4);
  settings = __builtin_bswap32(settings);
  if (settings < 0x00100000u || settings >= 0xE0000000u || (settings & 3)) return false;
  uint32_t track;
  std::memcpy(&track, base + settings + kRaceTrackId, 4);
  return __builtin_bswap32(track) == kTokyoCircuit;
}

}  // namespace

REX_HOOK_RAW(sub_82312F60) {
  // The listed cars' wheels moved into their arches before any of them is drawn (game\wheel_fix.cpp).
  fm4::wheel_fix::BeforePlayback(base, ctx.r3.u32);
  // The driver view's wheel and column pieces (game\driver_view.cpp).
  const fm4::driver_view::Playback playback(base, ctx.r3.u32, ctx.r5.u32);
  fm4::driver_view::ColumnBeforePlayback(ctx, base);
  // CAR DETAIL: the close-up cabin's light for a car seen from outside (game\car_detail.cpp).
  const fm4::car_detail::CabinLightScope cabin_light(base, ctx.r5.u32);
  // The caller uses no return value (0x82312F60's one call, then r30's view flags).
  if (ctx.r5.u32 && (base[ctx.r5.u32 + 588] & 0x08) && NoFlatSunShadow(base)) return;
#if FM4EVER_DEV_TOOLS
  if (g_on.load(std::memory_order_relaxed)) {
    const uint32_t presentation = ctx.r3.u32, view = ctx.r5.u32;
    if (base[presentation + 0x6F8] && (base[view + 588] & 0x08)) {
      g_focus_in_flat_pass.fetch_add(1, std::memory_order_relaxed);
      t_focus_shadow_view = true;
      __imp__sub_82312F60(ctx, base);
      t_focus_shadow_view = false;
      return;
    }
  }
#endif
  __imp__sub_82312F60(ctx, base);
}

REX_HOOK_RAW(sub_82312888) {
#if FM4EVER_DEV_TOOLS
  const bool watch = t_focus_shadow_view && ctx.lr == kPartPlaybackReturn;
  __imp__sub_82312888(ctx, base);
  if (!watch || !ctx.r3.u32) return;
  const std::string name = PartName(base, ctx.r3.u32);
  std::lock_guard lock(g_parts_mutex);
  g_parts_window.insert(name);
  if (g_parts_seen.insert(name).second) {
    REXLOG_INFO("[car shadow] the followed car's part '{}' is drawn into the flat sun shadow", name);
  }
#else
  __imp__sub_82312888(ctx, base);
#endif
}

REX_HOOK_RAW(sub_822F8B10) {
#if FM4EVER_DEV_TOOLS
  const uint32_t world = ctx.r3.u32;
  const bool watch = g_on.load(std::memory_order_relaxed);
  const uint8_t before = watch ? base[world + 2549] : 0;
  __imp__sub_822F8B10(ctx, base);
  if (watch && !before && base[world + 2549]) {
    REXLOG_INFO("[car shadow] the world {:08X} is ready (track load); its one-time message is queued",
                world);
  }
#else
  __imp__sub_822F8B10(ctx, base);
#endif
}
