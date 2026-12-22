#include "exec/textures.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include "exec/d3d12_codes.h"
#include "gfx/gpu_profiler.h"  // GpuTagsOn: the loads' tags (FM4_DEBUG_GPU_TAGS)

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfloat>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <xxhash.h>

#include <rex/logging.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/pipeline/texture/util.h>

namespace renderer::exec {

// The D3D12 names of the canonical codes and casts (exec\d3d12_codes.h).
using d3d12::Native;
using d3d12::ToGfx;

namespace shaders {
#if !defined(_WIN32)
using BYTE = unsigned char;  // the SDK's shader headers' byte type (windows.h's on Windows)
#endif
#include "texture_load_128bpb_cs.h"
#include "texture_load_16bpb_cs.h"
#include "texture_load_32bpb_cs.h"
#include "texture_load_64bpb_cs.h"
#include "texture_load_8bpb_cs.h"
#include "texture_load_bgrg8_rgb8_cs.h"
#include "texture_load_bgrg8_rgbg8_cs.h"
#include "texture_load_ctx1_cs.h"
#include "texture_load_depth_float_cs.h"
#include "texture_load_depth_unorm_cs.h"
#include "texture_load_dxn_rg8_cs.h"
#include "texture_load_dxt1_rgba8_cs.h"
#include "texture_load_dxt3_rgba8_cs.h"
#include "texture_load_dxt3a_cs.h"
#include "texture_load_dxt3aas1111_bgra4_cs.h"
#include "texture_load_dxt5_rgba8_cs.h"
#include "texture_load_dxt5a_r8_cs.h"
#include "texture_load_gbgr8_grgb8_cs.h"
#include "texture_load_gbgr8_rgb8_cs.h"
#include "texture_load_r10g11b11_rgba16_cs.h"
#include "texture_load_r10g11b11_rgba16_snorm_cs.h"
#include "texture_load_r11g11b10_rgba16_cs.h"
#include "texture_load_r11g11b10_rgba16_snorm_cs.h"
#include "texture_load_r4g4b4a4_b4g4r4a4_cs.h"
#include "texture_load_r5g5b5a1_b5g5r5a1_cs.h"
#include "texture_load_r5g5b6_b5g6r5_swizzle_rbga_cs.h"
#include "texture_load_r5g6b5_b5g6r5_cs.h"
// Scaled variants (textures loaded from scaled resolve output; uncompressed formats only).
#include "texture_load_128bpb_scaled_cs.h"
#include "texture_load_16bpb_scaled_cs.h"
#include "texture_load_32bpb_scaled_cs.h"
#include "texture_load_64bpb_scaled_cs.h"
#include "texture_load_8bpb_scaled_cs.h"
#include "texture_load_depth_float_scaled_cs.h"
#include "texture_load_depth_unorm_scaled_cs.h"
#include "texture_load_r10g11b11_rgba16_scaled_cs.h"
#include "texture_load_r10g11b11_rgba16_snorm_scaled_cs.h"
#include "texture_load_r11g11b10_rgba16_scaled_cs.h"
#include "texture_load_r11g11b10_rgba16_snorm_scaled_cs.h"
#include "texture_load_r4g4b4a4_b4g4r4a4_scaled_cs.h"
#include "texture_load_r5g5b5a1_b5g5r5a1_scaled_cs.h"
#include "texture_load_r5g5b6_b5g6r5_swizzle_rbga_scaled_cs.h"
#include "texture_load_r5g6b5_b5g6r5_scaled_cs.h"
// FM4ever's own (DXC).
#include "scaled_verify_cs.h"
#include "scaled_verify_cs_spv.h"  // the same as SPIR-V, for the Vulkan backend
// A rational scale's.
#include "scaled_fraction_dense_cs.h"
#include "scaled_fraction_dense_cs_spv.h"
#include "scaled_verify_f_cs.h"
#include "scaled_verify_f_cs_spv.h"
}  // namespace shaders

using namespace rex::graphics;

namespace {

// Load shaders, in the SDK's TextureCache::LoadShaderIndex order (the info table below follows
// it); the ones without Direct3D 12 bytecode are Vulkan-only.
enum LoadShader : uint32_t {
  k8bpb, k16bpb, k32bpb, k64bpb, k128bpb, kR5G5B5A1ToB5G5R5A1, kR5G6B5ToB5G6R5,
  kR5G6B5ToRGBA8, kR5G5B6ToB5G6R5WithRBGASwizzle, kRGBA4ToBGRA4, kRGBA4ToARGB4, kRGBA4ToRGBA8,
  kGBGR8ToGRGB8, kGBGR8ToRGB8, kBGRG8ToRGBG8, kBGRG8ToRGB8, kR10G11B11ToRGBA16,
  kR10G11B11ToRGBA16SNorm, kR11G11B10ToRGBA16, kR11G11B10ToRGBA16SNorm, kR16UNormToFloat,
  kR16SNormToFloat, kRG16UNormToFloat, kRG16SNormToFloat, kRGBA16UNormToFloat,
  kRGBA16SNormToFloat, kDXT1ToRGBA8, kDXT3ToRGBA8, kDXT5ToRGBA8, kDXNToRG8, kDXT3A,
  kDXT3AAs1111ToBGRA4, kDXT3AAs1111ToARGB4, kDXT5AToR8, kCTX1, kDepthUnorm, kDepthFloat,
  kLoadCount,
  kNoLoad = kLoadCount,
};

// TextureCache::LoadShaderInfo: source / destination element size (log2 bytes), bytes per host
// block, guest blocks per thread along X (log2).
struct LoadInfo {
  uint32_t source_bpe_log2, dest_bpe_log2, bytes_per_host_block, guest_x_blocks_per_thread_log2;
};
constexpr LoadInfo kLoadInfo[kLoadCount] = {
    {3, 4, 1, 4}, {4, 4, 2, 4}, {4, 4, 4, 3}, {4, 4, 8, 2}, {4, 4, 16, 1}, {4, 4, 2, 4},
    {4, 4, 2, 4}, {4, 4, 4, 4}, {4, 4, 2, 4}, {4, 4, 2, 4}, {4, 4, 2, 4}, {4, 4, 4, 4},
    {4, 4, 4, 3}, {4, 4, 8, 3}, {4, 4, 4, 3}, {4, 4, 8, 3}, {4, 4, 8, 3}, {4, 4, 8, 3},
    {4, 4, 8, 3}, {4, 4, 8, 3}, {4, 4, 2, 4}, {4, 4, 2, 4}, {4, 4, 4, 3}, {4, 4, 4, 3},
    {4, 4, 8, 2}, {4, 4, 8, 2}, {4, 4, 4, 2}, {4, 4, 4, 1}, {4, 4, 4, 1}, {4, 4, 2, 1},
    {4, 4, 1, 2}, {4, 4, 2, 2}, {4, 4, 2, 2}, {4, 4, 1, 2}, {4, 4, 2, 2}, {4, 4, 4, 3},
    {4, 4, 4, 3},
};
constexpr uint32_t kLoadGuestXThreadsPerGroupLog2 = 2;
constexpr uint32_t kLoadGuestYBlocksPerGroupLog2 = 5;

// TextureCache::LoadConstants (root constants of the load shaders).
struct LoadConstants {
  uint32_t is_tiled_3d_endian_scale;
  uint32_t guest_offset;
  uint32_t guest_pitch_aligned;
  uint32_t guest_z_stride_block_rows_aligned;
  uint32_t size_blocks[3];
  uint32_t host_offset;
  uint32_t host_pitch;
  uint32_t height_texels;
};

// D3D12TextureCache::HostFormat.
struct HostFormat {
  DXGI_FORMAT resource, unsigned_view;
  LoadShader load;
  DXGI_FORMAT signed_view;
  LoadShader load_signed;
  bool block_compressed;
  DXGI_FORMAT uncompressed;
  LoadShader load_decompress;
  uint32_t swizzle;
};

constexpr uint32_t kRRRR = xenos::XE_GPU_TEXTURE_SWIZZLE_RRRR;
constexpr uint32_t kRGGG = xenos::XE_GPU_TEXTURE_SWIZZLE_RGGG;
constexpr uint32_t kRGBB = xenos::XE_GPU_TEXTURE_SWIZZLE_RGBB;
constexpr uint32_t kRGBA = xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA;
constexpr DXGI_FORMAT kNone = DXGI_FORMAT_UNKNOWN;
constexpr HostFormat kUnsupported(uint32_t swizzle) {
  return {kNone, kNone, kNoLoad, kNone, kNoLoad, false, kNone, kNoLoad, swizzle};
}

// Indexed by xenos::TextureFormat (comments name the guest format).
constexpr HostFormat kHostFormats[64] = {
    kUnsupported(kRRRR),  // k_1_REVERSE
    kUnsupported(kRRRR),  // k_1
    {DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8_UNORM, k8bpb, DXGI_FORMAT_R8_SNORM, kNoLoad, false,
     kNone, kNoLoad, kRRRR},  // k_8
    {DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM, kR5G5B5A1ToB5G5R5A1, kNone, kNoLoad,
     false, kNone, kNoLoad, kRGBA},  // k_1_5_5_5 (red and blue swapped by the load shader)
    {DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G6R5_UNORM, kR5G6B5ToB5G6R5, kNone, kNoLoad, false,
     kNone, kNoLoad, kRGBB},  // k_5_6_5 (likewise)
    {DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G6R5_UNORM, kR5G5B6ToB5G6R5WithRBGASwizzle, kNone,
     kNoLoad, false, kNone, kNoLoad, XE_GPU_MAKE_TEXTURE_SWIZZLE(R, B, G, G)},  // k_6_5_5
    {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, k32bpb, DXGI_FORMAT_R8G8B8A8_SNORM,
     kNoLoad, false, kNone, kNoLoad, kRGBA},  // k_8_8_8_8
    {DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM, k32bpb, kNone, kNoLoad, false,
     kNone, kNoLoad, kRGBA},  // k_2_10_10_10
    {DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8_UNORM, k8bpb, DXGI_FORMAT_R8_SNORM, kNoLoad, false,
     kNone, kNoLoad, kRRRR},  // k_8_A
    kUnsupported(kRRRR),      // k_8_B
    {DXGI_FORMAT_R8G8_TYPELESS, DXGI_FORMAT_R8G8_UNORM, k16bpb, DXGI_FORMAT_R8G8_SNORM, kNoLoad,
     false, kNone, kNoLoad, kRGGG},  // k_8_8
    {DXGI_FORMAT_G8R8_G8B8_UNORM, DXGI_FORMAT_G8R8_G8B8_UNORM, kGBGR8ToGRGB8, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kGBGR8ToRGB8, kRGBB},  // k_Cr_Y1_Cb_Y0_REP
    {DXGI_FORMAT_R8G8_B8G8_UNORM, DXGI_FORMAT_R8G8_B8G8_UNORM, kBGRG8ToRGBG8, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kBGRG8ToRGB8, kRGBB},  // k_Y1_Cr_Y0_Cb_REP
    kUnsupported(kRGGG),  // k_16_16_EDRAM
    kUnsupported(kRGBA),  // k_8_8_8_8_A
    {DXGI_FORMAT_B4G4R4A4_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM, kRGBA4ToBGRA4, kNone, kNoLoad, false,
     kNone, kNoLoad, kRGBA},  // k_4_4_4_4
    {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, kR11G11B10ToRGBA16,
     DXGI_FORMAT_R16G16B16A16_SNORM, kR11G11B10ToRGBA16SNorm, false, kNone, kNoLoad,
     kRGBB},  // k_10_11_11
    {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, kR10G11B11ToRGBA16,
     DXGI_FORMAT_R16G16B16A16_SNORM, kR10G11B11ToRGBA16SNorm, false, kNone, kNoLoad,
     kRGBB},  // k_11_11_10
    {DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM, k64bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kDXT1ToRGBA8, kRGBA},  // k_DXT1
    {DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC2_UNORM, k128bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kDXT3ToRGBA8, kRGBA},  // k_DXT2_3
    {DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_UNORM, k128bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kDXT5ToRGBA8, kRGBA},  // k_DXT4_5
    kUnsupported(kRGBA),  // k_16_16_16_16_EDRAM
    // Depth as R32_FLOAT (stencil is not sampled).
    {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, kDepthUnorm, DXGI_FORMAT_R32_FLOAT, kNoLoad,
     false, kNone, kNoLoad, kRRRR},  // k_24_8
    {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, kDepthFloat, DXGI_FORMAT_R32_FLOAT, kNoLoad,
     false, kNone, kNoLoad, kRRRR},  // k_24_8_FLOAT
    {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM, k16bpb, DXGI_FORMAT_R16_SNORM, kNoLoad, false,
     kNone, kNoLoad, kRRRR},  // k_16
    {DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_UNORM, k32bpb, DXGI_FORMAT_R16G16_SNORM,
     kNoLoad, false, kNone, kNoLoad, kRGGG},  // k_16_16
    {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, k64bpb,
     DXGI_FORMAT_R16G16B16A16_SNORM, kNoLoad, false, kNone, kNoLoad, kRGBA},  // k_16_16_16_16
    {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_FLOAT, k16bpb, DXGI_FORMAT_R16_FLOAT, kNoLoad, false,
     kNone, kNoLoad, kRRRR},  // k_16_EXPAND
    {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, k32bpb, DXGI_FORMAT_R16G16_FLOAT, kNoLoad,
     false, kNone, kNoLoad, kRGGG},  // k_16_16_EXPAND
    {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, k64bpb,
     DXGI_FORMAT_R16G16B16A16_FLOAT, kNoLoad, false, kNone, kNoLoad, kRGBA},  // k_16_16_16_16_EXPAND
    {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_FLOAT, k16bpb, DXGI_FORMAT_R16_FLOAT, kNoLoad, false,
     kNone, kNoLoad, kRRRR},  // k_16_FLOAT
    {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, k32bpb, DXGI_FORMAT_R16G16_FLOAT, kNoLoad,
     false, kNone, kNoLoad, kRGGG},  // k_16_16_FLOAT
    {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, k64bpb,
     DXGI_FORMAT_R16G16B16A16_FLOAT, kNoLoad, false, kNone, kNoLoad, kRGBA},  // k_16_16_16_16_FLOAT
    kUnsupported(kRRRR),  // k_32
    kUnsupported(kRGGG),  // k_32_32
    kUnsupported(kRGBA),  // k_32_32_32_32
    {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, k32bpb, DXGI_FORMAT_R32_FLOAT, kNoLoad, false,
     kNone, kNoLoad, kRRRR},  // k_32_FLOAT
    {DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, k64bpb, DXGI_FORMAT_R32G32_FLOAT, kNoLoad,
     false, kNone, kNoLoad, kRGGG},  // k_32_32_FLOAT
    {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, k128bpb,
     DXGI_FORMAT_R32G32B32A32_FLOAT, kNoLoad, false, kNone, kNoLoad, kRGBA},  // k_32_32_32_32_FLOAT
    kUnsupported(kRRRR),  // k_32_AS_8
    kUnsupported(kRGGG),  // k_32_AS_8_8
    kUnsupported(kRRRR),  // k_16_MPEG
    kUnsupported(kRGGG),  // k_16_16_MPEG
    kUnsupported(kRRRR),  // k_8_INTERLACED
    kUnsupported(kRRRR),  // k_32_AS_8_INTERLACED
    kUnsupported(kRGGG),  // k_32_AS_8_8_INTERLACED
    kUnsupported(kRRRR),  // k_16_INTERLACED
    kUnsupported(kRRRR),  // k_16_MPEG_INTERLACED
    kUnsupported(kRGGG),  // k_16_16_MPEG_INTERLACED
    {DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM, k128bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8_UNORM, kDXNToRG8, kRGGG},  // k_DXN
    {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, k32bpb, DXGI_FORMAT_R8G8B8A8_SNORM,
     kNoLoad, false, kNone, kNoLoad, kRGBA},  // k_8_8_8_8_AS_16_16_16_16
    {DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM, k64bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kDXT1ToRGBA8, kRGBA},  // k_DXT1_AS_16_16_16_16
    {DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC2_UNORM, k128bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kDXT3ToRGBA8, kRGBA},  // k_DXT2_3_AS_16_16_16_16
    {DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_UNORM, k128bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8G8B8A8_UNORM, kDXT5ToRGBA8, kRGBA},  // k_DXT4_5_AS_16_16_16_16
    {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, k32bpb, kNone, kNoLoad, false,
     kNone, kNoLoad, kRGBA},  // k_2_10_10_10_AS_16_16_16_16
    {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, kR11G11B10ToRGBA16,
     DXGI_FORMAT_R16G16B16A16_SNORM, kR11G11B10ToRGBA16SNorm, false, kNone, kNoLoad,
     kRGBB},  // k_10_11_11_AS_16_16_16_16
    {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, kR10G11B11ToRGBA16,
     DXGI_FORMAT_R16G16B16A16_SNORM, kR10G11B11ToRGBA16SNorm, false, kNone, kNoLoad,
     kRGBB},  // k_11_11_10_AS_16_16_16_16
    kUnsupported(kRGBB),  // k_32_32_32_FLOAT
    // R8_UNORM has the size of BC2 without its 4x4 alignment requirement.
    {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM, kDXT3A, kNone, kNoLoad, false, kNone, kNoLoad,
     kRRRR},  // k_DXT3A
    {DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_UNORM, k64bpb, kNone, kNoLoad, true,
     DXGI_FORMAT_R8_UNORM, kDXT5AToR8, kRRRR},  // k_DXT5A
    {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UNORM, kCTX1, kNone, kNoLoad, false, kNone, kNoLoad,
     kRGGG},  // k_CTX1
    {DXGI_FORMAT_B4G4R4A4_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM, kDXT3AAs1111ToBGRA4, kNone, kNoLoad,
     false, kNone, kNoLoad, kRGBA},  // k_DXT3A_AS_1_1_1_1
    kUnsupported(kRGBA),  // k_8_8_8_8_GAMMA_EDRAM
    kUnsupported(kRGBA),  // k_2_10_10_10_FLOAT_EDRAM
};

const HostFormat& Host(xenos::TextureFormat format) { return kHostFormats[uint32_t(format) & 63]; }

// D3D12TextureCache::IsDecompressionNeeded; unaligned_block_textures: the device takes block-compressed
// textures of any size (gfx::DeviceFeatures). `packed_422`: the device samples the 4:2:2
// formats as they are (gfx::DeviceFeatures); else those load as RGBA8, as unaligned ones do.
bool DecompressionNeeded(xenos::TextureFormat format, uint32_t width, uint32_t height,
                         bool unaligned_block_textures, bool packed_422) {
  if (Host(format).uncompressed == kNone) return false;
  const FormatInfo* info = FormatInfo::Get(format);
  if (!packed_422 && info->block_width == 2 && info->block_height == 1) return true;
  if (!(width & (info->block_width - 1)) && !(height & (info->block_height - 1))) return false;
  return !(info->block_width == 4 && info->block_height == 4 && unaligned_block_textures);
}

bool SignedSeparate(xenos::TextureFormat format) {
  const HostFormat& host = Host(format);
  return host.load_signed != kNoLoad && host.load_signed != host.load;
}

// TextureCache::GuestToHostSwizzle.
uint32_t GuestToHostSwizzle(uint32_t guest_swizzle, uint32_t host_format_swizzle) {
  uint32_t host_swizzle = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t guest_component = (guest_swizzle >> (3 * i)) & 0b111;
    const uint32_t host_component = guest_component >= xenos::XE_GPU_TEXTURE_SWIZZLE_0
                                        ? guest_component & 0b101
                                        : (host_format_swizzle >> (3 * guest_component)) & 0b111;
    host_swizzle |= host_component << (3 * i);
  }
  return host_swizzle;
}

DXGI_FORMAT UintPow2Format(uint32_t element_size_log2) {
  switch (element_size_log2) {
    case 0: return DXGI_FORMAT_R8_UINT;
    case 1: return DXGI_FORMAT_R16_UINT;
    case 2: return DXGI_FORMAT_R32_UINT;
    case 3: return DXGI_FORMAT_R32G32_UINT;
    default: return DXGI_FORMAT_R32G32B32A32_UINT;
  }
}

constexpr bool AreDimensionsCompatible(xenos::FetchOpDimension binding,
                                       xenos::DataDimension resource) {
  switch (binding) {
    case xenos::FetchOpDimension::k1D:
    case xenos::FetchOpDimension::k2D:
      return resource == xenos::DataDimension::k1D || resource == xenos::DataDimension::k2DOrStacked ||
             resource == xenos::DataDimension::k3D;
    case xenos::FetchOpDimension::k3DOrStacked:
      return resource == xenos::DataDimension::k3D;
    case xenos::FetchOpDimension::kCube:
      return resource == xenos::DataDimension::kCube;
    default:
      return false;
  }
}

enum NullSrv : uint32_t { kNull2DArray, kNull3D, kNullCube, kNullCount };
constexpr uint32_t kSrvCacheSize = 16384;

}  // namespace

