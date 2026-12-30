// The race's mouse camera, the pure part (GitHub issue 81; game\race_mouse_camera.cpp):
// what goes into FM4's look of a race camera, when it may, and the development build's
// scripted angles. No guest memory here, so race_mouse_camera_test.cpp checks it.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::race_mouse_camera {

constexpr float kPi = 3.14159265f;

// The look of a race camera (CCamFollow +0x108, CCamDriver / CCamHood / CCamBumperHigh +0xE4): its fields.
namespace look {
constexpr uint32_t kSnap = 0x00;      // byte: the cockpit, hood and bumper cameras' look (45-degree steps past 45)
constexpr uint32_t kCurrent = 0x04;   // float: the angle the camera has now (radians, + = looking right)
constexpr uint32_t kVelocity = 0x08;  // float: the chase cameras' spring towards the target
constexpr uint32_t kBack = 0x10;      // byte: LOOK STRAIGHT BACK held (the angle is pi then)
constexpr uint32_t kTarget = 0x14;    // float: the stick's direction, atan2(right - left, forward - back)
}  // namespace look

// The game's own gates on looking round, read from its data as its look read (sub_82386D78) reads them:
//   the game mode ([0x82DC3828] + 0x10): 1, 3, 0x13, 0x21-0x23 have no looking round (sub_822D5438);
//   split screen is mode 7: the keyboard is player 1's, and which of the two cameras is player 1's is not traced, so
//   the mouse camera stays out of split screen.
constexpr bool ModeHasLook(uint32_t mode) {
  return !(mode == 1 || mode == 3 || mode == 0x13 || (mode >= 0x21 && mode <= 0x23));
}
constexpr uint32_t kSplitScreenMode = 7;

// The cockpit, hood and bumper cameras move the eye for exactly 90, 135 and 180 degrees (to 0.0002 rad; sub_8268CF90,
// the game's look steps land on them). A mouse angle passing through one would jump the eye for that frame and back,
// so it is kept just off them: a little band round each (wider than the game's) becomes the band's top, so the angle
// never moves back as the mouse goes on (one step of 0.04 degrees at most).
inline float AwayFromEyeSteps(float angle) {
  constexpr float kSteps[] = {kPi, -kPi, kPi / 2, -kPi / 2, 3 * kPi / 4, -3 * kPi / 4};
  constexpr float kBelow = 0.0003f, kAbove = 0.0005f;
  for (float s : kSteps) {
    if (angle >= s - kBelow && angle <= s + kAbove) {
      angle = s + kAbove;
      break;
    }
  }
  return angle > kPi ? angle - 2.0f * kPi : angle;
}

// The look's read zeroes the camera's velocity for a frame when the stick starts or stops looking round (it sets the
// camera manager's counter, mgr + 0x7C): the road's speed blur, which follows that velocity, pauses for that frame. With
// the mouse holding the angle, the read finds the stick centered and the mouse's own angle in the target, so it calls
// every frame the end of a look. True for such a false end: the mouse drove this look at its last read and
// drives it now, and LOOK STRAIGHT BACK (whose start and end are real ones) did not change.
constexpr bool FalseLookEnd(bool driven_before, bool driven_now, bool back_before, bool back_now) {
  return driven_before && driven_now && back_before == back_now;
}

// The look's target from the mouse camera's angle (keyboard_pad TurnYaw: + turns the view right, as the right
// stick's LOOK RIGHT, whose action 12 makes the look's atan2 positive): in (-pi, pi], off the eye steps.
inline float GameAngle(float yaw) {
  float a = std::remainder(yaw, 2.0f * kPi);
  if (a <= -kPi) a += 2.0f * kPi;
  return AwayFromEyeSteps(a);
}

// What the look's update (sub_822BBCC0) returns for an angle it was given outright: the cockpit-style look (kSnap)
// says 1 past 45 degrees either way - its caller then tries the eye steps and marks the camera as looking away
// (cam+0x101 = 0) -, the chase cameras' 0.
constexpr bool LookingAway(bool snap, float current) {
  return snap && !(current >= -kPi / 4 && current <= kPi / 4);
}

// The development build's scripted angles (fm4_debug_mouse_camera): "seconds:degrees" or "seconds:off" entries,
// comma separated, in time order, seconds from the start. Between an entry and the next the camera is held at that
// angle (or let go). Bad entries are skipped.
struct Step {
  double at = 0.0;
  std::optional<float> degrees;  // none: let go
};
inline std::vector<Step> ParseSchedule(std::string_view text) {
  std::vector<Step> out;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    std::string entry(text.substr(0, comma));
    text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    const size_t colon = entry.find(':');
    if (colon == std::string::npos) continue;
    char* end = nullptr;
    const double at = std::strtod(entry.c_str(), &end);
    if (end != entry.c_str() + colon || !(at >= 0.0)) continue;
    const std::string value = entry.substr(colon + 1);
    Step step;
    step.at = at;
    if (value != "off") {
      const float degrees = std::strtof(value.c_str(), &end);
      if (value.empty() || end != value.c_str() + value.size() || !std::isfinite(degrees)) continue;
      step.degrees = degrees;
    }
    if (!out.empty() && at < out.back().at) continue;  // out of order
    out.push_back(step);
  }
  return out;
}
// The step in force at `seconds` (index), or -1 before the first.
inline int StepAt(const std::vector<Step>& steps, double seconds) {
  int at = -1;
  for (size_t i = 0; i < steps.size() && steps[i].at <= seconds; ++i) at = int(i);
  return at;
}

}  // namespace fm4::race_mouse_camera
