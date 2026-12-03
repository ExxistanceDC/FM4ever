// The gfx layer's formats (DXGI numbers, gfx\types.h) as Vulkan formats, with what the backend
// needs to know of each: block size for copies, depth and stencil aspects, integer components
// (clears take integer values there).
#pragma once

#include <cstdint>

#include "gfx/types.h"
#include "vulkan/vk.h"

namespace renderer::vulkan {

struct FormatInfo {
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint8_t block_bytes = 0;  // bytes of a texel, or of a 4x4 block (compressed)
  uint8_t block_size = 1;   // 1, or 4 for block-compressed formats
  bool typeless = false;    // a DXGI typeless format: a mutable image, the views pick
  bool depth = false, stencil = false;  // the Vulkan format's aspects
  // A plane view of a depth format (DXGI R24_UNORM_X8, X24_G8_UINT...): the aspect it selects.
  VkImageAspectFlags plane_aspect = 0;
  bool integer = false;  // UINT / SINT components (clear values are integers)
  bool sint = false;
};

// The format's information (format VK_FORMAT_UNDEFINED: no Vulkan counterpart).
const FormatInfo& Info(gfx::Format format);
// The format a depth-stencil image of a DXGI typeless or depth format takes (R24G8_TYPELESS:
// D24_UNORM_S8_UINT...); VK_FORMAT_UNDEFINED if it is not one.
VkFormat DepthImageFormat(gfx::Format format);
// D24_UNORM_S8_UINT and its views as D32_SFLOAT_S8_UINT (a device without D24 depth attachments,
// or the test aid): set once, before the first image (vulkan::Device::ReadProperties).
void SetDepth24AsFloat(bool on);
bool Depth24AsFloat();
// The bytes of a copy footprint's texel or block for a subresource of `format` (depth-stencil
// formats: plane 0 the depth, 4 bytes; plane 1 the stencil, 1 byte, as D3D12 lays them out).
uint32_t PlaneBlockBytes(gfx::Format format, uint32_t plane);

}  // namespace renderer::vulkan
