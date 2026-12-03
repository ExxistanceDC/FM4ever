#include "app/impulse_feel.h"

#include <algorithm>
#include <cmath>

namespace fm4::impulse_feel {

namespace {

constexpr float kPressed = 0.05f;  // a pedal past this is in use

// On for `on_ms`, then off for `off_ms`, from `start`.
bool PulseOn(int64_t now, int64_t start, int on_ms, int off_ms) {
  const int64_t on = std::max(1, on_ms), period = on + std::max(0, off_ms);
  return (now - start) % period < on;
}

}  // namespace

const char* NameOf(Mode mode) {
  switch (mode) {
    case Mode::kAbs: return "abs";
    case Mode::kLock: return "lock";
    case Mode::kSpin: return "spin";
    case Mode::kTcs: return "tcs";
    default: return "off";
  }
}

int Feel::Scaled(int medium, int strength, const Tuning& t) {
  if (strength <= kOff || medium <= 0) return 0;
  const float scale = strength == kWeak ? t.weak_scale : strength >= kStrong ? t.strong_scale : 1.0f;
  return std::clamp(int(std::lround(float(medium) * scale)), 0, 100);
}

float Feel::SpinAmp(float slip, const Tuning& t) {
  if (slip < t.spin_start) return 0;
  const float span = t.spin_full - t.spin_start;
  const float x = span > 0 ? std::min(1.0f, (slip - t.spin_start) / span) : 1.0f;
  return float(t.spin_min_amp) + float(t.spin_max_amp - t.spin_min_amp) * x;
}

uint16_t Feel::ToMotor(int amplitude) {
  return uint16_t((std::clamp(amplitude, 0, 100) * 65535 + 50) / 100);
}

Output Feel::Drive(int64_t now, const CarInput& car, const Tuning& t, int strength) {
  Output out;
  const int64_t dt = last_ms_ < 0 ? 0 : std::max<int64_t>(0, now - last_ms_);
  last_ms_ = now;
  if (strength <= kOff) {
    Idle();
    return out;
  }
  const bool braking = car.brake > kPressed;

  // Brake trigger: a locked wheel (ABS off) outranks the ABS pulse.
  const bool locked = !car.abs_enabled && braking && car.wheel_lock >= t.lock_slip;
  const bool abs_acting =
      car.abs_enabled && braking && (car.abs_active || car.wheel_lock >= t.abs_slip);
  if (abs_acting) {
    if (now >= abs_until_) abs_start_ = now;  // a new run starts on a pulse
    abs_until_ = now + std::max(0, t.abs_hold_ms);
  }
  if (locked) {
    out.left = Scaled(t.lock_amp, strength, t);
    out.brake = Mode::kLock;
  } else if (now < abs_until_ && abs_start_ >= 0) {
    out.brake = Mode::kAbs;
    out.left = PulseOn(now, abs_start_, t.abs_on_ms, t.abs_off_ms) ? Scaled(t.abs_amp, strength, t) : 0;
  }

  // Throttle trigger: the wheelspin buzz, eased; traction control's pulse over it.
  const float target = car.throttle > kPressed ? SpinAmp(car.wheel_spin, t) : 0.0f;
  if (t.spin_smooth_ms <= 0) {
    spin_ = target;
  } else {
    const float a = std::min(1.0f, float(dt) / float(t.spin_smooth_ms));
    spin_ += (target - spin_) * a;
    if (target == 0 && spin_ < 1.0f) spin_ = 0;
  }
  const int spin = spin_ > 0 ? Scaled(std::max(1, int(std::lround(spin_))), strength, t) : 0;
  if (car.tcs_active) {
    if (now >= tcs_until_) tcs_start_ = now;
    tcs_until_ = now + std::max(0, t.tcs_hold_ms);
  }
  if (now < tcs_until_ && tcs_start_ >= 0) {
    const bool on = PulseOn(now, tcs_start_, t.tcs_on_ms, t.tcs_off_ms);
    out.right = on ? std::max(spin, Scaled(t.tcs_amp, strength, t)) : spin;
    out.throttle = Mode::kTcs;
  } else if (spin > 0) {
    out.right = spin;
    out.throttle = Mode::kSpin;
  }
  return out;
}

Output Feel::Idle() {
  last_ms_ = -1;
  spin_ = 0;
  abs_start_ = -1;
  abs_until_ = 0;
  tcs_start_ = -1;
  tcs_until_ = 0;
  return Output{};
}

}  // namespace fm4::impulse_feel
