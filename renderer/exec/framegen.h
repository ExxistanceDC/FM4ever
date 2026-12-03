// Frame generation's inputs: what the native
// renderer gives the app's frame-generation layer (fm4\src\gpu\framegen.cpp: NVIDIA DLSS frame
// generation through Streamline) for one race frame - made by Executor::FrameGenInputs
// (framegen_passes.cpp) after the frame's upscaled scene. No vendor types here.
#pragma once

#include <cstdint>

#include "gfx/types.h"

// The native textures the vendor frame-generation SDKs take (Streamline, FidelityFX: D3D12 only).
struct ID3D12Resource;

namespace renderer::exec {

struct FrameGenInputs {
  // The scene's depth (R32_FLOAT, NDC z: near 0, far 1) and motion vectors (R16G16_FLOAT, pixels
  // of this size, previous position minus current, without the jitter), both at the render size in
  // the screen's orientation; kFrameGenInputState until the frame is presented (the textures are
  // written again by the next race frame).
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* motion = nullptr;
  uint32_t width = 0, height = 0;
  static constexpr gfx::ResourceState kState = gfx::ResourceState::kAllShaderResource;
  // The camera, as Streamline's common constants want it: row-major matrices for row vectors
  // (v * M), without the jitter, in the screen's orientation.
  float view_to_clip[16] = {};
  float clip_to_view[16] = {};
  float clip_to_prev_clip[16] = {};
  float prev_clip_to_clip[16] = {};
  float jitter[2] = {};  // pixels of the render size, in the screen's orientation
  float position[3] = {}, up[3] = {}, right[3] = {}, forward[3] = {};  // world space
  float near_z = 0.1f, far_z = 1000.0f, fov_y = 1.0f, aspect = 1.0f;
  // No history to generate from (a camera cut, the first frame, no camera before).
  bool reset = true;
};

}  // namespace renderer::exec
