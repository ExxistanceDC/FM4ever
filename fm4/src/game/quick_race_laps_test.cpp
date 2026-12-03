// Unit test of Quick Race's LAPS choices (game\quick_race_laps_choices.h) and the LT gate shared with
// the paint room's ROOM list (game\lt_gate.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_quick_race_laps_test
//   out\fm4\fm4_quick_race_laps_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <vector>

#include "game/lt_gate.h"
#include "game/quick_race_laps_choices.h"

using namespace fm4::quick_race_laps;
using fm4::LtGate;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

}  // namespace

int main() {
  // Every count of the disc's circuits (1 to 5) is in the list already: 18 choices, 1 to 75.
  for (int own = 1; own <= 5; ++own) {
    const std::vector<int> c = Choices(own);
    Expect("size, own in the list", (long long)c.size(), 18);
    Expect("own's place", c[size_t(IndexOf(c, own))], own);
  }
  const std::vector<int> base = Choices(0);
  Expect("size, no own count", (long long)base.size(), 18);
  Expect("first", base.front(), 1);
  Expect("tenth", base[9], 10);
  Expect("after 10", base[10], 15);
  Expect("last", base.back(), 75);

  // A count outside the list goes in at its place.
  const std::vector<int> c12 = Choices(12);
  Expect("size with 12", (long long)c12.size(), 19);
  Expect("12 after 10", c12[10], 12);
  Expect("15 after 12", c12[11], 15);
  Expect("12's index", IndexOf(c12, 12), 10);
  const std::vector<int> c90 = Choices(90);
  Expect("90 last", c90.back(), 90);

  // Index of a count not offered: the nearest below; below the first: the first.
  Expect("index of 12 without it", IndexOf(base, 12), 9);
  Expect("index of 0", IndexOf(base, 0), 0);
  Expect("index of 200", IndexOf(base, 200), 17);

  // Steps stop at the ends.
  Expect("step left at the start", Step(base, 0, -1), 0);
  Expect("step right at the end", Step(base, 17, 1), 17);
  Expect("step right", Step(base, 9, 1), 10);
  Expect("step left", Step(base, 10, -1), 9);
  Expect("step in an empty list", Step({}, 3, 1), 0);

  // Ascending everywhere.
  for (int own = 0; own <= 100; ++own) {
    const std::vector<int> c = Choices(own);
    for (size_t i = 1; i < c.size(); ++i) {
      if (c[i] <= c[i - 1]) {
        ++g_failed;
        std::printf("FAIL not ascending for own %d at %zu\n", own, i);
        break;
      }
    }
  }

  // LT held through A / B: no re-open until LT is let go, then a new press opens.
  {
    LtGate gate;
    Expect("first press opens", gate.Update(true, true), 1);
    gate.Closed();
    Expect("held after closing, the game's press: no open", gate.Update(true, true), 0);
    Expect("still held: no open", gate.Update(true, false), 0);
    Expect("held again with a press: no open", gate.Update(true, true), 0);
    Expect("let go: no open that frame", gate.Update(false, true), 0);
    Expect("a new press opens", gate.Update(true, true), 1);
    gate.Closed();
    Expect("released at once after closing", gate.Update(false, false), 0);
    Expect("then a press opens", gate.Update(true, true), 1);
    Expect("no press, armed: no open", gate.Update(false, false), 0);
  }

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