size_t Textures::KeyHasher::operator()(const Key& key) const {
  // Field by field: the struct's padding bytes are indeterminate.
  const uint64_t fields[] = {key.base_page, key.mip_page, key.width_minus_1, key.height_minus_1,
                             key.depth_or_array_size_minus_1, key.pitch, key.mip_max_level,
                             uint64_t(key.dimension), uint64_t(key.format),
                             uint64_t(key.endianness), key.tiled, key.packed_mips,
                             key.signed_separate, key.scaled, key.base_version, key.mips_version,
                             uint64_t(key.valid)};
  return size_t(XXH3_64bits(fields, sizeof(fields)));
}

bool Textures::Initialize() {
  view_descriptor_size_ = device_.DescriptorSize(gfx::DescriptorHeapType::kViews);

  // Load root signature: 0 - constants, 1 - source SRV, 2 - destination UAV.
  using gfx::LayoutParameterType;
  const gfx::DescriptorRange source = {gfx::DescriptorRangeType::kSrv, 1, 0, 0, 0};
  const gfx::DescriptorRange dest = {gfx::DescriptorRangeType::kUav, 1, 0, 0, 0};
  gfx::LayoutParameter parameters[3];
  parameters[0].type = LayoutParameterType::kConstants;
  parameters[0].values = sizeof(LoadConstants) / sizeof(uint32_t);
  parameters[1].ranges = &source;
  parameters[1].range_count = 1;
  parameters[2].ranges = &dest;
  parameters[2].range_count = 1;
  gfx::PipelineLayoutDesc desc;
  desc.parameters = parameters;
  desc.parameter_count = 3;
  load_root_signature_ = device_.CreatePipelineLayout(desc);
  if (!load_root_signature_) return false;
  gfx::ShaderCode code[kLoadCount] = {};
#define FM4_LOAD_SHADER(index, name) code[index] = {shaders::name, sizeof(shaders::name)}
  FM4_LOAD_SHADER(k8bpb, texture_load_8bpb_cs);
  FM4_LOAD_SHADER(k16bpb, texture_load_16bpb_cs);
  FM4_LOAD_SHADER(k32bpb, texture_load_32bpb_cs);
  FM4_LOAD_SHADER(k64bpb, texture_load_64bpb_cs);
  FM4_LOAD_SHADER(k128bpb, texture_load_128bpb_cs);
  FM4_LOAD_SHADER(kR5G5B5A1ToB5G5R5A1, texture_load_r5g5b5a1_b5g5r5a1_cs);
  FM4_LOAD_SHADER(kR5G6B5ToB5G6R5, texture_load_r5g6b5_b5g6r5_cs);
  FM4_LOAD_SHADER(kR5G5B6ToB5G6R5WithRBGASwizzle, texture_load_r5g5b6_b5g6r5_swizzle_rbga_cs);
  FM4_LOAD_SHADER(kRGBA4ToBGRA4, texture_load_r4g4b4a4_b4g4r4a4_cs);
  FM4_LOAD_SHADER(kGBGR8ToGRGB8, texture_load_gbgr8_grgb8_cs);
  FM4_LOAD_SHADER(kGBGR8ToRGB8, texture_load_gbgr8_rgb8_cs);
  FM4_LOAD_SHADER(kBGRG8ToRGBG8, texture_load_bgrg8_rgbg8_cs);
  FM4_LOAD_SHADER(kBGRG8ToRGB8, texture_load_bgrg8_rgb8_cs);
  FM4_LOAD_SHADER(kR10G11B11ToRGBA16, texture_load_r10g11b11_rgba16_cs);
  FM4_LOAD_SHADER(kR10G11B11ToRGBA16SNorm, texture_load_r10g11b11_rgba16_snorm_cs);
  FM4_LOAD_SHADER(kR11G11B10ToRGBA16, texture_load_r11g11b10_rgba16_cs);
  FM4_LOAD_SHADER(kR11G11B10ToRGBA16SNorm, texture_load_r11g11b10_rgba16_snorm_cs);
  FM4_LOAD_SHADER(kDXT1ToRGBA8, texture_load_dxt1_rgba8_cs);
  FM4_LOAD_SHADER(kDXT3ToRGBA8, texture_load_dxt3_rgba8_cs);
  FM4_LOAD_SHADER(kDXT5ToRGBA8, texture_load_dxt5_rgba8_cs);
  FM4_LOAD_SHADER(kDXNToRG8, texture_load_dxn_rg8_cs);
  FM4_LOAD_SHADER(kDXT3A, texture_load_dxt3a_cs);
  FM4_LOAD_SHADER(kDXT3AAs1111ToBGRA4, texture_load_dxt3aas1111_bgra4_cs);
  FM4_LOAD_SHADER(kDXT5AToR8, texture_load_dxt5a_r8_cs);
  FM4_LOAD_SHADER(kCTX1, texture_load_ctx1_cs);
  FM4_LOAD_SHADER(kDepthUnorm, texture_load_depth_unorm_cs);
  FM4_LOAD_SHADER(kDepthFloat, texture_load_depth_float_cs);
#undef FM4_LOAD_SHADER
  gfx::ShaderCode scaled_code[kLoadCount] = {};
#define FM4_LOAD_SHADER(index, name) scaled_code[index] = {shaders::name, sizeof(shaders::name)}
  FM4_LOAD_SHADER(k8bpb, texture_load_8bpb_scaled_cs);
  FM4_LOAD_SHADER(k16bpb, texture_load_16bpb_scaled_cs);
  FM4_LOAD_SHADER(k32bpb, texture_load_32bpb_scaled_cs);
  FM4_LOAD_SHADER(k64bpb, texture_load_64bpb_scaled_cs);
  FM4_LOAD_SHADER(k128bpb, texture_load_128bpb_scaled_cs);
  FM4_LOAD_SHADER(kR5G5B5A1ToB5G5R5A1, texture_load_r5g5b5a1_b5g5r5a1_scaled_cs);
  FM4_LOAD_SHADER(kR5G6B5ToB5G6R5, texture_load_r5g6b5_b5g6r5_scaled_cs);
  FM4_LOAD_SHADER(kR5G5B6ToB5G6R5WithRBGASwizzle, texture_load_r5g5b6_b5g6r5_swizzle_rbga_scaled_cs);
  FM4_LOAD_SHADER(kRGBA4ToBGRA4, texture_load_r4g4b4a4_b4g4r4a4_scaled_cs);
  FM4_LOAD_SHADER(kR10G11B11ToRGBA16, texture_load_r10g11b11_rgba16_scaled_cs);
  FM4_LOAD_SHADER(kR10G11B11ToRGBA16SNorm, texture_load_r10g11b11_rgba16_snorm_scaled_cs);
  FM4_LOAD_SHADER(kR11G11B10ToRGBA16, texture_load_r11g11b10_rgba16_scaled_cs);
  FM4_LOAD_SHADER(kR11G11B10ToRGBA16SNorm, texture_load_r11g11b10_rgba16_snorm_scaled_cs);
  FM4_LOAD_SHADER(kDepthUnorm, texture_load_depth_unorm_scaled_cs);
  FM4_LOAD_SHADER(kDepthFloat, texture_load_depth_float_scaled_cs);
#undef FM4_LOAD_SHADER
  load_pipelines_.resize(kLoadCount);
  load_pipelines_scaled_.resize(kLoadCount);
  for (uint32_t i = 0; i < kLoadCount; ++i) {
    if (code[i].data) {
      load_pipelines_[i] = device_.CreateComputePipeline(load_root_signature_.get(), code[i]);
      if (!load_pipelines_[i]) return false;
    }
    if (scaled_resolves_ && scaled_code[i].data) {
      load_pipelines_scaled_[i] = device_.CreateComputePipeline(load_root_signature_.get(), scaled_code[i]);
      if (!load_pipelines_scaled_[i]) return false;
    }
  }
  fractional_ = scaled_resolves_ && !scaled_resolves_->scale().whole();
  if (fractional_) {
    // The dense gather (scaled_fraction.hlsl dense): 16 constants, t0 the scaled extent (raw), u0 dense_.
    const gfx::DescriptorRange dense_ranges[2] = {{gfx::DescriptorRangeType::kSrv, 1, 0, 0, 0},
                                                  {gfx::DescriptorRangeType::kUav, 1, 0, 0, 1}};
    gfx::LayoutParameter dense_parameters[2];
    dense_parameters[0].type = LayoutParameterType::kConstants;
    dense_parameters[0].values = 16;
    dense_parameters[1].ranges = dense_ranges;
    dense_parameters[1].range_count = 2;
    gfx::PipelineLayoutDesc dense_desc;
    dense_desc.parameters = dense_parameters;
    dense_desc.parameter_count = 2;
    dense_root_signature_ = device_.CreatePipelineLayout(dense_desc);
    if (!dense_root_signature_) return false;
    dense_pipeline_ = device_.CreateComputePipeline(
        dense_root_signature_.get(),
        {shaders::scaled_fraction_dense_cs, sizeof(shaders::scaled_fraction_dense_cs),
         shaders::scaled_fraction_dense_cs_spv, sizeof(shaders::scaled_fraction_dense_cs_spv)});
    if (!dense_pipeline_) return false;
  }
  debug_verify_scaled_ = scaled_resolves_ && FM4_TEST_ENV("FM4_DEBUG_VERIFY_SCALED");
  if (const char* host = FM4_TEST_ENV("FM4_DEBUG_HOST_RESOLVE")) host_resolves_allowed_ = std::atoi(host) != 0;
  debug_verify_host_ = FM4_TEST_ENV("FM4_DEBUG_VERIFY_HOST_RESOLVE") != nullptr;
  if (const char* partial = FM4_TEST_ENV("FM4_DEBUG_PARTIAL_RELOAD")) partial_reloads_allowed_ = std::atoi(partial) != 0;
  if (const char* scaled = FM4_TEST_ENV("FM4_DEBUG_PARTIAL_RELOAD_SCALED")) {
    partial_reloads_scaled_ = std::atoi(scaled) != 0;
  }
  debug_verify_partial_ = FM4_TEST_ENV("FM4_DEBUG_VERIFY_PARTIAL_RELOAD") != nullptr;
  {
    const gfx::Format views[4] = {gfx::Format::kR32Uint, gfx::Format::kR10G10B10A2Uint,
                                  gfx::Format::kR8G8B8A8Uint, gfx::Format::kR16G16Uint};
    for (uint32_t i = 0; i < 4; ++i) host_views_writable_[i] = device_.ShaderWritable(views[i]);
  }
  if (debug_verify_scaled_ || debug_verify_host_) {
    const gfx::DescriptorRange verify_ranges[2] = {{gfx::DescriptorRangeType::kSrv, 2, 0, 0, 0},
                                                   {gfx::DescriptorRangeType::kUav, 1, 0, 0, 2}};
    gfx::LayoutParameter verify_parameters[2];
    verify_parameters[0].type = LayoutParameterType::kConstants;
    verify_parameters[0].values = 4;
    verify_parameters[1].ranges = verify_ranges;
    verify_parameters[1].range_count = 2;
    gfx::PipelineLayoutDesc verify_desc;
    verify_desc.parameters = verify_parameters;
    verify_desc.parameter_count = 2;
    verify_root_signature_ = device_.CreatePipelineLayout(verify_desc);
    if (!verify_root_signature_) return false;
    verify_pipeline_ = device_.CreateComputePipeline(
        verify_root_signature_.get(),
        {shaders::scaled_verify_cs, sizeof(shaders::scaled_verify_cs), shaders::scaled_verify_cs_spv,
         sizeof(shaders::scaled_verify_cs_spv)});
    verify_result_ = device_.CreateBuffer(
        {256, gfx::HeapType::kDefault, true, gfx::ResourceState::kUnorderedAccess});
    if (!verify_pipeline_ || !verify_result_) {
      return false;
    }
    if (fractional_) {
      verify_fraction_pipeline_ = device_.CreateComputePipeline(
          verify_root_signature_.get(),
          {shaders::scaled_verify_f_cs, sizeof(shaders::scaled_verify_f_cs), shaders::scaled_verify_f_cs_spv,
           sizeof(shaders::scaled_verify_f_cs_spv)});
      if (!verify_fraction_pipeline_) return false;
    }
  }

  if (!CreateScratchArena(kScratchArenaSize)) return false;
  if (const char* budget = FM4_TEST_ENV("FM4_TEXTURE_BUDGET")) {
    unsigned textures = 0, seconds = 0;
    if (std::sscanf(budget, "%u,%u", &textures, &seconds) == 2) {
      texture_budget_ = textures;
      evict_seconds_ = seconds;
    }
  }
  using gfx::DescriptorHeapType;
  null_srvs_ = device_.CreateDescriptorHeap(DescriptorHeapType::kViews, kNullCount, false);
  srv_cache_ = device_.CreateDescriptorHeap(DescriptorHeapType::kViews, kSrvCacheSize, false);
  if (!null_srvs_ || !srv_cache_) return false;
  null_start_ = device_.CpuStart(null_srvs_.get());
  cache_start_ = device_.CpuStart(srv_cache_.get());
  gfx::ViewDesc null_desc;
  null_desc.format = gfx::Format::kR8G8B8A8Unorm;
  null_desc.mapping = gfx::kMappingZero;
  null_desc.mip_levels = 1;
  null_desc.dimension = gfx::ViewDimension::kTexture2DArray;
  null_desc.slices = 1;
  device_.CreateShaderResourceView(nullptr, &null_desc,
                                   {null_start_.ptr + kNull2DArray * view_descriptor_size_});
  null_desc.dimension = gfx::ViewDimension::kTexture3D;
  device_.CreateShaderResourceView(nullptr, &null_desc, {null_start_.ptr + kNull3D * view_descriptor_size_});
  null_desc.dimension = gfx::ViewDimension::kTextureCube;
  device_.CreateShaderResourceView(nullptr, &null_desc,
                                   {null_start_.ptr + kNullCube * view_descriptor_size_});
  return true;
}

