// Unit test of Quick Race's LAPS and GRID choices (Hot Lap's UNLIMITED;
// game\quick_race_laps_choices.h) and the LT gate shared with the paint
// room's ROOM list (game\lt_gate.h): built only when asked for, then run:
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
  // Every count from 1 to 75: the disc's circuits (1 to 5) are in it already.
  for (int own = 1; own <= 5; ++own) {
    const std::vector<int> c = Choices(own);
    Expect("size, own in the list", (long long)c.size(), 75);
    Expect("own's place", c[size_t(IndexOf(c, own))], own);
  }
  const std::vector<int> base = Choices(0);
  Expect("size, no own count", (long long)base.size(), 75);
  Expect("first", base.front(), 1);
  for (size_t i = 0; i < base.size(); ++i) Expect("every count", base[i], (long long)i + 1);
  Expect("last", base.back(), 75);
  Expect("18 offered", base[size_t(IndexOf(base, 18))], 18);

  // A track's own count inside the range is not doubled; one past the top goes in at its place.
  Expect("size with 12", (long long)Choices(12).size(), 75);
  Expect("size with 75", (long long)Choices(75).size(), 75);
  const std::vector<int> c90 = Choices(90);
  Expect("size with 90", (long long)c90.size(), 76);
  Expect("90 last", c90.back(), 90);
  Expect("75 before 90", c90[74], 75);

  // Index of a count not offered: the nearest below; below the first: the first.
  Expect("index of 12", IndexOf(base, 12), 11);
  Expect("index of 0", IndexOf(base, 0), 0);
  Expect("index of 200", IndexOf(base, 200), 74);

  // Steps stop at the ends.
  Expect("step left at the start", Step(base, 0, -1), 0);
  Expect("step right at the end", Step(base, 74, 1), 74);
  Expect("step right", Step(base, 9, 1), 10);
  Expect("step left", Step(base, 10, -1), 9);
  Expect("step in an empty list", Step({}, 3, 1), 0);

  // Steps of five go to the next multiple of five, the ends stay.
  auto at = [&](const std::vector<int>& c, int laps) { return IndexOf(c, laps); };
  Expect("13 +5", base[size_t(StepBy(base, at(base, 13), 1, 5))], 15);
  Expect("15 +5", base[size_t(StepBy(base, at(base, 15), 1, 5))], 20);
  Expect("13 -5", base[size_t(StepBy(base, at(base, 13), -1, 5))], 10);
  Expect("10 -5", base[size_t(StepBy(base, at(base, 10), -1, 5))], 5);
  Expect("4 -5: to 1", base[size_t(StepBy(base, at(base, 4), -1, 5))], 1);
  Expect("73 +5: to 75", base[size_t(StepBy(base, at(base, 73), 1, 5))], 75);
  Expect("75 +5 stays", StepBy(base, 74, 1, 5), 74);
  Expect("1 -5 stays", StepBy(base, 0, -1, 5), 0);
  Expect("a step of one", StepBy(base, 9, 1, 1), 10);
  Expect("75 +5 with 90: to 90", c90[size_t(StepBy(c90, 74, 1, 5))], 90);
  Expect("empty", StepBy({}, 0, 1, 5), 0);

  // A held direction: one on the press, ones after the delay, fives once held long; a tap moves one.
  {
    HeldSteps held;
    Expect("rest", held.Update(false, 0.0), 0);
    Expect("press: one", held.Update(true, 1.0), 1);
    Expect("held, before the delay", held.Update(true, 1.2), 0);
    Expect("held past the delay: one", held.Update(true, 1.41), 1);
    Expect("before the next repeat", held.Update(true, 1.45), 0);
    Expect("the next repeat: one", held.Update(true, 1.49), 1);
    Expect("held long: five", held.Update(true, 2.41), 5);
    Expect("before the next five", held.Update(true, 2.45), 0);
    Expect("the next five", held.Update(true, 2.51), 5);
    Expect("let go", held.Update(false, 2.6), 0);
    Expect("a new press: one", held.Update(true, 2.7), 1);
  }
  // 1 to 75 held at 60 frames a second: there in under 3 s, by ones first.
  {
    HeldSteps held;
    int index = 0;
    double reached = -1.0, fives_from = -1.0;
    for (int frame = 0; frame < 600 && reached < 0.0; ++frame) {
      const double now = frame / 60.0;
      const int size = held.Update(true, now);
      if (size == 5 && fives_from < 0.0) fives_from = base[size_t(index)];
      if (size) index = StepBy(base, index, 1, size);
      if (base[size_t(index)] == 75) reached = now;
    }
    Expect("1 to 75 held: reached", reached > 0.0, 1);
    Expect("1 to 75 held: under 3 s", reached < 3.0, 1);
    Expect("ones up past 10 before the fives", fives_from > 10.0, 1);
  }

  // GRID (the follow-up, GitHub issue 64): 2 to 16 cars, one at a time, shown as NUMBER OF OPPONENTS 1 to
  // 15; DEFAULT beside 11 (12 cars), MAX at 15 (16 cars).
  Expect("grid choices", kGridCount, 15);
  Expect("grid 2 first", kGridChoices[0], 2);
  Expect("grid MAX last", kGridChoices[kGridCount - 1], 16);
  for (int i = 1; i < kGridCount; ++i) Expect("grid one car a step", kGridChoices[i] - kGridChoices[i - 1], 1);
  Expect("shown: 2 cars = 1 opponent", Opponents(kGridChoices[0]), 1);
  Expect("shown: MAX = 15 opponents", Opponents(kGridChoices[kGridCount - 1]), 15);
  Expect("shown: DEFAULT = 11 opponents", Opponents(kGridDefaultCars), 11);
  Expect("DEFAULT is the Xbox 360's 12", kGridDefaultCars, 12);
  Expect("grid index of 2", GridIndexOf(2), 0);
  Expect("grid index of 12", GridIndexOf(12), 10);
  Expect("grid index of 14", GridIndexOf(14), 12);
  Expect("grid index of 16", GridIndexOf(16), 14);
  Expect("grid index of 0: 12", GridIndexOf(0), GridIndexOf(12));
  Expect("grid index of 1: 12", GridIndexOf(1), GridIndexOf(12));
  Expect("grid index of 20: 12", GridIndexOf(20), GridIndexOf(12));
  // The kept field: the setting's own number is no override; any other is.
  Expect("kept = setting 12", KeptGrid(12, 12), 0);
  Expect("kept = setting 15", KeptGrid(15, 15), 0);
  Expect("16 over setting 12", KeptGrid(16, 12), 16);
  Expect("12 under setting 16", KeptGrid(12, 16), 12);
  Expect("2 under setting 12", KeptGrid(2, 12), 2);
  Expect("8 under setting 14", KeptGrid(8, 14), 8);

  // Y DEFAULTS: LAPS to the track's own count, GRID to GRID SIZE's field (the row's opening number, kept = no
  // override); a point-to-point track's fixed LAPS stays.
  {
    const std::vector<int> c3 = Choices(3);
    const RowValues d = Defaults(c3, 3, IndexOf(c3, 40), false, 12);
    Expect("defaults: laps to own", c3[size_t(d.laps)], 3);
    Expect("defaults: GRID SIZE 12: grid 12", kGridChoices[d.grid], 12);
    Expect("defaults: GRID SIZE 14: grid 14", kGridChoices[Defaults(c3, 3, 0, false, 14).grid], 14);
    const int max = kGridChoices[kGridCount - 1];
    Expect("defaults: GRID SIZE MAX: grid MAX", kGridChoices[Defaults(c3, 3, 0, false, max).grid], 16);
    for (const int setting : {12, 14, 16}) {
      // As the row opens untouched (GridIndexOf(setting)), and kept it is no override.
      const int grid = Defaults(c3, 3, 0, false, setting).grid;
      Expect("defaults: the row's opening number", grid, GridIndexOf(setting));
      Expect("defaults kept: no override", KeptGrid(kGridChoices[grid], setting), 0);
    }
    const RowValues same = Defaults(c3, 3, IndexOf(c3, 3), false, 12);
    Expect("defaults at defaults: laps stay", c3[size_t(same.laps)], 3);
    const RowValues d90 = Defaults(c90, 90, 0, false, 12);
    Expect("defaults: own above 75", c90[size_t(d90.laps)], 90);
    const std::vector<int> one = {1};
    const RowValues p2p = Defaults(one, 1, 0, true, 14);
    Expect("point-to-point: laps stay 1", one[size_t(p2p.laps)], 1);
    Expect("point-to-point: GRID SIZE 14: grid 14", kGridChoices[p2p.grid], 14);
    Expect("no own count: laps stay", Defaults(base, 0, 17, false, 12).laps, 17);
  }

  // Hot Lap: UNLIMITED first, before 1, and the DEFAULT; a number ends the session after it.
  {
    const std::vector<int> hot = Choices(3, true);
    Expect("hot lap: size", (long long)hot.size(), 76);
    Expect("hot lap: UNLIMITED first", hot.front(), kUnlimited);
    Expect("hot lap: then 1", hot[1], 1);
    Expect("hot lap: 75 last", hot.back(), 75);
    Expect("hot lap: own 90 at its place", Choices(90, true).back(), 90);
    Expect("hot lap: 90 list size", (long long)Choices(90, true).size(), 77);
    Expect("quick race: no UNLIMITED", Choices(3, false).front(), 1);
    Expect("hot lap: default UNLIMITED", DefaultLaps(3, true), kUnlimited);
    Expect("quick race: default own", DefaultLaps(3, false), 3);
    // Opening: nothing chosen opens on UNLIMITED (Hot Lap) / the track's own (Quick Race); a held number on it.
    Expect("hot lap: opens on UNLIMITED", hot[size_t(IndexOf(hot, Opening(0, 3, true)))], kUnlimited);
    Expect("hot lap: opens on the held 5", hot[size_t(IndexOf(hot, Opening(5, 3, true)))], 5);
    Expect("quick race: opens on own", Opening(0, 3, false), 3);
    // Kept: UNLIMITED holds nothing (the default); the track's own count in Hot Lap is a choice; Quick Race as before.
    Expect("hot lap: UNLIMITED kept holds nothing", Chosen(kUnlimited, 3, true), 0);
    Expect("hot lap: own count kept is a choice", Chosen(3, 3, true), 3);
    Expect("hot lap: 10 kept", Chosen(10, 3, true), 10);
    Expect("quick race: own kept holds nothing", Chosen(3, 3, false), 0);
    Expect("quick race: 10 kept", Chosen(10, 3, false), 10);
    // The builder: no count passed for nothing chosen (the game's endless session), the number otherwise.
    Expect("hot lap builder: default passes no count", HotLapCount(0), 0);
    Expect("hot lap builder: UNLIMITED kept passes no count", HotLapCount(Chosen(kUnlimited, 3, true)), 0);
    Expect("hot lap builder: 2 kept passes 2", HotLapCount(Chosen(2, 2, true)), 2);
    Expect("hot lap builder: 7 kept passes 7", HotLapCount(Chosen(7, 2, true)), 7);
    // Steps: left at UNLIMITED stays (the end), right gives 1; left from 1 gives UNLIMITED; fives from it go to 5,
    // and down from 4 by fives reach UNLIMITED, the end.
    Expect("hot lap: left at UNLIMITED stays", StepBy(hot, 0, -1, 1), 0);
    Expect("hot lap: right from UNLIMITED: 1", hot[size_t(StepBy(hot, 0, 1, 1))], 1);
    Expect("hot lap: left from 1: UNLIMITED", hot[size_t(StepBy(hot, 1, -1, 1))], kUnlimited);
    Expect("hot lap: UNLIMITED +5: 5", hot[size_t(StepBy(hot, 0, 1, 5))], 5);
    Expect("hot lap: 4 -5: UNLIMITED", hot[size_t(StepBy(hot, IndexOf(hot, 4), -1, 5))], kUnlimited);
    // Y DEFAULTS in Hot Lap: back to UNLIMITED from any number, the track's own count included.
    Expect("hot lap defaults from 40", hot[size_t(Defaults(hot, 3, IndexOf(hot, 40), false, 12, true).laps)],
           kUnlimited);
    Expect("hot lap defaults from own", hot[size_t(Defaults(hot, 3, IndexOf(hot, 3), false, 12, true).laps)],
           kUnlimited);
    Expect("hot lap defaults at UNLIMITED", Defaults(hot, 3, 0, false, 12, true).laps, 0);
    const std::vector<int> hot0 = Choices(0, true);
    Expect("hot lap defaults, no own count", hot0[size_t(Defaults(hot0, 0, 9, false, 12, true).laps)], kUnlimited);
    // Ascending with UNLIMITED too.
    for (int own = 0; own <= 100; ++own) {
      const std::vector<int> c = Choices(own, true);
      for (size_t i = 1; i < c.size(); ++i) {
        if (c[i] <= c[i - 1]) {
          ++g_failed;
          std::printf("FAIL hot lap not ascending for own %d at %zu\n", own, i);
          break;
        }
      }
    }
  }

  // The dialog's rows: circuits LAPS (+ GRID in Quick Race); point-to-point GRID only in Quick Race; drag, soccer
  // and a point-to-point Hot Lap none.
  Expect("Quick Race circuit", int(RowsFor(true, true, -1)), int(Rows::kLapsAndGrid));
  Expect("Hot Lap circuit", int(RowsFor(false, true, -1)), int(Rows::kLaps));
  Expect("Quick Race point-to-point", int(RowsFor(true, false, 2)), int(Rows::kGridOnly));
  Expect("Hot Lap point-to-point", int(RowsFor(false, false, 2)), int(Rows::kNone));
  Expect("drag", int(RowsFor(true, false, 3)), int(Rows::kNone));
  Expect("soccer", int(RowsFor(true, false, 4)), int(Rows::kNone));
  Expect("unknown one-run track", int(RowsFor(true, false, -1)), int(Rows::kNone));
  // Rows: both selectable on a circuit; on point-to-point GRID (1) alone, up stays (the end sound).
  Expect("down from LAPS", StepRow(0, 1, 0, 1), 1);
  Expect("down at GRID stays", StepRow(1, 1, 0, 1), 1);
  Expect("up from GRID", StepRow(1, -1, 0, 1), 0);
  Expect("up at LAPS stays", StepRow(0, -1, 0, 1), 0);
  Expect("point-to-point: up at GRID stays", StepRow(1, -1, 1, 1), 1);
  Expect("point-to-point: down at GRID stays", StepRow(1, 1, 1, 1), 1);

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
