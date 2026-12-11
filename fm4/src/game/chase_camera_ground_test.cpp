// Unit test of the chase cameras' bridge rule (game\chase_camera_ground_rules.h): built only when asked
// for, then run:
//   cmake --build out\fm4 --target fm4_chase_camera_ground_test
//   out\fm4\fm4_chase_camera_ground_test.exe        (exit code 0 = every case passed)
// Heights are the measured ones: FM4 holds CHASE FAR 2.5 m and CHASE
// NEAR 2.08 m over the road.
#include <cstdio>

#include "game/chase_camera_ground_rules.h"

using namespace fm4::chase_ground;

namespace {

int g_failed = 0;

void Expect(const char* what, bool got, bool want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %d, want %d\n", what, got, want);
}

}  // namespace

int main() {
  // Sidewinder's crossover: road -0.90, deck top 3.80 (4.70 over the road).
  const float road = -0.90f, deck = 3.80f;
  Expect("far camera under the deck: lifted by the game", WouldLift(road + 2.5f, deck), true);
  Expect("far camera under the deck: uses the road", IsUnderpass(road + 2.5f, deck, true, road), true);
  // The near camera's probe finds the road itself (2.08 m under it, nearer than the deck): nothing to change.
  Expect("near camera at Sidewinder: the road, no lift", WouldLift(road + 2.08f, road), false);
  Expect("near camera at Sidewinder: not an underpass", IsUnderpass(road + 2.08f, road, true, road), false);
  // A camera springing low under the deck still finds the road under it.
  Expect("far camera 0.6 m low", IsUnderpass(road + 1.9f, deck, true, road), true);

  // Rally di Positano's overhang: lower road -13.5, the upper road's edge -9.3 over it (4.2 m).
  Expect("Positano, near camera", IsUnderpass(-13.5f + 2.08f, -9.3f, true, -13.5f), true);
  Expect("Positano, far camera", IsUnderpass(-13.5f + 2.5f, -9.3f, true, -13.5f), true);

  // Rising ground behind the car (a crest): the ground is over the camera and nothing is under it. As in FM4.
  Expect("crest: lifted", WouldLift(10.0f, 10.6f), true);
  Expect("crest: nothing under", IsUnderpass(10.0f, 10.6f, false, 0.0f), false);
  // The second probe finds the same hill surface (it lies within its reach): no room, as in FM4.
  Expect("crest: the same surface", IsUnderpass(10.0f, 10.6f, true, 10.6f), false);
  // The camera sunk just into the road: the game's lift stays.
  Expect("sunk camera", IsUnderpass(5.0f, 4.9f, true, 4.9f), false);

  // A raised platform 1.3 m over the road (Silverstone, Autopark): under the camera, never lifts it.
  Expect("platform under the camera", WouldLift(2.5f, 1.3f), false);
  // ...and if the camera springs below it, too little room for a car under it: the game's lift stays.
  Expect("platform over a low camera", IsUnderpass(1.2f, 1.3f, true, 0.0f), false);
  // Exactly the clearance.
  Expect("3.0 m clearance", IsUnderpass(2.5f, 3.0f, true, 0.0f), true);
  Expect("2.9 m clearance", IsUnderpass(2.5f, 2.9f, true, 0.0f), false);
  // A road found over the camera is no road under it.
  Expect("lower surface over the camera", IsUnderpass(2.5f, 6.0f, true, 2.6f), false);

  if (g_failed == 0) std::printf("all chase camera ground cases passed\n");
  return g_failed == 0 ? 0 : 1;
}
