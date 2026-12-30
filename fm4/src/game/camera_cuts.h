// Camera cuts: which frames the game's camera cut to. Made for motion interpolation
// (removed), whose in-between image before such a frame must not blend two unrelated
// views; kept for the frame sequences' records and for frame generation, whose history
// starts again at a cut. A test of the frames alone (a large jump or a changed projection)
// misses a cut between two similar cameras, such as two replay TV cameras near each other.
//
// The game's cuts:
//   - CamMgr::SetActiveCamera (sub_82687860, r3 = the camera manager): a camera switch;
//   - CTSCCamera::SwitchTrackCamera (sub_826910F8, r3 = the TV camera, its manager at +0xA0): a
//     replay TV cut when the move is not blended (byte +0x2B1 stays 0);
//   - CamMgr::Update with snap (sub_82689198, r6 = 1, from the replay jump sub_82481C50).
// Such a cut is pending on its camera manager until the per-view camera sync (sub_822CA758) pushes
// that manager's view - 64 bytes from +0xC0, by value - to the render side. The render thread
// applies it in CPresentationCamera::SetViewTransform (sub_822BC278: the 64 bytes to +0x10); the
// frame it builds then is a cut. The GPU thread maps its frame to that render frame
// (fm4::aspect::GpuRenderFrame).
#pragma once

#include <cstdint>

namespace fm4::camera_cuts {

// Game thread, from the per-view camera sync's hook (game\photo_camera.cpp), before the sync
// pushes the view: a cut pending for the view's camera manager goes with the pushed view.
void OnCameraSync(uint8_t* base, uint32_t view);

// Game thread: this camera manager's next view is a cut (a jump of the camera that is no switch of the game's).
void NoteCut(uint32_t manager);

// GPU thread: whether the frame it executes is the first after a camera cut. Ask at its swap.
bool FrameIsCut();

}  // namespace fm4::camera_cuts
