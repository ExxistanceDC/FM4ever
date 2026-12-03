// A bigger AI field, development build only. A probe,
// not the feature: it measures fields of up to 16 cars and either look, and shows how far more than 16
// gets. More than 16 overruns the game's 16-car arrays (the research lists them): two that stop the
// load are bypassed here, and the race then still aborts at the end of loading. Test runs only.
//
//   CForzaCommandLineParameters (static 0x82DC4570, constructor sub_823EA4A0): maxcars +0x51C (16; the
//     field is clamped to maxcars - 1 AI in sub_82492210 and sub_8248DF10, its only readers), maxaicars
//     +0x520 (11; the GAME OPTIONS spinner's limit), NumQuickRaceAICars +0x6B4 (11; Quick Race's AI).
//   sub_826DE348(name, count r4, splitscreen r5): the render scenario's name from the car count -
//     <= 1 "1-Car", <= 8 "8-Car", <= 12 "12-Car", else "16-Car" (crowd off, no visible damage, no live
//     reflection cube, the cheaper car shaders, half-rate bloom). Called by sub_826DEA68 (the race's
//     scenario, race r4: cars at +0x68, each car's slot index at +0x3074, +0x3102 set = not counted)
//     and sub_824D7C30.
//
// fm4_debug_ai_field = N (2-32) sets maxcars N and both AI limits N - 1; fm4_debug_ai_field_normal_look
// makes fields over 12 cars use the "12-Car" scenario (through game\grid_size.cpp's hook on sub_826DE348,
// which ENHANCEMENTS > GRID SIZE, the feature built from this probe, shares). Each race scenario then logs
// the race's cars and their slot indices ([ai field]). Both settings are developer cvars: in the end-user
// build they are constants (0, false), and the hooks only call through, so both builds connect the same
// hook set to fm4_game.dll's slots (scripts\build\hook_slots.py).
#include "game/ai_field_probe.h"

#include <cstdint>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>

#include "app/dev_tools.h"

FM4_DEV_CVAR_INT32(fm4_debug_ai_field, 0, "FM4",
                   "Test aid (development build): the race's car limit (maxcars) and "
                   "Quick Race's AI count set to this many cars and this many minus one. Up to 16 "
                   "is the game's own range; more than 16 overruns the game's 16-car arrays and the "
                   "race aborts at the end of loading, so test runs only (0 = the game's: 16 at "
                   "most, Quick Race 12)")
    .range(0, 32);
FM4_DEV_CVAR_BOOL(fm4_debug_ai_field_normal_look, false, "FM4",
                  "Test aid: races of more than 12 cars use the 12-car render scenario "
                  "(crowds, damage, the live reflection cube, the normal car shaders) instead of "
                  "the game's 16-car one");

REX_EXTERN(__imp__sub_826DEA68);
REX_EXTERN(__imp__sub_824770A0);
REX_EXTERN(__imp__sub_826A5948);

namespace fm4::ai_field_probe {
namespace {

constexpr uint32_t kMaxCars = 0x51C, kMaxAiCars = 0x520, kQuickRaceAiCars = 0x6B4;
constexpr uint32_t kRaceCars = 0x68, kRacePhase = 0x174;
constexpr uint32_t kCarSlot = 0x3074, kCarUncounted = 0x3102;
constexpr uint32_t kBucketCap = 0x76;

uint32_t Load32(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); }
void Store32(uint8_t* base, uint32_t a, uint32_t v) { rex::memory::store_and_swap<uint32_t>(base + a, v); }

}  // namespace

bool NormalLook() { return REXCVAR_GET(fm4_debug_ai_field_normal_look); }

