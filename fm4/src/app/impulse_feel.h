// What an Xbox One / Series pad's trigger motors (impulse triggers) do while the
// player drives: the brake trigger pulses while ABS acts and buzzes for a locked
// wheel with the ABS assist off; the throttle trigger buzzes with the driven
// wheels' spin, rising with it, and pulses while traction control acts. Kerbs and
// rough ground are left to the game's own body rumble. Pure logic, no guest or
// SDL access, so it is unit-tested (impulse_feel_test.cpp); game\pad_effects.cpp
// feeds it from the same car values as the DualSense and sends the result.
//
// A trigger motor takes one amplitude, no frequency (SDL_RumbleGamepadTriggers; the Xbox One driver
// sends 0-100), so a pulse is the amplitude switched on and off here. Over Bluetooth the pad takes
// a new value every 50 ms at most, so pulses are 50 ms on / 50 ms off (10 Hz) by default.
#pragma once

#include <cstdint>

#include "app/dualsense_feel.h"

namespace fm4::impulse_feel {

using CarInput = fm4::dualsense_feel::CarInput;

// TRIGGER RUMBLE: OFF, WEAK, MEDIUM, STRONG.
enum Strength : int { kOff = 0, kWeak = 1, kMedium = 2, kStrong = 3 };

// The feel, from the hidden fm4.toml values (game\pad_effects.cpp reads them every frame).
// Amplitudes are percent of the motor (0-100), the MEDIUM ones; WEAK and STRONG multiply them.
struct Tuning {
  float weak_scale = 0.4f, strong_scale = 1.3f;
  // Brake: ABS counts as acting as for the DualSense's ABS PULSE (the assist on, the brake on, the
  // car's ABS flag or a tyre slipping backwards past abs_slip). While it acts, and at least
  // abs_hold_ms, the motor runs abs_on_ms at abs_amp, then rests abs_off_ms, and again.
  float abs_slip = 0.2f;
  int abs_amp = 18, abs_on_ms = 50, abs_off_ms = 50, abs_hold_ms = 150;
  // With the ABS assist off, a tyre slipping backwards past lock_slip with the brake on: a steady
  // buzz at lock_amp.
  float lock_slip = 0.8f;
  int lock_amp = 35;
  // Throttle: with the throttle on and the largest forward tyre slip past spin_start, a steady buzz
  // from spin_min_amp rising in a straight line to spin_max_amp at spin_full and over, eased over
  // spin_smooth_ms so it does not flutter (ordinary full-throttle slip is 0.05-0.2).
  float spin_start = 0.25f, spin_full = 0.9f;
  int spin_min_amp = 10, spin_max_amp = 35, spin_smooth_ms = 80;
  // Traction control acting (the dash's TCS light), at least tcs_hold_ms: a pulse like ABS's at
  // tcs_amp (over the wheelspin buzz when that is stronger).
  int tcs_amp = 18, tcs_on_ms = 50, tcs_off_ms = 50, tcs_hold_ms = 150;
};

// What each trigger does, for the dev log.
enum class Mode : uint8_t { kOff, kAbs, kLock, kSpin, kTcs };
const char* NameOf(Mode mode);

struct Output {
  int left = 0, right = 0;  // amplitudes, 0-100
  Mode brake = Mode::kOff, throttle = Mode::kOff;
  bool operator==(const Output&) const = default;
};

// Keeps the state between frames (the pulses' phases and holds, the eased wheelspin).
class Feel {
 public:
  // One frame while driving, at `now_ms` (a steady clock), with TRIGGER RUMBLE at `strength`.
  Output Drive(int64_t now_ms, const CarInput& car, const Tuning& tuning, int strength);
  // Not driving: both motors at rest; the state is forgotten.
  Output Idle();

  // A MEDIUM amplitude at a setting (0 for OFF; at most 100).
  static int Scaled(int medium, int strength, const Tuning& tuning);
  // The wheelspin buzz's MEDIUM amplitude for a forward slip ratio (before easing).
  static float SpinAmp(float slip, const Tuning& tuning);
  // A 0-100 amplitude as SDL takes it (0-65535).
  static uint16_t ToMotor(int amplitude);

 private:
  int64_t last_ms_ = -1;
  float spin_ = 0;  // the eased wheelspin amplitude (MEDIUM)
  int64_t abs_start_ = -1, abs_until_ = 0;
  int64_t tcs_start_ = -1, tcs_until_ = 0;
};

}  // namespace fm4::impulse_feel
