// Debug camera override (game\debug_camera.cpp): author tooling that puts the main 3D
// view's camera at an exact place (fm4_debug_camera). Off by default.
#pragma once

#include <cstdint>

struct PPCContext;

namespace fm4::debug_camera {

// Game thread, from the per-view camera sync's hook (game\photo_camera.cpp), before the sync
// pushes the view (r3 = the per-view record).
void OnCameraSync(const PPCContext& ctx, uint8_t* base, uint32_t view);

// Render thread, from the menu 3D camera setup's hook (game\aspect.cpp, sub_824BBF20; r4 = the
// parameter block), before the original runs.
void OnMenuCamera(uint8_t* base, uint32_t params);

}  // namespace fm4::debug_camera
