// EXTREME CAMERA (game\extreme_camera.cpp): a free camera the player flies in the menus'
// 3D scenes - the dealership's and garage's car view, the career home - toggled with Y.
#pragma once

#include <cstdint>

struct PPCContext;

namespace fm4::extreme_camera {

// Render thread, from the menu 3D camera setup's hook (game\aspect.cpp, sub_824BBF20; r4 = the
// parameter block), after the debug camera's.
void OnMenuCamera(PPCContext& ctx, uint8_t* base, uint32_t params);

// From CCarPresentation::SetTireTransform's hook (game\debug_camera.cpp, sub_822E4DC8), after the
// original: the drawn car's body and wheel matrices, for the focus on the car.
void OnTireTransform(const uint8_t* base, uint32_t presentation, uint32_t wheel);

// For the keyboard's free-camera keys and mouse look, any thread: the Extreme Camera is
// flying; Autovista (CNatalHomespace) had the controller within the last 300 ms.
bool On();
bool AutovistaHasInput();
// The dealership's or garage's car view (CCarColorSelect) has the controller and is in its own FREE LOOK.
bool CarViewFreeLook();






























}  // namespace fm4::extreme_camera
