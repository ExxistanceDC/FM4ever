// Tyre and engine smoke at frame rates above 60, and the
// development build's particle log (FM4_DEBUG_PARTICLE_LOG).
//
// What the game does (default.xex 0.0.4.8, from FM4ever's own analysis):
//   - sub_822CE0A0, CCarPresentation vtable slot 54: the tyre effects, once per tyre per frame;
//     f2 = the grass / dirt amount, f3 = the smoke / dust amount (smoke only above 0.3, 822CE278),
//     the flags (bit0 smoke, bit1 dust, bit2 grass, bit3 dirt) at [r1 + 0x9C] of its caller's frame.
//     [[r3+8]+0x1F58] nonzero = the NEW particle system (sub_822B4888 on the presentation's
//     handles), else the OLD one (sub_829A1E28, types 1-4).
//   - sub_82951530, slot 50: engine smoke, f1 = the amount; NEW +0x14F4 or OLD type 0.
//   - sub_822B4888 (NEW system r3, f1 = amount): makes floor([+0x148] + [[+0x48]+0x20] x [+0xF4] x
//     [+0xF0] x amount) particles, at most the ring's free room ([+0x30] capacity - [+0x34] count),
//     and keeps the fraction in +0x148. No dt: the amount is a per-frame value (measured: the same
//     mean per call at 60 and 120, so twice the sum a second at 120), so the smoke a second follows
//     the frame rate.
//   - sub_829A1E28 (OLD smoke system r3, r4 type, f1 amount): adds an emit rate to [+0x60] and
//     spawns one particle a step through sub_829A1B68 while it is >= 1 (no dt either).
//   - sub_82367378 (the particle presentation's Update, f1 = dt; reached from sub_822A61F0): ages,
//     moves and kills particles by dt (sub_823562A0 per NEW system).
//
// The fix: while the game loop runs above the vblank (loop_rate.cpp: FRAME RATE 120 / UNLIMITED),
// the amount the tyre and engine effects pass to the NEW system's emit is multiplied by
// min(1, dt x 60), dt the particle update's: the particles a second of the Xbox 360's 60 frames a
// second at any rate. On the vblank (60, or slower) it is untouched, as on the Xbox 360. The smoke
// threshold (the amount itself, above 0.3) and every one-shot burst (contact sparks, glass,
// backfire: not called from these two) stay as they are; motion and lifetime are dt-based already.
// The OLD system's emit is not changed (the benchmark replay never reaches it).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

#include <fmt/format.h>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

#include "game/loop_rate.h"

REX_EXTERN(__imp__sub_822CE0A0);  // CCarPresentation: tyre effects (this, f1, f2, f3, ..., flags)
REX_EXTERN(__imp__sub_82951530);  // CCarPresentation: engine smoke (this, f1 amount, f2)
REX_EXTERN(__imp__sub_822B4888);  // NEW system: emit (system, ..., f1 amount)
REX_EXTERN(__imp__sub_829A1E28);  // OLD smoke system: emit (system, type, f1 amount, ...)
REX_EXTERN(__imp__sub_829A1B68);  // OLD smoke system: add one particle (system, particle)
REX_EXTERN(__imp__sub_82367378);  // particle presentation: update (this, f1 dt)
REX_EXTERN(__imp__sub_823562A0);  // NEW system: update (system, f1 dt)

namespace {

enum Site { kNone, kTyre, kEngine };
// The continuous emitter whose call is in progress on this thread.
thread_local int t_site = kNone;

// The last particle update's dt (seconds; 0 before the first).
std::atomic<float> g_particle_dt{0.0f};

// The share of an emit amount kept: min(1, dt x 60) above the vblank, else 1.
float EmitScale() {
  if (!fm4::game::GameLoopAboveVblank()) return 1.0f;
  const float dt = g_particle_dt.load(std::memory_order_relaxed);
  return dt > 0.0f ? std::min(1.0f, dt * 60.0f) : 1.0f;
}

}  // namespace

