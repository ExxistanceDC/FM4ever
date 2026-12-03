// The Direct3D 12 / DXGI names the executor spells the gfx layer's canonical codes with (gfx\types.h,
// gfx\pipeline.h: the codes are those numbers) in pipelines.cpp, textures.cpp and framegen_passes.cpp.
//
// On Windows this is d3d12\native.h itself: the real headers and their casts, unchanged. Elsewhere
// (the Linux build) there are no D3D12 headers: the same names are defined here,
// with the same numbers, in namespace renderer (so they cannot clash with the real ones), together
// with the few casts the three files make. tests\d3d12_codes_test.cpp checks every number against
// the Windows SDK's headers (FM4_D3D12_CODES_PORTABLE: this definition on Windows too).
#pragma once

#if defined(_WIN32) && !defined(FM4_D3D12_CODES_PORTABLE)

#include "d3d12/native.h"

#else

#include <bit>
#include <cstdint>

#include "gfx/pipeline.h"
#include "gfx/types.h"

// The native texture frame generation hands on (exec\framegen.h): never defined here.
struct ID3D12Resource;

namespace renderer {

enum DXGI_FORMAT : uint32_t {
  DXGI_FORMAT_UNKNOWN = 0,
  DXGI_FORMAT_R32G32B32A32_FLOAT = 2,
  DXGI_FORMAT_R32G32B32A32_UINT = 3,
  DXGI_FORMAT_R16G16B16A16_TYPELESS = 9,
  DXGI_FORMAT_R16G16B16A16_FLOAT = 10,
  DXGI_FORMAT_R16G16B16A16_UNORM = 11,
  DXGI_FORMAT_R16G16B16A16_SNORM = 13,
  DXGI_FORMAT_R32G32_FLOAT = 16,
  DXGI_FORMAT_R32G32_UINT = 17,
  DXGI_FORMAT_D32_FLOAT_S8X24_UINT = 20,
  DXGI_FORMAT_R10G10B10A2_TYPELESS = 23,
  DXGI_FORMAT_R10G10B10A2_UNORM = 24,
  DXGI_FORMAT_R8G8B8A8_TYPELESS = 27,
  DXGI_FORMAT_R8G8B8A8_UNORM = 28,
  DXGI_FORMAT_R8G8B8A8_SNORM = 31,
  DXGI_FORMAT_R16G16_TYPELESS = 33,
  DXGI_FORMAT_R16G16_FLOAT = 34,
  DXGI_FORMAT_R16G16_UNORM = 35,
  DXGI_FORMAT_R16G16_SNORM = 37,
  DXGI_FORMAT_R32_FLOAT = 41,
  DXGI_FORMAT_R32_UINT = 42,
  DXGI_FORMAT_R8G8_TYPELESS = 48,
  DXGI_FORMAT_R8G8_UNORM = 49,
  DXGI_FORMAT_R8G8_SNORM = 51,
  DXGI_FORMAT_R16_TYPELESS = 53,
  DXGI_FORMAT_R16_FLOAT = 54,
  DXGI_FORMAT_R16_UNORM = 56,
  DXGI_FORMAT_R16_UINT = 57,
  DXGI_FORMAT_R16_SNORM = 58,
  DXGI_FORMAT_R8_TYPELESS = 60,
  DXGI_FORMAT_R8_UNORM = 61,
  DXGI_FORMAT_R8_UINT = 62,
  DXGI_FORMAT_R8_SNORM = 63,
  DXGI_FORMAT_R8G8_B8G8_UNORM = 68,
  DXGI_FORMAT_G8R8_G8B8_UNORM = 69,
  DXGI_FORMAT_BC1_UNORM = 71,
  DXGI_FORMAT_BC2_UNORM = 74,
  DXGI_FORMAT_BC3_UNORM = 77,
  DXGI_FORMAT_BC4_UNORM = 80,
  DXGI_FORMAT_BC5_UNORM = 83,
  DXGI_FORMAT_B5G6R5_UNORM = 85,
  DXGI_FORMAT_B5G5R5A1_UNORM = 86,
  DXGI_FORMAT_B4G4R4A4_UNORM = 115,
};

enum D3D12_BLEND : uint32_t {
  D3D12_BLEND_ZERO = 1,
  D3D12_BLEND_ONE = 2,
  D3D12_BLEND_SRC_COLOR = 3,
  D3D12_BLEND_INV_SRC_COLOR = 4,
  D3D12_BLEND_SRC_ALPHA = 5,
  D3D12_BLEND_INV_SRC_ALPHA = 6,
  D3D12_BLEND_DEST_ALPHA = 7,
  D3D12_BLEND_INV_DEST_ALPHA = 8,
  D3D12_BLEND_DEST_COLOR = 9,
  D3D12_BLEND_INV_DEST_COLOR = 10,
  D3D12_BLEND_SRC_ALPHA_SAT = 11,
  D3D12_BLEND_BLEND_FACTOR = 14,
  D3D12_BLEND_INV_BLEND_FACTOR = 15,
};
enum D3D12_BLEND_OP : uint32_t {
  D3D12_BLEND_OP_ADD = 1,
  D3D12_BLEND_OP_SUBTRACT = 2,
  D3D12_BLEND_OP_REV_SUBTRACT = 3,
  D3D12_BLEND_OP_MIN = 4,
  D3D12_BLEND_OP_MAX = 5,
};
enum D3D12_FILL_MODE : uint32_t { D3D12_FILL_MODE_WIREFRAME = 2, D3D12_FILL_MODE_SOLID = 3 };
enum D3D12_CULL_MODE : uint32_t {
  D3D12_CULL_MODE_NONE = 1,
  D3D12_CULL_MODE_FRONT = 2,
  D3D12_CULL_MODE_BACK = 3,
};
enum D3D12_COMPARISON_FUNC : uint32_t { D3D12_COMPARISON_FUNC_NEVER = 1 };
enum D3D12_STENCIL_OP : uint32_t { D3D12_STENCIL_OP_KEEP = 1 };
enum D3D12_PRIMITIVE_TOPOLOGY_TYPE : uint32_t {
  D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED = 0,
  D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT = 1,
  D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE = 2,
  D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE = 3,
};
enum D3D12_INDEX_BUFFER_STRIP_CUT_VALUE : uint32_t {
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED = 0,
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF = 1,
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF = 2,
};
enum D3D12_TEXTURE_ADDRESS_MODE : uint32_t {
  D3D12_TEXTURE_ADDRESS_MODE_WRAP = 1,
  D3D12_TEXTURE_ADDRESS_MODE_MIRROR = 2,
  D3D12_TEXTURE_ADDRESS_MODE_CLAMP = 3,
  D3D12_TEXTURE_ADDRESS_MODE_BORDER = 4,
  D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE = 5,
};
enum D3D12_FILTER_TYPE : uint32_t { D3D12_FILTER_TYPE_POINT = 0, D3D12_FILTER_TYPE_LINEAR = 1 };
enum D3D12_FILTER_REDUCTION_TYPE : uint32_t { D3D12_FILTER_REDUCTION_TYPE_STANDARD = 0 };
enum D3D12_FILTER : uint32_t { D3D12_FILTER_ANISOTROPIC = 0x55 };
// d3d12.h's macro: min bits 4-5, mag 2-3, mip 0-1, reduction 7-8.
constexpr D3D12_FILTER D3D12_ENCODE_BASIC_FILTER(uint32_t min, uint32_t mag, uint32_t mip,
                                                 uint32_t reduction) {
  return D3D12_FILTER(((min & 3) << 4) | ((mag & 3) << 2) | (mip & 3) | ((reduction & 3) << 7));
}

struct D3D12_SAMPLER_DESC {
  D3D12_FILTER Filter;
  D3D12_TEXTURE_ADDRESS_MODE AddressU, AddressV, AddressW;
  float MipLODBias;
  uint32_t MaxAnisotropy;
  D3D12_COMPARISON_FUNC ComparisonFunc;
  float BorderColor[4];
  float MinLOD, MaxLOD;
};

namespace d3d12 {

inline gfx::Format ToGfx(DXGI_FORMAT f) { return gfx::Format(f); }
inline DXGI_FORMAT Native(gfx::Format f) { return DXGI_FORMAT(f); }
static_assert(sizeof(gfx::SamplerDesc) == sizeof(D3D12_SAMPLER_DESC));
inline gfx::SamplerDesc ToGfx(const D3D12_SAMPLER_DESC& s) { return std::bit_cast<gfx::SamplerDesc>(s); }
inline ::ID3D12Resource* Native(gfx::Resource* r) { return reinterpret_cast<::ID3D12Resource*>(r); }

}  // namespace d3d12

}  // namespace renderer

#endif
