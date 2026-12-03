// A device of the D3D12 backend as a gfx::Device, for code that picks the backend and otherwise
// uses the layer alone (the offline tools): it names no D3D12 type.
#pragma once

#include <memory>

#include "gfx/device.h"

namespace renderer::d3d12 {

// A headless device of its own on the hardware adapter with the most video memory
// (d3d12::Device::Initialize: the debug layer, and its GPU-based validation, when asked for and
// installed). Null: no Direct3D 12 device.
std::unique_ptr<gfx::Device> CreateDevice(bool debug_layer, bool gpu_validation = false);

}  // namespace renderer::d3d12
