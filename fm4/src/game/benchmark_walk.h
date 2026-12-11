// The benchmark's way back into My Profile after the replay (game\benchmark.cpp's Leave). Pure, so
// game\benchmark_walk_test.cpp checks it.
//
// Once the replay theater's B has left the replay's game mode, the screen under it takes the controller again: the
// one My Profile was opened from. Two are known, and the run goes back the way it came:
//   - the career home (CMainMenu, scene 0x6B; PLAY CAREER > MY PROFILE, a career game mode 9-0x11 or 0x16): its
//     focus is still on MY PROFILE, and A opens My Profile (scene 0x7D), as runs did earlier;
//   - the mode select (CSplash, scene 0xDD; SELECT's OPTIONS shortcut, or the in-game guide's OPTIONS,
//     game mode 0): nothing is pressed; the mode select opens My Profile at its next input as SELECT
//     does (game\mode_select_options.cpp RequestProfile).
// A run started from the mode select's My Profile pressed A there (PLAY CAREER:
// the career home, GO RACE focused), then on GO RACE (the World Tour map), then on the map for ~50 s (an event's
// SWITCH CAR prompt), under the cover. So: A only on the career home, and only when the run came from it; after a
// press or a request only My Profile's scene may come (any other scene: stop at once); a screen it does not know,
// or no answer, stops the walk in a few seconds. The caller then lifts the cover and leaves the player there.
#pragma once

#include <cstdint>

namespace fm4::benchmark {

// Where the run's My Profile was opened from, by the game mode at the run's start ([0x82DC3828] + 0x10).
enum class Route { kUnknown, kCareerHome, kModeSelect };

inline Route RouteOfMode(uint32_t mode) {
  if (mode == 0) return Route::kModeSelect;  // the mode select's own mode (mode_select_options.cpp)
  // The career's modes (sub_82520400's career branch: 9-0x11, 0x16); PLAY CAREER sets 10.
  if ((mode >= 9 && mode <= 0x11) || mode == 0x16) return Route::kCareerHome;
  return Route::kUnknown;
}

inline const char* RouteName(Route r) {
  switch (r) {
    case Route::kCareerHome: return "the career home";
    case Route::kModeSelect: return "the mode select";
    case Route::kUnknown: break;
  }
  return "an unknown screen";
}

// What the walk sees at one look (every few ms).
struct ReturnView {
  int64_t now_ms = 0;
  bool career_home_up = false;  // the career home's input ran in the last 150 ms
  bool mode_select_up = false;  // the mode select's input ran in the last 150 ms
  bool profile_scene = false;   // My Profile's scene (0x7D) has come since the replay was left
  bool other_scene = false;     // another scene has come since the walk's first press or request
};

enum class ReturnAction {
  kWait,           // look again
  kPressA,         // A on the career home
  kAskModeSelect,  // the mode select to open My Profile (no press)
  kArrived,        // My Profile's scene came
  kStop,           // stop here: Why() says why
};

class ProfileReturn {
 public:
  static constexpr int64_t kPlaceMs = 3000;   // a known screen takes input within this, or the walk stops
  static constexpr int64_t kAnswerMs = 3000;  // My Profile's scene comes this long after a press / request
  static constexpr int kTries = 2;            // presses (or requests) at most: a press a menu dropped is tried again

  ProfileReturn(Route route, int64_t start_ms) : route_(route), start_ms_(start_ms) {}

  ReturnAction Next(const ReturnView& v) {
    if (stopped_) return ReturnAction::kStop;
    if (v.profile_scene) return ReturnAction::kArrived;
    if (tries_ > 0 && v.other_scene) return Stop("another scene came instead of My Profile's");
    // Which screen has the controller; both at once is not a place the walk knows.
    Route up = Route::kUnknown;
    if (v.career_home_up && !v.mode_select_up) up = Route::kCareerHome;
    if (v.mode_select_up && !v.career_home_up) up = Route::kModeSelect;
    if (tries_ == 0) {
      if (up == Route::kUnknown) {
        if (v.now_ms - start_ms_ > kPlaceMs) return Stop("no screen it knows took the controller");
        return ReturnAction::kWait;
      }
      // A presses only on the career home the run came from; the mode select's opening presses nothing.
      if (up == Route::kCareerHome && route_ != Route::kCareerHome) {
        return Stop("the career home came back, but the run did not start from it");
      }
      return Act(up, v.now_ms);
    }
    if (v.now_ms - acted_ms_ <= kAnswerMs) return ReturnAction::kWait;
    // No answer: once more on the same screen, if it is still the one up.
    if (tries_ >= kTries) return Stop("My Profile did not come");
    if (up != acted_on_) return Stop("the screen changed without My Profile's scene");
    return Act(up, v.now_ms);
  }

  const char* Why() const { return why_; }
  int Tries() const { return tries_; }
  Route ActedOn() const { return acted_on_; }

 private:
  ReturnAction Act(Route up, int64_t now_ms) {
    ++tries_;
    acted_on_ = up;
    acted_ms_ = now_ms;
    return up == Route::kCareerHome ? ReturnAction::kPressA : ReturnAction::kAskModeSelect;
  }
  ReturnAction Stop(const char* why) {
    stopped_ = true;
    why_ = why;
    return ReturnAction::kStop;
  }

  Route route_;
  int64_t start_ms_;
  int64_t acted_ms_ = 0;
  int tries_ = 0;
  Route acted_on_ = Route::kUnknown;
  bool stopped_ = false;
  const char* why_ = "";
};

}  // namespace fm4::benchmark
