// Unit test of the benchmark's way back into My Profile (game\benchmark_walk.h): built only when asked for,
// then run:
//   cmake --build out\fm4 --target fm4_benchmark_walk_test
//   out\fm4\fm4_benchmark_walk_test.exe        (exit code 0 = every case passed)
#include <cstdio>

#include "game/benchmark_walk.h"

using namespace fm4::benchmark;

namespace {

int g_failed = 0;

const char* Name(ReturnAction a) {
  switch (a) {
    case ReturnAction::kWait: return "wait";
    case ReturnAction::kPressA: return "press A";
    case ReturnAction::kAskModeSelect: return "ask the mode select";
    case ReturnAction::kArrived: return "arrived";
    case ReturnAction::kStop: return "stop";
  }
  return "?";
}

void Expect(const char* what, ReturnAction got, ReturnAction want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %s, want %s\n", what, Name(got), Name(want));
}
void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

ReturnView At(int64_t ms, bool home, bool mode_select, bool profile = false, bool other = false) {
  ReturnView v;
  v.now_ms = ms;
  v.career_home_up = home;
  v.mode_select_up = mode_select;
  v.profile_scene = profile;
  v.other_scene = other;
  return v;
}

void Routes() {
  Expect("mode 0", int(RouteOfMode(0)), int(Route::kModeSelect));
  Expect("mode 10 (PLAY CAREER)", int(RouteOfMode(10)), int(Route::kCareerHome));
  Expect("mode 9", int(RouteOfMode(9)), int(Route::kCareerHome));
  Expect("mode 0x11", int(RouteOfMode(0x11)), int(Route::kCareerHome));
  Expect("mode 0x16", int(RouteOfMode(0x16)), int(Route::kCareerHome));
  Expect("mode 5 (Quick Race)", int(RouteOfMode(5)), int(Route::kUnknown));
  Expect("mode 24 (a replay)", int(RouteOfMode(24)), int(Route::kUnknown));
}

// The runs earlier (the career home's MY PROFILE): one A at once, My Profile's scene, done - as before.
void CareerHome() {
  ProfileReturn r(Route::kCareerHome, 0);
  Expect("home: A at once", r.Next(At(0, true, false)), ReturnAction::kPressA);
  Expect("home: waits for the scene", r.Next(At(500, false, false)), ReturnAction::kWait);
  Expect("home: arrived", r.Next(At(900, false, false, true)), ReturnAction::kArrived);
  Expect("home: one press", r.Tries(), 1);
}

// A press the menu dropped (still coming in): once more, on the same screen.
void CareerHomeDropped() {
  ProfileReturn r(Route::kCareerHome, 0);
  Expect("dropped: A", r.Next(At(0, true, false)), ReturnAction::kPressA);
  Expect("dropped: wait", r.Next(At(2000, true, false)), ReturnAction::kWait);
  Expect("dropped: A again", r.Next(At(3100, true, false)), ReturnAction::kPressA);
  Expect("dropped: no third", r.Next(At(6200, true, false)), ReturnAction::kStop);
  Expect("dropped: stays stopped", r.Next(At(6300, true, false, true)), ReturnAction::kStop);
}

// The run came from the mode select's My Profile. No A there - the mode select is
// asked to open My Profile, and it comes.
void ModeSelect() {
  ProfileReturn r(Route::kModeSelect, 0);
  Expect("mode select: waits for a screen", r.Next(At(100, false, false)), ReturnAction::kWait);
  Expect("mode select: asked", r.Next(At(200, false, true)), ReturnAction::kAskModeSelect);
  Expect("mode select: wait", r.Next(At(250, false, false)), ReturnAction::kWait);
  Expect("mode select: arrived", r.Next(At(400, false, false, true)), ReturnAction::kArrived);
}

// What went wrong, now: the career home must never take an A when the run did not come from it.
void CareerHomeNotTheRoute() {
  ProfileReturn r(Route::kModeSelect, 0);
  Expect("not the route: stop", r.Next(At(200, true, false)), ReturnAction::kStop);
  ProfileReturn u(Route::kUnknown, 0);
  Expect("unknown route, career home: stop", u.Next(At(200, true, false)), ReturnAction::kStop);
  ProfileReturn m(Route::kUnknown, 0);
  Expect("unknown route, mode select: asked (nothing pressed)", m.Next(At(200, false, true)),
         ReturnAction::kAskModeSelect);
}

// After the press, any scene but My Profile's: stop at once, no second press.
void OtherScene() {
  ProfileReturn r(Route::kCareerHome, 0);
  Expect("other: A", r.Next(At(0, true, false)), ReturnAction::kPressA);
  Expect("other: the World Tour map", r.Next(At(800, false, false, false, true)), ReturnAction::kStop);
  ProfileReturn s(Route::kModeSelect, 0);
  Expect("other (mode select): asked", s.Next(At(0, false, true)), ReturnAction::kAskModeSelect);
  Expect("other (mode select): the career home's scene", s.Next(At(300, false, false, false, true)),
         ReturnAction::kStop);
}

// Nothing it knows takes the controller (a popup, a screen of another route): stop within kPlaceMs, nothing pressed.
void NoKnownScreen() {
  ProfileReturn r(Route::kCareerHome, 1000);
  Expect("none: wait", r.Next(At(1000, false, false)), ReturnAction::kWait);
  Expect("none: still waiting", r.Next(At(1000 + ProfileReturn::kPlaceMs, false, false)), ReturnAction::kWait);
  Expect("none: stop", r.Next(At(1001 + ProfileReturn::kPlaceMs, false, false)), ReturnAction::kStop);
  Expect("none: nothing pressed", r.Tries(), 0);
  ProfileReturn b(Route::kCareerHome, 0);
  Expect("both inputs at once: not a known place", b.Next(At(10, true, true)), ReturnAction::kWait);
}

// No answer and the screen changed: stop, no press on the new one.
void ScreenChanged() {
  ProfileReturn r(Route::kModeSelect, 0);
  Expect("changed: asked", r.Next(At(0, false, true)), ReturnAction::kAskModeSelect);
  Expect("changed: now the career home", r.Next(At(3100, true, false)), ReturnAction::kStop);
}

// The whole walk is bounded: at most two tries a few seconds apart.
void Bounded() {
  ProfileReturn r(Route::kModeSelect, 0);
  int64_t t = 0;
  int acts = 0;
  ReturnAction a = ReturnAction::kWait;
  for (; t < 60000; t += 5) {
    a = r.Next(At(t, false, true));
    if (a == ReturnAction::kAskModeSelect) ++acts;
    if (a == ReturnAction::kStop) break;
  }
  Expect("bounded: stopped", a, ReturnAction::kStop);
  Expect("bounded: two requests", acts, 2);
  Expect("bounded: within 7 s", t <= 2 * ProfileReturn::kAnswerMs + 1000, 1);
}

}  // namespace

int main() {
  Routes();
  CareerHome();
  CareerHomeDropped();
  ModeSelect();
  CareerHomeNotTheRoute();
  OtherScene();
  NoKnownScreen();
  ScreenChanged();
  Bounded();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