// TextureCache::BindingInfoFromFetchConstant (invalid fetch constants allowed, as FM4 runs with
// gpu_allow_invalid_fetch_constants).
Textures::Key Textures::KeyFromFetch(const xenos::xe_gpu_texture_fetch_t& fetch,
                                     uint8_t* swizzled_signs) {
  Key key;
  *swizzled_signs = uint8_t(xenos::TextureSign::kUnsigned) * uint8_t(0b01010101);
  if (fetch.type != xenos::FetchConstantType::kTexture &&
      fetch.type != xenos::FetchConstantType::kInvalidTexture) {
    return key;
  }
  uint32_t width_minus_1, height_minus_1, depth_minus_1, base_page, mip_page, mip_max_level;
  texture_util::GetSubresourcesFromFetchConstant(fetch, &width_minus_1, &height_minus_1,
                                                 &depth_minus_1, &base_page, &mip_page, nullptr,
                                                 &mip_max_level);
  if (!base_page && !mip_page) return key;
  if (fetch.dimension == xenos::DataDimension::k1D &&
      (width_minus_1 >= xenos::kTexture2DCubeMaxWidthHeight || fetch.tiled || fetch.packed_mips)) {
    return key;
  }
  key.base_page = base_page;
  key.mip_page = mip_page;
  key.dimension = fetch.dimension;
  key.width_minus_1 = width_minus_1;
  key.height_minus_1 = height_minus_1;
  key.depth_or_array_size_minus_1 = depth_minus_1;
  key.pitch = fetch.pitch;
  key.mip_max_level = mip_max_level;
  key.tiled = fetch.tiled;
  key.packed_mips = fetch.packed_mips;
  key.format = GetBaseFormat(fetch.format);
  key.endianness = fetch.endianness;
  key.valid = true;
  *swizzled_signs = texture_util::SwizzleSigns(fetch);
  return key;
}

void Textures::Bind(gfx::CommandList* list, const RegisterFile& regs, uint32_t used_mask,
                    const std::array<Versions, 32>& versions, gfx::Resource* shared_memory,
                    ViewAllocator allocate, void* allocate_context, uint32_t guest_mask) {
  for (uint32_t i = 0; i < 32; ++i) {
    if (!(used_mask & (1u << i))) continue;
    Binding& binding = bindings_[i];
    const uint32_t* dwords = &regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + i * 6];
    const bool guest = (guest_mask >> i) & 1;
    auto same = [&](const Binding& made) {
      return made.retire_generation == retire_generation_ && made.guest == guest &&
             made.versions.base == versions[i].base &&
             made.versions.mips == versions[i].mips &&
             std::memcmp(made.fetch_dwords.data(), dwords, sizeof(made.fetch_dwords)) == 0;
    };
    auto touch = [this](const Binding& made) {
      if (made.texture) made.texture->last_used = use_seconds_;
      if (made.texture_signed) made.texture_signed->last_used = use_seconds_;
    };
    if (same(binding)) {
      touch(binding);
      continue;
    }
    // A binding made lately for this fetch constant and these versions (by another slot or an
    // earlier draw): draws alternate between a few hundred textures.
    uint64_t hash = versions[i].base * 0x9E3779B97F4A7C15ull ^ versions[i].mips ^ uint64_t(guest);
    for (uint32_t d = 0; d < 6; ++d) {
      hash = (hash ^ dwords[d]) * 0x9E3779B97F4A7C15ull;
      hash ^= hash >> 29;
    }
    Binding& recent = recent_bindings_[size_t(hash) & (recent_bindings_.size() - 1)];
    if (same(recent)) {
      binding = recent;
      touch(binding);
      continue;
    }
    const xenos::xe_gpu_texture_fetch_t fetch = regs.GetTextureFetch(i);
    binding = {};
    std::memcpy(binding.fetch_dwords.data(), dwords, sizeof(binding.fetch_dwords));
    binding.versions = versions[i];
    binding.guest = guest;
    binding.key = KeyFromFetch(fetch, &binding.swizzled_signs);
    if (!binding.key.valid) {
      binding.retire_generation = retire_generation_;
      recent = binding;
      continue;
    }
    binding.key.base_version = versions[i].base;
    binding.key.mips_version = versions[i].mips;
    if (scaled_resolves_ && !guest) binding.key.scaled = ScaledEligible(binding.key) ? 1 : 0;
    binding.host_swizzle = GuestToHostSwizzle(fetch.swizzle, Host(binding.key.format).swizzle);
    const bool any_unsigned = texture_util::IsAnySignNotSigned(binding.swizzled_signs);
    const bool any_signed = texture_util::IsAnySignSigned(binding.swizzled_signs);
    if (SignedSeparate(binding.key.format)) {
      if (any_unsigned) {
        binding.texture = FindOrCreate(binding.key, list, shared_memory, allocate, allocate_context);
      }
      if (any_signed) {
        Key signed_key = binding.key;
        signed_key.signed_separate = 1;
        binding.texture_signed =
            FindOrCreate(signed_key, list, shared_memory, allocate, allocate_context);
      }
    } else {
      binding.texture = FindOrCreate(binding.key, list, shared_memory, allocate, allocate_context);
    }
    // After FindOrCreate: it may itself retire a texture.
    binding.retire_generation = retire_generation_;
    recent = binding;
  }
}

void Textures::LogFailure(const Key& key, const char* reason) {
  if (failures_logged_ >= 16) return;
  ++failures_logged_;
  REXLOG_WARN("[textures] texture left null ({}): base {:08X} mips {:08X}, format {}, {}x{}x{}, "
              "dimension {}, mips 0-{}, pitch {}{}{}{}",
              reason, uint32_t(key.base_page) << 12, uint32_t(key.mip_page) << 12,
              uint32_t(key.format), key.width(), key.height(), key.depth_or_array_size(),
              uint32_t(key.dimension), uint32_t(key.mip_max_level), uint32_t(key.pitch),
              key.tiled ? ", tiled" : "", key.packed_mips ? ", packed mips" : "",
              key.signed_separate ? ", signed" : "");
}

