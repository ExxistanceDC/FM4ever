// A device of the Vulkan backend as a gfx::Device, for code that picks the
// backend and otherwise uses the layer alone (the offline tools): it names no Vulkan type.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "gfx/device.h"

namespace renderer::vulkan {

// A headless device of its own on the discrete GPU (vulkan::Device::Initialize), Vulkan 1.3 or
// later. `validation`: the Khronos validation layer, when the loader finds it (VK_LAYER_PATH);
// its messages come back through TakeDebugMessages. Null: no usable Vulkan device.
std::unique_ptr<gfx::Device> CreateDevice(bool validation);

// The device and queue of a host that renders on Vulkan and presents (the SDK's Vulkan GPU
// backend), for this renderer to draw on: the handles as plain pointers (VkInstance,
// VkPhysicalDevice, VkDevice, VkQueue), so the host needs none of this backend's headers. The
// host made the device with every feature the device supports (SDK: vulkan_enable_all_features)
// and keeps it; `queue_mutex` is held around every use of the queue, by both.
struct SharedDevice {
  void* instance = nullptr;
  void* physical_device = nullptr;
  void* device = nullptr;
  uint32_t queue_family = 0;
  void* queue = nullptr;
  std::recursive_mutex* queue_mutex = nullptr;
  // A queue of a transfer-only family where the host made one (SDK: vulkan_enable_all_features),
  // for gfx::BufferReader's copies; its mutex held around every use, by both. Null: none.
  uint32_t transfer_family = UINT32_MAX;
  void* transfer_queue = nullptr;
  std::recursive_mutex* transfer_mutex = nullptr;
  std::vector<std::string> extensions;  // the device extensions it enabled
  bool all_features = false;  // made with every feature the device supports (required)
  // EDRAM depth loads in one pass with VK_EXT_shader_stencil_export where the device has it;
  // false: the 9-pass path (one draw per stencil bit) always.
  bool stencil_export = true;
};
// Null: the shared device lacks what this backend needs (logged).
std::unique_ptr<gfx::Device> CreateSharedDevice(const SharedDevice& shared);

// DLSS on Vulkan: NGX's instance and device extensions (VkInstance, VkPhysicalDevice as
// plain pointers), for the host to enable where it makes the instance and the device it shares (the
// SDK's rex::ui::vulkan::SetHostExtensions); it lists the ones it enabled in SharedDevice::extensions.
// NGX is asked only when a DLSS file is in exec::CurrentDlssLocation's folder (set it first), the
// device's only on an NVIDIA GPU. Empty without the DLSS SDK's Vulkan files.
std::vector<std::string> DlssInstanceExtensions();
std::vector<std::string> DlssDeviceExtensions(void* instance, void* physical_device);

// A texture as the host's presenter takes it (rex::system::GpuSwapSource): its VkImage, a view of
// mip 0 as a sampled image of `format` with D3D12's component `mapping` (made once, kept with the
// texture), its layout (every image stays in VK_IMAGE_LAYOUT_GENERAL) and size.
struct PresentImage {
  void* image = nullptr;
  uint64_t view = 0;
  uint32_t layout = 0;
  uint32_t width = 0, height = 0;
};
PresentImage PresentImageOf(gfx::Device& device, gfx::Resource* texture, gfx::Format format,
                            uint32_t mapping);

}  // namespace renderer::vulkan
