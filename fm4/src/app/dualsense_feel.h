// What a DualSense shows while the player drives: the adaptive triggers and the light
// bar as a shift light, from the player car's live values. Pure logic, no guest or SDL access, so
// it is unit-tested (dualsense_feel_test.cpp); game\pad_effects.cpp feeds it and sends the result.
//
// The design: a trigger that gets lighter under a resting finger reads
// as "dropping away", so nothing here lowers the force under the
// finger. R2: a light, steady weight across the pull; with ROAD FEEL,
// a faint vibration from the finger on while a wheel runs over a kerb
// or rough ground. L2: free for most of the pull, firming at its end;
// while ABS acts it vibrates gently under the finger wherever it is;
// with ABS off, a locked wheel buzzes there. No clicks on R2.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include <rex/input/dualsense.h>

namespace fm4::dualsense_feel {

// The player car this frame (game\pad_effects.cpp reads them from the car's dynamics and the pad).
struct CarInput {
  float rpm = 0;          // engine
  float redline_rpm = 0;  // the car's redline (0: unknown)
  float limiter_rpm = 0;  // the most the engine reaches (0: unknown)
  int gear = 0;           // the gearbox's gear, as the game counts it
  float throttle = 0;     // the car's throttle, 0-1
  float brake = 0;        // the car's brake, 0-1
  bool abs_active = false;   // ABS acting now
  bool abs_enabled = true;   // the ABS assist on
  bool tcs_active = false;   // traction control acting now (the dash's TCS light; impulse_feel.h)
  float wheel_spin = 0;   // the largest forward tyre slip ratio (the driven wheels'; 0 = gripping)
  float wheel_lock = 0;   // the largest backward slip ratio, as a positive number (1 = locked)
  float speed_kmh = 0;    // the car's speed
  // Each tyre's ground: its surface type (the order of Media\physics\surfaceTypes.xml), -1 off the
  // ground.
  std::array<int, 4> surface{-1, -1, -1, -1};
  float finger = 0;       // where the player's finger holds R2: 0 (at rest) to 1 (fully pulled)
  float brake_finger = 0; // and L2
};

// What a surface type gives ROAD FEEL: nothing, kerb ridges, or rough ground.
enum class Texture : uint8_t { kNone, kKerb, kRough };
// A surface type's texture (game\pad_effects.cpp has where the types come from).
Texture TextureOf(int surface);

// Trigger strength settings: OFF, WEAK, MEDIUM, STRONG; they scale the curves' strengths.
enum Strength : int { kOff = 0, kWeak = 1, kMedium = 2, kStrong = 3 };

// The feel, from the hidden fm4.toml values (game\pad_effects.cpp reads them every frame). Zones are
// the trigger's travel, 0 (at rest) to 9 (fully pulled); strengths 1-8.
struct Tuning {
  // WEAK and STRONG multiply the MEDIUM strengths below (at least 1 where MEDIUM has any).
  float weak_scale = 0.6f, strong_scale = 1.6f;
  // Brake (L2): free before brake_start_zone, then from brake_start_strength rising to
  // brake_end_strength at brake_end_zone and on.
  int brake_start_zone = 8, brake_end_zone = 9;
  int brake_start_strength = 1, brake_end_strength = 2;
  // ABS (ABS PULSE LOW / MEDIUM): ABS counts as acting with the assist on, the brake on and either
  // the car's ABS flag set or a tyre slipping backwards past abs_slip (the flag is seldom set when
  // the car's update ends; under ABS the tyres slip 0.2-0.6, under plain braking up to about 0.15).
  // While it acts (and at least abs_hold_ms), L2 vibrates at abs_hz with abs_low / abs_medium
  // (1-8) from abs_lead zones before the finger to the end of the pull: under the finger wherever it
  // is, as an ABS pedal pulses under the foot. Not acting: the brake's weight, its free part free.
  int abs_hz = 20, abs_low = 2, abs_medium = 3, abs_hold_ms = 150, abs_lead = 1;
  float abs_slip = 0.2f;
  // A locked wheel with the ABS assist off: a vibration of lock_low / lock_medium (1-8) at lock_hz
  // from brake_start_zone while a tyre slips backwards past lock_slip and the brake is on.
  float lock_slip = 0.8f;
  int lock_hz = 40, lock_low = 3, lock_medium = 5;
  // Throttle (R2): a steady weight from throttle_start_strength at rest rising to
  // throttle_end_strength at full pull.
  int throttle_start_strength = 2, throttle_end_strength = 4;
  // ROAD FEEL: while a tyre touches a kerb (or, with road_rough, rough ground: grass, gravel, dirt,
  // sand, cobbles, brick, the bumpiest tarmac) at road_min_kmh or more, and road_hold_ms after, R2
  // vibrates from the finger's zone to the end of the pull with road_strength (MEDIUM; scaled like
  // the strengths, 1-8): on a kerb at road_kerb_hz_per_kmh times the speed, kept within
  // road_kerb_min_hz - road_kerb_max_hz (ridges passing faster the faster the car goes); on rough
  // ground at road_rough_hz.
  int road_strength = 1, road_hold_ms = 60;
  float road_min_kmh = 10.0f, road_kerb_hz_per_kmh = 0.2f;
  int road_kerb_min_hz = 10, road_kerb_max_hz = 60, road_rough_hz = 25;
  bool road_rough = true;
  // A click on R2 (click_ms of vibration at click_hz, click_strength) on a gear change and every
  // limiter_ms within limiter_margin of the limiter: off (the throttle
  // should not move back and forth); clicks = true brings it back.
  bool clicks = false;
  int click_ms = 45, click_hz = 120, click_strength = 7;
  int limiter_ms = 110;
  float limiter_margin = 0.015f;
  // Light bar (fractions of the redline): green up to
  // light_orange_start, a short blend to orange by
  // light_orange_full, red flashing light_flash_hz times a second
  // from light_flash on; light_brightness (0-255) scales it.
  float light_orange_start = 0.8f, light_orange_full = 0.88f, light_flash = 0.98f;
  int light_flash_hz = 8, light_brightness = 255;
};

// The CONTROLLER page's DualSense rows.
struct Options {
  int throttle = kOff;      // DUALSENSE THROTTLE: Strength
  bool road_feel = false;   // DUALSENSE THROTTLE FEEL: STEADY (false) / ROAD FEEL
  int brake = kOff;         // DUALSENSE BRAKE: Strength
  int abs = 0;              // DUALSENSE ABS PULSE: OFF, LOW, MEDIUM
  bool lights = false;      // DUALSENSE LIGHT EFFECTS
};

// What each trigger does, for the dev log.
enum class TriggerMode : uint8_t { kFree, kResistance, kAbs, kLock, kRoad, kClick };
const char* NameOf(TriggerMode mode);

// As rex::input::PadEffects (SDK patch 94); the default is the pad as the driver leaves it.
struct Output {
  rex::input::dualsense::TriggerEffect left_trigger = rex::input::dualsense::Off();
  rex::input::dualsense::TriggerEffect right_trigger = rex::input::dualsense::Off();
  std::optional<rex::input::dualsense::Rgb> light_bar;  // empty: the player number's colour
  TriggerMode brake = TriggerMode::kFree, throttle = TriggerMode::kFree;
};

// Per-zone strengths 0-8 (0: none in that zone).
using Zones = std::array<uint8_t, rex::input::dualsense::kZones>;

// Keeps the state between frames (the road texture, the ABS pulse, the last gear).
class Feel {
 public:
  // One frame while driving, at `now_ms` (a steady clock).
  Output Drive(int64_t now_ms, const CarInput& car, const Tuning& tuning, const Options& options);
  // Not driving (menus, pause, replays, another car): the pad as the driver leaves it; the state
  // is forgotten.
  Output Idle();

  // The light bar for `rpm_fraction` of the redline at `now_ms` (exposed for the tests).
  static rex::input::dualsense::Rgb ShiftLight(float rpm_fraction, int64_t now_ms,
                                               const Tuning& tuning);
  // A setting's strength for a MEDIUM strength (0 stays 0; others at least 1, at most 8).
  static int Scaled(int medium, int setting, const Tuning& tuning);
  // The steady weights: the brake's and the throttle's per-zone strengths for a setting.
  static Zones BrakeZones(int setting, const Tuning& tuning);
  static Zones ThrottleZones(int setting, const Tuning& tuning);

  // The R2 strengths last worked out, and the road texture R2 last vibrated for.
  const Zones& throttle_zones() const { return throttle_zones_; }
  Texture road_texture() const { return road_texture_; }

 private:
  Zones throttle_zones_{};
  Texture road_texture_ = Texture::kNone;
  int64_t road_until_ = 0;
  std::optional<int> gear_;
  int64_t click_until_ = 0;
  int64_t next_limiter_click_ = 0;
  int64_t abs_until_ = 0;
};

}  // namespace fm4::dualsense_feel