Textures::Texture* Textures::FindOrCreate(const Key& key, gfx::CommandList* list,
                                          gfx::Resource* shared_memory, ViewAllocator allocate,
                                          void* allocate_context) {
  if (auto it = textures_.find(key); it != textures_.end()) {
    it->second->last_used = use_seconds_;
    return it->second.get();
  }
  // A new version of a texture already on the host (render-to-texture targets get one every
  // frame): reload it into the same resource. The GPU executes in order, so draws recorded
  // earlier still read the previous contents; its SRVs stay valid.
  Key unversioned = key;
  unversioned.base_version = unversioned.mips_version = 0;
  if (auto current = current_.find(unversioned); current != current_.end()) {
    auto old = textures_.find(current->second->key);
    // Resolves wrote this version into it: taken as it is, no load.
    if (old != textures_.end() && old->second->resource && old->second->host) {
      if (HostCurrent(*old->second, key)) {
        std::unique_ptr<Texture> texture = std::move(old->second);
        textures_.erase(old);
        texture->key = key;
        // What the resolves wrote goes in; the views of what it held stay valid for the draws already
        // recorded and are freed with the submission.
        std::swap(texture->resource, texture->spare);
        std::swap(texture->state, texture->spare_state);
        for (const auto& [view, index] : texture->srvs) srv_retired_.push_back(index);
        texture->srvs.clear();
        texture->writes.clear();
        texture->loaded_stamp = 0;  // what resolves wrote, not a load
        texture->last_used = use_seconds_;
        Texture* stored = texture.get();
        textures_.emplace(key, std::move(texture));
        current->second = stored;
        ++stats_.host_hits;
        if (trace_) {
          std::printf("  texture %08X v%llu fmt %u %ux%u: written by resolves, not loaded\n",
                      uint32_t(key.base_page) << 12, (unsigned long long)key.base_version,
                      uint32_t(key.format), key.width(), key.height());
        }
        if (debug_verify_host_) VerifyScaled(*stored, list, shared_memory, allocate, allocate_context, true);
        return stored;
      }
      if (!old->second->writes.empty()) ++stats_.host_misses;
    }
    if (old != textures_.end() && old->second->resource) {
      std::unique_ptr<Texture> texture = std::move(old->second);
      textures_.erase(old);
      texture->key = key;
      texture->last_used = use_seconds_;
      ++texture->reloads;
      Texture* stored = texture.get();
      textures_.emplace(key, std::move(texture));
      current->second = stored;
      ++stats_.reloads;
      // A texture over a resolve destination made before it was noted gets shader-writable resources
      // now, the same texture otherwise (its old resource and views go with this submission).
      if (host_resolves_ && !stored->host) MakeHost(*stored);
      // Only the bands the executor wrote since the last load, if that is known.
      const bool partial = PartialReload(*stored, list, shared_memory, allocate, allocate_context);
      if (!partial && !Load(*stored, list, shared_memory, allocate, allocate_context)) {
        ++stats_.unsupported;
        LogFailure(key, "reload failed");
        // Retired as an eviction retires: left under this version's key it would bind later as
        // loaded. The next request makes the texture again.
        auto failed = textures_.find(key);
        ForgetHost(stored);
        texture_bytes_ -= stored->bytes;
        current_.erase(current);
        retired_.push_back(std::move(failed->second));
        textures_.erase(failed);
        ++stats_.retired;
        ++retire_generation_;
        return nullptr;
      }
      // FM4_DEBUG_VERIFY_PARTIAL_RELOAD=1: against a whole load from the shared memory, texel by texel.
      if (partial && debug_verify_partial_) {
        VerifyScaled(*stored, list, shared_memory, allocate, allocate_context, true);
      }
      if (debug_verify_scaled_ && key.scaled) {
        VerifyScaled(*stored, list, shared_memory, allocate, allocate_context);
      }
      return stored;
    }
  }
  if (!debug_evicted_.empty() && debug_evicted_.count(unversioned) && debug_recreations_logged_ < 60) {
    ++debug_recreations_logged_;
    REXLOG_INFO("[textures] DEBUG re-created after eviction: base {:08X} mips {:08X} fmt {} {}x{} "
                "mips 0-{}, versions {} / {}, current entry {}",
                uint32_t(key.base_page) << 12, uint32_t(key.mip_page) << 12, uint32_t(key.format),
                key.width(), key.height(), uint32_t(key.mip_max_level), key.base_version,
                key.mips_version, current_.count(unversioned) ? "present" : "none");
  }
  auto texture = std::make_unique<Texture>();
  texture->key = key;
  texture->last_used = use_seconds_;
  const HostFormat& host = Host(key.format);
  const bool decompress =
      DecompressionNeeded(key.format, key.width(), key.height(), unaligned_block_, packed_422_);
  const DXGI_FORMAT format = decompress ? host.uncompressed : host.resource;
  Texture* result = nullptr;
  const char* failure = "no host format";
  if (format != kNone) {
    gfx::TextureDesc desc;
    desc.format = ToGfx(format);
    desc.dimension = key.dimension == xenos::DataDimension::k3D ? gfx::TextureDimension::k3D
                                                                : gfx::TextureDimension::k2D;
    desc.width = key.width();
    desc.height = key.height();
    if (key.scaled) {
      // Host(width) x Host(height): N texels per guest texel at a whole scale, as the SDK's scaled
      // loaders write them; dense at a rational one (the gather's).
      desc.width = scaled_resolves_->scale().x.Host(desc.width);
      desc.height = scaled_resolves_->scale().y.Host(desc.height);
    }
    desc.depth_or_array_size = uint16_t(key.depth_or_array_size());
    desc.mip_levels = uint16_t(key.mip_max_level + 1);
    failure = "resource creation failed";
    const auto create_start = std::chrono::steady_clock::now();
    uint64_t bytes = 0;
    // Over a resolve destination: shader-writable, of its size class's typeless
    // format, with a resource of its own (few and large).
    gfx::Format host_resource = gfx::Format::kUnknown;
    if (host_resolves_ && !decompress && OverResolveDestination(key) &&
        HostWritable(key, &host_resource, &texture->host_view, &texture->host_bits)) {
      gfx::TextureDesc host_desc = desc;
      host_desc.format = host_resource;
      host_desc.usage = gfx::kTextureShaderWrite;
      texture->resource = device_.CreateTexture(host_desc, gfx::ResourceState::kCopyDest);
      if (texture->resource) texture->spare = device_.CreateTexture(host_desc, gfx::ResourceState::kCopyDest);
      if (!texture->spare) texture->resource.Reset();
      if (texture->resource) {
        bytes = 2 * device_.TextureBytes(host_desc);
        texture->host = true;
        ++stats_.host_textures;
      } else {
        noted_destinations_[key.base_page << 12].refused = true;  // not tried again there
      }
    }
    if (!texture->resource) texture->resource = heaps_->Create(desc, gfx::ResourceState::kCopyDest, &bytes);
    const bool created = bool(texture->resource);
    const auto load_start = std::chrono::steady_clock::now();
    stats_.create_ns += (load_start - create_start).count();
    if (created) {
      failure = "load failed";
      const bool loaded = Load(*texture, list, shared_memory, allocate, allocate_context);
      stats_.first_load_ns += (std::chrono::steady_clock::now() - load_start).count();
      if (loaded) {
        result = texture.get();
        ++stats_.textures;
        texture->bytes = bytes;
        texture_bytes_ += texture->bytes;
        if (debug_verify_scaled_ && key.scaled) {
          VerifyScaled(*texture, list, shared_memory, allocate, allocate_context);
        }
      }
    }
  }
  if (!result) {
    ++stats_.unsupported;
    LogFailure(key, failure);
  }
  // Failures are cached as null textures so they are not retried every draw.
  if (!result) texture->resource.Reset();
  Texture* stored = textures_.emplace(key, std::move(texture)).first->second.get();
  if (stored->host && stored->resource) host_textures_.push_back(stored);
  // A newer version of a texture whose creation failed retires it (with a resource, the reload
  // above reuses it).
  auto [current, inserted] = current_.try_emplace(unversioned, stored);
  if (!inserted && current->second != stored) {
    auto old = textures_.find(current->second->key);
    if (old != textures_.end()) {
      ForgetHost(old->second.get());
      texture_bytes_ -= old->second->bytes;
      retired_.push_back(std::move(old->second));
      textures_.erase(old);
      ++stats_.retired;
      ++retire_generation_;
    }
    current->second = stored;
  }
  return stored->resource ? stored : nullptr;
}

// Resolves written into the textures that
// sample them.
bool Textures::HostWritable(const Key& key, gfx::Format* resource, gfx::Format* view,
                            uint32_t* bits) const {
  if (!key.valid || !key.tiled || !key.base_page || key.packed_mips || key.signed_separate ||
      key.dimension != xenos::DataDimension::k2DOrStacked || key.depth_or_array_size() != 1 ||
      key.mip_max_level || SignedSeparate(key.format)) {
    return false;
  }
  const FormatInfo* info = FormatInfo::Get(key.format);
  if (info->block_width != 1 || info->block_height != 1 || info->bytes_per_block() != 4) return false;
  // The load shaders that make a host texel of one guest dword: the 32bpb copy, the depth ones.
  const HostFormat& host = Host(key.format);
  uint32_t transform;
  switch (host.load) {
    case k32bpb: transform = 0; break;
    case kDepthFloat: transform = 1; break;
    case kDepthUnorm: transform = 2; break;
    default: return false;
  }
  uint32_t kind;
  switch (host.resource) {
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      *resource = gfx::Format::kR10G10B10A2Typeless;
      *view = gfx::Format::kR10G10B10A2Uint;
      kind = 1;
      break;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      *resource = gfx::Format::kR8G8B8A8Typeless;
      *view = gfx::Format::kR8G8B8A8Uint;
      kind = 2;
      break;
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R16G16_FLOAT:
      *resource = gfx::Format::kR16G16Typeless;
      *view = gfx::Format::kR16G16Uint;
      kind = 3;
      break;
    case DXGI_FORMAT_R32_FLOAT:
      *resource = gfx::Format::kR32Typeless;
      *view = gfx::Format::kR32Uint;
      kind = 0;
      break;
    default:
      return false;
  }
  if (!host_views_writable_[kind]) return false;
  *bits = kind | (transform << 2);
  return true;
}

bool Textures::OverResolveDestination(const Key& key) const {
  auto it = noted_destinations_.find(key.base_page << 12);
  return it != noted_destinations_.end() && !it->second.refused &&
         it->second.pitch_div_32 == key.pitch && it->second.scaled == (key.scaled != 0);
}

void Textures::NoteResolveDestination(const ResolveDestination& destination) {
  if (!host_resolves_) return;
  if (noted_destinations_.size() >= 4096) noted_destinations_.clear();
  NotedDestination& noted = noted_destinations_[destination.base];
  noted.pitch_div_32 = destination.pitch_div_32;
  noted.scaled = destination.scaled;
}

bool Textures::HostTarget(const ResolveDestination& destination, HostTexture* out) {
  if (!host_resolves_) return false;
  // The texture of the destination's base and pitch the copy reaches (the one bound last when the
  // game samples the address in more than one way: the others load as before).
  Texture* best = nullptr;
  for (Texture* texture : host_textures_) {
    const Key& key = texture->key;
    if ((key.base_page << 12) != destination.base || key.pitch != destination.pitch_div_32 ||
        (key.scaled != 0) != destination.scaled || !texture->resource ||
        destination.x0 >= key.width() || destination.y0 >= key.height()) {
      continue;
    }
    // Its contents stand for this version or a later one already: a frame replayed again (fpk render
    // --repeat) makes the same versions again, and a bind of them keeps what the texture holds, as
    // without this. In the game every resolve makes a newer version.
    if (key.base_version >= destination.version) continue;
    if (!best || texture->last_used > best->last_used) best = texture;
  }
  if (!best) return false;
  // Host texels of the destination (the HOST_DEST resolves write them dense, a block of a guest
  // texel at Host(g)).
  const Ratio sx = destination.scaled ? scaled_resolves_->scale().x : Ratio(1);
  const Ratio sy = destination.scaled ? scaled_resolves_->scale().y : Ratio(1);
  out->resource = best->spare.get();
  out->state = &best->spare_state;
  out->view_format = best->host_view;
  out->origin_x = sx.Host(destination.origin_x);
  out->origin_y = sy.Host(destination.origin_y);
  out->width = sx.Host(best->key.width());
  out->height = sy.Host(best->key.height());
  out->format_bits = best->host_bits | ((uint32_t(best->key.endianness) & 3) << 4);
  out->texture = best;
  out->generation = retire_generation_;
  return true;
}

void Textures::Produced(const HostTexture& target, const ResolveDestination& destination) {
  if (target.generation != retire_generation_) return;
  Texture& texture = *const_cast<Texture*>(static_cast<const Texture*>(target.texture));
  ++stats_.host_writes;
  const uint32_t width = texture.key.width(), height = texture.key.height();
  const Texture::Write write = {std::min(destination.x0, width),  std::min(destination.y0, height),
                                std::min(destination.x1, width),  std::min(destination.y1, height),
                                destination.extent_start,          destination.extent_length,
                                destination.version};
  // A write of all of it starts the run again; the bands' runs are short.
  if ((write.x0 == 0 && write.y0 == 0 && write.x1 == width && write.y1 == height) ||
      texture.writes.size() >= 8) {
    texture.writes.clear();
  }
  texture.writes.push_back(write);
}

bool Textures::HostCurrent(const Texture& texture, const Key& key) const {
  if (texture.writes.empty() || !unchanged_ || texture.writes.back().version != key.base_version) {
    return false;
  }
  // The writes' rectangles cover every texel: each cell between their edges lies in one of them.
  const uint32_t width = key.width(), height = key.height();
  uint32_t xs[18], ys[18];
  size_t nx = 0, ny = 0;
  xs[nx++] = 0;
  xs[nx++] = width;
  ys[ny++] = 0;
  ys[ny++] = height;
  for (const Texture::Write& w : texture.writes) {
    xs[nx++] = w.x0;
    xs[nx++] = w.x1;
    ys[ny++] = w.y0;
    ys[ny++] = w.y1;
  }
  std::sort(xs, xs + nx);
  std::sort(ys, ys + ny);
  nx = size_t(std::unique(xs, xs + nx) - xs);
  ny = size_t(std::unique(ys, ys + ny) - ys);
  for (size_t j = 0; j + 1 < ny && ys[j] < height; ++j) {
    for (size_t i = 0; i + 1 < nx && xs[i] < width; ++i) {
      bool covered = false;
      for (const Texture::Write& w : texture.writes) {
        covered |= w.x0 <= xs[i] && xs[i + 1] <= w.x1 && w.y0 <= ys[j] && ys[j + 1] <= w.y1;
      }
      if (!covered) return false;
    }
  }
  // Nothing else wrote their extents since (guest writes; the chain mode test of kept resolve bytes).
  for (const Texture::Write& w : texture.writes) {
    if (!unchanged_(unchanged_context_, w.extent_start, w.extent_length, w.version)) return false;
  }
  return true;
}

void Textures::MakeHost(Texture& texture) {
  const Key& key = texture.key;
  gfx::Format resource, view;
  uint32_t bits;
  if (!OverResolveDestination(key) ||
      DecompressionNeeded(key.format, key.width(), key.height(), unaligned_block_, packed_422_) ||
      !HostWritable(key, &resource, &view, &bits)) {
    return;
  }
  gfx::TextureDesc desc = device_.TextureDescOf(texture.resource.get());
  desc.format = resource;
  desc.usage = gfx::kTextureShaderWrite;
  gfx::Ref<gfx::Resource> made = device_.CreateTexture(desc, gfx::ResourceState::kCopyDest);
  gfx::Ref<gfx::Resource> spare = made ? device_.CreateTexture(desc, gfx::ResourceState::kCopyDest) : nullptr;
  if (!spare) {
    noted_destinations_[key.base_page << 12].refused = true;
    return;
  }
  scratch_.push_back(std::move(texture.resource));  // released with this submission
  texture.resource = std::move(made);
  texture.loaded_stamp = 0;  // a new resource, nothing in it yet
  texture.spare = std::move(spare);
  texture.state = texture.spare_state = gfx::ResourceState::kCopyDest;
  for (const auto& [v, index] : texture.srvs) srv_retired_.push_back(index);
  texture.srvs.clear();
  // Same key, new views: bindings drop the view slots they cached, which are reused from the next
  // submission on.
  ++retire_generation_;
  texture_bytes_ -= texture.bytes;
  texture.bytes = 2 * device_.TextureBytes(desc);
  texture_bytes_ += texture.bytes;
  texture.host = true;
  texture.host_view = view;
  texture.host_bits = bits;
  host_textures_.push_back(&texture);
  ++stats_.host_textures;
}

