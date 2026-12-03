// When SELECT on the mode select opens OPTIONS (game\mode_select_options.cpp): once per press, and not
// again while the screen is still leaving; and when SELECT inside the OPTIONS it opened goes on to the career home.
// Pure, so game\mode_select_options_test.cpp checks it.
//
// SELECT is read every frame the mode select takes input: a SELECT held from another screen (or still held as the
// mode select comes back) reads as held, not as a new press. The opening of My Profile only starts the change of
// screen, so after SELECT fires the gate waits until the mode select's input has been away (a gap of more than
// 150 ms: it left) or 3 s have passed (it never went).
#pragma once

#include <cstdint>

namespace fm4::mode_select_options {

struct PressGate {
  static constexpr int64_t kGapMs = 150, kLeavingMs = 3000;

  // One frame of the mode select's input at `now_ms`: `down` SELECT read as down, `can_offer` the screen offers it
  // (the list's top level, no popup over it). True when SELECT opens OPTIONS now; `*offered`: the prompt shows.
  bool Frame(int64_t now_ms, bool down, bool can_offer, bool* offered) {
    const bool returned = !seen_ || now_ms - seen_ms_ > kGapMs;
    seen_ = true;
    seen_ms_ = now_ms;
    if (leaving_ && (returned || now_ms - fired_ms_ > kLeavingMs)) leaving_ = false;
    // (The first frame after a gap counts as held: a press must start while the mode select takes input.)
    const bool was_down = down_ || returned;
    down_ = down;
    const bool offer = can_offer && !leaving_;
    const bool fire = offer && down && !was_down;
    if (fire) {
      leaving_ = true;
      fired_ms_ = now_ms;
    }
    *offered = offer && !fire;
    return fire;
  }

 private:
  bool seen_ = false, leaving_ = false, down_ = false;
  int64_t seen_ms_ = 0, fired_ms_ = 0;
};

// The OPTIONS route (My Profile opened by SELECT on the mode select) and SELECT (home) on it: the route lasts until
// the mode select takes input again after a gap (or 3 s on, if the screen never went). Home on the route does
// nothing while the SELECT that opened it has not been let go yet (`opening_held`, watched by the caller), so one
// press or hold never both opens OPTIONS and goes home. Home on the route goes back to the mode select (the game's
// own handler, in the career's mode), which then opens the career home - if it comes back within 5 s.
struct OptionsRoute {
  static constexpr int64_t kHomeWaitMs = 5000;

  void Opened(int64_t now_ms) {
    active_ = true;
    opened_ms_ = now_ms;
  }
  // A screen's SELECT (home) at `now_ms`: kNotOurs (the game's own, off the route), kHeld (the opening press still
  // down: nothing to do), kHome (on the route: the career home is to follow).
  enum class Home { kNotOurs, kHeld, kHome };
  Home OnHome(int64_t now_ms, bool opening_held) {
    if (!active_) return Home::kNotOurs;
    if (opening_held) return Home::kHeld;
    home_ = true;
    home_ms_ = now_ms;
    return Home::kHome;
  }
  // The mode select's input runs; `returned`: it had been away. True: open the career home now.
  bool ModeSelect(int64_t now_ms, bool returned) {
    if (active_ && (returned || now_ms - opened_ms_ > PressGate::kLeavingMs)) active_ = false;
    if (!home_ || !returned) return false;
    home_ = false;
    return now_ms - home_ms_ < kHomeWaitMs;
  }
  bool active() const { return active_; }

 private:
  bool active_ = false, home_ = false;
  int64_t opened_ms_ = 0, home_ms_ = 0;
};

}  // namespace fm4::mode_select_options
