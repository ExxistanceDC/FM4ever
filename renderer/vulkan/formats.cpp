#include "vulkan/formats.h"

#include <array>

namespace renderer::vulkan {

namespace {

// By DXGI_FORMAT number. Typeless formats name the format their images are made in (views of the
// size class reinterpret it: VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT); a depth format's plane views
// name the depth format, with the aspect they select.
struct Entry {
  uint32_t dxgi;
  FormatInfo info;
};
constexpr VkImageAspectFlags kDepthAspect = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencilAspect = VK_IMAGE_ASPECT_STENCIL_BIT;
FormatInfo Color(VkFormat f, uint8_t bytes, bool typeless = false) {
  FormatInfo i;
  i.format = f;
  i.block_bytes = bytes;
  i.typeless = typeless;
  return i;
}
FormatInfo Integer(VkFormat f, uint8_t bytes, bool sint = false) {
  FormatInfo i = Color(f, bytes);
  i.integer = true;
  i.sint = sint;
  return i;
}
FormatInfo Block(VkFormat f, uint8_t bytes) {
  FormatInfo i = Color(f, bytes);
  i.block_size = 4;
  return i;
}
FormatInfo Depth(VkFormat f, uint8_t bytes, bool stencil, VkImageAspectFlags plane = 0,
                 bool typeless = false) {
  FormatInfo i = Color(f, bytes, typeless);
  i.depth = true;
  i.stencil = stencil;
  i.plane_aspect = plane;
  i.integer = plane == kStencilAspect;
  return i;
}

std::array<FormatInfo, 128> MakeTable() {
  std::array<FormatInfo, 128> t = {};
  t[1] = Color(VK_FORMAT_R32G32B32A32_UINT, 16, true);
  t[2] = Color(VK_FORMAT_R32G32B32A32_SFLOAT, 16);
  t[3] = Integer(VK_FORMAT_R32G32B32A32_UINT, 16);
  t[4] = Integer(VK_FORMAT_R32G32B32A32_SINT, 16, true);
  t[5] = Color(VK_FORMAT_R32G32B32_UINT, 12, true);
  t[6] = Color(VK_FORMAT_R32G32B32_SFLOAT, 12);
  t[7] = Integer(VK_FORMAT_R32G32B32_UINT, 12);
  t[8] = Integer(VK_FORMAT_R32G32B32_SINT, 12, true);
  t[9] = Color(VK_FORMAT_R16G16B16A16_SFLOAT, 8, true);
  t[10] = Color(VK_FORMAT_R16G16B16A16_SFLOAT, 8);
  t[11] = Color(VK_FORMAT_R16G16B16A16_UNORM, 8);
  t[12] = Integer(VK_FORMAT_R16G16B16A16_UINT, 8);
  t[13] = Color(VK_FORMAT_R16G16B16A16_SNORM, 8);
  t[14] = Integer(VK_FORMAT_R16G16B16A16_SINT, 8, true);
  t[15] = Color(VK_FORMAT_R32G32_SFLOAT, 8, true);
  t[16] = Color(VK_FORMAT_R32G32_SFLOAT, 8);
  t[17] = Integer(VK_FORMAT_R32G32_UINT, 8);
  t[18] = Integer(VK_FORMAT_R32G32_SINT, 8, true);
  t[19] = Depth(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, true, 0, true);
  t[20] = Depth(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, true);
  t[21] = Depth(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, true, kDepthAspect);
  t[22] = Depth(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, true, kStencilAspect);
  t[23] = Color(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, true);
  t[24] = Color(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4);
  t[25] = Integer(VK_FORMAT_A2B10G10R10_UINT_PACK32, 4);
  t[26] = Color(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4);
  t[27] = Color(VK_FORMAT_R8G8B8A8_UNORM, 4, true);
  t[28] = Color(VK_FORMAT_R8G8B8A8_UNORM, 4);
  t[29] = Color(VK_FORMAT_R8G8B8A8_SRGB, 4);
  t[30] = Integer(VK_FORMAT_R8G8B8A8_UINT, 4);
  t[31] = Color(VK_FORMAT_R8G8B8A8_SNORM, 4);
  t[32] = Integer(VK_FORMAT_R8G8B8A8_SINT, 4, true);
  t[33] = Color(VK_FORMAT_R16G16_SFLOAT, 4, true);
  t[34] = Color(VK_FORMAT_R16G16_SFLOAT, 4);
  t[35] = Color(VK_FORMAT_R16G16_UNORM, 4);
  t[36] = Integer(VK_FORMAT_R16G16_UINT, 4);
  t[37] = Color(VK_FORMAT_R16G16_SNORM, 4);
  t[38] = Integer(VK_FORMAT_R16G16_SINT, 4, true);
  t[39] = Color(VK_FORMAT_R32_SFLOAT, 4, true);
  t[40] = Depth(VK_FORMAT_D32_SFLOAT, 4, false);
  t[41] = Color(VK_FORMAT_R32_SFLOAT, 4);
  t[42] = Integer(VK_FORMAT_R32_UINT, 4);
  t[43] = Integer(VK_FORMAT_R32_SINT, 4, true);
  t[44] = Depth(VK_FORMAT_D24_UNORM_S8_UINT, 4, true, 0, true);
  t[45] = Depth(VK_FORMAT_D24_UNORM_S8_UINT, 4, true);
  t[46] = Depth(VK_FORMAT_D24_UNORM_S8_UINT, 4, true, kDepthAspect);
  t[47] = Depth(VK_FORMAT_D24_UNORM_S8_UINT, 4, true, kStencilAspect);
  t[48] = Color(VK_FORMAT_R8G8_UNORM, 2, true);
  t[49] = Color(VK_FORMAT_R8G8_UNORM, 2);
  t[50] = Integer(VK_FORMAT_R8G8_UINT, 2);
  t[51] = Color(VK_FORMAT_R8G8_SNORM, 2);
  t[52] = Integer(VK_FORMAT_R8G8_SINT, 2, true);
  t[53] = Color(VK_FORMAT_R16_UNORM, 2, true);
  t[54] = Color(VK_FORMAT_R16_SFLOAT, 2);
  t[55] = Depth(VK_FORMAT_D16_UNORM, 2, false);
  t[56] = Color(VK_FORMAT_R16_UNORM, 2);
  t[57] = Integer(VK_FORMAT_R16_UINT, 2);
  t[58] = Color(VK_FORMAT_R16_SNORM, 2);
  t[59] = Integer(VK_FORMAT_R16_SINT, 2, true);
  t[60] = Color(VK_FORMAT_R8_UNORM, 1, true);
  t[61] = Color(VK_FORMAT_R8_UNORM, 1);
  t[62] = Integer(VK_FORMAT_R8_UINT, 1);
  t[63] = Color(VK_FORMAT_R8_SNORM, 1);
  t[64] = Integer(VK_FORMAT_R8_SINT, 1, true);
  t[67] = Color(VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4);
  // DXGI R8G8_B8G8 / G8R8_G8B8 have no counterpart: Vulkan's _422 formats store red and blue the
  // other way round and sample only through a Y'CbCr conversion. Textures of them load as RGBA8
  // here (DeviceFeatures::packed_422_textures false, exec\textures.cpp).
  t[70] = Block(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8);
  t[70].typeless = true;
  t[71] = Block(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8);
  t[72] = Block(VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8);
  t[73] = Block(VK_FORMAT_BC2_UNORM_BLOCK, 16);
  t[73].typeless = true;
  t[74] = Block(VK_FORMAT_BC2_UNORM_BLOCK, 16);
  t[75] = Block(VK_FORMAT_BC2_SRGB_BLOCK, 16);
  t[76] = Block(VK_FORMAT_BC3_UNORM_BLOCK, 16);
  t[76].typeless = true;
  t[77] = Block(VK_FORMAT_BC3_UNORM_BLOCK, 16);
  t[78] = Block(VK_FORMAT_BC3_SRGB_BLOCK, 16);
  t[79] = Block(VK_FORMAT_BC4_UNORM_BLOCK, 8);
  t[79].typeless = true;
  t[80] = Block(VK_FORMAT_BC4_UNORM_BLOCK, 8);
  t[81] = Block(VK_FORMAT_BC4_SNORM_BLOCK, 8);
  t[82] = Block(VK_FORMAT_BC5_UNORM_BLOCK, 16);
  t[82].typeless = true;
  t[83] = Block(VK_FORMAT_BC5_UNORM_BLOCK, 16);
  t[84] = Block(VK_FORMAT_BC5_SNORM_BLOCK, 16);
  // DXGI's packed 16-bit formats list their components from the lowest bit; Vulkan's from the
  // highest: B5G6R5 is R5G6B5_UNORM_PACK16, B5G5R5A1 is A1R5G5B5, B4G4R4A4 is A4R4G4B4.
  t[85] = Color(VK_FORMAT_R5G6B5_UNORM_PACK16, 2);
  t[86] = Color(VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2);
  t[87] = Color(VK_FORMAT_B8G8R8A8_UNORM, 4);
  t[88] = Color(VK_FORMAT_B8G8R8A8_UNORM, 4);
  t[90] = Color(VK_FORMAT_B8G8R8A8_UNORM, 4, true);
  t[91] = Color(VK_FORMAT_B8G8R8A8_SRGB, 4);
  t[95] = Block(VK_FORMAT_BC6H_UFLOAT_BLOCK, 16);
  t[96] = Block(VK_FORMAT_BC6H_SFLOAT_BLOCK, 16);
  t[98] = Block(VK_FORMAT_BC7_UNORM_BLOCK, 16);
  t[99] = Block(VK_FORMAT_BC7_SRGB_BLOCK, 16);
  t[115] = Color(VK_FORMAT_A4R4G4B4_UNORM_PACK16, 2);
  return t;
}

std::array<FormatInfo, 128> g_table = MakeTable();
bool g_depth24_as_float = false;
const FormatInfo kNone = {};

}  // namespace

const FormatInfo& Info(gfx::Format format) {
  const uint32_t n = uint32_t(format);
  return n < g_table.size() ? g_table[n] : kNone;
}

VkFormat DepthImageFormat(gfx::Format format) {
  switch (uint32_t(format)) {
    case 19: case 20: case 21: case 22: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case 39: case 40: return VK_FORMAT_D32_SFLOAT;
    case 44: case 45: case 46: case 47:
      return g_depth24_as_float ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D24_UNORM_S8_UINT;
    case 53: case 55: return VK_FORMAT_D16_UNORM;
    default: return VK_FORMAT_UNDEFINED;
  }
}

void SetDepth24AsFloat(bool on) {
  g_depth24_as_float = on;
  const VkFormat f = on ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D24_UNORM_S8_UINT;
  const uint8_t bytes = on ? 8 : 4;
  g_table[44] = Depth(f, bytes, true, 0, true);
  g_table[45] = Depth(f, bytes, true);
  g_table[46] = Depth(f, bytes, true, kDepthAspect);
  g_table[47] = Depth(f, bytes, true, kStencilAspect);
}

bool Depth24AsFloat() { return g_depth24_as_float; }

uint32_t PlaneBlockBytes(gfx::Format format, uint32_t plane) {
  const FormatInfo& info = Info(format);
  if (info.depth && info.stencil) return plane ? 1 : 4;
  return info.block_bytes;
}

}  // namespace renderer::vulkan
