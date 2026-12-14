// Nine forward gears: the pure rules the hooks in
// game\nine_gears.cpp apply, kept here so game\nine_gears_test.cpp can check them without the game.
//
// Gear numbering of the game's gearbox: 0 reverse, 1..count-1 forward, 9 neutral, 10 "no request" (request
// bytes only), where count (reverse included) is at most 9. A car whose gearbox row says NumGears 10 gets a
// count of 10 in its dynamics' gearbox: forward gears 1..9 and neutral moved to index 10. Every rule below
// leaves a count of 9 or less exactly as the game has it.
#pragma once

#include <cstdint>

namespace fm4::nine_gears {

// The gearbox table's slots (reverse + nine forward) a nine-speed car uses; also its NumGears.
inline constexpr uint32_t kNineSpeedCount = 10;
// The game's own neutral index, and the request byte's "no request".
inline constexpr uint32_t kNeutral = 9;
inline constexpr uint32_t kNoRequest = 10;

constexpr bool IsNineSpeed(uint32_t count) { return count == kNineSpeedCount; }

// Neutral's gear index for a gearbox with `count` slots: 10 for a nine-speed car, 9 (the game's) otherwise.
constexpr uint32_t NeutralFor(uint32_t count) { return IsNineSpeed(count) ? kNineSpeedCount : kNeutral; }

// A compare's three bits, as `cmplwi gear, imm` / `cmpwi gear, imm` set them (gears are bytes: 0..255, so
// signed and unsigned agree).
struct Bits {
  bool lt, gt, eq;
};
constexpr Bits Compare(uint32_t gear, uint32_t imm) { return {gear < imm, gear > imm, gear == imm}; }
// The compare a "gear is neutral" test makes with `count` slots (the game's own: imm 9).
constexpr Bits NeutralCompare(uint32_t gear, uint32_t count) { return Compare(gear, NeutralFor(count)); }

// The dash's branch-free neutral test (`addi r10, gear, -9` ...): the difference it continues with.
constexpr uint32_t NeutralDifference(uint32_t gear, uint32_t count) { return gear - NeutralFor(count); }

// A direct gear request (manual modes) as the target gear it becomes: the game stores the request as is
// (after its own clamp), and 9 means neutral. A nine-speed car keeps a neutral request neutral (index 10);
// its ninth gear is reached by shifting up and down. Every other count: the request unchanged.
constexpr uint32_t RequestTarget(uint32_t request, uint32_t count) {
  return (IsNineSpeed(count) && (request & 0xFF) == kNeutral) ? kNineSpeedCount : request;
}

// The ninth ratio's carrier in the car data: the gearbox row's CVTShiftTime slot (car data +0xC7C), which a
// non-CVT gearbox leaves at -1.0. For a row with NumGears 10 the loader's value (the ninth ratio) is stored
// as -(8 + ratio): no row's CVT time is that low, and it survives any copy of the car data.
inline constexpr float kMarkerBase = 8.0f;
inline constexpr float kMinRatio = 0.1f, kMaxRatio = 6.0f;  // a ninth ratio outside this is ignored
constexpr float EncodeNinth(float ratio) { return -(kMarkerBase + ratio); }
constexpr bool IsNinthMarker(float value) {
  return value <= -(kMarkerBase + kMinRatio) && value >= -(kMarkerBase + kMaxRatio);
}
constexpr float DecodeNinth(float value) { return -value - kMarkerBase; }
// The car data builder (sub_828B1560) calls a gearbox a CVT when its CVT time is not -1.0 (car data +0x2CB0, which
// the gearbox init turns into the CVT mode: gear 1 held, the ratio sliding between first and top). A marker is not a
// CVT time: the test answers as for -1.0. Every other value keeps the game's answer.
constexpr bool CvtTestAsMinusOne(float cvt_time) { return IsNinthMarker(cvt_time); }

// The ninth ratio the gearbox runs: the stock ninth scaled by the eighth's tuning (tuned eighth over stock
// eighth), so the gear set keeps its stock step and the order never inverts; never below kMinRatio.
constexpr float NinthRatio(float tuned_eighth, float stock_eighth, float stock_ninth) {
  const float r = (stock_eighth > 0.0f) ? tuned_eighth * (stock_ninth / stock_eighth) : stock_ninth;
  return r < kMinRatio ? kMinRatio : r;
}

// The automatic's shift points for a nine-speed car (sub_8281FD88 fills them: shift-up = redline x 0.96 for gears
// 1..count-2, the redline for the top gear; shift-down of gear i = ratio i / ratio i-1 x gear i-1's shift-up x 0.85).
// The automatic shifts up on rpm alone, so an overdrive ninth was taken at eighth's 96 % point and the car settled
// slower in ninth. For a nine-speed car in the automatic: eighth shifts up only at the redline (the limiter), and ninth
// shifts down where eighth's old shift point falls in ninth, so the car drops back to eighth once ninth is slower.
// Everything else: unchanged.
struct ShiftPoints {
  bool change;
  float up8, down9;
};
constexpr ShiftPoints NineSpeedShiftPoints(uint32_t count, uint32_t mode, float redline, float up8, float ratio8,
                                           float ratio9, float down9) {
  if (!IsNineSpeed(count) || mode != 0 || !(ratio8 > 0.0f) || !(ratio9 > 0.0f) || !(redline > 0.0f)) {
    return {false, up8, down9};
  }
  return {true, redline, up8 * (ratio9 / ratio8)};
}

// The car-stats run's per-gear table holds nine entries (reverse..eighth): the count it loops to, capped.
inline constexpr uint32_t kStatsSlots = 9;
constexpr uint32_t StatsCount(uint32_t count) { return count > kStatsSlots ? kStatsSlots : count; }

}  // namespace fm4::nine_gears