void Textures::ForgetHost(const Texture* texture) {
  if (!texture || !texture->host) return;
  std::erase(host_textures_, texture);
}

bool Textures::GatherDense(const Key& key, gfx::CommandList* list, ViewAllocator allocate,
                           void* allocate_context, uint32_t dense_width, uint32_t dense_height,
                           uint32_t pitch, uint32_t slice_bytes, uint32_t row_first, uint32_t row_end) {
  row_end = std::min(row_end, dense_height);
  if (row_first >= row_end) return false;
  ScaledResolves::Extent* extent = ScaledSource(key, false);
  if (!extent) return false;
  // FM4_DEBUG_GPU_TAGS: the gather's GPU time on its own, apart from the 1x load after it.
  const gfx::GpuPassTagScope tag_scope(list, gfx::GpuTagsOn() ? gfx::GpuTag("dense gather") : list->pass_tag());
  const bool is_3d = key.dimension == xenos::DataDimension::k3D;
  const uint32_t slices = is_3d ? 1 : key.depth_or_array_size();
  const uint64_t bytes = uint64_t(slice_bytes) * slices;
  if (bytes > dense_bytes_ || !dense_) {
    // Grown to the next power of two; the old one lives until this submission is done.
    uint64_t size = std::max<uint64_t>(dense_bytes_, 1u << 20);
    while (size < bytes) size *= 2;
    gfx::Ref<gfx::Resource> made =
        device_.CreateBuffer({size, gfx::HeapType::kDefault, true, gfx::ResourceState::kUnorderedAccess});
    if (!made) return false;
    if (dense_) scratch_.push_back(std::move(dense_));
    dense_ = std::move(made);
    dense_bytes_ = size;
    dense_state_ = gfx::ResourceState::kUnorderedAccess;
  }
  const FormatInfo* info = FormatInfo::Get(key.format);
  const uint32_t bytes_per_block = info->bytes_per_block();
  const texture_util::TextureGuestLayout layout = texture_util::GetGuestTextureLayout(
      key.dimension, key.pitch, key.width(), key.height(), key.depth_or_array_size(), key.tiled, key.format,
      key.packed_mips, true, 0);
  const ResolutionScale& scale = scaled_resolves_->scale();
  const uint32_t area = scale.area();
  scaled_resolves_->Transition(list, *extent, gfx::ResourceState::kNonPixelShaderResource);
  gfx::Transition(list, dense_.get(), dense_state_, gfx::ResourceState::kUnorderedAccess);
  const DescriptorRange views = allocate(allocate_context, 2);
  gfx::ViewDesc raw;
  raw.format = gfx::Format::kR32Typeless;
  raw.dimension = gfx::ViewDimension::kBuffer;
  raw.raw = true;
  raw.elements = uint32_t((uint64_t(extent->end - extent->start) * area) / 4);
  device_.CreateShaderResourceView(extent->buffer.get(), &raw, views.cpu);
  raw.elements = uint32_t(dense_bytes_ / 4);
  device_.CreateUnorderedAccessView(dense_.get(), &raw, {views.cpu.ptr + view_descriptor_size_});
  const uint32_t b_log2 = uint32_t(std::countr_zero(bytes_per_block));
  const uint32_t constants[16] = {
      (scale.x.p & 0x1FF) | (((scale.x.q - 1) & 0x3F) << 9) | ((scale.y.p & 0x1FF) << 15) |
          (((scale.y.q - 1) & 0x3F) << 24),
      scale.layout_x() | (scale.layout_y() << 8),
      b_log2,
      (key.base_page << 12) - extent->start,
      0,
      0,
      dense_width | (dense_height << 16),
      0,
      0,
      0,
      (layout.base.row_pitch_bytes / bytes_per_block) / 32,
      pitch,
      layout.base.array_slice_stride_bytes,
      slice_bytes,
      row_first,
      row_end};
  list->SetComputeRootSignature(dense_root_signature_.get());
  list->SetPipelineState(dense_pipeline_.get());
  list->SetComputeRoot32BitConstants(0, 16, constants, 0);
  list->SetComputeRootDescriptorTable(1, views.gpu);
  const uint32_t per_log2 = 4 - b_log2;
  list->Dispatch((((dense_width + (1u << per_log2) - 1) >> per_log2) + 7) / 8, (row_end - row_first + 7) / 8,
                 slices);
  gfx::Transition(list, dense_.get(), dense_state_, gfx::ResourceState::kNonPixelShaderResource);
  return true;
}

ScaledResolves::Extent* Textures::ScaledSource(const Key& key, bool mips) {
  const FormatInfo* info = FormatInfo::Get(key.format);
  const uint32_t bytes = info->bytes_per_block();
  const texture_util::TextureGuestLayout layout = texture_util::GetGuestTextureLayout(
      key.dimension, key.pitch, key.width(), key.height(), key.depth_or_array_size(), key.tiled,
      key.format, key.packed_mips, key.base_page != 0, key.mip_max_level);
  const uint32_t start = (mips ? key.mip_page : key.base_page) << 12;
  const uint32_t length = mips ? layout.mips_total_extent_bytes : layout.base.level_data_extent_bytes;
  return scaled_resolves_->Find(start, start + length, uint32_t(std::countr_zero(bytes)));
}

void Textures::VerifyScaled(Texture& texture, gfx::CommandList* list,
                            gfx::Resource* shared_memory, ViewAllocator allocate,
                            void* allocate_context, bool host_written) {
  ++state_epoch_;
  const Key& key = texture.key;
  if (!texture.resource || key.dimension == xenos::DataDimension::k3D) return;
  const HostFormat& host = Host(key.format);
  const DXGI_FORMAT view = key.signed_separate ? host.signed_view : host.unsigned_view;
  if (view == kNone) return;
  // The same texture at 1x, from the shared memory - or (host_written) its own key loaded again.
  Texture twin;
  twin.key = key;
  gfx::TextureDesc desc = device_.TextureDescOf(texture.resource.get());
  desc.usage = 0;
  if (!host_written) {
    twin.key.scaled = 0;
    desc.width = key.width();
    desc.height = key.height();
  }
  twin.resource = device_.CreateTexture(desc, gfx::ResourceState::kCopyDest);
  if (!twin.resource) return;
  const size_t loaded_before = loaded_.size();
  const bool loaded = Load(twin, list, shared_memory, allocate, allocate_context);
  loaded_.resize(loaded_before);  // the twin is not a cached texture
  scratch_.push_back(twin.resource);  // released with this submission
  if (!loaded) return;
  const gfx::ResourceState readable = gfx::ResourceState::kAllShaderResource;
  const gfx::Barrier barriers[2] = {
      gfx::Barrier::Transition(twin.resource.get(), twin.state, readable),
      gfx::Barrier::Transition(texture.resource.get(), texture.state, readable)};
  list->ResourceBarrier(texture.state == readable ? 1 : 2, barriers);
  texture.state = readable;

  const DescriptorRange views = allocate(allocate_context, 3);
  gfx::ViewDesc srv;
  srv.format = ToGfx(view);
  srv.dimension = gfx::ViewDimension::kTexture2DArray;
  srv.mip_levels = key.mip_max_level + 1;
  srv.slices = key.depth_or_array_size();
  device_.CreateShaderResourceView(texture.resource.get(), &srv, views.cpu);
  device_.CreateShaderResourceView(twin.resource.get(), &srv, {views.cpu.ptr + view_descriptor_size_});
  gfx::ViewDesc uav;
  uav.format = gfx::Format::kR32Typeless;
  uav.dimension = gfx::ViewDimension::kBuffer;
  uav.elements = 64;
  uav.raw = true;
  device_.CreateUnorderedAccessView(verify_result_.get(), &uav,
                                    {views.cpu.ptr + 2 * view_descriptor_size_});
  list->SetComputeRootSignature(verify_root_signature_.get());
  list->SetPipelineState(verify_pipeline_.get());
  list->SetComputeRootDescriptorTable(1, views.gpu);
  const ResolutionScale scale = host_written || !scaled_resolves_ ? ResolutionScale{} : scaled_resolves_->scale();
  if (!scale.whole()) {
    // A rational scale's dense texture (its base level only): each texel against the 1x texel of
    // its guest texel (scaled_verify.hlsl FRACTIONAL).
    const gfx::TextureDesc dense_desc = device_.TextureDescOf(texture.resource.get());
    list->SetPipelineState(verify_fraction_pipeline_.get());
    const uint32_t constants[4] = {(scale.x.p & 0x1FF) | (((scale.x.q - 1) & 0x3F) << 9) |
                                       ((scale.y.p & 0x1FF) << 15) | (((scale.y.q - 1) & 0x3F) << 24),
                                   0, uint32_t(dense_desc.width), uint32_t(dense_desc.height)};
    list->SetComputeRoot32BitConstants(0, 4, constants, 0);
    list->Dispatch((constants[2] + 7) / 8, (constants[3] + 7) / 8, key.depth_or_array_size());
    const gfx::Barrier uav_barrier = gfx::Barrier::Uav(verify_result_.get());
    list->ResourceBarrier(1, &uav_barrier);
    ++verified_textures_;
    return;
  }
  const uint32_t width = host_written ? desc.width : key.width();
  const uint32_t height = host_written ? desc.height : key.height();
  const uint32_t level_first = key.base_page ? 0 : 1;
  const uint32_t level_last = key.mip_page ? key.mip_max_level : 0;
  for (uint32_t level = level_first; level <= level_last; ++level) {
    // The verify shader compares N x N texels per guest texel: whole scales (B4 for dense).
    const uint32_t constants[4] = {scale.x.WholeOnly() | (scale.y.WholeOnly() << 8), level,
                                   std::max(width >> level, 1u), std::max(height >> level, 1u)};
    list->SetComputeRoot32BitConstants(0, 4, constants, 0);
    list->Dispatch((constants[2] + 7) / 8, (constants[3] + 7) / 8, key.depth_or_array_size());
  }
  const gfx::Barrier uav_barrier = gfx::Barrier::Uav(verify_result_.get());
  list->ResourceBarrier(1, &uav_barrier);
  ++verified_textures_;
}

bool Textures::ScaledEligible(const Key& key) {
  if (!key.tiled || !key.base_page) return false;
  // A cube's faces must stay square, which unequal scales would not leave them: from its 1x copy.
  const ResolutionScale& scale = scaled_resolves_->scale();
  if (key.dimension == xenos::DataDimension::kCube && scale.x != scale.y) return false;
  // Resolves write uncompressed texels of 1-16 bytes.
  const FormatInfo* info = FormatInfo::Get(key.format);
  const uint32_t bytes = info->bytes_per_block();
  if (info->block_width != 1 || info->block_height != 1 || !bytes || bytes > 16 ||
      (bytes & (bytes - 1))) {
    return false;
  }
  const HostFormat& host = Host(key.format);
  if (host.load == kNoLoad || !load_pipelines_scaled_[host.load]) return false;
  if (SignedSeparate(key.format) &&
      (host.load_signed == kNoLoad || !load_pipelines_scaled_[host.load_signed])) {
    return false;
  }
  if (!ScaledSource(key, false)) return false;
  if (fractional_) {
    // A rational scale's dense texture is the base level's (floor(w s / 2^l) is not floor(w / 2^l) s),
    // gathered from a tiled 2D layout (stacked slices and cube faces too).
    if (key.mip_max_level && key.mip_page) {
      ++stats_.dense_refused_mips;
      return false;
    }
    if (key.dimension == xenos::DataDimension::k3D) {
      ++stats_.dense_refused_3d;
      return false;
    }
    // A base small enough to lie in a packed mip tail is laid out otherwise: from the 1x copy.
    if (key.packed_mips &&
        texture_util::GetGuestTextureLayout(key.dimension, key.pitch, key.width(), key.height(),
                                            key.depth_or_array_size(), key.tiled, key.format,
                                            key.packed_mips, true, 0)
                .packed_level == 0) {
      ++stats_.dense_refused_3d;
      return false;
    }
    return true;
  }
  return !(key.mip_max_level && key.mip_page) || ScaledSource(key, true);
}