#if FM4EVER_DEV_TOOLS
namespace {

uint32_t Load32(const uint8_t* base, uint32_t address) {
  return rex::memory::load_and_swap<uint32_t>(base + address);
}
float LoadFloat(const uint8_t* base, uint32_t address) {
  return rex::memory::load_and_swap<float>(base + address);
}

// The log: per second of particle time (the sum of the update's dt), per emitter.
bool LogOn() {
  static const bool on = std::getenv("FM4_DEBUG_PARTICLE_LOG") != nullptr;
  return on;
}

// The NEW system handles in a CCarPresentation (the loader sub_82955008's names).
constexpr struct {
  uint32_t offset;
  const char* name;
} kHandles[] = {{0x14F4, "EngineSmoke"}, {0x14F8, "Backfire"}, {0x14FC, "TireSmoke"},
                {0x1500, "Dust"},        {0x1504, "Dirt"},     {0x1508, "Grass"},
                {0x150C, "Sparks"},      {0x1510, "Glass"}};
// The OLD smoke system's definitions by type (Media\Effects\particles.xml <smoke>).
const char* const kOldTypes[] = {"engine_smoke", "tire_smoke", "tire_dust", "tire_grass", "tire_dirt"};

const char* SiteName(int site) { return site == kTyre ? "tyre" : site == kEngine ? "engine" : "other"; }

thread_local uint64_t* t_old_spawned = nullptr;  // the OLD emit in progress: its spawn counter

struct Emit {
  uint64_t calls = 0, requested = 0, spawned = 0;
  double amount = 0, passed = 0, rate_scale = 0;
};
struct Alive {
  uint64_t sum = 0;
  uint32_t max = 0, capacity = 0;
};
struct Tyre {
  uint64_t calls = 0, new_system = 0, old_system = 0, skipped = 0;
  uint64_t bits[4] = {};
  double f2 = 0, f3 = 0, f3_scaled = 0;
};

std::mutex g_mutex;
std::unordered_map<uint32_t, const char*> g_names;  // NEW system -> effect name
std::map<std::string, Emit> g_emits;               // this second's, by "site/effect/system"
std::map<std::string, Alive> g_alive;              // this second's, by effect
Tyre g_tyre;
uint64_t g_engine_calls = 0;
// The clock: the dt of the first particle presentation's updates.
uint32_t g_clock_owner = 0, g_other_updates = 0;
double g_clock = 0, g_dt_min = 0, g_dt_max = 0, g_dt_sum = 0;
int64_t g_second = 0;
uint64_t g_frames = 0;

void NameHandles(const uint8_t* base, uint32_t car) {
  for (const auto& h : kHandles) {
    const uint32_t system = Load32(base, car + h.offset);
    if (system) g_names[system] = h.name;
  }
}

const char* SystemName(uint32_t system) {
  const auto it = g_names.find(system);
  return it == g_names.end() ? "unnamed" : it->second;
}

// One second of the clock: its lines, then the counters start again.
void Flush() {
  const double mean = g_frames ? g_dt_sum / double(g_frames) : 0;
  REXLOG_INFO("[particles] t={} frames={} dt_ms={:.3f} dt_min_ms={:.3f} dt_max_ms={:.3f}", g_second,
              g_frames, mean * 1e3, g_dt_min * 1e3, g_dt_max * 1e3);
  if (g_tyre.calls) {
    REXLOG_INFO("[particles] t={} key=tyre-calls calls={} new={} old={} skipped={} smoke={} dust={} "
                "grass={} dirt={} f2={:.4f} f3={:.4f} f3_scaled={:.4f}",
                g_second, g_tyre.calls, g_tyre.new_system, g_tyre.old_system, g_tyre.skipped,
                g_tyre.bits[0], g_tyre.bits[1], g_tyre.bits[2], g_tyre.bits[3], g_tyre.f2, g_tyre.f3,
                g_tyre.f3_scaled);
  }
  if (g_engine_calls) REXLOG_INFO("[particles] t={} key=engine-calls calls={}", g_second, g_engine_calls);
  for (const auto& [key, e] : g_emits) {
    REXLOG_INFO("[particles] t={} key={} calls={} amount={:.4f} passed={:.4f} requested={} spawned={} "
                "rate_scale={:.4f}",
                g_second, key, e.calls, e.amount, e.passed, e.requested, e.spawned,
                e.calls ? e.rate_scale / double(e.calls) : 0.0);
  }
  for (const auto& [name, a] : g_alive) {
    REXLOG_INFO("[particles] t={} key=alive/{} alive_per_frame={:.1f} max_one_system={} capacity={}",
                g_second, name, g_frames ? double(a.sum) / double(g_frames) : 0.0, a.max, a.capacity);
  }
  g_emits.clear();
  g_alive.clear();
  g_tyre = {};
  g_engine_calls = 0;
  g_frames = 0;
  g_dt_sum = g_dt_min = g_dt_max = 0;
}

void Tick(uint32_t presentation, double dt) {
  std::lock_guard lock(g_mutex);
  if (!g_clock_owner) {
    g_clock_owner = presentation;
    REXLOG_INFO("[particles] clock: particle presentation {:08X}", presentation);
  }
  if (presentation != g_clock_owner) {
    // A new presentation (a new scene): it takes the clock after a few updates without the old one.
    if (++g_other_updates < 4) return;
    REXLOG_INFO("[particles] clock: particle presentation {:08X} (was {:08X})", presentation,
                g_clock_owner);
    g_clock_owner = presentation;
  }
  g_other_updates = 0;
  if (!(dt > 0)) return;
  g_clock += dt;
  ++g_frames;
  g_dt_sum += dt;
  g_dt_min = g_frames == 1 ? dt : std::fmin(g_dt_min, dt);
  g_dt_max = std::fmax(g_dt_max, dt);
  const int64_t second = int64_t(std::floor(g_clock));
  if (second != g_second) {
    Flush();
    g_second = second;
  }
}

void NoteTyreCall(const PPCContext& ctx, const uint8_t* base) {
  const uint32_t car = ctx.r3.u32;
  const uint32_t flags = Load32(base, ctx.r1.u32 + 0x9C);
  const uint32_t owner = Load32(base, car + 8);
  const bool new_system = owner && base[owner + 0x1F58];
  std::lock_guard lock(g_mutex);
  NameHandles(base, car);
  ++g_tyre.calls;
  if (Load32(base, car + 0x6F4) & 0x80000000u) ++g_tyre.skipped;
  ++(new_system ? g_tyre.new_system : g_tyre.old_system);
  for (int i = 0; i < 4; ++i) g_tyre.bits[i] += (flags >> i) & 1;
  g_tyre.f2 += ctx.f2.f64;
  g_tyre.f3 += ctx.f3.f64;
  g_tyre.f3_scaled += ctx.f3.f64 * EmitScale();
}

}  // namespace
#endif

