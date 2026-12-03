// The arcade cars' unlock codes; see arcade_code.h.
#include "app/arcade_code.h"

#include <cstdlib>

namespace fm4::arcade_code {
namespace {

// The left stick counts as a direction past half way along its stronger axis, and keeps it until
// it falls back under a quarter (no flicker at the edge).
constexpr int kStickPress = 16384, kStickRelease = 8192;
// A trigger counts as pressed past half way, released under a quarter.
constexpr int kTriggerPress = 128, kTriggerRelease = 64;

constexpr uint16_t kOtherButtons = kA | kB | kX | kY | kStart | kBack | kLeftThumb | kRightThumb;

}  // namespace

uint32_t Reader::Held(const Input& in) {
  uint32_t held = 0;
  if (in.buttons & kDpadUp) held |= kUp;
  if (in.buttons & kDpadDown) held |= kDown;
  if (in.buttons & kDpadLeft) held |= kLeft;
  if (in.buttons & kDpadRight) held |= kRight;

  const int x = in.left_x, y = in.left_y;
  int stick = 0;
  switch (stick_) {  // the direction held last frame, while the stick stays past the release
    case kUp: stick = y > kStickRelease ? kUp : 0; break;
    case kDown: stick = y < -kStickRelease ? kDown : 0; break;
    case kLeft: stick = x < -kStickRelease ? kLeft : 0; break;
    case kRight: stick = x > kStickRelease ? kRight : 0; break;
    default: break;
  }
  if (!stick) {
    if (std::abs(y) >= std::abs(x)) {
      if (y >= kStickPress) stick = kUp;
      if (y <= -kStickPress) stick = kDown;
    } else {
      if (x >= kStickPress) stick = kRight;
      if (x <= -kStickPress) stick = kLeft;
    }
  }
  stick_ = stick;
  held |= uint32_t(stick);

  if (in.buttons & kLeftShoulder) held |= kLB;
  if (in.buttons & kRightShoulder) held |= kRB;
  if (in.left_trigger >= ((held_ & kLT) ? kTriggerRelease : kTriggerPress)) held |= kLT;
  if (in.right_trigger >= ((held_ & kRT) ? kTriggerRelease : kTriggerPress)) held |= kRT;
  if (in.buttons & kOtherButtons) held |= kOther;
  return held;
}

void Reader::Reset() {
  primed_ = false;
  held_ = 0;
  stick_ = 0;
  step_ = 0;
}

// A wrong press: the sequence starts again, with this press as its first step when it is Up alone.
void Reader::Restart(uint32_t pressed) {
  step_ = pressed == kUp ? 1 : 0;
}

Code Reader::Feed(double seconds, const Input& input) {
  const uint32_t held = Held(input);
  if (!primed_) {
    primed_ = true;
    held_ = held;
    return Code::kNone;
  }
  const uint32_t pressed = held & ~held_;
  held_ = held;
  if (step_ > 0 && seconds - last_step_ > kGapSeconds) step_ = 0;  // too slow: start again
  if (!pressed) return Code::kNone;

  if (pressed & kOther) {
    step_ = 0;
    return Code::kNone;
  }
  static constexpr uint32_t kOrder[4] = {kUp, kDown, kLeft, kRight};
  if (pressed & kDirections) {
    if (step_ < 4 && pressed == kOrder[step_]) {
      ++step_;
    } else {
      Restart(pressed);
    }
    if (step_ > 0) last_step_ = seconds;
    return Code::kNone;
  }
  // LB, RB, LT or RT: only the last step takes them.
  if (step_ < 4) {
    step_ = 0;
    return Code::kNone;
  }
  const uint32_t pair = held & kPairs;
  if (pair == (kLB | kRB)) {
    step_ = 0;
    return Code::kScud;
  }
  if (pair == (kLT | kRT)) {
    step_ = 0;
    return Code::kDaytona;
  }
  if ((pair & (kLB | kRB)) && (pair & (kLT | kRT))) {
    step_ = 0;  // a bumper with a trigger: neither code
    return Code::kNone;
  }
  last_step_ = seconds;  // one of the two so far: the other may follow within the gap
  return Code::kNone;
}

}  // namespace fm4::arcade_code
