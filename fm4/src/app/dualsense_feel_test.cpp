// Unit test of the DualSense feel (app\dualsense_feel.h): built only when asked for, then
// run:
//   cmake --build out\fm4 --target fm4_dualsense_feel_test
//   out\fm4\fm4_dualsense_feel_test.exe        (exit code 0 = every case passed)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "app/dualsense_feel.h"

using namespace fm4::dualsense_feel;
namespace ds = rex::input::dualsense;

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
  car.limiter_rpm = 8200;
  car.gear = 3;
  car.throttle = 0.5f;
  car.finger = 0.5f;
  car.speed_kmh = 100;
  return car;
}

Options All(int strength, bool road) {
  Options o;
  o.throttle = strength;
  o.road_feel = road;
  o.brake = strength;
  o.abs = 2;
  o.lights = true;
  return o;
}

bool NoVibration(const ds::TriggerEffect& e) { return e[0] != ds::kModeVibration; }

int ZoneOf(float finger) { return std::clamp(int(finger * 10), 0, 9); }

}  // namespace

int main() {
  const Tuning t;

  {  // Off: nothing changes.
    Feel feel;
    const Output out = feel.Drive(0, Cruising(), t, Options{});
    Check(out.left_trigger == ds::Off() && out.right_trigger == ds::Off(), "settings off: free triggers");
    Check(!out.light_bar, "settings off: the player colour");
  }
  {  // Strengths scale the strength, not the start point.
    Check(Feel::Scaled(2, kOff, t) == 0 && Feel::Scaled(2, kWeak, t) == 1 &&
              Feel::Scaled(2, kMedium, t) == 2 && Feel::Scaled(2, kStrong, t) == 3,
          "scaled strengths: 0, 1, 2, 3");
    for (int s = kWeak; s <= kStrong; ++s) {
      const Zones b = Feel::BrakeZones(s, t);
      bool free_first = true;
      for (int z = 0; z < t.brake_start_zone; ++z) free_first &= b[size_t(z)] == 0;
      Check(free_first && b[size_t(t.brake_start_zone)] >= 1, "brake: free before its start zone at every strength");
    }
    const Zones m = Feel::BrakeZones(kMedium, t);
    Check(m[8] == 1 && m[9] == 2, "brake MEDIUM: 1 at zone 8, 2 at zone 9 (the chosen values)");
    const Zones r = Feel::ThrottleZones(kMedium, t);
    Check(r[0] == 2 && r[9] == 4 && std::is_sorted(r.begin(), r.end()), "throttle MEDIUM: 2 rising to 4");
    const Zones w = Feel::ThrottleZones(kWeak, t), s = Feel::ThrottleZones(kStrong, t);
    Check(w[0] == 1 && w[9] == 2 && s[0] == 3 && s[9] == 6, "throttle WEAK 1 to 2, STRONG 3 to 6");
  }
  {  // STEADY: R2 the same whatever the road does; never a vibration.
    Feel feel;
    CarInput car = Cruising();
    const Options o = All(kMedium, false);
    const ds::TriggerEffect first = feel.Drive(0, car, t, o).right_trigger;
    bool same = true;
    for (int i = 1; i < 300; ++i) {
      car.surface.fill(i % 3 ? 6 : 2);  // kerbs and grass
      car.wheel_spin = (i % 70) / 70.0f;
      car.finger = (i % 100) / 100.0f;
      same &= feel.Drive(i * 10, car, t, o).right_trigger == first;
    }
    Check(same && first == ds::ZoneFeedback(Feel::ThrottleZones(kMedium, t)), "steady: a fixed weight");
  }
  {  // The surface types (Media\physics\surfaceTypes.xml's order).
    Check(TextureOf(6) == Texture::kKerb && TextureOf(51) == Texture::kKerb, "kerbs: RumbleStrip, SpeedBump");
    Check(TextureOf(2) == Texture::kRough && TextureOf(23) == Texture::kRough && TextureOf(46) == Texture::kRough,
          "rough: grass, gravel, cobbles");
    Check(TextureOf(0) == Texture::kNone && TextureOf(39) == Texture::kNone && TextureOf(-1) == Texture::kNone,
          "none: asphalt, slightly bumpy asphalt, off the ground");
  }
  {  // ROAD FEEL on smooth tarmac: the steady weight, nothing else.
    Feel feel;
    CarInput car = Cruising();
    car.surface.fill(0);
    const Output out = feel.Drive(0, car, t, All(kMedium, true));
    Check(out.throttle == TriggerMode::kResistance &&
              out.right_trigger == ds::ZoneFeedback(Feel::ThrottleZones(kMedium, t)),
          "road feel, tarmac: the steady weight");
  }
  {  // ROAD FEEL on a kerb: a vibration of road_strength from the finger's zone, faster with speed.
    const Options o = All(kMedium, true);
    for (const float finger : {0.0f, 0.45f, 0.95f}) {
      Feel feel;
      CarInput car = Cruising();
      car.finger = finger;
      car.surface = {0, 0, 6, 0};  // one wheel on the kerb
      const Output out = feel.Drive(0, car, t, o);
      const int hz = int(std::lround(car.speed_kmh * t.road_kerb_hz_per_kmh));
      Check(out.throttle == TriggerMode::kRoad &&
                out.right_trigger == ds::Vibration(ZoneOf(finger), t.road_strength, hz),
            "kerb: road_strength at speed x road_kerb_hz_per_kmh, from the finger's zone");
    }
    Feel slow, fast;
    CarInput car = Cruising();
    car.surface = {6, 6, 0, 0};
    car.speed_kmh = 20;
    Check(slow.Drive(0, car, t, o).right_trigger == ds::Vibration(ZoneOf(car.finger), 1, t.road_kerb_min_hz),
          "kerb: road_kerb_min_hz at low speed");
    car.speed_kmh = 400;
    Check(fast.Drive(0, car, t, o).right_trigger == ds::Vibration(ZoneOf(car.finger), 1, t.road_kerb_max_hz),
          "kerb: road_kerb_max_hz at the top");
    Feel crawl;
    car.speed_kmh = t.road_min_kmh - 1;
    Check(crawl.Drive(0, car, t, o).throttle == TriggerMode::kResistance, "kerb: nothing below road_min_kmh");
  }
  {  // ROAD FEEL: WEAK and MEDIUM 1, STRONG 2 (at most); rough ground at road_rough_hz; a kerb
     // outranks rough ground; held road_hold_ms after the wheel leaves it, then the steady weight.
    CarInput car = Cruising();
    car.surface = {2, 2, 2, 2};
    Feel weak, strong;
    Check(weak.Drive(0, car, t, All(kWeak, true)).right_trigger ==
              ds::Vibration(ZoneOf(car.finger), 1, t.road_rough_hz),
          "rough, WEAK: 1 at road_rough_hz");
    Check(strong.Drive(0, car, t, All(kStrong, true)).right_trigger ==
              ds::Vibration(ZoneOf(car.finger), 2, t.road_rough_hz),
          "rough, STRONG: 2");
    Feel both;
    car.surface = {2, 2, 6, 2};
    both.Drive(0, car, t, All(kMedium, true));
    Check(both.road_texture() == Texture::kKerb, "a kerb outranks grass");
    Feel held;
    car.surface = {6, 0, 0, 0};
    held.Drive(0, car, t, All(kMedium, true));
    car.surface = {0, 0, 0, 0};
    Check(held.Drive(t.road_hold_ms - 10, car, t, All(kMedium, true)).throttle == TriggerMode::kRoad,
          "road: held road_hold_ms");
    Check(held.Drive(t.road_hold_ms + 10, car, t, All(kMedium, true)).right_trigger ==
              ds::ZoneFeedback(Feel::ThrottleZones(kMedium, t)),
          "road: then the steady weight again");
    Tuning kerbs_only = t;
    kerbs_only.road_rough = false;
    Feel grass;
    car.surface = {2, 2, 2, 2};
    Check(grass.Drive(0, car, kerbs_only, All(kMedium, true)).throttle == TriggerMode::kResistance,
          "road_rough = false: grass gives nothing");
  }
  {  // Smooth tarmac: R2 never vibrates (no clicks by default).
    Feel feel;
    CarInput car = Cruising();
    car.surface.fill(0);
    const Options o = All(kStrong, true);
    bool none = true;
    for (int i = 0; i < 500; ++i) {
      car.gear = 1 + (i / 40) % 5;
      car.rpm = (i % 2) ? car.limiter_rpm : 3000;
      car.throttle = 1;
      car.wheel_spin = (i % 7) / 2.0f;
      none &= NoVibration(feel.Drive(i * 10, car, t, o).right_trigger);
    }
    Check(none, "R2: no vibration, no clicks");
    Tuning c = t;
    c.clicks = true;
    Feel clicky;
    car.rpm = 4000;
    car.gear = 2;
    clicky.Drive(0, car, c, o);
    car.gear = 3;
    Check(clicky.Drive(10, car, c, o).throttle == TriggerMode::kClick, "clicks = true brings the click back");
  }
  {  // ABS (the assist on). It acts on the car's flag or on
     // a tyre slipping backwards past abs_slip, and vibrates
     // from abs_lead zones before the finger, wherever the
     // finger is - not only in the brake's end zones.
    const Options o = All(kMedium, false);
    for (const float finger : {0.25f, 0.55f, 0.95f}) {
      Feel feel;
      CarInput car = Cruising();
      car.brake = finger;
      car.brake_finger = finger;
      car.wheel_lock = t.abs_slip + 0.1f;  // the flag not set, as the game mostly leaves it
      const Output out = feel.Drive(0, car, t, o);
      const int from = std::max(0, ZoneOf(finger) - t.abs_lead);
      Check(out.brake == TriggerMode::kAbs, "ABS: acting from the slip alone");
      Check(out.left_trigger == ds::Vibration(from, t.abs_medium, t.abs_hz),
            "ABS: a vibration of abs_medium at abs_hz from just before the finger");
      Check(from < t.brake_start_zone || finger > 0.9f, "ABS: under the finger, not in the end zones");
    }
    {  // The flag alone; LOW is gentler; held abs_hold_ms, then the weight again.
      Feel feel;
      CarInput car = Cruising();
      car.brake = 0.6f;
      car.brake_finger = 0.6f;
      car.abs_active = true;
      Options low = o;
      low.abs = 1;
      Check(feel.Drive(0, car, t, low).left_trigger == ds::Vibration(5, t.abs_low, t.abs_hz),
            "ABS PULSE LOW: abs_low, from the flag");
      Check(t.abs_low < t.abs_medium && t.abs_medium < t.lock_medium && t.abs_low < t.lock_low,
            "the ABS pulse is gentler than the lock-up buzz");
      car.abs_active = false;
      Check(feel.Drive(t.abs_hold_ms - 10, car, t, low).brake == TriggerMode::kAbs, "ABS: held");
      Check(feel.Drive(t.abs_hold_ms + 10, car, t, low).brake == TriggerMode::kResistance, "ABS: released");
    }
    {  // Plain braking (slip under abs_slip), the brake off, or ABS PULSE OFF: no pulse.
      CarInput car = Cruising();
      car.brake = 1;
      car.brake_finger = 1;
      car.wheel_lock = t.abs_slip - 0.05f;
      Feel plain;
      Check(plain.Drive(0, car, t, o).brake == TriggerMode::kResistance, "plain braking: the weight");
      car.wheel_lock = 1;
      car.brake = 0;
      car.brake_finger = 0;
      Feel lifted;
      Check(lifted.Drive(0, car, t, o).left_trigger == ds::ZoneFeedback(Feel::BrakeZones(kMedium, t)),
            "brake off: no pulse");
      car.brake = 1;
      car.abs_active = true;
      Options off = o;
      off.abs = 0;
      Feel quiet;
      Check(quiet.Drive(0, car, t, off).brake == TriggerMode::kResistance, "ABS PULSE OFF: just the weight");
      off.brake = kOff;
      Feel none;
      Check(none.Drive(0, car, t, off).left_trigger == ds::Off(), "all off: a free brake");
    }
  }
  {  // A locked wheel with the ABS assist off: a buzz from the brake's start zone.
    Feel feel;
    CarInput car = Cruising();
    car.brake = 1;
    car.abs_enabled = false;
    car.wheel_lock = 1.0f;
    const Output out = feel.Drive(0, car, t, All(kMedium, false));
    Check(out.brake == TriggerMode::kLock &&
              out.left_trigger == ds::Vibration(t.brake_start_zone, t.lock_medium, t.lock_hz),
          "lock-up: a buzz in the brake's zones");
    car.abs_enabled = true;
    Feel assisted;
    Check(assisted.Drive(0, car, t, All(kMedium, false)).brake != TriggerMode::kLock,
          "lock-up buzz only with the ABS assist off");
  }
  {  // The light: green, a short blend to orange, steady orange, red flashing at the redline.
    const ds::Rgb green = Feel::ShiftLight(t.light_orange_start, 0, t);
    Check(green.red == 0 && green.green == 255 && green.blue == 0, "below orange: green");
    const ds::Rgb orange = Feel::ShiftLight(t.light_orange_full, 0, t);
    Check(orange.red == 255 && orange.green == 48 && orange.blue == 0, "orange: 255, 48, 0");
    const ds::Rgb still = Feel::ShiftLight((t.light_orange_full + t.light_flash) / 2, 0, t);
    Check(still == orange, "between orange and the flash: steady orange, no red");
    bool never_yellow = true, never_red = true;
    for (int i = 0; i <= 100; ++i) {
      const float f = t.light_flash * float(i) / 100.0f - 0.001f;
      const ds::Rgb c = Feel::ShiftLight(f, 0, t);
      const bool blending = f > t.light_orange_start && f < t.light_orange_full;
      never_yellow &= blending || !(c.red > 128 && c.green > 128);
      never_red &= !(c.red > 0 && c.green == 0);
    }
    Check(never_yellow && never_red, "below the flash: no yellow outside the short blend, no steady red");
    const ds::Rgb on = Feel::ShiftLight(t.light_flash, 0, t);
    const ds::Rgb off = Feel::ShiftLight(t.light_flash, 500 / t.light_flash_hz, t);
    Check(on == ds::Rgb{255, 0, 0} && off == ds::Rgb{0, 0, 0}, "at the redline: red on and off");
    Tuning dim = t;
    dim.light_brightness = 128;
    Check(Feel::ShiftLight(0, 0, dim).green == 128, "brightness scales the colour");
  }
  {  // Idle forgets: free triggers, the player colour.
    Feel feel;
    feel.Drive(0, Cruising(), t, All(kStrong, true));
    const Output idle = feel.Idle();
    Check(idle.left_trigger == ds::Off() && idle.right_trigger == ds::Off() && !idle.light_bar,
          "idle: the pad as the driver leaves it");
  }
  std::printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
