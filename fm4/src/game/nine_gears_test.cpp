// Unit test of the nine-gear rules (game\nine_gears_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_nine_gears_test
//   out\fm4\fm4_nine_gears_test.exe        (exit code 0 = every case passed)
// Every changed compare is checked against the game's own for every gearbox count up to 9 and every gear
// value a byte holds: the hooks must give the same answer there. Count 10 gets the nine-speed rules.
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "game/nine_gears_rules.h"

using namespace fm4::nine_gears;

namespace {

int g_failed = 0;
long g_checked = 0;

void Expect(bool ok, const char* what, long a = 0, long b = 0) {
  ++g_checked;
  if (ok) return;
  ++g_failed;
  if (g_failed <= 40) std::printf("FAIL %s (%ld, %ld)\n", what, a, b);
}

bool Same(Bits x, Bits y) { return x.lt == y.lt && x.gt == y.gt && x.eq == y.eq; }

}  // namespace

int main() {
  // Every count a game gearbox can have (0..9, and the clamp makes 9 the most), every gear byte value:
  // the neutral compare is the game's `cmplwi gear, 9`, the dash's difference is `gear - 9`, a request
  // is stored unchanged, and nothing is a nine-speed gearbox.
  for (uint32_t count = 0; count <= 9; ++count) {
    Expect(!IsNineSpeed(count), "legacy count is not a nine-speed gearbox", long(count));
    Expect(NeutralFor(count) == 9, "legacy neutral is 9", long(count));
    for (uint32_t gear = 0; gear <= 255; ++gear) {
      Expect(Same(NeutralCompare(gear, count), Compare(gear, 9)), "legacy compare = the game's", long(count),
             long(gear));
      // cmpwi (signed) on a byte value: the same bits.
      const bool slt = int32_t(gear) < 9, sgt = int32_t(gear) > 9;
      const Bits b = NeutralCompare(gear, count);
      Expect(b.lt == slt && b.gt == sgt && b.eq == (gear == 9), "legacy signed compare = the game's",
             long(count), long(gear));
      Expect(NeutralDifference(gear, count) == gear - 9u, "legacy dash difference = gear - 9", long(count),
             long(gear));
      Expect(RequestTarget(gear, count) == gear, "legacy request unchanged", long(count), long(gear));
    }
  }
  // Counts no gearbox reaches (above 10): treated as the game's too.
  for (uint32_t count = 11; count <= 255; ++count) {
    Expect(!IsNineSpeed(count) && NeutralFor(count) == 9, "count above 10 is not nine-speed", long(count));
  }

  // The nine-speed gearbox: neutral 10; ninth (9) is a gear.
  Expect(IsNineSpeed(10) && NeutralFor(10) == 10, "count 10 is nine-speed");
  for (uint32_t gear = 0; gear <= 255; ++gear) {
    const Bits b = NeutralCompare(gear, 10);
    Expect(b.eq == (gear == 10) && b.lt == (gear < 10) && b.gt == (gear > 10), "nine-speed compare", long(gear));
  }
  Expect(!NeutralCompare(9, 10).eq, "ninth is not neutral");
  Expect(NeutralDifference(10, 10) == 0, "dash: neutral at 10 -> 0");
  Expect(NeutralDifference(9, 10) != 0, "dash: ninth is a gear");
  for (uint32_t r = 0; r <= 8; ++r) Expect(RequestTarget(r, 10) == r, "nine-speed request 0..8 kept", long(r));
  Expect(RequestTarget(9, 10) == 10, "nine-speed neutral request -> neutral 10");
  Expect(RequestTarget(10, 10) == 10, "no request stays");

  // The ninth ratio's marker: the game's own CVT times are never markers; a ninth ratio survives the trip.
  const float legacy[] = {-1.0f, 1.0f, 0.0f, -0.5f, 2.0f, -7.9f, -8.0f, -8.05f, -14.5f};
  for (float v : legacy) Expect(!IsNinthMarker(v), "a game CVT time is not a marker", long(v * 100));
  const float ratios[] = {0.1f, 0.48f, 0.6566f, 0.8325f, 1.0f, 2.5f, 6.0f};
  for (float r : ratios) {
    const float m = EncodeNinth(r);
    Expect(IsNinthMarker(m), "marker recognised", long(r * 10000));
    Expect(std::fabs(DecodeNinth(m) - r) < 2e-6f, "marker decodes to the ratio", long(r * 10000));
  }

  // The CVT test: the game's own CVT times keep the game's answer (only -1.0 is "no CVT"); a marker reads as -1.0.
  const float cvt_times[] = {-1.0f, 1.0f, 0.0f, 0.5f, 2.0f, -0.99f, -1.01f, -7.9f, -8.05f, -14.5f, 100.0f};
  for (float v : cvt_times) Expect(!CvtTestAsMinusOne(v), "a game CVT time keeps the game's test", long(v * 100));
  for (float r : ratios) Expect(CvtTestAsMinusOne(EncodeNinth(r)), "a marker is no CVT", long(r * 10000));

  // The ninth gear follows the tuned eighth by the stock step; never below the minimum.
  Expect(std::fabs(NinthRatio(0.8325f, 0.8325f, 0.6566f) - 0.6566f) < 1e-6f, "stock eighth -> stock ninth");
  Expect(std::fabs(NinthRatio(1.0f, 0.8325f, 0.6566f) - 0.6566f / 0.8325f) < 1e-6f, "ninth follows the eighth");
  Expect(NinthRatio(0.48f, 0.8325f, 0.6566f) < 0.48f, "ninth stays below the eighth");
  Expect(NinthRatio(0.01f, 0.8325f, 0.6566f) == kMinRatio, "ninth clamped to the minimum");

  // The automatic's shift points: every count but 10, every mode, and degenerate inputs keep the game's values.
  {
    const float r8 = 0.8325f, r9 = 0.6566f, redline = 890.1f, up8 = 854.5f, down9 = 572.9f;
    for (uint32_t count = 0; count <= 255; ++count) {
      for (uint32_t mode = 0; mode <= 3; ++mode) {
        const ShiftPoints p = NineSpeedShiftPoints(count, mode, redline, up8, r8, r9, down9);
        const bool want = count == 10 && mode == 0;
        Expect(p.change == want, "shift points change only for a nine-speed automatic", long(count), long(mode));
        if (!want) Expect(p.up8 == up8 && p.down9 == down9, "shift points kept", long(count), long(mode));
      }
    }
    const ShiftPoints p = NineSpeedShiftPoints(10, 0, redline, up8, r8, r9, down9);
    Expect(p.up8 == redline, "eighth shifts up at the redline");
    Expect(std::fabs(p.down9 - up8 * r9 / r8) < 1e-3f, "ninth shifts down at eighth's old point");
    // The Jesko: redline 8,500 rpm, eighth's old point 8,160 rpm -> ninth down at 6,436 rpm.
    const float k = 9.549296f;
    const ShiftPoints j = NineSpeedShiftPoints(10, 0, 8500.0f / k, 8160.0f / k, r8, r9, 5470.0f / k);
    Expect(std::fabs(j.down9 * k - 6435.8f) < 1.0f, "the Jesko's ninth down at about 6,436 rpm", long(j.down9 * k));
    Expect(!NineSpeedShiftPoints(10, 0, redline, up8, 0.0f, r9, down9).change, "no ratio: unchanged");
    Expect(!NineSpeedShiftPoints(10, 0, 0.0f, up8, r8, r9, down9).change, "no redline: unchanged");
  }

  // The car-stats table: nine entries.
  for (uint32_t c = 0; c <= 9; ++c) Expect(StatsCount(c) == c, "stats count up to 9 unchanged", long(c));
  Expect(StatsCount(10) == 9, "stats count 10 -> 9");

  std::printf("%s: %ld checks, %d failed\n", g_failed ? "FAILED" : "passed", g_checked, g_failed);
  return g_failed ? 1 : 0;
}
