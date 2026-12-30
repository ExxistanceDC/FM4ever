// Where the new version's notice goes on the mode select (app\update_notice.cpp), and when it may show. Pure, for
// app\update_notice_test.cpp.
//
// The mode select's header, in the game's 1280x720 units (its 16:9 frame, as large as the window holds, centred; below
// 16:9 the header moves down with that frame): the FORZA MOTORSPORT logo from y 95 to 135 and x 88 to 404, the rule
// under it at 178 to 184. The notice is centred across the window, right of the logo at every shape, with its middle on
// the logo's (kMiddle), so it stands in the header between the logo and the screen's right edge, clear of the rule.
#pragma once

#include <algorithm>
#include <cmath>

namespace fm4::update_notice {

inline constexpr float kLogoTop = 95.0f, kLogoBottom = 135.0f, kLogoRight = 404.0f, kRuleTop = 178.0f;
inline constexpr float kMiddle = 115.0f;
// The corners' radius, a share of the notice's height: 5 pixels at 1080p (the achievement pop-up's is 0.5, round ends).
inline constexpr float kCorner = 5.0f / 76.0f;

// The notice's top edge in window pixels, for a notice `height` pixels tall.
inline float TopOf(float display_w, float display_h, float height, float middle = kMiddle) {
  const float s = std::min(display_h / 720.0f, display_w / 1280.0f);
  const float origin = display_h * 0.5f - 360.0f * s;
  return std::max(0.0f, std::round(origin + middle * s - height * 0.5f));
}

// How it comes and goes, the pick (the achievement pop-up's badge that opens to the right was too much like an
// achievement): a thin line opens up and down into the box, and it closes the same way. The share of its height the box
// has `age` seconds after it appeared, for a notice that lasts `lasts`.
inline constexpr double kOpenTime = 0.38, kCloseTime = 0.30;
inline constexpr float kLine = 0.03f;
inline float Openness(double age, double lasts) {
  const auto eased = [](double p) {  // fast, then settling
    return p <= 0.0 ? 0.0 : p >= 1.0 ? 1.0 : 1.0 - std::pow(2.0, -10.0 * p);
  };
  const double open = std::min(eased(age / kOpenTime), eased((lasts - age) / kCloseTime));
  return kLine + (1.0f - kLine) * float(open);
}

// When it shows: once the mode select has taken input at its top list for kSettle with nothing else on screen; it then
// runs its time by itself, and goes early (kLeave) when the player leaves the screen. The version counts as told once
// it has been up for kTold. A gap of up to kHitch (a slow frame: the screen's input runs once a frame) is neither
// something over the screen nor the player leaving it. Times in seconds.
inline constexpr double kSettle = 1.5, kTold = 2.5, kLeave = 0.2, kHitch = 0.35;

class Timing {
 public:
  enum class Phase { kWaiting, kShowing, kLeaving, kOver };
  struct Now {
    bool on_screen = false;  // the mode select is the screen up
    bool free = false;       // ... at its top list, taking input, with no pop-up, movie, guide or achievement over it
    bool ready = false;      // the notice's pictures are there
  };

  // One frame at `now` (seconds, any start), for a notice that lasts `lasts`.
  Phase Step(double now, const Now& n, double lasts) {
    if (n.free) free_at_ = now;
    if (n.on_screen) on_screen_at_ = now;
    switch (phase_) {
      case Phase::kWaiting:
        if (!n.free) {
          if (now - free_at_ > kHitch) free_since_ = -1.0;
        } else if (free_since_ < 0.0) {
          free_since_ = now;
        } else if (n.ready && now - free_since_ >= kSettle) {
          phase_ = Phase::kShowing;
          since_ = now;
        }
        break;
      case Phase::kShowing:
        if (now - since_ >= lasts) {
          phase_ = Phase::kOver;
        } else if (!n.on_screen && now - on_screen_at_ > kHitch) {
          phase_ = Phase::kLeaving;
          left_ = now;
        }
        break;
      case Phase::kLeaving:
        if (now - left_ >= kLeave) phase_ = Phase::kOver;
        break;
      case Phase::kOver:
        break;
    }
    return phase_;
  }
  double Age(double now) const { return now - since_; }
  // 1, falling to 0 as it leaves early.
  float Alpha(double now) const {
    return phase_ == Phase::kLeaving ? float(std::clamp(1.0 - (now - left_) / kLeave, 0.0, 1.0)) : 1.0f;
  }
  // The player has had time to read it.
  bool Told(double now) const {
    const double until = phase_ == Phase::kLeaving ? left_ : now;
    return phase_ != Phase::kWaiting && until - since_ >= kTold;
  }

 private:
  Phase phase_ = Phase::kWaiting;
  double free_since_ = -1.0, since_ = 0.0, left_ = 0.0;
  double free_at_ = -1.0, on_screen_at_ = -1.0;  // last seen so
};

}  // namespace fm4::update_notice