// D3D12TextureCache::LoadTextureDataFromResidentMemoryImpl, base and mips; from the shared memory,
// or at the resolution scale from scaled resolve output (key.scaled).
bool Textures::Load(Texture& texture, gfx::CommandList* list, gfx::Resource* shared_memory,
                    ViewAllocator allocate, void* allocate_context, uint32_t band_first, uint32_t band_count) {
  ++state_epoch_;
  const Key& key = texture.key;
  const HostFormat& host = Host(key.format);
  const uint32_t width = key.width(), full_height = key.height();
  // A band of the base level (PartialReload: a tiled 2D texture of one level, 32-row bands): its rows
  // in the host texture start at band_y; the guest's at a whole macro tile row from the base.
  const bool band = band_count != 0;
  const uint32_t band_y = band ? band_first * 32 : 0;
  const uint32_t height = band ? std::min(full_height - band_y, band_count * 32) : full_height;
  const bool decompress = DecompressionNeeded(key.format, width, height, unaligned_block_, packed_422_);
  const LoadShader load = key.signed_separate ? host.load_signed
                    : decompress        ? host.load_decompress
                                        : host.load;
  if (load == kNoLoad) return false;
  const bool scaled = key.scaled != 0;
  // A rational scale: the base level gathered dense, then loaded by the 1x
  // shader as an untiled texture of the dense size (GatherDense).
  const bool dense = scaled && fractional_;
  gfx::Pipeline* pipeline =
      scaled && !dense ? load_pipelines_scaled_[load].get() : load_pipelines_[load].get();
  if (!pipeline) return false;
  if (dense && (key.mip_page || !key.base_page)) return false;
  // The SDK's scaled loaders write N x N texels per guest texel (whole scales).
  const uint32_t sx = scaled && !dense ? scaled_resolves_->scale().x.WholeOnly() : 1;
  const uint32_t sy = scaled && !dense ? scaled_resolves_->scale().y.WholeOnly() : 1;
  const uint32_t dense_width = dense ? scaled_resolves_->scale().x.Host(width) : 0;
  const uint32_t dense_height = dense ? scaled_resolves_->scale().y.Host(full_height) : 0;
  // A band at a rational scale: the dense texture's host rows of its guest rows (the bands'
  // host rows partition the texture's: Host() is the gather's HostEdge).
  const uint32_t dense_row0 = dense && band ? scaled_resolves_->scale().y.Host(band_y) : 0;
  const uint32_t dense_rows =
      !dense ? 0 : band ? scaled_resolves_->scale().y.Host(band_y + height) - dense_row0 : dense_height;
  if (trace_) {
    std::printf("  texture load %08X v%llu fmt %u %ux%ux%u mips %u%s%s\n", uint32_t(key.base_page) << 12,
                (unsigned long long)key.base_version, uint32_t(key.format), width, height,
                key.depth_or_array_size(), uint32_t(key.mip_max_level), scaled ? " scaled" : "",
                key.tiled ? " tiled" : "");
  }
  const LoadInfo& info = kLoadInfo[load];
  // FM4_DEBUG_GPU_TAGS (test aid): this load's GPU time under its format and size.
  uint16_t tag = 0;
  if (gfx::GpuTagsOn()) {
    char label[64];
    std::snprintf(label, sizeof(label), "texture fmt %u %ux%u%s%s", uint32_t(key.format), width, height,
                  key.mip_max_level && key.mip_page ? " mips" : "", texture.host ? " host" : "");
    tag = gfx::GpuTag(label);
  }
  const gfx::GpuPassTagScope tag_scope(list, tag);

  const texture_util::TextureGuestLayout layout = texture_util::GetGuestTextureLayout(
      key.dimension, key.pitch, width, full_height, key.depth_or_array_size(), key.tiled, key.format,
      key.packed_mips, key.base_page != 0, key.mip_max_level);
  if (band && (!key.tiled || key.mip_max_level || key.packed_mips || layout.packed_level == 0 ||
               band_y >= full_height)) {
    return false;
  }
  const bool is_3d = key.dimension == xenos::DataDimension::k3D;
  const uint32_t depth = is_3d ? key.depth_or_array_size() : 1;
  const uint32_t array_size = is_3d ? 1 : key.depth_or_array_size();
  const FormatInfo* format_info = FormatInfo::Get(key.format);
  const uint32_t block_width = format_info->block_width, block_height = format_info->block_height;
  const uint32_t bytes_per_block = format_info->bytes_per_block();
  const uint32_t level_first = key.base_page ? 0 : 1;
  const uint32_t level_last = key.mip_page ? key.mip_max_level : 0;
  if (level_first > level_last) return false;
  const uint32_t level_packed = layout.packed_level;
  const uint32_t loop_first = level_packed == 0 ? uint32_t(level_first != 0)
                                                : std::min(level_first, level_packed);
  const uint32_t loop_last = level_packed == 0 ? uint32_t(level_last != 0)
                                               : std::min(level_last, level_packed);

  // Host layout in the scratch buffer (rows padded to the blocks a thread writes).
  const bool host_block_compressed = host.block_compressed && !decompress;
  const uint32_t host_block_width = host_block_compressed ? block_width : 1;
  const uint32_t host_block_height = host_block_compressed ? block_height : 1;
  uint32_t host_x_blocks_per_thread = 1u << info.guest_x_blocks_per_thread_log2;
  if (!host_block_compressed) host_x_blocks_per_thread *= block_width;
  const DXGI_FORMAT copy_format = decompress ? host.uncompressed : host.resource;
  gfx::SubresourceFootprint base_layout = {};
  gfx::SubresourceFootprint mip_layouts[xenos::kTextureMaxMips] = {};
  uint64_t base_slice_size = 0, mip_slice_sizes[xenos::kTextureMaxMips] = {};
  uint64_t buffer_size = 0;
  auto round_up = [](uint32_t v, uint32_t m) { return (v + m - 1) / m * m; };
  for (uint32_t loop = loop_first; loop <= loop_last; ++loop) {
    const bool is_base = loop == 0;
    const uint32_t level = level_packed == 0 ? 0 : loop;
    gfx::SubresourceFootprint& l = is_base ? base_layout : mip_layouts[level];
    l.offset = buffer_size;
    l.footprint.format = ToGfx(copy_format);
    if (level == level_packed) {
      const auto& packed = is_base ? layout.base : layout.mips[level];
      l.footprint.width = packed.x_extent_blocks * block_width;
      l.footprint.height = packed.y_extent_blocks * block_height;
      l.footprint.depth = packed.z_extent;
    } else {
      l.footprint.width = std::max(width >> level, 1u);
      l.footprint.height = std::max(height >> level, 1u);
      l.footprint.depth = std::max(depth >> level, 1u);
    }
    l.footprint.width = round_up(l.footprint.width * sx, host_block_width);
    l.footprint.height = round_up(l.footprint.height * sy, host_block_height);
    if (dense) {
      l.footprint.width = dense_width;
      l.footprint.height = dense_rows;
    }
    l.footprint.row_pitch = round_up(round_up(l.footprint.width / host_block_width,
                                              host_x_blocks_per_thread) *
                                         info.bytes_per_host_block,
                                     gfx::kTextureDataPitch);
    const uint64_t slice_size =
        (uint64_t(l.footprint.row_pitch) * (l.footprint.height / host_block_height) *
             l.footprint.depth +
         gfx::kTextureDataPlacement - 1) /
        gfx::kTextureDataPlacement * gfx::kTextureDataPlacement;
    (is_base ? base_slice_size : mip_slice_sizes[level]) = slice_size;
    buffer_size += slice_size * array_size;
  }

  // Scratch space: the persistent arena (reset after each flush), or a buffer of its own when
  // the arena is full.
  gfx::Resource* scratch = nullptr;
  uint64_t scratch_offset = 0;
  const uint64_t aligned_size = (buffer_size + gfx::kTextureDataPlacement - 1) /
                                gfx::kTextureDataPlacement * gfx::kTextureDataPlacement;
  scratch_needed_ += aligned_size;
  if (scratch_arena_used_ + buffer_size <= scratch_arena_size_) {
    scratch = scratch_arena_.get();
    scratch_offset = scratch_arena_used_;
    scratch_arena_used_ += aligned_size;
    gfx::Transition(list, scratch, scratch_arena_state_, gfx::ResourceState::kUnorderedAccess);
  } else {
    const auto create_start = std::chrono::steady_clock::now();
    gfx::Ref<gfx::Resource> own = device_.CreateBuffer(
        {buffer_size, gfx::HeapType::kDefault, true, gfx::ResourceState::kUnorderedAccess});
    if (!own) return false;
    stats_.scratch_buffer_ns += (std::chrono::steady_clock::now() - create_start).count();
    ++stats_.scratch_buffers;
    stats_.scratch_buffer_bytes += buffer_size;
    scratch = own.get();
    scratch_.push_back(std::move(own));
  }

  // Descriptors: destination UAV, then the source as a typed SRV of its elements - the shared
  // memory, or (scaled) the extents holding the base and the mips, each view starting at the
  // scaled address of its range (so guest_offset starts at 0).
  const DescriptorRange views = allocate(allocate_context, scaled ? 3 : 2);
  gfx::ViewDesc uav;
  uav.format = ToGfx(UintPow2Format(info.dest_bpe_log2));
  uav.dimension = gfx::ViewDimension::kBuffer;
  uav.first_element = scratch_offset >> info.dest_bpe_log2;
  uav.elements = uint32_t(buffer_size >> info.dest_bpe_log2);
  device_.CreateUnorderedAccessView(scratch, &uav, views.cpu);
  gfx::ViewDesc srv;
  srv.format = ToGfx(UintPow2Format(info.source_bpe_log2));
  srv.dimension = gfx::ViewDimension::kBuffer;
  gfx::GpuDescriptor source_base = {views.gpu.ptr + view_descriptor_size_};
  gfx::GpuDescriptor source_mips = source_base;
  // The dense gather's rows and slices (untiled; the pitch a multiple of 32 texels and 256 bytes).
  const uint32_t dense_pitch = dense ? round_up(round_up(dense_width, 32) * bytes_per_block, 256) : 0;
  const uint32_t dense_slice = dense ? round_up(dense_pitch * dense_height, 4096) : 0;
  if (dense) {
    if (!GatherDense(key, list, allocate, allocate_context, dense_width, dense_height, dense_pitch,
                     dense_slice, dense_row0, dense_row0 + dense_rows)) {
      return false;
    }
    srv.elements = uint32_t((uint64_t(dense_slice) * array_size) >> info.source_bpe_log2);
    device_.CreateShaderResourceView(dense_.get(), &srv, {views.cpu.ptr + view_descriptor_size_});
    ++stats_.scaled_loads;
    ++stats_.dense_loads_by_format[uint32_t(key.format) & 63];
  } else if (!scaled) {
    srv.elements = (512u << 20) >> info.source_bpe_log2;
    device_.CreateShaderResourceView(shared_memory, &srv, {views.cpu.ptr + view_descriptor_size_});
  } else {
    const uint32_t area = sx * sy;
    for (uint32_t mips = 0; mips < 2; ++mips) {
      if (mips ? !(level_last >= 1 && key.mip_page) : level_first != 0) continue;
      ScaledResolves::Extent* extent = ScaledSource(key, mips != 0);
      if (!extent) return false;
      scaled_resolves_->Transition(list, *extent, gfx::ResourceState::kNonPixelShaderResource);
      const uint32_t start = (mips ? key.mip_page : key.base_page) << 12;
      srv.first_element = (uint64_t(start - extent->start) * area) >> info.source_bpe_log2;
      srv.elements = uint32_t(((uint64_t(extent->end - extent->start) * area) >> info.source_bpe_log2) -
                              srv.first_element);
      device_.CreateShaderResourceView(extent->buffer.get(), &srv,
                                       {views.cpu.ptr + (1 + mips) * view_descriptor_size_});
    }
    source_mips = {views.gpu.ptr + 2 * view_descriptor_size_};
    ++stats_.scaled_loads;
  }
  list->SetComputeRootSignature(load_root_signature_.get());
  list->SetPipelineState(pipeline);
  list->SetComputeRootDescriptorTable(2, views.gpu);

  LoadConstants constants = {};
  constants.is_tiled_3d_endian_scale = uint32_t(key.tiled && !dense) | (uint32_t(is_3d) << 1) |
                                       (uint32_t(key.endianness) << 2) | (sx << 4) | (sy << 7);
  const uint32_t x_blocks_per_group_log2 =
      kLoadGuestXThreadsPerGroupLog2 + info.guest_x_blocks_per_thread_log2;
  for (uint32_t loop = loop_first; loop <= loop_last; ++loop) {
    const bool is_base = loop == 0;
    const uint32_t level = level_packed == 0 ? 0 : loop;
    list->SetComputeRootDescriptorTable(1, is_base ? source_base : source_mips);
    constants.guest_offset = scaled ? 0 : (is_base ? key.base_page : key.mip_page) << 12;
    if (!is_base) constants.guest_offset += layout.mip_offsets_bytes[level] * (sx * sy);
    const auto& guest_level = is_base ? layout.base : layout.mips[level];
    // A band: a tiled 32bpb texel's address 32 rows further down is 32 rows' bytes further on (whole
    // 4 KB macro tiles; Xenia's XeTextureTiledOffset2D), so the band loads as a texture of its own.
    // At a whole scale its scaled bytes start as many scaled bytes further on.
    if (is_base && band) constants.guest_offset += band_y * guest_level.row_pitch_bytes * (sx * sy);
    uint32_t guest_pitch = guest_level.row_pitch_bytes;
    if (key.tiled) guest_pitch /= bytes_per_block;  // tiled: pitch in blocks
    constants.guest_pitch_aligned = guest_pitch;
    constants.guest_z_stride_block_rows_aligned = guest_level.z_slice_stride_block_rows;
    uint32_t level_width, level_height, level_depth;
    if (level == level_packed) {
      level_width = guest_level.x_extent_blocks * block_width;
      level_height = guest_level.y_extent_blocks * block_height;
      level_depth = guest_level.z_extent;
    } else {
      level_width = std::max(width >> level, 1u);
      level_height = std::max(height >> level, 1u);
      level_depth = std::max(depth >> level, 1u);
    }
    constants.size_blocks[0] = (level_width + block_width - 1) / block_width * sx;
    constants.size_blocks[1] = (level_height + block_height - 1) / block_height * sy;
    constants.size_blocks[2] = level_depth;
    constants.height_texels = level_height;
    if (dense) {
      // The gathered texels: untiled rows of the dense size from the buffer's start (a band: its rows).
      constants.guest_offset = dense_row0 * dense_pitch;
      constants.guest_pitch_aligned = dense_pitch;
      constants.guest_z_stride_block_rows_aligned = dense_height;
      constants.size_blocks[0] = dense_width;
      constants.size_blocks[1] = dense_rows;
      constants.height_texels = dense_rows;
    }
    const uint32_t groups_x =
        (constants.size_blocks[0] + (1u << x_blocks_per_group_log2) - 1) >> x_blocks_per_group_log2;
    const uint32_t groups_y = (constants.size_blocks[1] + (1u << kLoadGuestYBlocksPerGroupLog2) - 1) >>
                              kLoadGuestYBlocksPerGroupLog2;
    const gfx::SubresourceFootprint& l = is_base ? base_layout : mip_layouts[level];
    const uint32_t slice_size = uint32_t(is_base ? base_slice_size : mip_slice_sizes[level]);
    constants.host_offset = uint32_t(l.offset);
    constants.host_pitch = l.footprint.row_pitch;
    for (uint32_t slice = 0; slice < array_size; ++slice) {
      list->SetComputeRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
      list->Dispatch(groups_x, groups_y, constants.size_blocks[2]);
      constants.guest_offset += dense ? dense_slice : guest_level.array_slice_stride_bytes * (sx * sy);
      constants.host_offset += slice_size;
    }
  }

  // Scratch buffer -> texture subresources (packed mips as boxes out of the packed tail). A
  // reloaded texture goes back to COPY_DEST first (after the draws that read its old contents).
  gfx::Barrier barriers[2];
  uint32_t barrier_count = 0;
  using gfx::ResourceState;
  if (scratch == scratch_arena_.get()) {
    if (scratch_arena_state_ != ResourceState::kCopySource) {
      barriers[barrier_count++] =
          gfx::Barrier::Transition(scratch, scratch_arena_state_, ResourceState::kCopySource);
      scratch_arena_state_ = ResourceState::kCopySource;
    }
  } else {
    barriers[barrier_count++] =
        gfx::Barrier::Transition(scratch, ResourceState::kUnorderedAccess, ResourceState::kCopySource);
  }
  if (texture.state != ResourceState::kCopyDest) {
    barriers[barrier_count++] =
        gfx::Barrier::Transition(texture.resource.get(), texture.state, ResourceState::kCopyDest);
    texture.state = ResourceState::kCopyDest;
  }
  if (barrier_count) list->ResourceBarrier(barrier_count, barriers);
  texture.writes.clear();  // its contents are the shared memory's now
  base_layout.offset += scratch_offset;
  for (auto& l : mip_layouts) l.offset += scratch_offset;
  const uint32_t level_count = key.mip_max_level + 1;
  gfx::TextureCopyLocation source, dest;
  source.resource = scratch;
  source.type = gfx::TextureCopyLocation::Type::kPlacedFootprint;
  dest.resource = texture.resource.get();
  dest.type = gfx::TextureCopyLocation::Type::kSubresource;
  for (uint32_t level = level_first; level <= level_last; ++level) {
    const uint32_t guest_level = std::min(level, level_packed);
    const gfx::SubresourceFootprint& placed = level ? mip_layouts[guest_level] : base_layout;
    source.offset = placed.offset;
    source.footprint = placed.footprint;
    dest.subresource = level;
    const uint64_t slice_size = level ? mip_slice_sizes[guest_level] : base_slice_size;
    gfx::Box box;
    const gfx::Box* box_ptr = nullptr;
    if (level >= level_packed) {
      uint32_t x_blocks, y_blocks, z;
      texture_util::GetPackedMipOffset(width, height, depth, key.format, level, x_blocks, y_blocks,
                                       z);
      box.left = x_blocks * block_width * sx;
      box.top = y_blocks * block_height * sy;
      box.front = z;
      box.right = box.left + round_up(std::max((width * sx) >> level, 1u), host_block_width);
      box.bottom = box.top + round_up(std::max((height * sy) >> level, 1u), host_block_height);
      box.back = box.front + std::max(depth >> level, 1u);
      box_ptr = &box;
    }
    // A band's first host row (at a scale its scaled rows').
    const uint32_t host_y = dense ? dense_row0 : band_y * sy;
    for (uint32_t slice = 0; slice < array_size; ++slice) {
      list->CopyTextureRegion(dest, 0, host_y, 0, source, box_ptr);
      dest.subresource += level_count;
      source.offset += slice_size;
    }
  }
  loaded_.push_back(&texture);
  ++stats_.loads;
  // What it holds now is what the shared memory holds (in GPU order) after every write noted so far:
  // a band's rows are, and the rest were already (PartialReload).
  texture.loaded_stamp = shared_stamp_ ? shared_stamp_(shared_context_) : 0;
  if (scaled && !band) texture.loaded_prunes = scaled_resolves_->prunes();
  return true;
}

