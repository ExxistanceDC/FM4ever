// 360-degree panorama capture at a spot of a track: the game draws its scene from the spot
// in six directions, with every car left out, and the native renderer's frame recorder
// writes each of those frames (a FramePacket, like F10's). The HDR scene before the game's
// tone map is then taken from each packet offline (fpk scene) and the six views are put
// together into one equirectangular picture (scripts\homespace\panorama.py).
//
// F10 also notes where it was taken (the track, the followed car's place on it, the camera): a
// frame-<N>.spot.json next to frame-<N>.fpk, which a later run's capture goes back to.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

struct PPCContext;

namespace fm4::panorama {

// Game thread, from the per-view camera sync's hook (game\photo_camera.cpp), before the sync
// pushes the view (r3 = the per-view record): notes the spot; while a capture runs, puts the
// view's camera at the spot, looking along the face being drawn.
void OnCameraSync(const PPCContext& ctx, uint8_t* base, uint32_t view);

// The camera sync's aspect (game\aspect.cpp, its two calls): true while the sync on this thread
// draws a face, with the face's aspect.
bool ForcedAspect(float* aspect);
// Whether the camera sync on this thread draws a face (the cockpit flags it passes on are then
// off: game\photo_camera.cpp).
bool DrawingFace();

// Whether the bind_panorama key (F11) is registered: fm4_debug_panorama_key (author tooling).
bool KeyEnabled();
// Starts a capture at the next camera sync (the bind_panorama key, F11; or a scripted press).
void Request();

// GPU thread (gpu\shadow_capture.cpp): a frame the capture wants written, as `name` (a path
// relative to the dump folder, without .fpk), and that the recorder wrote it.
bool TakeDumpRequest(std::string* name);
void OnDumpWritten(const std::string& name, const std::filesystem::path& path);
// After an F10 or scheduled dump (frame-<N>.fpk): the spot it was taken at, as JSON next to it
// (frame-<N>.spot.json); nothing when no spot is known (no race camera yet).
void WriteSpot(const std::filesystem::path& fpk, uint64_t frame);

}  // namespace fm4::panorama