void OnParams(uint8_t* base, uint32_t params) {
  const int32_t cars = REXCVAR_GET(fm4_debug_ai_field);
  if (cars < 2) return;
  REXLOG_INFO("[ai field] maxcars {} -> {}, maxaicars {} -> {}, Quick Race AI {} -> {}",
              Load32(base, params + kMaxCars), cars, Load32(base, params + kMaxAiCars), cars - 1,
              Load32(base, params + kQuickRaceAiCars), cars - 1);
  Store32(base, params + kMaxCars, uint32_t(cars));
  Store32(base, params + kMaxAiCars, uint32_t(cars - 1));
  Store32(base, params + kQuickRaceAiCars, uint32_t(cars - 1));
}

// The race's cars and their slot indices (after sub_826DEA68 chose the race's scenario).
void LogCars(const uint8_t* base, uint32_t race) {
  const uint32_t first = Load32(base, race + kRaceCars), last = Load32(base, race + kRaceCars + 4);
  if (last < first || last - first > 64 * 4) return;
  std::string slots;
  uint32_t counted = 0;
  for (uint32_t p = first; p < last; p += 4) {
    const uint32_t car = Load32(base, p);
    if (!car) continue;
    const bool uncounted = base[car + kCarUncounted] != 0;
    counted += !uncounted;
    slots += fmt::format(" {}{}", Load32(base, car + kCarSlot), uncounted ? "*" : "");
  }
  REXLOG_INFO("[ai field] race phase {}: {} cars ({} counted), slot indices:{}",
              Load32(base, race + kRacePhase), (last - first) / 4, counted, slots);
}

}  // namespace fm4::ai_field_probe

// sub_824770A0(bucket r3): a race setup's class bucket (4 of 0x78 bytes from setup +0x24); its player
// cap +0x76 is 16 (`stb` at 0x824770FC). sub_82490DE8 fills the AI slots in a loop that takes a car only
// while its bucket is under that cap, so a field over 16 never completes there (the game hangs while
// loading; seen); the probe raises the cap to the field.
REX_HOOK_RAW(sub_824770A0) {
  const uint32_t bucket = ctx.r3.u32;
  __imp__sub_824770A0(ctx, base);
  const int32_t cars = REXCVAR_GET(fm4_debug_ai_field);
  if (cars > 16 && bucket) base[bucket + fm4::ai_field_probe::kBucketCap] = uint8_t(cars);
}

// sub_826A5948(?, entries r4, count r5): one 8-byte entry per race object into its
// caller's stack message of 16 (sub_826A5F48 type 0x14 at r1+0x54, sub_826A6288 type
// 0x1D at r1+0x64), unbounded: with more than 16 cars it overwrites the caller's saved
// registers (sub_826A5F48 returned with r29-r31 = -1 and the race's setup crashed).
// The probe runs it into a bigger buffer below the stack and hands back the first 16.
REX_HOOK_RAW(sub_826A5948) {
  if (REXCVAR_GET(fm4_debug_ai_field) <= 16) {
    __imp__sub_826A5948(ctx, base);
    return;
  }
  using fm4::ai_field_probe::Load32;
  const uint32_t sp = ctx.r1.u32, entries = ctx.r4.u32, count = ctx.r5.u32;
  const uint32_t buffer = (sp - 0x400) & ~0xFu;  // 64 entries of 8 bytes, below the caller's frame
  ctx.r4.u64 = buffer;
  ctx.r1.u64 = buffer - 0x100;
  __imp__sub_826A5948(ctx, base);
  ctx.r1.u64 = sp;
  const uint32_t n = Load32(base, count);
  const uint32_t kept = n < 16 ? n : 16;
  std::memcpy(base + entries, base + buffer, kept * 8);
  fm4::ai_field_probe::Store32(base, count, kept);
  if (n > 16) REXLOG_INFO("[ai field] sub_826A5948 listed {} objects, the first 16 kept", n);
}

// sub_826DEA68(name r3, race r4, ...): the race's render scenario.
REX_HOOK_RAW(sub_826DEA68) {
  const uint32_t race = ctx.r4.u32;
  __imp__sub_826DEA68(ctx, base);
  if (REXCVAR_GET(fm4_debug_ai_field) >= 2 && race) fm4::ai_field_probe::LogCars(base, race);
}