REX_HOOK_RAW(sub_822CE0A0) {
#if FM4EVER_DEV_TOOLS
  if (LogOn()) NoteTyreCall(ctx, base);
#endif
  const int site = t_site;
  t_site = kTyre;
  __imp__sub_822CE0A0(ctx, base);
  t_site = site;
}

REX_HOOK_RAW(sub_82951530) {
#if FM4EVER_DEV_TOOLS
  if (LogOn()) {
    std::lock_guard lock(g_mutex);
    NameHandles(base, ctx.r3.u32);
    ++g_engine_calls;
  }
#endif
  const int site = t_site;
  t_site = kEngine;
  __imp__sub_82951530(ctx, base);
  t_site = site;
}

REX_HOOK_RAW(sub_822B4888) {
  const float amount = float(ctx.f1.f64);
  // Only the continuous emitters' amounts; a burst called from anywhere else keeps its count.
  if (t_site != kNone) {
    const float scale = EmitScale();
    if (scale < 1.0f) ctx.f1.f64 = double(amount * scale);
  }
#if FM4EVER_DEV_TOOLS
  if (LogOn()) {
    const uint32_t system = ctx.r3.u32;
    const float passed = float(ctx.f1.f64);
    const uint32_t definition = Load32(base, system + 0x48);
    const float rate_scale = LoadFloat(base, system + 0xF4);
    // The game's own arithmetic (822B48DC-822B4968), in single precision.
    const float density = LoadFloat(base, definition + 0x20) * rate_scale * LoadFloat(base, system + 0xF0);
    const float total = std::fma(density, passed, LoadFloat(base, system + 0x148));
    const int64_t requested = total > 0 ? int64_t(total) : 0;
    const uint32_t count_before = Load32(base, system + 0x34);
    __imp__sub_822B4888(ctx, base);
    const uint32_t count_after = Load32(base, system + 0x34);
    std::lock_guard lock(g_mutex);
    Emit& e = g_emits[fmt::format("{}/{}/new", SiteName(t_site), SystemName(system))];
    ++e.calls;
    e.amount += amount;
    e.passed += passed;
    e.requested += uint64_t(requested);
    e.spawned += count_after >= count_before ? count_after - count_before : 0;
    e.rate_scale += rate_scale;
    return;
  }
#endif
  __imp__sub_822B4888(ctx, base);
}

REX_HOOK_RAW(sub_829A1E28) {
#if FM4EVER_DEV_TOOLS
  if (LogOn()) {
    const uint32_t type = ctx.r4.u32;
    const float amount = float(ctx.f1.f64);
    uint64_t spawned = 0;
    uint64_t* const outer = t_old_spawned;
    t_old_spawned = &spawned;
    __imp__sub_829A1E28(ctx, base);
    t_old_spawned = outer;
    std::lock_guard lock(g_mutex);
    const std::string name = type < 5 ? kOldTypes[type] : fmt::format("type{}", type);
    Emit& e = g_emits[fmt::format("{}/{}/old", SiteName(t_site), name)];
    ++e.calls;
    e.amount += amount;
    e.passed += amount;
    e.spawned += spawned;
    e.requested += spawned;
    e.rate_scale += 1.0;
    return;
  }
#endif
  __imp__sub_829A1E28(ctx, base);
}

REX_HOOK_RAW(sub_829A1B68) {
#if FM4EVER_DEV_TOOLS
  if (t_old_spawned) ++*t_old_spawned;
#endif
  __imp__sub_829A1B68(ctx, base);
}

REX_HOOK_RAW(sub_82367378) {
  const uint32_t presentation = ctx.r3.u32;
  const double dt = ctx.f1.f64;
  if (dt > 0) g_particle_dt.store(float(dt), std::memory_order_relaxed);
  __imp__sub_82367378(ctx, base);
#if FM4EVER_DEV_TOOLS
  if (LogOn()) Tick(presentation, dt);
#else
  (void)presentation;
#endif
}

REX_HOOK_RAW(sub_823562A0) {
#if FM4EVER_DEV_TOOLS
  if (LogOn()) {
    const uint32_t system = ctx.r3.u32;
    __imp__sub_823562A0(ctx, base);
    const uint32_t count = Load32(base, system + 0x34);
    std::lock_guard lock(g_mutex);
    Alive& a = g_alive[SystemName(system)];
    a.sum += count;
    if (count >= a.max) {
      a.max = count;
      a.capacity = Load32(base, system + 0x30);
    }
    return;
  }
#endif
  __imp__sub_823562A0(ctx, base);
}
