#include "app/dualsense_feel.h"

#include <algorithm>
#include <cmath>

namespace fm4::dualsense_feel {

namespace ds = rex::input::dualsense;

namespace {

constexpr float kPressed = 0.05f;  // a pedal past this is in use
constexpr ds::Rgb kOrange{255, 48, 0};

int Clamp(int v, int lo, int hi) { return std::min(std::max(v, lo), hi); }

// Strengths from `from` at zone `start` rising in a straight line to `to` at zone `end`, held at
// `to` past it; nothing before `start`.
Zones Ramp(int start, int end, int from, int to) {
  Zones z{};
  if (from <= 0 && to <= 0) return z;
  start = Clamp(start, 0, ds::kZones - 1);
  end = Clamp(end, start, ds::kZones - 1);
  for (int i = start; i < ds::kZones; ++i) {
    const float x = end > start ? std::min(1.0f, float(i - start) / float(end - start)) : 1.0f;
    z[size_t(i)] = uint8_t(Clamp(int(std::lround(float(from) + float(to - from) * x)), 1, 8));
  }
  return z;
}

}  // namespace

const char* NameOf(TriggerMode mode) {
  switch (mode) {
    case TriggerMode::kResistance: return "resistance";
    case TriggerMode::kAbs: return "abs";
    case TriggerMode::kLock: return "lock";
    case TriggerMode::kRoad: return "road";
    case TriggerMode::kClick: return "click";
    default: return "free";
  }
}

ds::Rgb Feel::ShiftLight(float rpm_fraction, int64_t now_ms, const Tuning& tuning) {
  const float scale = float(Clamp(tuning.light_brightness, 0, 255));
  if (rpm_fraction >= tuning.light_flash && tuning.light_flash_hz > 0) {
    // Red, on and off light_flash_hz times a second.
    const int64_t half_period_ms = std::max<int64_t>(1, 500 / tuning.light_flash_hz);
    const bool on = (now_ms / half_period_ms) % 2 == 0;
    return on ? ds::Rgb{uint8_t(scale), 0, 0} : ds::Rgb{0, 0, 0};
  }
  const float span = tuning.light_orange_full - tuning.light_orange_start;
  float t = span > 0 ? (rpm_fraction - tuning.light_orange_start) / span
                     : float(rpm_fraction >= tuning.light_orange_full);
  t = std::clamp(t, 0.0f, 1.0f);
  // Green -> orange. The DualSense's red LED outshines its green, so its orange is red with green
  // at under a fifth of it (255, 48, 0); half-and-half reads as yellow.
  const float red = t * kOrange.red / 255.0f;
  const float green = 1.0f + t * (kOrange.green / 255.0f - 1.0f);
  return ds::Rgb{uint8_t(std::lround(red * scale)), uint8_t(std::lround(green * scale)), 0};
}

int Feel::Scaled(int medium, int setting, const Tuning& t) {
  if (setting <= kOff || medium <= 0) return 0;
  const float scale = setting == kWeak ? t.weak_scale : setting >= kStrong ? t.strong_scale : 1.0f;
  return Clamp(int(std::lround(float(medium) * scale)), 1, 8);
}

Zones Feel::BrakeZones(int setting, const Tuning& t) {
  if (setting <= kOff) return Zones{};
  return Ramp(t.brake_start_zone, t.brake_end_zone, Scaled(t.brake_start_strength, setting, t),
              Scaled(t.brake_end_strength, setting, t));
}

Zones Feel::ThrottleZones(int setting, const Tuning& t) {
  if (setting <= kOff) return Zones{};
  return Ramp(0, ds::kZones - 1, Scaled(t.throttle_start_strength, setting, t),
              Scaled(t.throttle_end_strength, setting, t));
}

Texture TextureOf(int surface) {
  // Media\physics\surfaceTypes.xml, in its order: 6 RumbleStrip and 51 SpeedBump (category
  // RumbleStrip) are kerbs. Rough: the off-road ground (OffRoadness 1, category SoftWorld: 1 Dirt,
  // 2 Grass, 23 Gravel, 24 Sand, 25 SlowGrass, 27 Quicksand) and the hard surfaces whose own
  // Bumpiness Rumble is 0.01 or more (10 Brick, 13 Grasscrete, 38 BrickNoPenalty, 41 / 44
  // BumpyAsphalt / BumpyConcreteExtreme, 46-49 the cobblestones). Plain and slightly bumpy tarmac,
  // walls and objects: none.
  switch (surface) {
    case 6: case 51:
      return Texture::kKerb;
    case 1: case 2: case 23: case 24: case 25: case 27:
    case 10: case 13: case 38: case 41: case 44: case 46: case 47: case 48: case 49:
      return Texture::kRough;
    default:
      return Texture::kNone;
  }
}

Output Feel::Drive(int64_t now_ms, const CarInput& car, const Tuning& t, const Options& options) {
  Output out;
  const bool changed_gear = gear_ && *gear_ != car.gear;
  gear_ = car.gear;

  // Throttle (R2): a steady weight; with ROAD FEEL, a faint vibration from the finger on while a
  // tyre runs over a kerb or rough ground.
  if (options.throttle > kOff) {
    throttle_zones_ = ThrottleZones(options.throttle, t);
    out.throttle = TriggerMode::kResistance;
    out.right_trigger = ds::ZoneFeedback(throttle_zones_);
    if (options.road_feel) {
      Texture under = Texture::kNone;  // a kerb outranks rough ground
      if (car.speed_kmh >= t.road_min_kmh) {
        for (const int s : car.surface) {
          const Texture x = TextureOf(s);
          if (x == Texture::kKerb || (x == Texture::kRough && t.road_rough && under == Texture::kNone)) {
            under = x;
          }
        }
      }
      if (under != Texture::kNone) {
        road_texture_ = under;
        road_until_ = now_ms + std::max(0, t.road_hold_ms);
      }
      if (now_ms < road_until_ && road_texture_ != Texture::kNone) {
        const int hz = road_texture_ == Texture::kKerb
                           ? Clamp(int(std::lround(car.speed_kmh * t.road_kerb_hz_per_kmh)),
                                   std::max(1, t.road_kerb_min_hz),
                                   Clamp(t.road_kerb_max_hz, std::max(1, t.road_kerb_min_hz), 255))
                           : Clamp(t.road_rough_hz, 1, 255);
        const int finger = Clamp(int(car.finger * float(ds::kZones)), 0, ds::kZones - 1);
        out.right_trigger =
            ds::Vibration(finger, Clamp(Scaled(t.road_strength, options.throttle, t), 1, 8), hz);
        out.throttle = TriggerMode::kRoad;
      } else {
        road_texture_ = Texture::kNone;
      }
    }
    // The clicks (off unless t.clicks): a gear change, and the limiter every limiter_ms.
    if (t.clicks) {
      if (changed_gear) click_until_ = std::max(click_until_, now_ms + t.click_ms);
      const bool at_limiter = car.limiter_rpm > 0 && car.throttle > kPressed &&
                              car.rpm >= car.limiter_rpm * (1.0f - t.limiter_margin);
      if (!at_limiter) {
        next_limiter_click_ = 0;
      } else if (now_ms >= next_limiter_click_) {
        click_until_ = std::max(click_until_, now_ms + t.click_ms);
        next_limiter_click_ = now_ms + std::max(t.limiter_ms, t.click_ms + 10);
      }
      if (now_ms < click_until_) {
        out.right_trigger = ds::Vibration(0, Clamp(t.click_strength, 1, 8), Clamp(t.click_hz, 1, 255));
        out.throttle = TriggerMode::kClick;
      }
    }
  } else {
    throttle_zones_ = Zones{};
    road_texture_ = Texture::kNone;
  }

  // Brake (L2): free, then firming at the end of the pull. While ABS acts it
  // vibrates from just before the finger to the end of the pull, wherever
  // the finger is - modelled on the lock-up buzz, gentler. With the ABS
  // assist off, a locked wheel buzzes in the brake's zones (kept as it is).
  const Zones brake = BrakeZones(options.brake, t);
  const int start = Clamp(t.brake_start_zone, 0, ds::kZones - 1);
  const bool braking = car.brake > kPressed;
  const bool abs_acting = options.abs > 0 && car.abs_enabled && braking &&
                          (car.abs_active || car.wheel_lock >= t.abs_slip);
  if (abs_acting) abs_until_ = now_ms + t.abs_hold_ms;
  const bool locked = options.abs > 0 && !car.abs_enabled && braking && car.wheel_lock >= t.lock_slip;
  const int finger = Clamp(int(car.brake_finger * float(ds::kZones)), 0, ds::kZones - 1);
  const int from = Clamp(finger - std::max(0, t.abs_lead), 0, ds::kZones - 1);
  if (locked) {
    out.left_trigger = ds::Vibration(start, Clamp(options.abs >= 2 ? t.lock_medium : t.lock_low, 1, 8),
                                     Clamp(t.lock_hz, 1, 255));
    out.brake = TriggerMode::kLock;
  } else if (options.abs > 0 && now_ms < abs_until_) {
    out.left_trigger = ds::Vibration(from, Clamp(options.abs >= 2 ? t.abs_medium : t.abs_low, 1, 8),
                                     Clamp(t.abs_hz, 1, 255));
    out.brake = TriggerMode::kAbs;
  } else if (options.brake > kOff) {
    out.left_trigger = ds::ZoneFeedback(brake);
    out.brake = TriggerMode::kResistance;
  }

  if (options.lights && car.redline_rpm > 0) {
    out.light_bar = ShiftLight(car.rpm / car.redline_rpm, now_ms, t);
  }
  return out;
}

Output Feel::Idle() {
  throttle_zones_ = Zones{};
  road_texture_ = Texture::kNone;
  road_until_ = 0;
  gear_.reset();
  click_until_ = 0;
  next_limiter_click_ = 0;
  abs_until_ = 0;
  return Output{};
}

}  // namespace fm4::dualsense_feel