bool Textures::PartialReload(Texture& texture, gfx::CommandList* list, gfx::Resource* shared_memory,
                             ViewAllocator allocate, void* allocate_context) {
  if (!shared_written_ || !shared_stamp_ || !partial_reloads_allowed_ || !texture.loaded_stamp ||
      !texture.resource) {
    return false;
  }
  const Key& key = texture.key;
  // Scaled ones too: their bands from the scaled resolve output, dense at a rational scale.
  if (key.scaled && (!partial_reloads_scaled_ || texture.loaded_prunes != scaled_resolves_->prunes())) return false;
  if (!key.valid || !key.tiled || !key.base_page || key.packed_mips || key.signed_separate ||
      key.mip_max_level || key.dimension != xenos::DataDimension::k2DOrStacked || key.depth_or_array_size() != 1) {
    return false;
  }
  const FormatInfo* info = FormatInfo::Get(key.format);
  if (info->block_width != 1 || info->block_height != 1 || info->bytes_per_block() != 4 ||
      DecompressionNeeded(key.format, key.width(), key.height(), unaligned_block_, packed_422_)) {
    return false;
  }
  const texture_util::TextureGuestLayout layout = texture_util::GetGuestTextureLayout(
      key.dimension, key.pitch, key.width(), key.height(), 1, true, key.format, false, true, 0);
  if (layout.packed_level == 0) return false;
  const uint32_t band_bytes = 32 * layout.base.row_pitch_bytes;
  const uint32_t bands = (key.height() + 31) / 32;
  if (!band_bytes || bands < 2) return false;
  // The bands whose pages the executor wrote since the resource was last made to match a load.
  const uint32_t base = uint32_t(key.base_page) << 12;
  std::vector<uint8_t> dirty(bands);
  uint32_t dirty_count = 0;
  for (uint32_t b = 0; b < bands; ++b) {
    dirty[b] = shared_written_(shared_context_, base + b * band_bytes, band_bytes, texture.loaded_stamp);
    dirty_count += dirty[b];
  }
  if (dirty_count == bands) return false;  // loaded whole, as before
  ++stats_.partial_reloads;
  stats_.partial_bands += dirty_count;
  stats_.partial_bands_of += bands;
  if (!dirty_count) {
    // Nothing it was loaded from changed: it holds what a load would give.
    ++stats_.unchanged_reloads;
    texture.loaded_stamp = shared_stamp_(shared_context_);
    return true;
  }
  for (uint32_t b = 0; b < bands;) {
    if (!dirty[b]) {
      ++b;
      continue;
    }
    uint32_t run = 1;
    while (b + run < bands && dirty[b + run]) ++run;
    if (!Load(texture, list, shared_memory, allocate, allocate_context, b, run)) {
      texture.loaded_stamp = 0;
      return false;  // the caller loads it whole
    }
    b += run;
  }
  return true;
}

void Textures::FinishLoads(gfx::CommandList* list) {
  std::vector<gfx::Barrier> barriers;
  for (Texture* texture : loaded_) {
    const gfx::ResourceState after = gfx::ResourceState::kAllShaderResource;
    if (texture->state == after) continue;
    barriers.push_back(gfx::Barrier::Transition(texture->resource.get(), texture->state, after));
    texture->state = after;
  }
  loaded_.clear();
  if (!barriers.empty()) list->ResourceBarrier(uint32_t(barriers.size()), barriers.data());
}

bool Textures::OverBudget(uint64_t num, uint64_t den) const {
  const uint64_t srvs_in_use = srv_cache_used_ - srv_free_.size();
  return uint64_t(textures_.size()) * den > uint64_t(texture_budget_) * num ||
         texture_bytes_ * den > kTextureBytesBudget * num ||
         srvs_in_use * den * 4 > uint64_t(kSrvCacheSize) * 3 * num;
}

void Textures::ForgetBindings(const std::vector<const Texture*>& gone) {
  auto forget = [&gone](Binding& binding) {
    for (const Texture* texture : gone) {
      if (binding.texture == texture || binding.texture_signed == texture) {
        binding = {};  // retire_generation UINT64_MAX: made again at its next use
        return;
      }
    }
  };
  for (Binding& binding : bindings_) forget(binding);
  for (Binding& binding : recent_bindings_) forget(binding);
}

void Textures::EvictSome() {
  if (!evicting_) {
    if (use_seconds_ == evict_checked_seconds_) return;
    evict_checked_seconds_ = use_seconds_;
    if (use_seconds_ < evict_seconds_ || !OverBudget(1, 1)) return;
    evicting_ = true;
    evict_phase_start_ = use_seconds_;
    evict_phase_count_ = 0;
    if (evict_phases_logged_ < 20) {
      REXLOG_INFO("[textures] over the cache's limit ({} textures, {} MB, {} views): retiring the "
                  "longest unused, {} a submission",
                  textures_.size(), texture_bytes_ >> 20, srv_cache_used_ - srv_free_.size(),
                  kEvictPerSubmission);
    }
  }
  const uint32_t oldest_kept = use_seconds_ - evict_seconds_;
  if (evict_candidates_.empty() && evict_scanned_seconds_ != use_seconds_) {
    // At most one scan a second: when nothing is old enough, the next second may have some.
    evict_scanned_seconds_ = use_seconds_;
    for (const auto& [key, texture] : textures_) {
      if (texture->last_used < oldest_kept) evict_candidates_.emplace_back(texture->last_used, key);
    }
    auto older = [](const std::pair<uint32_t, Key>& a, const std::pair<uint32_t, Key>& b) {
      return a.first < b.first;
    };
    if (evict_candidates_.size() > kEvictCandidates) {
      std::nth_element(evict_candidates_.begin(), evict_candidates_.begin() + kEvictCandidates,
                       evict_candidates_.end(), older);
      evict_candidates_.resize(kEvictCandidates);
    }
    // The longest unused at the back.
    std::sort(evict_candidates_.begin(), evict_candidates_.end(),
              [&older](const auto& a, const auto& b) { return older(b, a); });
  }
  std::vector<const Texture*> gone;
  while (gone.size() < kEvictPerSubmission && !evict_candidates_.empty()) {
    const Key key = evict_candidates_.back().second;
    evict_candidates_.pop_back();
    auto it = textures_.find(key);
    // Gone since (retired), or bound again.
    if (it == textures_.end() || it->second->last_used >= oldest_kept) continue;
    Texture& texture = *it->second;
    Key unversioned = texture.key;
    unversioned.base_version = unversioned.mips_version = 0;
    if (auto current = current_.find(unversioned);
        current != current_.end() && current->second == &texture) {
      current_.erase(current);
    }
    texture_bytes_ -= texture.bytes;
    if (FM4_TEST_ENV("FM4_DEBUG_EVICTION") && debug_evictions_logged_ < 60 &&
        (texture.reloads || debug_evictions_logged_ < 12)) {
      ++debug_evictions_logged_;
      REXLOG_INFO("[textures] DEBUG evict: base {:08X} fmt {} {}x{} mips 0-{}, reloaded {} times, "
                  "unused {} s, resource {}",
                  uint32_t(texture.key.base_page) << 12, uint32_t(texture.key.format),
                  texture.key.width(), texture.key.height(), uint32_t(texture.key.mip_max_level),
                  texture.reloads, use_seconds_ - texture.last_used, texture.resource ? "yes" : "no");
    }
    if (FM4_TEST_ENV("FM4_DEBUG_EVICTION")) debug_evicted_.insert(unversioned);
    ForgetHost(&texture);
    gone.push_back(&texture);
    retired_.push_back(std::move(it->second));  // released by TakeReleases, below
    textures_.erase(it);
  }
  if (!gone.empty()) {
    ForgetBindings(gone);
    stats_.retired += uint32_t(gone.size());
    stats_.evicted += uint32_t(gone.size());
    evict_phase_count_ += uint32_t(gone.size());
  }
  if (!OverBudget(15, 16)) {
    evicting_ = false;
    evict_candidates_.clear();
    if (evict_phases_logged_ < 20) {
      ++evict_phases_logged_;
      REXLOG_INFO("[textures] back under the cache's limit: {} retired in {} s ({} textures, {} MB "
                  "held)",
                  evict_phase_count_, use_seconds_ - evict_phase_start_, textures_.size(),
                  texture_bytes_ >> 20);
    }
  }
}

bool Textures::CreateScratchArena(uint64_t size) {
  gfx::Ref<gfx::Resource> arena = device_.CreateBuffer(
      {size, gfx::HeapType::kDefault, true, gfx::ResourceState::kUnorderedAccess});
  if (!arena) return false;
  scratch_arena_ = std::move(arena);
  scratch_arena_size_ = size;
  scratch_arena_state_ = gfx::ResourceState::kUnorderedAccess;
  return true;
}

std::vector<gfx::Ref<gfx::Resource>> Textures::TakeReleases() {
  use_seconds_ = uint32_t(std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now() - created_)
                              .count());
  EvictSome();
  std::vector<gfx::Ref<gfx::Resource>> releases = std::move(scratch_);
  scratch_.clear();
  scratch_arena_used_ = 0;
  // Loads that did not fit: a bigger arena from the next submission on (the old one is released
  // with this one, after the GPU is done with it).
  // Back down once a while has passed needing far less (another screen's loads grew it).
  scratch_peak_ = std::max(scratch_peak_, scratch_needed_);
  if (use_seconds_ >= scratch_window_start_ + 20) {
    const uint64_t step = 32ull << 20;
    const uint64_t fits =
        std::max(kScratchArenaSize, (scratch_peak_ + scratch_peak_ / 4 + step - 1) / step * step);
    if (scratch_arena_size_ > 2 * fits) {
      gfx::Ref<gfx::Resource> old = scratch_arena_;
      if (CreateScratchArena(fits)) {
        releases.push_back(std::move(old));
        REXLOG_INFO("[textures] load scratch space back to {} MB", fits >> 20);
      } else {
        scratch_arena_ = std::move(old);
      }
    }
    scratch_window_start_ = use_seconds_;
    scratch_peak_ = 0;
  }
  if (scratch_growth_ && scratch_needed_ > scratch_arena_size_ &&
      scratch_arena_size_ < kScratchArenaMax) {
    const uint64_t step = 32ull << 20;
    const uint64_t size =
        std::min(kScratchArenaMax, (scratch_needed_ + scratch_needed_ / 4 + step - 1) / step * step);
    gfx::Ref<gfx::Resource> old = scratch_arena_;
    const gfx::ResourceState old_state = scratch_arena_state_;
    if (CreateScratchArena(size)) {
      releases.push_back(std::move(old));
      REXLOG_INFO("[textures] load scratch space {} MB (a submission's loads needed {} MB)",
                  size >> 20, scratch_needed_ >> 20);
    } else {
      scratch_arena_ = std::move(old);
      scratch_arena_state_ = old_state;
    }
  }
  scratch_needed_ = 0;
  srv_free_.insert(srv_free_.end(), srv_retired_.begin(), srv_retired_.end());
  srv_retired_.clear();
  for (const auto& texture : retired_) {
    if (texture->spare) releases.push_back(std::move(texture->spare));
    // The SRVs are copies in the non-shader-visible cache: reusable at once.
    for (const auto& [view, index] : texture->srvs) srv_free_.push_back(index);
    if (texture->resource) releases.push_back(std::move(texture->resource));
  }
  retired_.clear();
  return releases;
}

