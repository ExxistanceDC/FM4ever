// Unit test of the race's mouse camera's rules (GitHub issue 81, game\race_mouse_camera_rules.h): the
// angle given to FM4's look, the game's gates, what the look's update returns, the test aid's schedule. Built only
// when asked for, then run:
//   cmake --build out\fm4 --target fm4_race_mouse_camera_test
//   out\fm4\fm4_race_mouse_camera_test.exe        (exit code 0 = every case passed)
#include <cmath>
#include <cstdio>

#include "game/race_mouse_camera_rules.h"

using namespace fm4::race_mouse_camera;

namespace {

int g_failed = 0, g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

bool Near(double a, double b, double tolerance = 1e-5) { return std::abs(a - b) <= tolerance; }

void TestAngle() {
  // The mouse's angle is the look's: + right, as the stick's LOOK RIGHT (atan2(1, 0) = +pi/2).
  Check(Near(GameAngle(0.0f), 0.0), "behind: 0");
  Check(Near(GameAngle(0.5f), 0.5) && Near(GameAngle(-0.5f), -0.5), "small angles unchanged");
  Check(Near(GameAngle(kPi / 2 + 0.01f), kPi / 2 + 0.01f), "past 90 degrees: unchanged");
  // Wrapped into (-pi, pi].
  Check(Near(GameAngle(2 * kPi + 0.3f), 0.3, 1e-4), "once round and more: wrapped");
  Check(GameAngle(-kPi + 1e-3f) > -kPi, "just past -pi: inside");
  // Kept off the cockpit cameras' eye steps (90, 135, 180 degrees, either way) by more than the game's 0.0002.
  const float steps[] = {kPi, -kPi, kPi / 2, -kPi / 2, 3 * kPi / 4, -3 * kPi / 4};
  bool clear = true;
  for (float s : steps) {
    for (float d : {-0.0002f, -0.0001f, 0.0f, 0.0001f, 0.0002f}) {
      const float a = GameAngle(s + d);
      float nearest = 10.0f;
      for (float t : steps) nearest = std::min(nearest, std::abs(a - t));
      clear = clear && nearest > 0.0002f;
    }
  }
  Check(clear, "the eye steps: never within 0.0002 rad of one");
  Check(Near(GameAngle(kPi / 2 + 0.0001f), kPi / 2 + 0.0005f, 1e-6) &&
            Near(GameAngle(kPi / 2 - 0.0001f), kPi / 2 + 0.0005f, 1e-6) &&
            Near(GameAngle(-kPi / 2 - 0.0002f), -kPi / 2 + 0.0005f, 1e-6),
        "the eye steps: the band's top");
  Check(Near(GameAngle(kPi), -kPi + 0.0005f, 1e-5) && Near(GameAngle(kPi - 0.0002f), -kPi + 0.0005f, 1e-5),
        "straight back: just past it, wrapped");
  // A sweep across a full turn moves only forwards (no jump back at a step).
  float last = GameAngle(-kPi + 0.001f);
  bool forwards = true;
  for (int i = 1; i < 62000; ++i) {
    const float a = GameAngle(-kPi + 0.001f + float(i) * 0.0001f);
    forwards = forwards && a >= last;
    last = a;
  }
  // The false end of a look: only while the mouse keeps driving it.
  Check(FalseLookEnd(true, true, false, false), "held: the look has not ended");
  Check(!FalseLookEnd(false, true, false, false), "just taken: the game's own start or end stays");
  Check(!FalseLookEnd(true, false, false, false), "let go: a real end");
  Check(!FalseLookEnd(true, true, true, false) && !FalseLookEnd(true, true, false, true), "look back: a real cut");
  Check(forwards, "a sweep round: the angle never goes back");
}

void TestGates() {
  Check(ModeHasLook(0) && ModeHasLook(2) && ModeHasLook(10) && ModeHasLook(0x12) && ModeHasLook(0x20) &&
            ModeHasLook(0x24),
        "the modes with looking round");
  Check(!ModeHasLook(1) && !ModeHasLook(3) && !ModeHasLook(0x13) && !ModeHasLook(0x21) && !ModeHasLook(0x22) &&
            !ModeHasLook(0x23),
        "the modes without (sub_822D5438's)");
  Check(kSplitScreenMode == 7, "split screen is mode 7");
}

void TestUpdateResult() {
  Check(!LookingAway(false, 3.0f) && !LookingAway(false, -1.0f), "the chase look: never looking away");
  Check(!LookingAway(true, 0.0f) && !LookingAway(true, kPi / 4) && !LookingAway(true, -kPi / 4),
        "the cockpit look: inside 45 degrees forward");
  Check(LookingAway(true, kPi / 4 + 0.01f) && LookingAway(true, -kPi / 2) && LookingAway(true, kPi),
        "the cockpit look: past 45 degrees looking away");
}

void TestSchedule() {
  const auto s = ParseSchedule("52:90,55:off,58:-135.5,61:180");
  Check(s.size() == 4, "four steps");
  Check(s.size() == 4 && Near(s[0].at, 52) && s[0].degrees && Near(*s[0].degrees, 90) && !s[1].degrees &&
            Near(*s[2].degrees, -135.5) && Near(s[3].at, 61),
        "the steps read");
  Check(StepAt(s, 10) == -1 && StepAt(s, 52) == 0 && StepAt(s, 54.9) == 0 && StepAt(s, 55) == 1 &&
            StepAt(s, 100) == 3,
        "the step in force");
  const auto bad = ParseSchedule("x:1,5,6:abc,7:,8:1e40,9:10,3:20,12:off");
  Check(bad.size() == 2 && Near(bad[0].at, 9) && !bad[1].degrees, "bad entries skipped, out of order skipped");
  Check(ParseSchedule("").empty(), "empty: none");
}

}  // namespace

int main() {
  TestAngle();
  TestGates();
  TestUpdateResult();
  TestSchedule();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
