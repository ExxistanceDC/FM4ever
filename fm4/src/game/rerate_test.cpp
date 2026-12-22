// Unit test of the one-off re-rate's pure parts (game\rerate_math.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_rerate_test
//   out\fm4\fm4_rerate_test.exe        (exit code 0 = every case passed)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "app/rerate_percent_layout.h"
#include "game/rerate_math.h"

using namespace fm4::rerate;

namespace {

int g_failed = 0;

void Expect(const char* what, bool ok) {
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s\n", what);
}

void TestColumnNames() {
  const std::vector<std::string> a = ColumnNames(
      "CREATE TABLE [Profile0_Career_Garage]  (\n[Id] INTEGER PRIMARY KEY \n,[CarId] INT\n,\"PerformanceIndex\" REAL, "
      "`ClassID` INT DEFAULT (0), Plain REAL, PRIMARY KEY (Id), UNIQUE (CarId), CONSTRAINT x CHECK (Plain > 0))");
  Expect("column names", a == std::vector<std::string>({"Id", "CarId", "PerformanceIndex", "ClassID", "Plain"}));
  Expect("no column list", ColumnNames("CREATE TABLE x").empty());
  Expect("odd names left out", ColumnNames("CREATE TABLE t ([a b] INT, c INT)") == std::vector<std::string>({"c"}));
}

void TestFraction() {
  WorkModel m;
  m.total = 400;
  m.car_ms = 20.0;
  Expect("starts at 0", Fraction(m) == 0.0);
  // 400 cars x 20 ms = 8 s, no save between (under 15 s), one last save of 0.065 x 400 x 20 = 520 ms.
  m.done = 200;
  const double half = Fraction(m);
  Expect("half the cars", half > 0.46 && half < 0.48);
  m.done = 400;
  const double cars_done = Fraction(m);
  Expect("cars done, the save left", cars_done > 0.93 && cars_done < 0.94);
  m.in_save = true;
  m.save_elapsed_ms = 10000.0;  // a save running far past its estimate: held below its end
  const double saving = Fraction(m);
  Expect("in the save, below 1", saving > cars_done && saving < 0.999);
  m.in_save = false;
  m.saves_done = 1;
  m.save_ms = 520.0;
  Expect("never 1", Fraction(m) <= 0.995);
  // Resumed: 100 cars rated before a quit count as done from the start.
  WorkModel r;
  r.total = 400;
  r.done = 100;
  r.resumed = 100;
  Expect("resumed start", Fraction(r) > 0.23 && Fraction(r) < 0.24);
  // A long pass: saves between counted in the whole.
  WorkModel l;
  l.total = 2000;
  l.car_ms = 60.0;  // 120 s of cars; a save of ~7.8 s: one every 78 s of work
  Expect("interval scales with the save", SaveIntervalMs(l) > 77999.0 && SaveIntervalMs(l) < 78001.0);
  l.done = 1000;
  const double long_half = Fraction(l);
  Expect("long pass, half the cars", long_half > 0.46 && long_half < 0.48);
  l.done = 0;
  Expect("long pass, one save between", Fraction(l) == 0.0);
  WorkModel s;
  s.total = 417;
  s.car_ms = 18.0;
  Expect("small save, the least interval", SaveIntervalMs(s) == 15000.0);
  s.fixed_interval = true;
  s.save_every_ms = 2000.0;
  Expect("fixed interval", SaveIntervalMs(s) == 2000.0);
  Expect("empty garage", Fraction(WorkModel{}) == 0.0);
}

void TestResumeLines() {
  // The date field as plain tokens (day1, day2): the line format takes any word there.
  const std::string line = ProgressLine("day1", 352, 173, 417, 6291464, 0x52fdf7a1cee0de72ull);
  Expect("line text", line == "rerate-progress day1 after-id 352 cars 173 of 417 save 6291464 52fdf7a1cee0de72");
  const ResumePoint p = LastResumePoint("garbage\n" + line + "\n");
  Expect("parsed", p.valid && p.after_id == 352 && p.done == 173 && p.total == 417 && p.bytes == 6291464 &&
                       p.hash == 0x52fdf7a1cee0de72ull);
  const ResumePoint last = LastResumePoint(
      line + "\n" + ProgressLine("day2", 900, 300, 417, 6291464, 1) + "\r\n");
  Expect("the last one", last.valid && last.after_id == 900 && last.done == 300 && last.hash == 1);
  const ResumePoint negative = LastResumePoint(ProgressLine("day2", -5, 0, 10, 1, 2));
  Expect("negative id", negative.valid && negative.after_id == -5);
  Expect("none", !LastResumePoint("rerated-after-tire-grip-fix day1 417 cars, 0 changed\n").valid);
  Expect("broken", !LastResumePoint("rerate-progress day1 after-id x cars 1 of 2 save 3 4\n").valid);
  Expect("done over total", !LastResumePoint("rerate-progress d after-id 1 cars 5 of 2 save 3 4\n").valid);
}

void TestMarks() {
  const char* all = "rerated-after-tire-grip-fix";
  const char* trim = "rerated-after-port-trims-1";
  const std::string first = "rerated-after-tire-grip-fix day1 417 cars, 0 changed\n";
  const std::string both = first + "rerated-after-port-trims-1 day2 2 cars, 2 changed\r\n";
  Expect("mark found", HasMark(first, all) && HasMark(both, trim) && HasMark("x\r\nrerated-after-port-trims-1", trim));
  Expect("mark needs its own word", !HasMark("rerated-after-port-trims-10 day 1 cars, 0 changed\n", trim));
  Expect("progress is no mark", !HasMark(ProgressLine("day1", 3, 1, 2, 3, 4), all));
  Expect("fresh profile: all", DuePass("", false, all, trim) == PassKind::kAll);
  Expect("progress only: all", DuePass(ProgressLine("day1", 3, 1, 2, 3, 4) + "\n", false, all, trim) == PassKind::kAll);
  Expect("first pass done: trimmed", DuePass(first, false, all, trim) == PassKind::kTrimmed);
  Expect("both done: none", DuePass(both, false, all, trim) == PassKind::kNone);
  Expect("trim mark alone: all", DuePass("rerated-after-port-trims-1 day2 2 cars, 2 changed\n", false, all, trim) ==
                                     PassKind::kAll);
  Expect("forced: all", DuePass(both, true, all, trim) == PassKind::kAll);
}

void TestHashAndChunks() {
  Expect("fnv empty", Fnv1a("", 0) == 0xcbf29ce484222325ull);
  Expect("fnv a", Fnv1a("a", 1) == 0xaf63dc4c8601ec8cull);
  Expect("fnv continued", Fnv1a("b", 1, Fnv1a("a", 1)) == Fnv1a("ab", 2));
  Expect("chunk at 18 ms", ChunkCars(18.0, 1500.0) == 83);
  Expect("chunk floor", ChunkCars(1000.0, 1500.0) == 8);
  Expect("chunk ceiling", ChunkCars(0.5, 1500.0) == 256);
}

bool Near(float a, float b) { return a > b - 0.05f && a < b + 0.05f; }

void TestPercentPlace() {
  namespace rp = fm4::rerate_percent;
  // 16:9 in a 1280x720 window: the ring (the 405 capture's) 50 px tall, centred at 640, 591.5.
  const rp::Place a = rp::PlaceOf(0.48047f, 0.78681f, 0.51953f, 0.85625f, 16.0f / 9.0f, 1280.0f, 720.0f, false);
  Expect("16:9 place", a.ok && Near(a.centre_x, 640.0f) && Near(a.cap, 7.75f) && Near(a.cap_top, 591.5f - 3.875f));
  // 2560x1440: 15.5 px capitals about y 1183.
  const rp::Place b = rp::PlaceOf(0.48047f, 0.78681f, 0.51953f, 0.85625f, 16.0f / 9.0f, 2560.0f, 1440.0f, false);
  Expect("1440p place", b.ok && Near(b.centre_x, 1280.0f) && Near(b.cap, 15.5f) && Near(b.cap_top + b.cap * 0.5f, 1183.0f));
  // A 16:9 frame letterboxed in a 3440x1440 window: pillars of 440 px each side.
  const rp::Place c = rp::PlaceOf(0.48047f, 0.78681f, 0.51953f, 0.85625f, 16.0f / 9.0f, 3440.0f, 1440.0f, true);
  Expect("letterboxed place", c.ok && Near(c.centre_x, 1720.0f) && Near(c.cap, 15.5f));
  // A 16:10 frame letterboxed in a 16:9 window: bars top and bottom.
  const rp::Place d = rp::PlaceOf(0.4f, 0.5f, 0.6f, 0.6f, 1.6f, 1280.0f, 720.0f, true);
  Expect("bars place", d.ok && Near(d.centre_x, 640.0f) && Near(d.cap_top + d.cap * 0.5f, 0.55f * 720.0f));
  Expect("no ring", !rp::PlaceOf(0.5f, 0.5f, 0.5f, 0.6f, 1.7f, 100.0f, 100.0f, false).ok);
  Expect("percent 0", rp::Percent(0.0) == 0 && rp::Percent(-1.0) == 0);
  Expect("percent 34", rp::Percent(0.3449) == 34);
  Expect("percent never 100", rp::Percent(0.995) == 99 && rp::Percent(1.0) == 99);
}

void TestScreen() {
  // The estimate: half the patches merged at the default pace, no re-rate due.
  ScreenState s;
  s.first_patch_ms = 0.0;
  s.now_ms = 4000.0;
  s.patches = 200;
  s.patches_done = 100;
  const double left = RemainingMs(s);
  Expect("merge half, not due", left > 4000.0 + kRestMs && left < 4000.0 + 2.0 * kRestMs + 100.0);
  // Due, 400 cars guessed: their time on top.
  s.pass_due = true;
  s.cars_guess = 400;
  Expect("merge half, due", RemainingMs(s) > left + 400.0 * kCarMs);
  // A slower PC (80 ms a patch): everything twice as long.
  ScreenState slow = s;
  slow.now_ms = 8000.0;
  Expect("slower pace", RemainingMs(slow) > 1.9 * RemainingMs(s));
  // In the profile's read: never below a tenth of it.
  ScreenState rest;
  rest.first_patch_ms = 0.0;
  rest.patches = 200;
  rest.patches_done = 200;
  rest.merge_end_ms = 8000.0;
  rest.now_ms = 8000.0 + 10.0 * kRestMs;
  Expect("rest floor", RemainingMs(rest) >= 0.1 * kRestMs);
  // Before the first patch: the list's time, then the patches at the guessed count.
  ScreenState pre;
  pre.now_ms = 1000.0;
  Expect("before the patches", RemainingMs(pre) > kPreMs - 1000.0 + kPatchesGuess * kPatchMs);
  // Advance: a straight line when the estimate is right, never back, never 1.
  double shown = 0.0, worst = 0.0;
  for (double t = 16.0; t <= 10000.0; t += 16.0) {
    const double before = shown;
    shown = Advance(shown, t, 16.0, 10000.0 - t);
    Expect("never back", shown >= before);
    worst = std::max(worst, std::abs(shown - t / 10000.0));
  }
  Expect("straight line", worst < 0.01);
  Expect("never 1", shown <= 0.995);
  // An estimate that doubles halfway: no stall, no jump.
  shown = 0.5;
  const double next = Advance(shown, 5000.0, 16.0, 10000.0);
  Expect("slower, still moving", next > shown && next - shown < 0.002);
  // Behind the time gone: catches up at most 10 % a second.
  Expect("catch-up", Advance(0.1, 5000.0, 100.0, 5000.0) <= 0.1 + 0.01 + (0.9 * 100.0 / 5000.0) + 1e-9);
}

}  // namespace

int main() {
  TestPercentPlace();
  TestScreen();
  TestColumnNames();
  TestFraction();
  TestResumeLines();
  TestMarks();
  TestHashAndChunks();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
