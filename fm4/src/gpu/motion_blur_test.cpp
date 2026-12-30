// Unit test of PC GRAPHICS > MOTION BLUR's rules (gpu\motion_blur_rules.h): the scenes by the world's mode and
// camera, what each choice draws there, and an older settings file's values. Built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_motion_blur_test
//   out\fm4\fm4_motion_blur_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>

#include "gpu/motion_blur_rules.h"

using namespace fm4::motion_blur;

namespace {

int g_failed = 0, g_checks = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    std::printf("FAILED: %s\n", what.c_str());
    ++g_failed;
  }
}

constexpr Choice kAll[] = {Choice::kOff, Choice::kRacesOnly, Choice::kReplaysOnly, Choice::kOn};

// The table, off / races / replays / on.
void Row(const char* what, int32_t mode, int32_t camera, bool garage_photo, const bool (&want)[4]) {
  for (Choice c : kAll) {
    Check(Drawn(c, SceneOf(mode, camera, garage_photo)) == want[int(c)],
          std::string(what) + ", choice " + std::string(ValueOf(c)));
  }
}

}  // namespace

int main() {
  constexpr bool kDriving[4] = {false, true, false, true};
  constexpr bool kShown[4] = {false, false, true, true};
  constexpr bool kPhoto[4] = {true, true, true, true};
  // Driving, with every driving camera and whatever the camera reads (split screen, a frame before the first sync).
  for (int32_t camera : {0, 1, 2, 3, 4, 19, -1}) Row("driving", 2, camera, false, kDriving);
  // The race's end: the driver's camera first, then the cut to the scenes around the car.
  for (int32_t camera : {0, 1, 2, 3, 4, 19}) Row("the end, a driving camera", 3, camera, false, kDriving);
  for (int32_t camera : {12, 13, 14, 5, -1}) Row("the end, another camera", 3, camera, false, kShown);
  // A replay whatever its camera (the chase and cockpit cameras are a race's objects too).
  for (int32_t camera : {0, 1, 2, 3, 4, 12, 13, 14, 19, -1}) Row("a replay", 4, camera, false, kShown);
  Row("the pre-race scene", 0, 16, false, kShown);
  Row("the intro", 1, 15, false, kShown);
  Row("the countdown, the driver's camera", 1, 0, false, kShown);
  Row("the menus", -1, -1, false, kShown);
  // Photo mode is outside the setting: in a race or a replay, and in the garage. A race or replay soon after the garage's
  // photo mode is not one.
  Row("photo mode", 5, 18, false, kPhoto);
  Row("the garage's photo mode", -1, -1, true, kPhoto);
  Row("driving soon after the garage's photo mode", 2, 0, true, kDriving);
  Row("a replay soon after the garage's photo mode", 4, 12, true, kShown);
  // The values: each its own way back, and the switch of an older file.
  for (Choice c : kAll) Check(ChoiceOf(ValueOf(c)) == c, "a value reads back: " + std::string(ValueOf(c)));
  Check(ChoiceOf("true") == Choice::kOn, "an older file's ON");
  Check(ChoiceOf("false") == Choice::kOff, "an older file's OFF");
  Check(ValueOf(Choice::kOn) == "true" && ValueOf(Choice::kOff) == "false", "ON and OFF as an older FM4ever reads them");
  Check(ChoiceOf("") == Choice::kOn && ChoiceOf("sometimes") == Choice::kOn, "nothing or an unknown word: ON");
  Check(int(Choice::kOff) == 0 && int(Choice::kOn) == kChoices - 1, "the row's order: OFF first, ON last");
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
