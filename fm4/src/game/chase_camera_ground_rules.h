// The chase cameras' ground probe under a bridge: the
// decision, kept free of the game so fm4_chase_camera_ground_test can check it.
//
// FM4's chase-camera update (sub_823650B8) asks sub_822B5E58 for the upward-facing collision surface nearest to
// the camera's height (within 2.5 m above or below) and, if it lies above the camera minus 0.3 m, puts the camera
// 0.3 m over it: it keeps the camera out of rising ground behind the car. A bridge deck is an upward road surface
// too, so a deck less than 2.5 m over the camera lifts the camera onto the bridge (Sidewinder's crossover deck
// is 4.70 m over the road, the far camera rides 2.5 m over the road). A second probe 2.5 m lower tells the two
// apart: under a bridge it finds the road the car drives on, well under the deck; inside rising ground it finds
// nothing (or the same surface).
#pragma once

namespace fm4::chase_ground {

constexpr float kLift = 0.3f;          // the game's: the camera is kept this far over the surface found
constexpr float kProbeDrop = 2.5f;     // the second probe's centre, under the camera
constexpr float kMinClearance = 3.0f;  // deck over road: room for a car, an open underpass

// The game would lift the camera to `hit_y` + kLift.
inline bool WouldLift(float cam_y, float hit_y) { return hit_y > cam_y - kLift; }

// The surface found (`hit_y`) is a deck over an open underpass: the second probe found a road (`below_y`) under
// the camera and at least kMinClearance under the deck. The camera then uses the road, as in an open space.
inline bool IsUnderpass(float cam_y, float hit_y, bool below_found, float below_y) {
  return WouldLift(cam_y, hit_y) && below_found && below_y <= cam_y && hit_y - below_y >= kMinClearance;
}

}  // namespace fm4::chase_ground
