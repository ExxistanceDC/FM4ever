// Unit test of the Xbox trigger-motor feel (app\impulse_feel.h): built only when asked
// for, then run:
//   cmake --build out\fm4 --target fm4_impulse_feel_test
//   out\fm4\fm4_impulse_feel_test.exe        (exit code 0 = every case passed)
#include <cstdio>

#include "app/impulse_feel.h"

using namespace fm4::impulse_feel;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

CarInput Cruising() {
  CarInput car;
  car.rpm = 4000;
  car.redline_rpm = 8000;
  car.gear = 3;
  car.throttle = 0.5f;
  car.speed_kmh = 100;
  return car;
}

CarInput Braking(float lock, bool abs_assist, bool abs_flag = false) {
  CarInput car = Cruising();
  car.throttle = 0;
  car.brake = 1;
  car.wheel_lock = lock;
  car.abs_enabled = abs_assist;
  car.abs_active = abs_flag && abs_assist;
  return car;
}

CarInput Spinning(float slip) {
  CarInput car = Cruising();
  car.throttle = 1;
  car.wheel_spin = slip;
  return car;
}

}  // namespace

int main() {
  const Tuning t;

  {  // OFF: nothing, whatever the car does.
    Feel feel;
    Check(feel.Drive(0, Braking(1.0f, false), t, kOff) == Output{}, "off: both motors at rest");
    Check(feel.Drive(10, Spinning(2.0f), t, kOff) == Output{}, "off: no wheelspin buzz");
  }
  {  // Strengths: WEAK x0.4, MEDIUM as
     // tuned, STRONG x1.3, never past 100.
    Check(Feel::Scaled(20, kWeak, t) == 8 && Feel::Scaled(20, kMedium, t) == 20 &&
              Feel::Scaled(20, kStrong, t) == 26,
          "scaled: 8 / 20 / 26");
    Check(Feel::Scaled(90, kStrong, t) == 100, "scaled: STRONG capped at 100");
    Check(t.abs_amp == 18 && t.lock_amp == 35 && t.spin_min_amp == 10 && t.spin_max_amp == 35 &&
              t.tcs_amp == 18,
          "defaults: half the first build's amplitudes");
    Check(Feel::Scaled(0, kStrong, t) == 0, "scaled: 0 stays 0");
    Check(Feel::ToMotor(0) == 0 && Feel::ToMotor(100) == 65535 && Feel::ToMotor(50) == 32768,
          "motor: 0-100 to 0-65535");
  }
  {  // Cruising: both motors at rest.
    Feel feel;
    bool quiet = true;
    for (int i = 0; i < 50; ++i) quiet &= feel.Drive(i * 10, Cruising(), t, kStrong) == Output{};
    Check(quiet, "cruising: nothing");
  }
  {  // Plain braking (slip under abs_slip, no flag): nothing.
    Feel feel;
    bool quiet = true;
    for (int i = 0; i < 50; ++i) quiet &= feel.Drive(i * 10, Braking(0.12f, true), t, kMedium).left == 0;
    Check(quiet, "plain braking: no pulse");
  }
  {  // ABS acting: on abs_on_ms at abs_amp, off abs_off_ms, from the first frame.
    Feel feel;
    const Output first = feel.Drive(1000, Braking(0.3f, true), t, kMedium);
    Check(first.brake == Mode::kAbs && first.left == t.abs_amp, "ABS: the pulse starts on");
    Check(feel.Drive(1000 + t.abs_on_ms - 10, Braking(0.3f, true), t, kMedium).left == t.abs_amp,
          "ABS: still on within abs_on_ms");
    Check(feel.Drive(1000 + t.abs_on_ms + 10, Braking(0.3f, true), t, kMedium).left == 0,
          "ABS: off after abs_on_ms");
    Check(feel.Drive(1000 + t.abs_on_ms + t.abs_off_ms + 10, Braking(0.3f, true), t, kMedium).left ==
              t.abs_amp,
          "ABS: on again after the gap");
  }
  {  // The car's ABS flag alone counts; the hold keeps the pulse past a short gap in the flag.
    Feel feel;
    feel.Drive(0, Braking(0.0f, true, true), t, kMedium);
    const Output held = feel.Drive(t.abs_hold_ms - 10, Braking(0.0f, true), t, kMedium);
    Check(held.brake == Mode::kAbs, "ABS flag: held for abs_hold_ms");
    const Output after = feel.Drive(t.abs_hold_ms + 10, Braking(0.0f, true), t, kMedium);
    Check(after.brake == Mode::kOff && after.left == 0, "ABS: stops after the hold");
  }
  {  // ABS assist off: a locked wheel buzzes steadily at lock_amp; slipping less than lock_slip: nothing.
    Feel feel;
    bool steady = true;
    for (int i = 0; i < 30; ++i) {
      const Output o = feel.Drive(i * 10, Braking(1.0f, false), t, kMedium);
      steady &= o.brake == Mode::kLock && o.left == t.lock_amp;
    }
    Check(steady, "lock-up: a steady buzz at lock_amp");
    Check(feel.Drive(400, Braking(0.5f, false), t, kMedium).left == 0, "ABS off, no lock: nothing");
    Check(Feel{}.Drive(0, Braking(1.0f, false), t, kStrong).left == Feel::Scaled(t.lock_amp, kStrong, t),
          "lock-up STRONG: lock_amp x strong_scale");
  }
  {  // Wheelspin: nothing under spin_start; rising to spin_max_amp at spin_full; eased.
    Check(Feel::SpinAmp(0.2f, t) == 0, "spin: ordinary slip free");
    Check(Feel::SpinAmp(t.spin_start, t) == float(t.spin_min_amp), "spin: spin_min_amp at spin_start");
    Check(Feel::SpinAmp(t.spin_full, t) == float(t.spin_max_amp) &&
              Feel::SpinAmp(3.0f, t) == float(t.spin_max_amp),
          "spin: spin_max_amp from spin_full on");
    const float mid = Feel::SpinAmp((t.spin_start + t.spin_full) / 2, t);
    Check(mid > t.spin_min_amp && mid < t.spin_max_amp, "spin: rising between");
    Feel feel;
    const int first = feel.Drive(0, Spinning(1.0f), t, kMedium).right;
    int later = 0;
    int after_one_ease = 0;
    for (int i = 1; i <= 100; ++i) {
      later = feel.Drive(i * 10, Spinning(1.0f), t, kMedium).right;
      if (i * 10 == t.spin_smooth_ms) after_one_ease = later;
    }
    Check(first < t.spin_max_amp && after_one_ease > t.spin_max_amp / 2 && after_one_ease < t.spin_max_amp,
          "spin: eased in over spin_smooth_ms");
    Check(later == t.spin_max_amp, "spin: then at spin_max_amp");
    int gone = 1;
    for (int i = 101; i <= 200; ++i) gone = feel.Drive(i * 10, Cruising(), t, kMedium).right;
    Check(gone == 0, "spin: eased out to rest when the grip comes back");
    Feel lift;
    CarInput coasting = Spinning(1.0f);
    coasting.throttle = 0;
    bool none = true;
    for (int i = 0; i < 30; ++i) none &= lift.Drive(i * 10, coasting, t, kMedium).right == 0;
    Check(none, "spin: nothing off the throttle");
  }
  {  // Traction control: a pulse at tcs_amp, over the wheelspin buzz when stronger.
    Feel feel;
    CarInput car = Spinning(0.0f);
    car.tcs_active = true;
    const Output on = feel.Drive(0, car, t, kMedium);
    Check(on.throttle == Mode::kTcs && on.right == t.tcs_amp, "TCS: pulse on");
    const Output off = feel.Drive(t.tcs_on_ms + 10, car, t, kMedium);
    Check(off.throttle == Mode::kTcs && off.right == 0, "TCS: pulse off");
  }
  {  // Idle: both at rest, the state forgotten (a new ABS run starts on a pulse).
    Feel feel;
    feel.Drive(0, Spinning(1.0f), t, kStrong);
    Check(feel.Idle() == Output{}, "idle: both at rest");
    Check(feel.Drive(5000 + t.abs_on_ms + 5, Braking(0.3f, true), t, kMedium).left == t.abs_amp,
          "after idle: ABS starts on a pulse");
  }
  std::printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
