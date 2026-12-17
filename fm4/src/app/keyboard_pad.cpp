// Keyboard and mouse as FM4's pad (see keyboard_pad.h).
#include "app/keyboard_pad.h"

#include <algorithm>
#include <cmath>

#include "app/drive_layout.h"
#include "app/key_bindings.h"

namespace fm4::keyboard_pad {
namespace {

// (The keys' tables are app\key_bindings.cpp's: the two layouts are its templates)

// Whether a race key's control ramps (steering and pedals): those carry on as the screen changes to a race.
bool Ramps(const Binding& b) {
  return b.axis == Axis::kLeftX || b.axis == Axis::kLeftTrigger || b.axis == Axis::kRightTrigger;
}

int16_t ToStick(float v) { return int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }
uint8_t ToTrigger(float v) { return uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

}  // namespace

std::span<const Binding> Bindings(Context context, Layout layout) {
  return BindingSet::Defaults().Table(context, layout);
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

double TurnYaw(double yaw, double dx, double degrees_per_count, double sensitivity) {
  constexpr double kPi = 3.14159265358979323846;
  yaw += dx * degrees_per_count * sensitivity * (kPi / 180.0);
  yaw = std::remainder(yaw, 2.0 * kPi);  // [-pi, pi]
  return yaw <= -kPi ? yaw + 2.0 * kPi : yaw;
}

Pad Mapper::Update(const Input& in, const Options& options, const Tuning& tuning) {
  Pad pad;
  if (!in.keys) return pad;
  const float seconds = float(std::clamp(in.seconds, 0.0, 0.1));
  const BindingSet& set = options.bindings ? *options.bindings : BindingSet::Defaults();
  const std::span<const Binding> binds = set.Table(in.context, options.layout);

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
    camera_held_ = false;
    camera_yaw_ = 0.0;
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
  // The warning and title screens: A's first key (Enter on the templates) is START too.
  if (in.start_screens && in.context == Context::kMenu) {
    const uint8_t start = set.StartScreensKey(options.layout);
    if (start && down[start]) pad.buttons |= kStart;
  }
  const auto axis = [&axes](Axis a) { return std::clamp(axes[size_t(a)], -1.0f, 1.0f); };

  float lx = axis(Axis::kLeftX), lt = std::max(0.0f, axis(Axis::kLeftTrigger)),
        rt = std::max(0.0f, axis(Axis::kRightTrigger));
  float rx = axis(Axis::kRightX), ry = axis(Axis::kRightY);
  bool gas_held = false, brake_held = false;  // the pedal keys (the triggers ramp after them)

  if (in.context == Context::kRace) {
    gas_held = rt > 0.0f;
    brake_held = lt > 0.0f;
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
    // The mouse camera: while its key is held the mouse turns the camera (an angle from where the hold began, behind
    // the car), and not the wheel; let go, the angle is dropped and the game's own look recentres the camera.
    bool camera = false;
    if (options.mouse_camera) {
      const KeyList& camera_keys = set.Keys(Group::kRace, options.layout, kRaceMouseCamera);
      for (uint8_t k : camera_keys.view()) camera = camera || down[k];
    }
    if (camera) {
      if (!camera_held_) camera_yaw_ = 0.0;
      camera_held_ = true;
      if (in.mouse_captured && in.mouse_dx != 0.0f) {
        camera_yaw_ = TurnYaw(camera_yaw_, in.mouse_dx, tuning.camera_degrees, options.mouse_sensitivity);
      }
    } else {
      camera_held_ = false;
      camera_yaw_ = 0.0;
    }
    pad.camera_held = camera_held_;
    pad.camera_yaw = float(camera_yaw_);
    const float lock = SteeringLock(options.speed_sensitivity, in.speed_kmh);
    const bool mouse = options.mouse_steering && in.mouse_captured && !camera;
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
    pad.capture_mouse = options.mouse_steering || camera;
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
  // The CONTROLLER page's layout: each RACE action to the control the layout gives it.
  if (in.context == Context::kRace && options.race_remap && !options.race_remap->identity) {
    pad = RemapRacePad(*options.race_remap, pad, gas_held, brake_held);
  }
  return pad;
}

}  // namespace fm4::keyboard_pad
