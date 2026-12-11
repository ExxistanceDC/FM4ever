// The guide's walk to the main menu (game\guide_game.cpp): its timing rules, pure logic over a clock in
// milliseconds so app\guide_chord_test.cpp can check them. After a race is quit the game runs its own scene changes
// for a while (the race unloaded, the menus' environment loaded, its post-race menu shown); a step down the screen
// stack in the middle of them is undone by the next one (the walk stepped back
// from a passing screen, the game's post-race menu came up over it and later dropped the player in FREE PLAY). So the
// walk steps only from a screen that has taken input steadily for a while, and counts as arrived only when the mode
// select has.
#pragma once

#include <cstdint>

namespace fm4::guide_walk {

inline constexpr int64_t kSettleMs = 1500;  // a screen counts as settled after taking input this long
inline constexpr int64_t kGapMs = 300;      // input missing this long ends a run

// One run of input on one screen (0 = no screen, any thread's caller keeps its own).
class Steady {
 public:
  // A frame of input on `screen` at `now_ms`.
  void Seen(uint32_t screen, int64_t now_ms) {
    if (screen != screen_ || now_ms - last_ >= kGapMs) {
      screen_ = screen;
      since_ = now_ms;
    }
    last_ = now_ms;
  }
  // The same screen has taken input without a break for at least `ms`, up to now.
  bool For(int64_t now_ms, int64_t ms = kSettleMs) const {
    return screen_ != 0 && now_ms - last_ < kGapMs && now_ms - since_ >= ms;
  }
  void Reset() { screen_ = 0; since_ = last_ = 0; }
  uint32_t screen() const { return screen_; }

 private:
  uint32_t screen_ = 0;
  int64_t since_ = 0;
  int64_t last_ = 0;
};

// The black cover over the walk: the screen fades to black as the walk starts,
// stays black while it runs and fades back in when it has arrived (or failed:
// never left black). Alpha 0 the game as it is, 1 black. Times in milliseconds.
class Cover {
 public:
  static constexpr int64_t kFadeMs = 250;   // each way
  static constexpr int64_t kMaxMs = 65000;  // fades back in by itself after this, whatever the walk does

  // The walk starts: fade out from wherever the cover is.
  void Start(int64_t now_ms) {
    base_ = Alpha(now_ms);
    started_ = true;
    start_ = now_ms;
    end_ = 0;
    ended_ = false;
  }
  // The walk has arrived or stopped: fade back in (once).
  void Finish(int64_t now_ms) {
    if (started_ && !ended_) {
      end_ = now_ms;
      ended_ = true;
    }
  }
  float Alpha(int64_t now_ms) const {
    if (!started_) return 0.0f;
    const int64_t end = EndAt();
    if (now_ms < end) return Up(now_ms);
    return Clamp(Up(end) - float(now_ms - end) / float(kFadeMs));
  }
  // Fully black: the walk may act unseen.
  bool Black(int64_t now_ms) const { return started_ && now_ms < EndAt() && Up(now_ms) >= 1.0f; }
  // Between the start and the fade back in: the walk's own sounds are kept quiet.
  bool Quiet(int64_t now_ms) const {
    return started_ && now_ms < EndAt();
  }
  // Nothing more to draw.
  bool Done(int64_t now_ms) const { return !started_ || (now_ms >= EndAt() && Alpha(now_ms) <= 0.0f); }

 private:
  static float Clamp(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
  float Up(int64_t t) const { return Clamp(base_ + float(t - start_) / float(kFadeMs)); }
  int64_t EndAt() const { return ended_ ? end_ : start_ + kMaxMs; }

  bool started_ = false;
  bool ended_ = false;
  int64_t start_ = 0;
  int64_t end_ = 0;
  float base_ = 0.0f;
};

}  // namespace fm4::guide_walk
