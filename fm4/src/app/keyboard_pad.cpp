// Keyboard and mouse as FM4's pad (see keyboard_pad.h).
#include "app/keyboard_pad.h"

#include <algorithm>
#include <cmath>

namespace fm4::keyboard_pad {
namespace {

using key::Letter;
using key::Numpad;

// Menus, replays, the pre-race and results scenes (FM2023's UI context, the same in both of its presets):
// Enter / Space A, Esc / Backspace / the right mouse button B, F X, R Y, [ ] the bumpers, - = (and the numpad's)
// the triggers, C Back, V Start, ; ' the stick presses, the arrows the D-pad, W A S D the left stick, I J K L the
// right stick (and in the menus Page Up / Page Down its up and down, kMenu).
#define FM4_MENU_KEYS                                                                    \
  {key::kEnter, kA}, {key::kSpace, kA}, {key::kEscape, kB}, {key::kBackspace, kB},       \
      {key::kRightMouse, kB}, {Letter('F'), kX}, {Letter('R'), kY},                      \
      {key::kLeftBracket, kLeftShoulder}, {key::kRightBracket, kRightShoulder},          \
      {key::kMinus, 0, Axis::kLeftTrigger, 1}, {key::kNumpadSubtract, 0, Axis::kLeftTrigger, 1}, \
      {key::kEquals, 0, Axis::kRightTrigger, 1}, {key::kNumpadAdd, 0, Axis::kRightTrigger, 1},  \
      {Letter('C'), kBack}, {Letter('V'), kStart}, {key::kSemicolon, kLeftThumb},        \
      {key::kQuote, kRightThumb}, {key::kUp, kDpadUp}, {key::kDown, kDpadDown},          \
      {key::kLeft, kDpadLeft}, {key::kRight, kDpadRight},                                \
      {Letter('W'), 0, Axis::kLeftY, 1}, {Letter('S'), 0, Axis::kLeftY, -1},             \
      {Letter('A'), 0, Axis::kLeftX, -1}, {Letter('D'), 0, Axis::kLeftX, 1},             \
      {Letter('I'), 0, Axis::kRightY, 1}, {Letter('K'), 0, Axis::kRightY, -1},           \
      {Letter('J'), 0, Axis::kRightX, -1}, {Letter('L'), 0, Axis::kRightX, 1}

// The menus also take Page Up / Page Down as the right stick's up and down (the follow-up, GitHub issue 65:
// the long lists that scroll by the right stick - the pre-race STARTING GRID, the pause menu's standings - scrolled
// by keys a keyboard player looks for; I / K stay). Not in the macro: the free camera and FREE LOOK give the two
// keys to the triggers.
constexpr Binding kMenu[] = {{key::kPageUp, 0, Axis::kRightY, 1}, {key::kPageDown, 0, Axis::kRightY, -1},
                             FM4_MENU_KEYS};

// A free camera (FM2023's free-camera context): the menu keys, and Page Up / Page Down up and down (the
// triggers), Z / X zoom in and out (D-pad up / down), Q / E roll (D-pad left / right).
constexpr Binding kFreeCamera[] = {
    {key::kPageUp, 0, Axis::kRightTrigger, 1}, {key::kPageDown, 0, Axis::kLeftTrigger, 1},
    {Letter('Z'), kDpadUp}, {Letter('X'), kDpadDown}, {Letter('Q'), kDpadLeft}, {Letter('E'), kDpadRight},
    FM4_MENU_KEYS};

// The car view's FREE LOOK (the dealership and the garage; the menu is hidden, so the arrows are
// free): the arrows, W A S D and I J K L turn round the car (the right stick; the left stick
// does nothing there - the player), the mouse too; F leaves it (X), the rest as the menus.
constexpr Binding kCarLook[] = {
    {key::kUp, 0, Axis::kRightY, 1},    {key::kDown, 0, Axis::kRightY, -1},
    {key::kLeft, 0, Axis::kRightX, -1}, {key::kRight, 0, Axis::kRightX, 1},
    {key::kEnter, kA}, {key::kSpace, kA}, {key::kEscape, kB}, {key::kBackspace, kB}, {key::kRightMouse, kB},
    {Letter('F'), kX}, {Letter('R'), kY}, {key::kLeftBracket, kLeftShoulder}, {key::kRightBracket, kRightShoulder},
    {key::kMinus, 0, Axis::kLeftTrigger, 1}, {key::kNumpadSubtract, 0, Axis::kLeftTrigger, 1},
    {key::kEquals, 0, Axis::kRightTrigger, 1}, {key::kNumpadAdd, 0, Axis::kRightTrigger, 1},
    {key::kPageUp, 0, Axis::kRightTrigger, 1}, {key::kPageDown, 0, Axis::kLeftTrigger, 1},
    {Letter('C'), kBack}, {Letter('V'), kStart}, {key::kSemicolon, kLeftThumb}, {key::kQuote, kRightThumb},
    {Letter('W'), 0, Axis::kRightY, 1}, {Letter('S'), 0, Axis::kRightY, -1},
    {Letter('A'), 0, Axis::kRightX, -1}, {Letter('D'), 0, Axis::kRightX, 1},
    {Letter('I'), 0, Axis::kRightY, 1}, {Letter('K'), 0, Axis::kRightY, -1},
    {Letter('J'), 0, Axis::kRightX, -1}, {Letter('L'), 0, Axis::kRightX, 1}};

#undef FM4_MENU_KEYS

// Driving, FM2023's default "WASD and NumPad" (its race context, preset 0), on FM4's default controller layout:
// W / S gas and brake, A / D steering, Numpad 0 handbrake (A), Numpad 9 / 7 shift up / down (B / X), Numpad 8
// clutch (LB), Tab the camera (Back), Enter / Numpad 2 / 4 / 6 look forward / back / left / right (the right
// stick; Numpad 2 is also look straight back, RB), R rewind (Y), Esc pause (Start). FM4ever's own: H heat / damage
// (the right stick press), T and the Up / Down arrows telemetry (the D-pad).
constexpr Binding kRaceNumpad[] = {
    {Letter('W'), 0, Axis::kRightTrigger, 1}, {Letter('S'), 0, Axis::kLeftTrigger, 1},
    {Letter('A'), 0, Axis::kLeftX, -1},       {Letter('D'), 0, Axis::kLeftX, 1},
    {Numpad(0), kA},                          {Numpad(9), kB},
    {Numpad(7), kX},                          {Numpad(8), kLeftShoulder},
    {key::kTab, kBack},                       {key::kEnter, 0, Axis::kRightY, 1},
    {Numpad(2), kRightShoulder, Axis::kRightY, -1},
    {Numpad(4), 0, Axis::kRightX, -1},        {Numpad(6), 0, Axis::kRightX, 1},
    {Letter('R'), kY},                        {key::kEscape, kStart},
    {key::kUp, kDpadUp},                      {key::kDown, kDpadDown},
    {Letter('T'), kDpadUp},                   {Letter('H'), kRightThumb},
};

// Driving, FM2023's "WASD No NumPad" (preset 3): Space handbrake, Page Down / Page Up shift up / down, Shift
// clutch, Enter the camera, the arrows look (Down also straight back); the rest as the default, and Backspace the
// D-pad's down (FM2023's quick action 3 in that preset: telemetry, whose page says D-PAD DOWN TO EXIT).
constexpr Binding kRaceNoNumpad[] = {
    {Letter('W'), 0, Axis::kRightTrigger, 1}, {Letter('S'), 0, Axis::kLeftTrigger, 1},
    {Letter('A'), 0, Axis::kLeftX, -1},       {Letter('D'), 0, Axis::kLeftX, 1},
    {key::kSpace, kA},                        {key::kPageDown, kB},
    {key::kPageUp, kX},                       {key::kShift, kLeftShoulder},
    {key::kEnter, kBack},                     {key::kUp, 0, Axis::kRightY, 1},
    {key::kDown, kRightShoulder, Axis::kRightY, -1},
    {key::kLeft, 0, Axis::kRightX, -1},       {key::kRight, 0, Axis::kRightX, 1},
    {Letter('R'), kY},                        {key::kEscape, kStart},
    {Letter('T'), kDpadUp},                   {Letter('H'), kRightThumb},
    {key::kBackspace, kDpadDown},
};

// Whether a race key's control ramps (steering and pedals): those carry on as the screen changes to a race.
bool Ramps(const Binding& b) {
  return b.axis == Axis::kLeftX || b.axis == Axis::kLeftTrigger || b.axis == Axis::kRightTrigger;
}

int16_t ToStick(float v) { return int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }
uint8_t ToTrigger(float v) { return uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

}  // namespace

std::span<const Binding> Bindings(Context context, Layout layout) {
  switch (context) {
    case Context::kRace:
      return layout == Layout::kNoNumpad ? std::span<const Binding>(kRaceNoNumpad)
                                         : std::span<const Binding>(kRaceNumpad);
    case Context::kFreeCamera:
      return kFreeCamera;
    case Context::kCarLook:
      return kCarLook;
    default:
      return kMenu;
  }
}

float SteeringLock(int sensitivity, float speed_kmh) {
  // The lock at 250 km/h and above, from full lock standing; in between by the speed.
  static constexpr float kLockAtSpeed[] = {1.0f, 0.75f, 0.55f, 0.4f};
  const float at_speed = kLockAtSpeed[std::clamp(sensitivity, 0, 3)];
  const float t = std::clamp(speed_kmh / 250.0f, 0.0f, 1.0f);
  return 1.0f + (at_speed - 1.0f) * t;
}

float StepAxis(float x, float target, float out_rate, float back_rate, float seconds) {
  for (int guard = 0; guard < 4 && seconds > 0.0f && x != target; ++guard) {
    const float direction = target > x ? 1.0f : -1.0f;
    const bool away = x == 0.0f || (x > 0.0f) == (direction > 0.0f);
    const float rate = away ? out_rate : back_rate;
    // Back towards the centre with the target beyond it: to the centre first.
    const float stop = !away && ((x > 0.0f) != (target > 0.0f)) && target != 0.0f ? 0.0f : target;
    const float distance = std::abs(stop - x);
    if (rate <= 0.0f) break;
    if (rate * seconds >= distance) {
      x = stop;
      seconds -= distance / rate;
    } else {
      x += direction * rate * seconds;
      seconds = 0.0f;
    }
  }
  return x;
}

void MouseSpeed::Add(float dx, float dy, double seconds) {
  acc_x_ += dx;
  acc_y_ += dy;
  acc_t_ += std::max(0.0, seconds);
  if (acc_t_ < kMinWindow) return;
  vx_ = acc_x_ / acc_t_;
  vy_ = acc_y_ / acc_t_;
  acc_x_ = acc_y_ = acc_t_ = 0.0;
}

void MouseSpeed::Reset() { *this = MouseSpeed(); }

float LookStick(double speed, double sensitivity, double full_speed, double lift) {
  if (full_speed <= 0.0) return 0.0f;
  const double s = std::min(std::abs(speed) * sensitivity / full_speed, 1.0);
  if (s < 1e-4) return 0.0f;
  const double out = lift + (1.0 - lift) * std::sqrt(s);
  return float(std::copysign(std::min(out, 1.0), speed));
}

Pad Mapper::Update(const Input& in, const Options& options, const Tuning& tuning) {
  Pad pad;
  if (!in.keys) return pad;
  const float seconds = float(std::clamp(in.seconds, 0.0, 0.1));
  const std::span<const Binding> binds = Bindings(in.context, options.layout);

  // A key held as the screen changes keeps quiet there until let go (Esc pauses the race as Start, and must not
  // then be the pause menu's B), except the race's steering and pedals, which carry on into a race.
  if (first_ || in.context != context_) {
    for (size_t k = 0; k < 256; ++k) suppressed_[k] = in.keys[k];
    if (in.context == Context::kRace) {
      for (const Binding& b : binds) {
        if (Ramps(b)) suppressed_[b.key] = false;
      }
    }
    if (in.context != Context::kRace) {
      steer_ = throttle_ = brake_ = 0.0f;
      steer_by_mouse_ = false;
    }
    mouse_.Reset();
    context_ = in.context;
    first_ = false;
  }
  std::array<bool, 256> down{};
  for (size_t k = 0; k < 256; ++k) {
    if (!in.keys[k]) suppressed_[k] = false;
    down[k] = in.keys[k] && !suppressed_[k];
  }

  float axes[7] = {};  // by Axis
  for (const Binding& b : binds) {
    if (!down[b.key]) continue;
    pad.buttons |= b.buttons;
    if (b.axis != Axis::kNone) axes[size_t(b.axis)] += float(b.direction);
  }
  if (in.start_screens && in.context == Context::kMenu && down[key::kEnter]) pad.buttons |= kStart;
  const auto axis = [&axes](Axis a) { return std::clamp(axes[size_t(a)], -1.0f, 1.0f); };

  float lx = axis(Axis::kLeftX), lt = std::max(0.0f, axis(Axis::kLeftTrigger)),
        rt = std::max(0.0f, axis(Axis::kRightTrigger));
  float rx = axis(Axis::kRightX), ry = axis(Axis::kRightY);

  if (in.context == Context::kRace) {
    // Steering: the key pressed last wins while both are held.
    bool left = false, right = false;
    for (const Binding& b : binds) {
      if (b.axis != Axis::kLeftX || !down[b.key]) continue;
      if (b.direction < 0) {
        left = true;
        if (!previous_[b.key]) last_steer_key_ = -1;
      } else {
        right = true;
        if (!previous_[b.key]) last_steer_key_ = 1;
      }
    }
    const float lock = SteeringLock(options.speed_sensitivity, in.speed_kmh);
    const bool mouse = options.mouse_steering && in.mouse_captured;
    if (left || right) {
      const float side = left && right ? float(last_steer_key_) : (right ? 1.0f : -1.0f);
      steer_ = StepAxis(steer_, side * lock, tuning.steer_speed * lock, tuning.steer_return, seconds);
      steer_by_mouse_ = false;
    } else {
      if (mouse && in.mouse_dx != 0.0f && tuning.steer_pixels > 0.0f) {
        steer_ += in.mouse_dx / tuning.steer_pixels;
        steer_by_mouse_ = true;
      }
      if (steer_by_mouse_) {
        steer_ *= std::exp(-tuning.steer_centring * seconds);  // the wheel's centre spring
      } else {
        steer_ = StepAxis(steer_, 0.0f, tuning.steer_speed, tuning.steer_return, seconds);
      }
    }
    steer_ = std::clamp(steer_, -lock, lock);
    throttle_ = StepAxis(throttle_, rt > 0.0f ? 1.0f : 0.0f, tuning.pedal_rise, tuning.pedal_fall, seconds);
    brake_ = StepAxis(brake_, lt > 0.0f ? 1.0f : 0.0f, tuning.pedal_rise, tuning.pedal_fall, seconds);
    lx = steer_;
    rt = throttle_;
    lt = brake_;
    pad.capture_mouse = options.mouse_steering;
  } else if ((in.context == Context::kFreeCamera || in.context == Context::kCarLook) && options.mouse_look) {
    // Mouse look: the right stick from the mouse's speed (up is look up).
    if (in.mouse_captured) {
      mouse_.Add(in.mouse_dx, in.mouse_dy, in.seconds);
      const float mx = LookStick(mouse_.x(), options.mouse_sensitivity, tuning.look_full_speed, tuning.look_lift);
      const float my = LookStick(-mouse_.y(), options.mouse_sensitivity, tuning.look_full_speed, tuning.look_lift);
      if (std::abs(mx) > std::abs(rx)) rx = mx;
      if (std::abs(my) > std::abs(ry)) ry = my;
    }
    pad.capture_mouse = true;
  }
  for (size_t k = 0; k < 256; ++k) previous_[k] = down[k];

  pad.lx = ToStick(lx);
  pad.ly = ToStick(axis(Axis::kLeftY));
  pad.rx = ToStick(rx);
  pad.ry = ToStick(ry);
  pad.left_trigger = ToTrigger(lt);
  pad.right_trigger = ToTrigger(rt);
  return pad;
}

}  // namespace fm4::keyboard_pad
