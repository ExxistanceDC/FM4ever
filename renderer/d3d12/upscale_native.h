// The D3D12 upscaler backends' side of UpscaleBackend (upscale.h): the vendor SDKs (FidelityFX,
// NGX) take the native device, command list and resources, so the backends turn the layer's
// objects into those here (the escape hatch, d3d12\native.h). Backend-internal: only the D3D12
// backends include it.
#pragma once

#include <d3d12.h>

#include "d3d12/command_list.h"
#include "d3d12/device.h"
#include "d3d12/native.h"
#include "exec/upscale.h"

namespace renderer::d3d12 {

using exec::UpscaleBackend;

// UpscaleBackend::Frame with the native resources and formats (the backends name it Frame).
struct NativeFrame {
  NativeFrame() = default;
  explicit NativeFrame(const UpscaleBackend::Frame& f)
      : color(Native(f.color)),
        color_format(Native(f.color_format)),
        depth(Native(f.depth)),
        depth_format(Native(f.depth_format)),
        motion(Native(f.motion)),
        output(Native(f.output)),
        width(f.width),
        height(f.height),
        output_width(f.output_width),
        output_height(f.output_height),
        jitter_x(f.jitter_x),
        jitter_y(f.jitter_y),
        frame_ms(f.frame_ms),
        reset(f.reset),
        depth_inverted(f.depth_inverted),
        near_z(f.near_z),
        far_z(f.far_z),
        fov_y(f.fov_y),
        sharpness(f.sharpness),
        reactive(Native(f.reactive)),
        opaque(Native(f.opaque)) {}
  ID3D12Resource* color = nullptr;
  DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN;
  ID3D12Resource* depth = nullptr;
  DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* output = nullptr;
  uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
  float jitter_x = 0, jitter_y = 0, frame_ms = 16.667f;
  bool reset = false, depth_inverted = false;
  float near_z = 0.1f, far_z = 5000.0f, fov_y = 1.0f, sharpness = 0;
  ID3D12Resource* reactive = nullptr;
  ID3D12Resource* opaque = nullptr;
};

}  // namespace renderer::d3d12
