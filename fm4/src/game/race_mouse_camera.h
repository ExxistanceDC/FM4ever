// The race's mouse camera (GitHub issue 81): while MOUSE
// CAMERA (HOLD)'s key is held in a race (the right mouse button by default), the mouse turns the camera round the
// car as an angle - the chase cameras round the car, the cockpit, hood and bumper cameras' view round the driver -,
// starting from behind it; let go, FM4's own look brings it back as it does when the right stick is let go.
//
// FM4's race cameras share one look (a direction from the right stick, eased towards; game\race_mouse_camera_rules.h
// has its fields). The angle goes straight into it: its target at the look's read (sub_82386D78), and the angle the
// camera has after the look's update (sub_822BBCC0), so there is no stick, no dead zone, no easing, and nothing that
// depends on the frame rate. Look straight back still wins while held.
#pragma once

namespace fm4::race_mouse_camera {

// The keyboard's pad read (app\keyboard_input.cpp, any thread): the key held in a race with the mouse camera on, and
// the angle (radians, + = turned to the right; keyboard_pad TurnYaw). A state older than a quarter of a second (the
// window lost its focus, the driver stopped reading) counts as let go.
void FromMouse(bool held, float yaw);

// The development build's scripted angles (fm4_debug_mouse_camera), each with a screenshot: started with the app.
void StartDebugTrigger();

}  // namespace fm4::race_mouse_camera