bool Textures::BoundTexture(uint32_t slot, BoundTextureInfo* out) const {
  const Binding& binding = bindings_[slot & 31];
  if (!binding.key.valid || !binding.texture || !binding.texture->resource) return false;
  const Key& key = binding.texture->key;
  const HostFormat& host = Host(key.format);
  if (DecompressionNeeded(key.format, key.width(), key.height(), unaligned_block_, packed_422_) || host.unsigned_view == kNone) {
    return false;
  }
  out->resource = binding.texture->resource.get();
  out->format = ToGfx(host.unsigned_view);
  out->mapping = binding.host_swizzle | gfx::kMappingAlwaysSet;
  out->width = key.width();
  out->height = key.height();
  out->guest_format = key.format;
  return true;
}

// D3D12TextureCache::FindOrCreateTextureDescriptor (bindful), without 3D-as-2D views.
uint32_t Textures::GetSrv(Texture& texture, bool is_signed, uint32_t host_swizzle) {
  const uint64_t srv_key = uint64_t(is_signed) << 32 | host_swizzle;
  if (auto it = texture.srvs.find(srv_key); it != texture.srvs.end()) return it->second;
  const Key& key = texture.key;
  if (SignedSeparate(key.format) && key.signed_separate != uint32_t(is_signed)) return UINT32_MAX;
  const HostFormat& host = Host(key.format);
  const DXGI_FORMAT format = is_signed ? host.signed_view
                             : (DecompressionNeeded(key.format, key.width(), key.height(), unaligned_block_, packed_422_)
                                    ? host.uncompressed
                                    : host.unsigned_view);
  if (format == kNone || (srv_free_.empty() && srv_cache_used_ >= kSrvCacheSize)) {
    return UINT32_MAX;
  }
  gfx::ViewDesc desc;
  desc.format = ToGfx(format);
  desc.mip_levels = key.mip_max_level + 1;
  switch (key.dimension) {
    case xenos::DataDimension::k3D:
      desc.dimension = gfx::ViewDimension::kTexture3D;
      break;
    case xenos::DataDimension::kCube:
      desc.dimension = gfx::ViewDimension::kTextureCube;
      break;
    default:
      desc.dimension = gfx::ViewDimension::kTexture2DArray;
      desc.slices = key.depth_or_array_size();
      break;
  }
  desc.mapping = host_swizzle | gfx::kMappingAlwaysSet;
  uint32_t index;
  if (!srv_free_.empty()) {
    index = srv_free_.back();
    srv_free_.pop_back();
  } else {
    index = srv_cache_used_++;
  }
  device_.CreateShaderResourceView(texture.resource.get(), &desc, CacheHandle(index));
  texture.srvs.emplace(srv_key, index);
  return index;
}

// D3D12TextureCache::WriteActiveTextureBindfulSRV.
void Textures::WriteSrv(const std::vector<DxbcShader::TextureBinding>& shader_bindings,
                        size_t binding_index, gfx::CpuDescriptor destination) {
  device_.CopyDescriptors(1, destination, SrvSource(shader_bindings, binding_index),
                          gfx::DescriptorHeapType::kViews);
}

namespace {
// FM4_DEBUG_FETCH_SIGNS=1 (test aid): the texture fetches' sign classes as bound
// (each unsigned-SRV binding of a draw), printed at exit, to back the translator's unsigned-first
// fetches (SDK patch 0123): those sample the unsigned SRV even where every component is signed
// (the null view, which the signed sample then replaces in every component) and skip the sign
// switch where the fetch constant's signs are all unsigned (0).
struct FetchSignCounts {
  std::atomic<uint64_t> all_unsigned{0}, some_signed{0}, all_signed_null{0}, all_signed_view{0},
      biased_or_gamma{0};
  ~FetchSignCounts() {
    std::fprintf(stderr,
                 "[textures] fetch signs" FM4_TEST_NOTE(" (FM4_DEBUG_FETCH_SIGNS)") ": %llu bindings all unsigned (sign switch "
                 "skipped), %llu some signed, %llu all signed with the null unsigned view, %llu all signed "
                 "with a real unsigned view, %llu with a biased or gamma component\n",
                 (unsigned long long)all_unsigned.load(), (unsigned long long)some_signed.load(),
                 (unsigned long long)all_signed_null.load(), (unsigned long long)all_signed_view.load(),
                 (unsigned long long)biased_or_gamma.load());
  }
};
void CountFetchSigns(uint8_t signs, bool unsigned_view_null) {
  static const bool on = FM4_TEST_ENV("FM4_DEBUG_FETCH_SIGNS") != nullptr;
  if (!on) return;
  static FetchSignCounts counts;
  if (!signs) {
    ++counts.all_unsigned;
    return;
  }
  if (!texture_util::IsAnySignNotSigned(signs)) {
    ++(unsigned_view_null ? counts.all_signed_null : counts.all_signed_view);
  } else if (texture_util::IsAnySignSigned(signs)) {
    ++counts.some_signed;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t sign = (signs >> (2 * i)) & 3;
    if (sign == uint32_t(xenos::TextureSign::kUnsignedBiased) || sign == uint32_t(xenos::TextureSign::kGamma)) {
      ++counts.biased_or_gamma;
      break;
    }
  }
}
}  // namespace

gfx::CpuDescriptor Textures::SrvSource(
    const std::vector<DxbcShader::TextureBinding>& shader_bindings, size_t binding_index) {
  const DxbcShader::TextureBinding& shader_binding = shader_bindings[binding_index];
  uint32_t index = UINT32_MAX;
  Binding& binding = bindings_[shader_binding.fetch_constant];
  auto srv = [&](Texture& texture, bool is_signed) {
    uint32_t& cached = binding.srv[is_signed];
    if (cached == Binding::kSrvUnknown) cached = GetSrv(texture, is_signed, binding.host_swizzle);
    return cached;
  };
  if (binding.key.valid && AreDimensionsCompatible(shader_binding.dimension, binding.key.dimension)) {
    // A 3D texture in a 2D binding stays null. For a tfetch3D that is right: the translator
    // declares a stacked-2D binding beside the 3D one and the shader samples the one matching the
    // fetch constant's dimension (FM4's 16x16x16 tone-mapping LUT). A tfetch1D/2D of a 3D texture
    // would need a 2D copy of its first slice (the SDK's 3D-as-2D resource): counted, not done.
    const bool special_view = binding.key.dimension == xenos::DataDimension::k3D &&
                              (shader_binding.dimension == xenos::FetchOpDimension::k1D ||
                               shader_binding.dimension == xenos::FetchOpDimension::k2D);
    if (special_view) {
      const bool also_3d = std::any_of(shader_bindings.begin(), shader_bindings.end(),
                                       [&](const DxbcShader::TextureBinding& other) {
                                         return other.fetch_constant == shader_binding.fetch_constant &&
                                                other.dimension == xenos::FetchOpDimension::k3DOrStacked;
                                       });
      if (!also_3d) ++stats_.special_views_skipped;
    } else if (shader_binding.is_signed) {
      if (texture_util::IsAnySignSigned(binding.swizzled_signs)) {
        Texture* texture =
            SignedSeparate(binding.key.format) ? binding.texture_signed : binding.texture;
        if (texture) index = srv(*texture, true);
      }
    } else if (texture_util::IsAnySignNotSigned(binding.swizzled_signs) && binding.texture) {
      index = srv(*binding.texture, false);
    }
  }
  if (!shader_binding.is_signed && binding.key.valid) CountFetchSigns(binding.swizzled_signs, index == UINT32_MAX);
  if (index != UINT32_MAX) return CacheHandle(index);
  const uint32_t null_index = shader_binding.dimension == xenos::FetchOpDimension::k3DOrStacked
                                  ? kNull3D
                              : shader_binding.dimension == xenos::FetchOpDimension::kCube
                                  ? kNullCube
                                  : kNull2DArray;
  return {null_start_.ptr + uint64_t(null_index) * view_descriptor_size_};
}

// D3D12TextureCache::GetSamplerParameters + WriteSampler (no anisotropy override).
gfx::SamplerDesc Textures::SamplerDesc(const RegisterFile& regs,
                                         const DxbcShader::SamplerBinding& binding) const {
  const xenos::xe_gpu_texture_fetch_t fetch = regs.GetTextureFetch(binding.fetch_constant);
  auto normalize = [](xenos::ClampMode mode) {
    if (mode == xenos::ClampMode::kClampToHalfway) return xenos::ClampMode::kClampToEdge;
    if (mode == xenos::ClampMode::kMirrorClampToHalfway ||
        mode == xenos::ClampMode::kMirrorClampToBorder) {
      return xenos::ClampMode::kMirrorClampToEdge;
    }
    return mode;
  };
  xenos::ClampMode clamp[3];
  texture_util::GetClampModesForDimension(fetch, clamp[0], clamp[1], clamp[2]);
  for (auto& c : clamp) c = normalize(c);
  const bool border = xenos::ClampModeUsesBorder(clamp[0]) ||
                      xenos::ClampModeUsesBorder(clamp[1]) || xenos::ClampModeUsesBorder(clamp[2]);
  const xenos::BorderColor border_color =
      border ? xenos::BorderColor(fetch.border_color) : xenos::BorderColor::k_ABGR_Black;
  uint32_t mip_min_level, mip_max_level;
  texture_util::GetSubresourcesFromFetchConstant(fetch, nullptr, nullptr, nullptr, nullptr, nullptr,
                                                 &mip_min_level, &mip_max_level);
  auto pick = [](xenos::TextureFilter binding_filter, xenos::TextureFilter fetch_filter) {
    return binding_filter == xenos::TextureFilter::kUseFetchConst ? fetch_filter : binding_filter;
  };
  const xenos::TextureFilter mag = pick(binding.mag_filter, fetch.mag_filter);
  const xenos::TextureFilter min = pick(binding.min_filter, fetch.min_filter);
  const xenos::TextureFilter mip = pick(binding.mip_filter, fetch.mip_filter);
  const bool mip_base_map = mip == xenos::TextureFilter::kBaseMap;
  xenos::AnisoFilter aniso = binding.aniso_filter == xenos::AnisoFilter::kUseFetchConst
                                 ? fetch.aniso_filter
                                 : binding.aniso_filter;
  aniso = std::min(aniso, xenos::AnisoFilter::kMax_16_1);
  ++sampler_stats_.bindings;
  ++sampler_stats_.requested[uint32_t(aniso)];
  // Anisotropic filtering as an enhancement: only where it can matter - a linearly filtered
  // texture with more than one level to choose from.
  if (min == xenos::TextureFilter::kLinear && mag == xenos::TextureFilter::kLinear &&
      !mip_base_map && mip_max_level > mip_min_level) {
    ++sampler_stats_.mipmapped_linear;
    if (anisotropy_ > 1) {
      // 2:1 is AnisoFilter 2 ... 16:1 is 5.
      const auto wanted = xenos::AnisoFilter(std::min(uint32_t(std::bit_width(anisotropy_)), 5u));
      if (wanted > aniso) {
        aniso = wanted;
        ++sampler_stats_.raised;
      }
    }
  }

  D3D12_SAMPLER_DESC desc = {};
  bool mip_linear;
  if (aniso != xenos::AnisoFilter::kDisabled) {
    desc.Filter = D3D12_FILTER_ANISOTROPIC;
    desc.MaxAnisotropy = 1u << (uint32_t(aniso) - 1);
    mip_linear = true;
  } else {
    mip_linear = mip == xenos::TextureFilter::kLinear;
    desc.Filter = D3D12_ENCODE_BASIC_FILTER(
        min == xenos::TextureFilter::kLinear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
        mag == xenos::TextureFilter::kLinear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
        mip_linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
        D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    desc.MaxAnisotropy = 1;
  }
  static constexpr D3D12_TEXTURE_ADDRESS_MODE kAddress[] = {
      D3D12_TEXTURE_ADDRESS_MODE_WRAP,        D3D12_TEXTURE_ADDRESS_MODE_MIRROR,
      D3D12_TEXTURE_ADDRESS_MODE_CLAMP,       D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE,
      D3D12_TEXTURE_ADDRESS_MODE_CLAMP,       D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE,
      D3D12_TEXTURE_ADDRESS_MODE_BORDER,      D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE,
  };
  desc.AddressU = kAddress[uint32_t(clamp[0]) & 7];
  desc.AddressV = kAddress[uint32_t(clamp[1]) & 7];
  desc.AddressW = kAddress[uint32_t(clamp[2]) & 7];
  desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
  switch (border_color) {
    case xenos::BorderColor::k_ABGR_White:
      desc.BorderColor[0] = desc.BorderColor[1] = desc.BorderColor[2] = desc.BorderColor[3] = 1.0f;
      break;
    case xenos::BorderColor::k_ACBYCR_Black:
      desc.BorderColor[0] = 0.5f;
      desc.BorderColor[2] = 0.5f;
      break;
    case xenos::BorderColor::k_ACBCRY_Black:
      desc.BorderColor[1] = 0.5f;
      desc.BorderColor[2] = 0.5f;
      break;
    default:
      break;
  }
  desc.MinLOD = float(mip_min_level);
  if (mip_base_map) {
    desc.MaxLOD = desc.MinLOD + (aniso == xenos::AnisoFilter::kDisabled ? 0.25f : 0.0f);
  } else {
    desc.MaxLOD = FLT_MAX;
  }
  (void)mip_linear;
  return ToGfx(desc);
}

}  // namespace renderer::exec
