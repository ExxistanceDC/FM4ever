#include "exec/edram.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>

#include <fmt/format.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/thread.h>

#include "exec/edram_footprint.h"
#include "exec/hud.h"

namespace renderer::exec {

using gfx::GpuPass;
using gfx::GpuPassScope;

namespace shaders {
#if !defined(_WIN32)
using BYTE = unsigned char;  // the SDK's shader headers' byte type (windows.h's on Windows)
#endif
// The SDK's precompiled resolve shaders (they read the EDRAM buffer layout).
#include "resolve_clear_32bpp_cs.h"
#include "resolve_clear_64bpp_cs.h"
#include "resolve_fast_32bpp_1x2xmsaa_cs.h"
#include "resolve_fast_32bpp_4xmsaa_cs.h"
#include "resolve_fast_64bpp_1x2xmsaa_cs.h"
#include "resolve_fast_64bpp_4xmsaa_cs.h"
#include "resolve_full_128bpp_cs.h"
#include "resolve_full_16bpp_cs.h"
#include "resolve_full_32bpp_cs.h"
#include "resolve_full_64bpp_cs.h"
#include "resolve_full_8bpp_cs.h"
// Their scaled variants (resolution scale: the EDRAM buffer and destinations scaled).
#include "resolve_clear_32bpp_scaled_cs.h"
#include "resolve_clear_64bpp_scaled_cs.h"
#include "resolve_fast_32bpp_1x2xmsaa_scaled_cs.h"
#include "resolve_fast_32bpp_4xmsaa_scaled_cs.h"
#include "resolve_fast_64bpp_1x2xmsaa_scaled_cs.h"
#include "resolve_fast_64bpp_4xmsaa_scaled_cs.h"
#include "resolve_full_128bpp_scaled_cs.h"
#include "resolve_full_16bpp_scaled_cs.h"
#include "resolve_full_32bpp_scaled_cs.h"
#include "resolve_full_64bpp_scaled_cs.h"
#include "resolve_full_8bpp_scaled_cs.h"
// SDK patch 21 (DXIL): signed 16-bit integer copies clamped after the copy.
#include "resolve_clamp_signed_16_cs.h"
// FM4ever's own (DXC, shaders\edram_*.hlsl).
#include "edram_dump_color_cs.h"
#include "edram_dump_color_ms_cs.h"
#include "edram_dump_depth_cs.h"
#include "edram_dump_depth_ms_cs.h"
#include "edram_load_color_ms_ps.h"
#include "edram_load_color_ps.h"
#include "edram_load_depth_ms_ps.h"
#include "edram_load_depth_only_ms_ps.h"
#include "edram_load_depth_only_ps.h"
#include "edram_load_depth_ps.h"
#include "edram_load_stencil_bit_ms_ps.h"
#include "edram_load_stencil_bit_ps.h"
#include "edram_load_vs.h"
#include "edram_fill_cs.h"
#include "edram_unswap_cs.h"
#include "scaled_resolve_downscale_box_cs.h"
#include "scaled_resolve_downscale_cs.h"
#include "scaled_resolve_seed_cs.h"
// The same as SPIR-V, for the Vulkan backend (renderer\CMakeLists.txt).
#include "resolve_clamp_signed_16_cs_spv.h"
#include "edram_dump_color_cs_spv.h"
#include "edram_dump_color_ms_cs_spv.h"
#include "edram_dump_depth_cs_spv.h"
#include "edram_dump_depth_ms_cs_spv.h"
#include "edram_load_color_ms_ps_spv.h"
#include "edram_load_color_ps_spv.h"
#include "edram_load_depth_ms_ps_spv.h"
#include "edram_load_depth_only_ms_ps_spv.h"
#include "edram_load_depth_only_ps_spv.h"
#include "edram_load_depth_ps_spv.h"
#include "edram_load_stencil_bit_ms_ps_spv.h"
#include "edram_load_stencil_bit_ps_spv.h"
#include "edram_load_vs_spv.h"
#include "edram_fill_cs_spv.h"
#include "edram_unswap_cs_spv.h"
#include "scaled_resolve_downscale_box_cs_spv.h"
#include "scaled_resolve_downscale_cs_spv.h"
#include "scaled_resolve_seed_cs_spv.h"
// A rational scale's (FRACTIONAL; DXIL and SPIR-V).
#include "edram_dump_color_f_cs.h"
#include "edram_dump_color_ms_f_cs.h"
#include "edram_dump_depth_f_cs.h"
#include "edram_dump_depth_ms_f_cs.h"
#include "edram_load_f_vs.h"
#include "edram_load_color_f_ps.h"
#include "edram_load_color_ms_f_ps.h"
#include "edram_load_depth_f_ps.h"
#include "edram_load_depth_ms_f_ps.h"
#include "edram_load_depth_only_f_ps.h"
#include "edram_load_depth_only_ms_f_ps.h"
#include "edram_load_stencil_bit_f_ps.h"
#include "edram_load_stencil_bit_ms_f_ps.h"
#include "edram_clear_f_cs.h"
#include "edram_fill_rows_f_cs.h"
#include "scaled_fraction_downscale_cs.h"
#include "edram_dump_color_f_cs_spv.h"
#include "edram_dump_color_ms_f_cs_spv.h"
#include "edram_dump_depth_f_cs_spv.h"
#include "edram_dump_depth_ms_f_cs_spv.h"
#include "edram_load_f_vs_spv.h"
#include "edram_load_color_f_ps_spv.h"
#include "edram_load_color_ms_f_ps_spv.h"
#include "edram_load_depth_f_ps_spv.h"
#include "edram_load_depth_ms_f_ps_spv.h"
#include "edram_load_depth_only_f_ps_spv.h"
#include "edram_load_depth_only_ms_f_ps_spv.h"
#include "edram_load_stencil_bit_f_ps_spv.h"
#include "edram_load_stencil_bit_ms_f_ps_spv.h"
#include "edram_clear_f_cs_spv.h"
#include "edram_fill_rows_f_cs_spv.h"
#include "scaled_fraction_downscale_cs_spv.h"
// Direct resolves, DXIL and SPIR-V, listed in kEdramResolveShaders.
#include "edram_resolve_shaders.h"
// Their specialised variants, listed in kEdramResolveSpecialised.
#include "edram_resolve_specialised.h"
// Direct hand-overs' loads, DXIL and SPIR-V, listed in kEdramDirectLoadShaders.
#include "edram_direct_load_shaders.h"
}  // namespace shaders

using namespace rex::graphics;
using gfx::Format;
using gfx::ResourceState;

namespace {

constexpr uint32_t kEdramBytes = 2048 * 5120;
constexpr uint32_t kSharedMemoryBytes = 512u << 20;
constexpr uint32_t kMaxRenderTargets = 256;
constexpr uint32_t kMaxHeight = 8192;

// Host formats of a color storage format: typeless resource, drawing view, UINT transfer view.
struct ColorFormats {
  Format resource, draw, uint_view;
};
ColorFormats GetColorFormats(xenos::ColorRenderTargetFormat storage) {
  switch (storage) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
      return {Format::kR8G8B8A8Typeless, Format::kR8G8B8A8Unorm, Format::kR8G8B8A8Uint};
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      return {Format::kR16G16B16A16Typeless, Format::kR16G16B16A16Unorm, Format::kR16G16B16A16Uint};
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
      return {Format::kR10G10B10A2Typeless, Format::kR10G10B10A2Unorm, Format::kR10G10B10A2Uint};
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      return {Format::kR16G16B16A16Typeless, Format::kR16G16B16A16Float, Format::kR16G16B16A16Uint};
    case xenos::ColorRenderTargetFormat::k_16_16:
      return {Format::kR16G16Typeless, Format::kR16G16Snorm, Format::kR16G16Uint};
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      return {Format::kR16G16B16A16Typeless, Format::kR16G16B16A16Snorm, Format::kR16G16B16A16Uint};
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      return {Format::kR16G16Typeless, Format::kR16G16Float, Format::kR16G16Uint};
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return {Format::kR32Typeless, Format::kR32Float, Format::kR32Uint};
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      return {Format::kR32G32Typeless, Format::kR32G32Float, Format::kR32G32Uint};
    default:
      return {Format::kUnknown, Format::kUnknown, Format::kUnknown};
  }
}

// Depth: typeless resource, depth stencil view, depth plane and stencil plane shader views.
struct DepthFormats {
  Format resource, dsv, depth, stencil;
};
DepthFormats GetDepthFormats(xenos::DepthRenderTargetFormat format) {
  if (format == xenos::DepthRenderTargetFormat::kD24FS8) {
    return {Format::kR32G8X24Typeless, Format::kD32FloatS8X24Uint, Format::kR32FloatX8X24Typeless,
            Format::kX32TypelessG8X24Uint};
  }
  return {Format::kR24G8Typeless, Format::kD24UnormS8Uint, Format::kR24UnormX8Typeless,
          Format::kX24TypelessG8Uint};
}

// What edram_load.hlsl writes for an EDRAM dword `v` (edram.hlsli's UnpackDepth / UnpackColor),
// for a load done as a host clear (Edram::LoadUniform). Depth: the host depth value.
float Float20e4To32(uint32_t f24) {
  f24 &= 0xFFFFFFu;
  if (!f24) return 0.0f;
  uint32_t mantissa = f24 & 0xFFFFFu;
  uint32_t exponent = f24 >> 20;
  if (!exponent) {
    const uint32_t lz = 31u - uint32_t(std::countl_zero(mantissa));  // firstbithigh
    const uint32_t shift = 20 - lz;
    exponent = 1 - shift;
    mantissa = (mantissa << shift) & 0xFFFFFu;
  }
  return std::bit_cast<float>(((exponent + 112) << 23) | (mantissa << 3));
}
float UniformDepth(uint32_t v, uint32_t format) {
  if (xenos::DepthRenderTargetFormat(format) == xenos::DepthRenderTargetFormat::kD24FS8) {
    return Float20e4To32(v >> 8) * 0.5f;
  }
  // Unorm24ToFloat32: two exact products and one rounded add.
  const float k = float(v >> 8);
  return k * (1.0f / 16777216.0f) + k * (1.0f / 281474976710656.0f);
}
// The UINT view's components as the floats ClearRenderTargetView takes (integers below 2^24 are
// exact); false where a component is not known exactly without the shader's float math.
bool UniformColorTexel(uint32_t v, uint32_t format, float out[4]) {
  uint32_t c[4] = {};
  using F = xenos::ColorRenderTargetFormat;
  switch (F(format)) {
    case F::k_8_8_8_8:
      c[0] = v & 0xFF, c[1] = (v >> 8) & 0xFF, c[2] = (v >> 16) & 0xFF, c[3] = v >> 24;
      break;
    case F::k_8_8_8_8_GAMMA:
      // Linear UNORM16 through the PWL curve: only black / white alpha known here.
      if (v & 0x00FFFFFFu) return false;
      if ((v >> 24) != 0 && (v >> 24) != 0xFF) return false;
      c[3] = (v >> 24) ? 65535 : 0;
      break;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10:
      c[0] = v & 0x3FF, c[1] = (v >> 10) & 0x3FF, c[2] = (v >> 20) & 0x3FF, c[3] = v >> 30;
      break;
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16: {
      // f32tof16(Float7e3To32(x)): every 7e3 value is a float16 one (exponent -9 to 4).
      for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t f10 = (v >> (10 * i)) & 0x3FF;
        if (!f10) continue;
        uint32_t mantissa = f10 & 0x7F, exponent = f10 >> 7;
        if (!exponent) {
          const uint32_t shift = 7 - (31u - uint32_t(std::countl_zero(mantissa)));
          exponent = 1 - shift;
          mantissa = (mantissa << shift) & 0x7F;
        }
        c[i] = ((exponent + 12) << 10) | (mantissa << 3);  // float exponent - 3 + 15
      }
      // Alpha: f32tof16(a / 3): exact for 0 and 1 only.
      if ((v >> 30) == 1 || (v >> 30) == 2) return false;
      c[3] = (v >> 30) ? 0x3C00 : 0;
      break;
    }
    case F::k_16_16:
    case F::k_16_16_FLOAT:
      c[0] = v & 0xFFFF, c[1] = v >> 16;
      break;
    case F::k_32_FLOAT:
      if (v >= (1u << 24)) return false;
      c[0] = v;
      break;
    default:
      return false;
  }
  for (uint32_t i = 0; i < 4; ++i) out[i] = float(c[i]);
  return true;
}

// A float16's bits for `f` if it is exactly 0 or a normal float16, else false.
bool ExactHalf(float f, uint32_t* half) {
  if (f == 0.0f) {
    *half = std::signbit(f) ? 0x8000u : 0u;
    return true;
  }
  const uint32_t u = std::bit_cast<uint32_t>(f);
  const int32_t exponent = int32_t((u >> 23) & 0xFF) - 127;
  if (exponent < -14 || exponent > 15 || (u & 0x1FFF)) return false;  // range, 10-bit mantissa
  *half = ((u >> 16) & 0x8000u) | (uint32_t(exponent + 15) << 10) | ((u >> 13) & 0x3FFu);
  return true;
}
// edram.hlsli's Float32To7e3 and Float32To20e4 (round to nearest even).
uint32_t Float32To7e3(float f) {
  if (!(f > 0.0f)) return 0;
  uint32_t u = std::bit_cast<uint32_t>(f);
  if (u >= 0x41FF8000u) return 0x3FFu;
  if (u < 0x3E800000u) {
    u = (0x800000u | (u & 0x7FFFFFu)) >> std::min(125u - (u >> 23), 24u);
  } else {
    u += 0xC2000000u;
  }
  u += 0x7FFFu + ((u >> 16) & 1u);
  return (u >> 16) & 0x3FFu;
}
float Float7e3To32(uint32_t f10) {
  f10 &= 0x3FFu;
  if (!f10) return 0.0f;
  uint32_t mantissa = f10 & 0x7Fu, exponent = f10 >> 7;
  if (!exponent) {
    const uint32_t shift = 7 - (31u - uint32_t(std::countl_zero(mantissa)));
    exponent = 1 - shift;
    mantissa = (mantissa << shift) & 0x7Fu;
  }
  return std::bit_cast<float>(((exponent + 124) << 23) | (mantissa << 16));
}
uint32_t Float32To20e4(float f) {
  if (!(f > 0.0f)) return 0;
  uint32_t u = std::bit_cast<uint32_t>(f);
  if (u >= 0x3FFFFFF8u) return 0xFFFFFFu;
  if (u < 0x38800000u) {
    u = (0x800000u | (u & 0x7FFFFFu)) >> std::min(113u - (u >> 23), 24u);
  } else {
    u += 0xC8000000u;
  }
  u += 3u + ((u >> 3) & 1u);
  return (u >> 3) & 0xFFFFFFu;
}
// An n-bit UNORM of `f` when f * (2^n - 1) is an integer in range (no rounding to agree on).
bool ExactUnorm(float f, uint32_t max, uint32_t* out) {
  const float scaled = f * float(max);
  if (!(f >= 0.0f && f <= 1.0f) || scaled != std::floor(scaled)) return false;
  *out = uint32_t(scaled);
  return true;
}

Format UintPow2Format(uint32_t log2) {
  return log2 >= 4 ? Format::kR32G32B32A32Uint : log2 == 3 ? Format::kR32G32Uint : Format::kR32Uint;
}

// Buffer views of `elements` elements of a format (raw: 32-bit words, byte-addressed).
gfx::ViewDesc BufferView(Format format, uint64_t first, uint32_t elements, bool raw = false) {
  gfx::ViewDesc view;
  view.format = raw ? Format::kR32Typeless : format;
  view.dimension = gfx::ViewDimension::kBuffer;
  view.raw = raw;
  view.first_element = first;
  view.elements = elements;
  return view;
}
gfx::ViewDesc RawView(uint32_t words) { return BufferView(Format::kR32Typeless, 0, words, true); }

// A layout of 32-bit constants (parameter 0, b0) and descriptor tables (parameters 1, 2).
struct Table {
  const gfx::DescriptorRange* ranges = nullptr;
  uint32_t count = 0;
};
gfx::Ref<gfx::PipelineLayout> CreateLayout(gfx::Device& device, uint32_t constants,
                                           std::initializer_list<Table> tables,
                                           bool vertex_input = false) {
  gfx::LayoutParameter parameters[3];
  parameters[0].type = gfx::LayoutParameterType::kConstants;
  parameters[0].values = constants;
  uint32_t count = 1;
  for (const Table& table : tables) {
    parameters[count].ranges = table.ranges;
    parameters[count].range_count = table.count;
    ++count;
  }
  gfx::PipelineLayoutDesc desc;
  desc.parameters = parameters;
  desc.parameter_count = count;
  desc.vertex_input = vertex_input;
  return device.CreatePipelineLayout(desc);
}

}  // namespace

namespace {
std::atomic<bool> g_oversized{false};
}  // namespace
void Edram::SetOversized(bool on) { g_oversized.store(on, std::memory_order_relaxed); }
bool Edram::Oversized() {
  // FM4_DEBUG_SCENE_ONE_PASS=1 / =0 (fpk): one pass / the bands whatever SetOversized says - the override
  // for a capture whose mark is missing or wrong. Unset: SetOversized's (the game's scene_tiling.cpp, or fpk from the
  // capture's ir::SceneMode, one pass when it has none).
  static const int from_env = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_SCENE_ONE_PASS");
    return v && *v ? (std::atoi(v) != 0 ? 1 : 0) : -1;
  }();
  return from_env >= 0 ? from_env == 1 : g_oversized.load(std::memory_order_relaxed);
}

bool Edram::PackConstantColor(const float color[4], uint32_t format, uint32_t* dword) {
  using F = xenos::ColorRenderTargetFormat;
  for (uint32_t i = 0; i < 4; ++i) {
    if (!std::isfinite(color[i])) return false;
  }
  uint32_t c[4];
  switch (F(format)) {
    case F::k_8_8_8_8:
      for (uint32_t i = 0; i < 4; ++i) {
        if (!ExactUnorm(color[i], 255, &c[i])) return false;
      }
      *dword = c[0] | (c[1] << 8) | (c[2] << 16) | (c[3] << 24);
      return true;
    case F::k_8_8_8_8_GAMMA: {
      // Linear UNORM16 on the host (edram.hlsli PackColor): exact only at the ends, where the PWL gamma
      // encoding gives 0 and 255 (the livery editor's bake clears to 0). FM4_DEBUG_CLEAR_GAMMA=0:
      // not noted, as before.
      static const bool gamma = [] {
        const char* v = FM4_TEST_ENV("FM4_DEBUG_CLEAR_GAMMA");
        return !(v && std::atoi(v) == 0);
      }();
      if (!gamma) return false;
      for (uint32_t i = 0; i < 4; ++i) {
        if (color[i] != 0.0f && color[i] != 1.0f) return false;
        c[i] = color[i] == 0.0f ? 0 : 255;
      }
      *dword = c[0] | (c[1] << 8) | (c[2] << 16) | (c[3] << 24);
      return true;
    }
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10:
      for (uint32_t i = 0; i < 3; ++i) {
        if (!ExactUnorm(color[i], 1023, &c[i])) return false;
      }
      if (!ExactUnorm(color[3], 3, &c[3])) return false;
      *dword = c[0] | (c[1] << 10) | (c[2] << 20) | (c[3] << 30);
      return true;
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16: {
      // A float16 render target: values float16 and 7e3 hold exactly, in [0, 1] (whatever the
      // shader translator clamps to then is the same value).
      for (uint32_t i = 0; i < 4; ++i) {
        uint32_t half;
        if (!(color[i] >= 0.0f && color[i] <= 1.0f) || !ExactHalf(color[i], &half)) return false;
      }
      for (uint32_t i = 0; i < 3; ++i) {
        c[i] = Float32To7e3(color[i]);
        if (Float7e3To32(c[i]) != color[i]) return false;
      }
      // PackColor: saturate(a) * 3 + 0.5, truncated (a float16's a * 3 is exact: fused or not, the
      // same).
      c[3] = uint32_t(color[3] * 3.0f + 0.5f);
      *dword = c[0] | (c[1] << 10) | (c[2] << 20) | (c[3] << 30);
      return true;
    }
    case F::k_16_16_FLOAT:
      if (!ExactHalf(color[0], &c[0]) || !ExactHalf(color[1], &c[1])) return false;
      *dword = c[0] | (c[1] << 16);
      return true;
    case F::k_32_FLOAT: {
      const uint32_t bits = std::bit_cast<uint32_t>(color[0]);
      if (color[0] != 0.0f && !std::isnormal(color[0])) return false;  // denormals may flush
      *dword = color[0] == 0.0f ? (bits & 0x80000000u) : bits;
      return true;
    }
    default:
      return false;
  }
}

bool Edram::PackConstantDepth(float depth, uint32_t stencil, uint32_t format, uint32_t* dword) {
  if (!(depth >= 0.0f && depth <= 1.0f)) return false;
  uint32_t depth24;
  if (xenos::DepthRenderTargetFormat(format) == xenos::DepthRenderTargetFormat::kD24FS8) {
    depth24 = Float32To20e4(depth * 2.0f);  // the host's float holds the guest value / 2
  } else {
    // D24 unorm: the host's conversion is exact only at the ends.
    if (depth != 0.0f && depth != 1.0f) return false;
    depth24 = depth == 0.0f ? 0 : 0xFFFFFFu;
  }
  *dword = (depth24 << 8) | (stencil & 0xFF);
  return true;
}

bool Edram::Initialize() {
  // A rational scale takes the FRACTIONAL shaders (and C; DXIL and SPIR-V from one
  // HLSL source, the SDK's scaled clears through dxbc-spirv on Vulkan as at whole scales).
  if (!scale_.valid()) return false;
  // A rational raster below a whole scale (stage D, ResolutionScale::rational_rasters) maps by the
  // same shaders - above 1x1 only: at 1x1 the resolves take the unscaled copies, which have no
  // FRACTIONAL path (with rational_rasters at 1x1 they found no pipeline: a crash on the first resolve
  // from the EDRAM buffer). A 1x1 frame keeps whole rasters, as before stage D.
  fractional_ = !scale_.whole() || (scale_.rational_rasters && scale_.scaled());
  edram_bytes_ = kEdramBytes * scale_.area();
  stencil_reference_output_ = device_.features().stencil_reference_output;
  programmable_sample_positions_ = device_.features().programmable_sample_positions;
  owner_.fill(kOwnerEdram);
  edram_current_.fill(true);
  uniform_.fill(false);
  virtual_.fill(false);
  load_all_ = FM4_TEST_ENV("FM4_DEBUG_EDRAM_LOAD_ALL") != nullptr;
  if (const char* direct = FM4_TEST_ENV("FM4_DEBUG_RESOLVE_DIRECT")) {
    direct_ = std::atoi(direct) != 0;
    direct_copies_ = std::atoi(direct) == 1;
  }
  if (load_all_) direct_ = direct_copies_ = false;
  if (const char* spec = FM4_TEST_ENV("FM4_DEBUG_RESOLVE_SPECIALISED")) specialised_ = std::atoi(spec) != 0;
  specialised_pipelines_.resize(std::size(shaders::kEdramResolveSpecialised));
  if (const char* lazy = FM4_TEST_ENV("FM4_DEBUG_LAZY_SCENE_CLEAR")) lazy_clears_ = std::atoi(lazy) != 0;
  if (const char* grow = FM4_TEST_ENV("FM4_DEBUG_GROW_OVERSIZED_CLEARS")) grow_oversized_clears_ = std::atoi(grow) != 0;
  if (load_all_) lazy_clears_ = false;
  if (const char* repeat = FM4_TEST_ENV("FM4_DEBUG_RESOLVE_REPEAT")) repeat_copies_ = std::atoi(repeat) != 0;
  if (load_all_) repeat_copies_ = false;
  if (const char* split = FM4_TEST_ENV("FM4_DEBUG_LOAD_SPLIT")) split_loads_ = std::atoi(split) != 0;
  if (load_all_) split_loads_ = false;
  if (const char* handover = FM4_TEST_ENV("FM4_DEBUG_DIRECT_HANDOVER")) {
    direct_handovers_ = std::atoi(handover) != 0;
    direct_depth_any_host_ = std::atoi(handover) == 2;
  }
  if (load_all_) direct_handovers_ = false;
  if (const char* noted = FM4_TEST_ENV("FM4_DEBUG_DIRECT_HANDOVER_NOTED")) {
    direct_handover_noted_old_ = std::atoi(noted) == 0;
  }
  full_height_ = FM4_TEST_ENV("FM4_DEBUG_RT_FULL_HEIGHT") != nullptr;
  if (const char* stress = FM4_TEST_ENV("FM4_DEBUG_RT_GROW_STRESS")) {
    grow_stress_ = uint32_t(std::strtoul(stress, nullptr, 0));
  }
  using gfx::DescriptorHeapType;
  view_size_ = device_.DescriptorSize(DescriptorHeapType::kViews);
  rtv_size_ = device_.DescriptorSize(DescriptorHeapType::kRenderTargets);
  dsv_size_ = device_.DescriptorSize(DescriptorHeapType::kDepthStencils);
  rtv_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kRenderTargets, kMaxRenderTargets * 2, false);
  dsv_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kDepthStencils, kMaxRenderTargets, false);
  if (!rtv_heap_ || !dsv_heap_) return false;

  // The EDRAM buffer, zero (the contents before the first frame are unknown).
  edram_ = device_.CreateBuffer({edram_bytes_, gfx::HeapType::kDefault, true, ResourceState::kUnorderedAccess});
  if (!edram_) return false;
  edram_state_ = ResourceState::kUnorderedAccess;

  // The views of the EDRAM buffer (the render targets' and the shared memory's come later).
  cpu_views_ = device_.CreateDescriptorHeap(DescriptorHeapType::kViews,
                                            kViewRenderTargets + 2 * kMaxRenderTargets, false);
  if (!cpu_views_) return false;
  cpu_views_start_ = device_.CpuStart(cpu_views_.get());
  {
    const gfx::ViewDesc raw = RawView(edram_bytes_ / 4);
    device_.CreateUnorderedAccessView(edram_.get(), &raw, CpuView(kViewEdramRawUav));
    const gfx::ViewDesc clear = BufferView(Format::kR32G32B32A32Uint, 0, edram_bytes_ / 16);
    device_.CreateUnorderedAccessView(edram_.get(), &clear, CpuView(kViewEdramClearUav));
    device_.CreateShaderResourceView(edram_.get(), &raw, CpuView(kViewEdramRawSrv));
    // Sized by the format's elements (UintPow2Format is 32-bit below 4 bytes; resolves read 4-16).
    for (uint32_t log2 = 0; log2 < 5; ++log2) {
      const gfx::ViewDesc typed =
          BufferView(UintPow2Format(log2), 0, edram_bytes_ >> std::max(log2, 2u));
      device_.CreateShaderResourceView(edram_.get(), &typed, CpuView(kViewEdramTypedSrv + log2));
    }
  }

  using gfx::DescriptorRange;
  using gfx::DescriptorRangeType;
  // A rational scale's FRACTIONAL variants take 5 constants more (edram.hlsli: the ratio, an origin,
  // a rational raster), and its resolves always the HOST_DEST fields before them.
  const uint32_t fraction_constants = fractional_ ? 5 : 0;
  // Dumps: b0 constants, table (t0, t1, u0).
  // At a rational scale every table ends with the fraction tables (edram.hlsli FRACTION_TABLES; t2,
  // the loads' t1): AllocateViews.
  const uint32_t table_ranges = fractional_ ? 3 : 2;
  const DescriptorRange transfer_ranges[3] = {{DescriptorRangeType::kSrv, 2, 0, 0, 0},
                                              {DescriptorRangeType::kUav, 1, 0, 0, 2},
                                              {DescriptorRangeType::kSrv, 1, 2, 0, 3}};
  transfer_root_signature_ = CreateLayout(device_, 8 + fraction_constants, {{transfer_ranges, table_ranges}});
  // Direct resolves: the same table, b0 the dump's constants and the resolve's.
  direct_root_signature_ = CreateLayout(
      device_,
      8 + sizeof(draw_util::ResolveCopyShaderConstants) / sizeof(uint32_t) +
          (fractional_ ? 4 + fraction_constants : 0),
      {{transfer_ranges, table_ranges}});
  // Direct resolves into a host texture too (HOST_DEST): 4 more constants, u1.
  const DescriptorRange host_ranges[3] = {{DescriptorRangeType::kSrv, 2, 0, 0, 0},
                                          {DescriptorRangeType::kUav, 2, 0, 0, 2},
                                          {DescriptorRangeType::kSrv, 1, 2, 0, 4}};
  host_root_signature_ = CreateLayout(
      device_, 8 + sizeof(draw_util::ResolveCopyShaderConstants) / sizeof(uint32_t) + 4 + fraction_constants,
      {{host_ranges, table_ranges}});
  // Loads: b0 constants, table (t0); vertex input allowed.
  const DescriptorRange load_range = {DescriptorRangeType::kSrv, fractional_ ? 2u : 1u, 0, 0, 0};
  load_root_signature_ = CreateLayout(device_, 8 + fraction_constants, {{&load_range, 1}}, true);
  // Direct hand-overs' loads: b0 the loaded target's constants and the holder's, table (t0-t2).
  const DescriptorRange direct_load_range = {DescriptorRangeType::kSrv, 3, 0, 0, 0};
  direct_load_root_signature_ = CreateLayout(device_, 16, {{&direct_load_range, 1}}, true);
  // SDK resolve copies: 5 constants, destination UAV table, source SRV table.
  const DescriptorRange uav_range = {DescriptorRangeType::kUav, 1, 0, 0, 0};
  const DescriptorRange srv_range = {DescriptorRangeType::kSrv, 1, 0, 0, 0};
  resolve_root_signature_ =
      CreateLayout(device_, sizeof(draw_util::ResolveCopyShaderConstants) / sizeof(uint32_t),
                   {{&uav_range, 1}, {&srv_range, 1}});
  // SDK resolve clears: 4 constants, EDRAM UAV table.
  clear_root_signature_ =
      CreateLayout(device_, sizeof(draw_util::ResolveClearShaderConstants) / sizeof(uint32_t),
                   {{&uav_range, 1}});
  if (!transfer_root_signature_ || !load_root_signature_ || !direct_load_root_signature_ || !resolve_root_signature_ ||
      !clear_root_signature_ || !direct_root_signature_ || !host_root_signature_) {
    return false;
  }

  auto compute = [&](gfx::PipelineLayout* layout, gfx::ShaderCode code) {
    return device_.CreateComputePipeline(layout, code);
  };
#define FM4_SHADER(name) gfx::ShaderCode{shaders::name, sizeof(shaders::name)}
  // FM4ever's own and SDK patch 21's: DXIL, and SPIR-V for the Vulkan backend.
#define FM4_HLSL(name) \
  gfx::ShaderCode{shaders::name, sizeof(shaders::name), shaders::name##_spv, sizeof(shaders::name##_spv)}
  if (fractional_) {
    dump_pipelines_[0] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_color_f_cs));
    dump_pipelines_[1] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_color_ms_f_cs));
    dump_pipelines_[2] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_depth_f_cs));
    dump_pipelines_[3] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_depth_ms_f_cs));
  } else {
    dump_pipelines_[0] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_color_cs));
    dump_pipelines_[1] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_color_ms_cs));
    dump_pipelines_[2] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_depth_cs));
    dump_pipelines_[3] = compute(transfer_root_signature_.get(), FM4_HLSL(edram_dump_depth_ms_cs));
  }
  // In draw_util::ResolveCopyShaderIndex order; the scaled variants at a resolution scale.
  const gfx::ShaderCode resolve_code[][2] = {
      {FM4_SHADER(resolve_fast_32bpp_1x2xmsaa_cs), FM4_SHADER(resolve_fast_32bpp_1x2xmsaa_scaled_cs)},
      {FM4_SHADER(resolve_fast_32bpp_4xmsaa_cs), FM4_SHADER(resolve_fast_32bpp_4xmsaa_scaled_cs)},
      {FM4_SHADER(resolve_fast_64bpp_1x2xmsaa_cs), FM4_SHADER(resolve_fast_64bpp_1x2xmsaa_scaled_cs)},
      {FM4_SHADER(resolve_fast_64bpp_4xmsaa_cs), FM4_SHADER(resolve_fast_64bpp_4xmsaa_scaled_cs)},
      {FM4_SHADER(resolve_full_8bpp_cs), FM4_SHADER(resolve_full_8bpp_scaled_cs)},
      {FM4_SHADER(resolve_full_16bpp_cs), FM4_SHADER(resolve_full_16bpp_scaled_cs)},
      {FM4_SHADER(resolve_full_32bpp_cs), FM4_SHADER(resolve_full_32bpp_scaled_cs)},
      {FM4_SHADER(resolve_full_64bpp_cs), FM4_SHADER(resolve_full_64bpp_scaled_cs)},
      {FM4_SHADER(resolve_full_128bpp_cs), FM4_SHADER(resolve_full_128bpp_scaled_cs)},
  };
  const gfx::ShaderCode clear_code[][2] = {
      {FM4_SHADER(resolve_clear_32bpp_cs), FM4_SHADER(resolve_clear_32bpp_scaled_cs)},
      {FM4_SHADER(resolve_clear_64bpp_cs), FM4_SHADER(resolve_clear_64bpp_scaled_cs)},
  };
  static_assert(std::size(resolve_code) == size_t(draw_util::ResolveCopyShaderIndex::kCount));
  const size_t variant = scale_.scaled() ? 1 : 0;
  if (fractional_) {
    // The EDRAM buffer's copies (edram_resolve.hlsl BUFFER_SOURCE: rows of unused slots left out),
    // with the direct copies' layout; its clears (edram_fill.hlsl clear), with the dumps'.
    for (size_t kind = 0; kind < std::size(buffer_pipelines_); ++kind) {
      for (const shaders::EdramResolveShader& s : shaders::kEdramResolveShaders) {
        if (s.kind == kind && s.scaled == 3) {
          buffer_pipelines_[kind] = compute(
              direct_root_signature_.get(),
              gfx::ShaderCode{s.dxil, size_t(s.dxil_size), s.spirv, size_t(s.spirv_size)});
        }
      }
      if (!buffer_pipelines_[kind]) return false;
    }
    fraction_clear_pipeline_ = compute(transfer_root_signature_.get(), FM4_HLSL(edram_clear_f_cs));
    fill_rows_pipeline_ = compute(transfer_root_signature_.get(), FM4_HLSL(edram_fill_rows_f_cs));
    if (!fraction_clear_pipeline_ || !fill_rows_pipeline_) return false;
    if (const char* sparse = FM4_TEST_ENV("FM4_DEBUG_SPARSE_ROWS")) sparse_rows_ = std::atoi(sparse) == 1;
    // Writing every row, a clear is the SDK's scaled one at N (the same dwords as edram_fill.hlsl's
    // clear then, and faster: it stores 16 bytes a thread).
    for (size_t i = 0; i < 2; ++i) {
      clear_pipelines_[i] = compute(clear_root_signature_.get(), clear_code[i][1]);
      if (!clear_pipelines_[i]) return false;
    }
  } else {
    for (const auto& code : resolve_code) {
      resolve_pipelines_.push_back(compute(resolve_root_signature_.get(), code[variant]));
    }
    for (size_t i = 0; i < 2; ++i) {
      clear_pipelines_[i] = compute(clear_root_signature_.get(), clear_code[i][variant]);
    }
  }
  if (scale_.scaled()) {
    // Seed / downscale: 8 constants, table (u0 the scaled extent, u1 shared memory).
    const DescriptorRange scaled_range = {DescriptorRangeType::kUav, 2, 0, 0, 0};
    scaled_root_signature_ = CreateLayout(device_, 8, {{&scaled_range, 1}});
    if (!scaled_root_signature_) return false;
    seed_pipeline_ = compute(scaled_root_signature_.get(), FM4_HLSL(scaled_resolve_seed_cs));
    if (fractional_) {
      // The downscale by the texels of the copy's rectangle (scaled_fraction.hlsl): 16 constants.
      fraction_downscale_root_signature_ = CreateLayout(device_, 16, {{&scaled_range, 1}});
      if (!fraction_downscale_root_signature_) return false;
      fraction_downscale_pipeline_ =
          compute(fraction_downscale_root_signature_.get(), FM4_HLSL(scaled_fraction_downscale_cs));
      if (!seed_pipeline_ || !fraction_downscale_pipeline_) return false;
    } else {
      downscale_pipeline_ = compute(scaled_root_signature_.get(), FM4_HLSL(scaled_resolve_downscale_cs));
      downscale_box_pipeline_ =
          compute(scaled_root_signature_.get(), FM4_HLSL(scaled_resolve_downscale_box_cs));
      if (!seed_pipeline_ || !downscale_pipeline_ || !downscale_box_pipeline_) return false;
    }
  }
  unswap_pipeline_ = compute(transfer_root_signature_.get(), FM4_HLSL(edram_unswap_cs));
  if (!unswap_pipeline_) return false;
  fill_pipeline_ = compute(transfer_root_signature_.get(), FM4_HLSL(edram_fill_cs));
  if (!fill_pipeline_) return false;
  for (const auto& p : dump_pipelines_) {
    if (!p) return false;
  }
  for (const auto& p : resolve_pipelines_) {
    if (!p) return false;
  }
  clamp_signed_16_pipeline_ =
      compute(resolve_root_signature_.get(), FM4_HLSL(resolve_clamp_signed_16_cs));
#undef FM4_SHADER
#undef FM4_HLSL
  if (!clear_pipelines_[0] || !clear_pipelines_[1] || !clamp_signed_16_pipeline_) return false;
  // The load pipelines were built at first use on the draw thread (44-54 a session, ~2 ms each
  // with a warm driver cache): built ahead now, while the game starts.
  load_prebuild_ = std::thread([this] { PrebuildLoadPipelines(); });
  return true;
}

Edram::~Edram() {
  stop_prebuild_.store(true, std::memory_order_relaxed);
  if (load_prebuild_.joinable()) load_prebuild_.join();
}

void Edram::SetSamplePositions(gfx::CommandList* list, uint32_t samples_log2) {
  const bool xenos_2x = samples_log2 == 1 && programmable_sample_positions_;
  if (xenos_2x == xenos_2x_positions_) return;
  if (xenos_2x) {
    // Host sample 1 is guest sample 0 (draw_util::GetD3D10SampleIndexForGuest2xMSAA), in 1/16 px.
    const gfx::SamplePosition positions[2] = {{2, 6}, {-2, -6}};
    list->SetSamplePositions(2, 1, positions);
  } else {
    list->SetSamplePositions(0, 0, nullptr);
  }
  xenos_2x_positions_ = xenos_2x;
}
void Edram::CopyViews(gfx::CpuDescriptor destination, uint32_t index, uint32_t count) {
  device_.CopyDescriptors(count, destination, CpuView(index), gfx::DescriptorHeapType::kViews);
}

void Edram::PrepareSharedMemoryViews(gfx::Resource* shared_memory) {
  if (cpu_views_shared_memory_ == shared_memory) return;
  cpu_views_shared_memory_ = shared_memory;
  for (uint32_t log2 = 0; log2 < 5; ++log2) {
    const gfx::ViewDesc uav =
        BufferView(UintPow2Format(log2), 0, kSharedMemoryBytes >> std::max(log2, 2u));
    device_.CreateUnorderedAccessView(shared_memory, &uav, CpuView(kViewSharedUav + log2));
  }
  const gfx::ViewDesc dwords = BufferView(Format::kR32Uint, 0, kSharedMemoryBytes / 4);
  device_.CreateUnorderedAccessView(shared_memory, &dwords, CpuView(kViewSharedClampUav));
  const gfx::ViewDesc raw = RawView(kSharedMemoryBytes / 4);
  device_.CreateUnorderedAccessView(shared_memory, &raw, CpuView(kViewSharedRawUav));
}

bool Edram::UnswapDepthSpan(gfx::CommandList* list, ViewAllocator allocate, void* context,
                            const draw_util::ResolveEdramInfo& edram_info,
                            const draw_util::ResolveInfo& info) {
  if (!unswapped_) {
    unswapped_ = device_.CreateBuffer(
        {edram_bytes_, gfx::HeapType::kDefault, true, ResourceState::kUnorderedAccess});
    if (!unswapped_) return false;
    unswapped_state_ = ResourceState::kUnorderedAccess;
    const gfx::ViewDesc raw = RawView(edram_bytes_ / 4);
    device_.CreateUnorderedAccessView(unswapped_.get(), &raw, CpuView(kViewUnswappedRawUav));
    device_.CreateShaderResourceView(unswapped_.get(), &raw, CpuView(kViewUnswappedRawSrv));
    for (uint32_t log2 = 0; log2 < 5; ++log2) {
      const gfx::ViewDesc typed =
          BufferView(UintPow2Format(log2), 0, edram_bytes_ >> std::max(log2, 2u));
      device_.CreateShaderResourceView(unswapped_.get(), &typed, CpuView(kViewUnswappedTypedSrv + log2));
    }
  }
  uint32_t base, row_length, rows;
  draw_util::GetResolveEdramTileSpan(edram_info, info.coordinate_info, info.height_div_8, base,
                                     row_length, rows);
  if (!row_length || !rows) return true;
  const DescriptorRange views = AllocateViews(list, allocate, context, 3, nullptr);
  CopyViews(views.cpu, kViewEdramRawSrv, 1);
  CopyViews({views.cpu.ptr + view_size_}, kViewEdramRawSrv, 1);
  CopyViews({views.cpu.ptr + 2 * view_size_}, kViewUnswappedRawUav, 1);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kNonPixelShaderResource);
  gfx::Transition(list, unswapped_.get(), unswapped_state_, ResourceState::kUnorderedAccess);
  const uint32_t constants[8] = {base, edram_info.pitch_tiles, row_length, rows, 0,
                                 (scale_.layout_x() << 12) | (scale_.layout_y() << 15), 0, 0};
  list->SetComputeRootSignature(transfer_root_signature_.get());
  list->SetPipelineState(unswap_pipeline_.get());
  list->SetComputeRoot32BitConstants(0, 8, constants, 0);
  list->SetComputeRootDescriptorTable(1, views.gpu);
  // 1280 * scale area dwords per tile, 64 per group.
  list->Dispatch(row_length * rows, 20 * scale_.area(), 1);
  gfx::Transition(list, unswapped_.get(), unswapped_state_, ResourceState::kNonPixelShaderResource);
  return true;
}

Edram::RenderTarget* Edram::DirectSource(const draw_util::ResolveEdramInfo& edram_info,
                                         uint32_t base, uint32_t row_length, uint32_t rows) {
  if (!direct_copies_ || !row_length || !rows || row_length > edram_info.pitch_tiles) return nullptr;
  const int32_t owner = owner_[base & (kTileCount - 1)];
  if (owner == kOwnerEdram) return nullptr;
  RenderTarget& rt = *render_targets_[owner];
  if (rt.released || !rt.resource || rt.depth != (edram_info.is_depth != 0) ||
      rt.samples_log2 != uint32_t(edram_info.msaa_samples) ||
      rt.pitch_tiles != edram_info.pitch_tiles || rt.is_64bpp != (edram_info.format_is_64bpp != 0)) {
    return nullptr;
  }
  const uint32_t storage =
      rt.depth ? edram_info.format
               : uint32_t(xenos::GetStorageColorFormat(xenos::ColorRenderTargetFormat(edram_info.format)));
  if (storage != rt.format) return nullptr;
  // The span within the render target: its rows inside the rows it holds (what lies past them was
  // never drawn into it), none wrapping into the next row.
  const uint32_t relative = (base - rt.base) & (kTileCount - 1);
  const uint32_t row_pixels = 16u >> (rt.samples_log2 >= 1 ? 1 : 0);
  if (relative % rt.pitch_tiles + row_length > rt.pitch_tiles ||
      (relative / rt.pitch_tiles + rows) * row_pixels > rt.height) {
    return nullptr;
  }
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t t = 0; t < row_length; ++t) {
      // An oversized target's tiles past those tracked are its own (SetOversized).
      if (rt.oversized && relative + r * edram_info.pitch_tiles + t >= rt.tracked_tiles) continue;
      if (owner_[(base + r * edram_info.pitch_tiles + t) & (kTileCount - 1)] != owner) return nullptr;
    }
  }
  return &rt;
}

int Edram::SpecialisedIndex(const RenderTarget& rt, size_t kind,
                            const draw_util::ResolveCopyShaderConstants& constants,
                            const Textures::HostTexture* host) const {
  // At scale 1 from a 32bpp target, with every value the variant fixes: the render target's format and
  // sample count, the resolve's EDRAM format (32bpp) and sample count, the destination format where the
  // copy reads it, the sample selection and the host texture's format.
  if (!specialised_ || scale_.scaled() || rt.is_64bpp) return -1;
  const auto& d = constants.dest_relative;
  if (d.edram_info.format_is_64bpp || uint32_t(d.edram_info.msaa_samples) != rt.samples_log2) return -1;
  for (size_t i = 0; i < std::size(shaders::kEdramResolveSpecialised); ++i) {
    const shaders::EdramResolveSpecialised& s = shaders::kEdramResolveSpecialised[i];
    if (s.kind == kind && s.depth == uint32_t(rt.depth) && s.samples_log2 == rt.samples_log2 &&
        s.source_format == rt.format && s.edram_format == uint32_t(d.edram_info.format) &&
        (s.dest_format == UINT32_MAX || s.dest_format == uint32_t(d.dest_info.copy_dest_format)) &&
        s.sample_select == uint32_t(d.dest_coordinate_info.copy_sample_select) &&
        s.host == uint32_t(host != nullptr) && (!host || s.host_format == host->format_bits)) {
      return int(i);
    }
  }
  return -1;
}

bool Edram::DirectCopy(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                       draw_util::ResolveCopyShaderIndex shader,
                       const draw_util::ResolveCopyShaderConstants& constants,
                       uint32_t destination_view, gfx::Resource* destination,
                       const gfx::ViewDesc* destination_desc, uint32_t groups_x, uint32_t groups_y,
                       const Textures::HostTexture* host) {
  const size_t kind = size_t(shader);
  if (kind >= std::size(direct_pipelines_) || (rt.depth && kind > 1)) return false;
  if (host && !HostCopy(shader)) host = nullptr;
  const size_t host_kind = kind == 6 ? 2 : kind;
  gfx::PipelineLayout* const layout = host ? host_root_signature_.get() : direct_root_signature_.get();
  gfx::Pipeline* pipeline = nullptr;
  if (const int index = SpecialisedIndex(rt, kind, constants, host); index >= 0) {
    gfx::Ref<gfx::Pipeline>& specialised = specialised_pipelines_[size_t(index)];
    if (!specialised) {
      const shaders::EdramResolveSpecialised& s = shaders::kEdramResolveSpecialised[index];
      specialised = device_.CreateComputePipeline(
          layout, gfx::ShaderCode{s.dxil, size_t(s.dxil_size), s.spirv, size_t(s.spirv_size)});
    }
    pipeline = specialised.get();
    if (pipeline) ++stats_.specialised_resolves;
  }
  if (!pipeline) {
    gfx::Ref<gfx::Pipeline>& general = host ? host_pipelines_[host_kind][rt.depth][rt.samples_log2 != 0]
                                            : direct_pipelines_[kind][rt.depth][rt.samples_log2 != 0];
    if (!general) {
      // The table's scaled column: 0 none, 1 whole, 2 rational (FRACTIONAL).
      const uint32_t scaled = fractional_ ? 2u : uint32_t(scale_.scaled());
      for (const shaders::EdramResolveShader& s : shaders::kEdramResolveShaders) {
        if (s.kind == kind && s.scaled == scaled && s.depth == uint32_t(rt.depth) &&
            s.msaa == uint32_t(rt.samples_log2 != 0) && s.host == uint32_t(host != nullptr)) {
          general = device_.CreateComputePipeline(
              layout, gfx::ShaderCode{s.dxil, size_t(s.dxil_size), s.spirv, size_t(s.spirv_size)});
          break;
        }
      }
    }
    pipeline = general.get();
    if (!pipeline) return false;
  }
  const DescriptorRange views = AllocateViews(list, allocate, context, host ? 4 : 3, &rt);
  CopyViews(views.cpu, kViewRenderTargets + 2 * rt.index, 2);
  if (destination) {
    device_.CreateUnorderedAccessView(destination, destination_desc, {views.cpu.ptr + 2 * view_size_});
  } else {
    CopyViews({views.cpu.ptr + 2 * view_size_}, destination_view, 1);
  }
  if (host) {
    gfx::ViewDesc uav;
    uav.format = host->view_format;
    uav.dimension = gfx::ViewDimension::kTexture2D;
    device_.CreateUnorderedAccessView(host->resource, &uav, {views.cpu.ptr + 3 * view_size_});
    gfx::Transition(list, host->resource, *host->state, ResourceState::kUnorderedAccess);
  }
  SetSamplePositions(list, rt.samples_log2);
  gfx::Transition(list, rt.resource.get(), rt.state,
                  rt.depth ? ResourceState::kNonPixelShaderResource | ResourceState::kDepthRead
                           : ResourceState::kNonPixelShaderResource);
  uint32_t values[8 + sizeof(constants) / sizeof(uint32_t) + 4 + 5] = {};
  const auto transfer = TransferConstants(rt, 0, 0);
  std::copy(transfer.begin(), transfer.begin() + 8, values);
  if (rt.oversized) values[5] |= 1u << 5;  // edram_resolve.hlsl: addresses past the EDRAM, no wrap
  std::memcpy(values + 8, &constants, sizeof(constants));
  const size_t host_values = 8 + sizeof(constants) / sizeof(uint32_t);
  if (host) {
    values[host_values] = host->origin_x | (host->origin_y << 16);
    values[host_values + 1] = host->width | (host->height << 16);
    values[host_values + 2] = host->format_bits;
    values[host_values + 3] = 0;
  }
  uint32_t value_count = uint32_t(host ? host_values + 4 : host_values);
  if (fractional_) {
    // edram.hlsli FRACTIONAL: the HOST_DEST fields always, host_origin the destination base's guest
    // texel on its texture (each slot's host texel is made from it); the ratio; the source
    // rectangle's origin on its surface; flags bit 7 the destination's unused rows left out.
    if (DestRowsSparse()) values[5] |= 0x80u;
    values[host_values] = resolve_dest_origin_;
    values[host_values + 3] = copy_host_rows_;
    values[host_values + 4] = FractionRatio();
    values[host_values + 5] = copy_surface_origin_;
    values[host_values + 6] = transfer[10];  // the render target's rational raster, if any
    values[host_values + 7] = transfer[11];
    values[host_values + 8] = transfer[12];
    value_count = uint32_t(host_values + 9);
  }
  list->SetComputeRootSignature(layout);
  list->SetPipelineState(pipeline);
  list->SetComputeRoot32BitConstants(0, value_count, values, 0);
  list->SetComputeRootDescriptorTable(1, views.gpu);
  list->Dispatch(groups_x, groups_y, 1);
  // The texture is read by the draws after the resolve.
  if (host) gfx::Transition(list, host->resource, *host->state, ResourceState::kAllShaderResource);
  return true;
}

bool Edram::ScaledCopy(gfx::CommandList* list, ViewAllocator allocate, void* context,
                       const draw_util::ResolveInfo& info, draw_util::ResolveCopyShaderIndex shader,
                       const draw_util::ResolveCopyShaderConstants& constants, uint32_t groups_x,
                       uint32_t groups_y, bool unswapped_source, RenderTarget* direct,
                       const Textures::HostTexture* host) {
  using Index = draw_util::ResolveCopyShaderIndex;
  // Texel size of the destination (the unit of the scaled layout).
  uint32_t texel_bytes_log2;
  switch (shader) {
    case Index::kFull8bpp: texel_bytes_log2 = 0; break;
    case Index::kFull16bpp: texel_bytes_log2 = 1; break;
    case Index::kFast64bpp1x2xMSAA:
    case Index::kFast64bpp4xMSAA:
    case Index::kFull64bpp: texel_bytes_log2 = 3; break;
    case Index::kFull128bpp: texel_bytes_log2 = 4; break;
    default: texel_bytes_log2 = 2; break;
  }
  // The destination's extent in the scaled store, from the base (where the copy's view starts)
  // to the end of what the copy may write.
  const uint32_t base = info.copy_dest_base & 0x1FFFFFFF;
  const uint32_t extent_start = info.copy_dest_extent_start & 0x1FFFFFFF;
  const uint32_t extent_end = extent_start + info.copy_dest_extent_length;
  ScaledResolves::Extent* extent =
      scaled_resolves_ ? scaled_resolves_->Acquire(list, std::min(base, extent_start), extent_end)
                       : nullptr;
  if (!extent) return false;
  scaled_resolves_->Transition(list, *extent, gfx::ResourceState::kUnorderedAccess);
  const uint32_t origin = extent->start;
  const uint32_t area = scale_.area();
  const uint64_t extent_bytes = uint64_t(extent->end - extent->start) * area;

  const DescriptorRange raw_views = allocate(context, 2);
  const gfx::ViewDesc raw = RawView(uint32_t(extent_bytes / 4));
  device_.CreateUnorderedAccessView(extent->buffer.get(), &raw, raw_views.cpu);
  CopyViews({raw_views.cpu.ptr + view_size_}, kViewSharedRawUav, 1);
  const gfx::Barrier uav_barrier = gfx::Barrier::Uav(nullptr);  // every UAV (the extent, shared memory)
  // The 1x copy of color: the average of each guest texel's host texels where a decoder exists
  // for the format (at the texel size the copy wrote); depth and the rest: the middle one.
  uint32_t box_format = 0;
  if (!info.IsCopyingDepth()) {
    struct BoxFormat {
      xenos::ColorFormat format;
      uint32_t box, texel_bytes_log2;
    };
    static constexpr BoxFormat kBoxFormats[] = {
        {xenos::ColorFormat::k_8_8_8_8, 1, 2},        {xenos::ColorFormat::k_2_10_10_10, 2, 2},
        {xenos::ColorFormat::k_8_8, 3, 1},            {xenos::ColorFormat::k_16_16_FLOAT, 4, 2},
        {xenos::ColorFormat::k_16_16_16_16_FLOAT, 5, 3}, {xenos::ColorFormat::k_32_FLOAT, 6, 2},
    };
    for (const BoxFormat& f : kBoxFormats) {
      if (f.format == info.copy_dest_info.copy_dest_format && f.texel_bytes_log2 == texel_bytes_log2) {
        box_format = f.box;
      }
    }
  }
  // scaled_resolve.hlsl's seed copies a guest texel into every slot of its layout's block (at a
  // rational scale too); its point and box downscales read the middle slot or all of them, whole
  // scales only (a rational scale's is scaled_fraction.hlsl's, by the rectangle's texels).
  const uint32_t sx = scale_.layout_x(), sy = scale_.layout_y();
  uint32_t scaled_constants[8] = {0, 0, origin, texel_bytes_log2, sx | (sy << 8),
                                  (sx >> 1) | ((sy >> 1) << 8), box_format,
                                  uint32_t(info.copy_dest_info.copy_dest_endian)};
  // The copy's constants as the FRACTIONAL shaders take them.
  draw_util::ResolveCopyShaderConstants copy_constants = constants;
  if (fractional_) {
    const draw_util::ResolveEdramInfo& edram_info =
        info.IsCopyingDepth() ? info.depth_edram_info : info.color_edram_info;
    copy_surface_origin_ = ResolveSurfaceOrigin(
        info, edram_info, info.IsCopyingDepth() ? info.depth_original_base : info.color_original_base);
    // The half-pixel fill is the rasterization's gap at the scale; render targets at 1x (replicate)
    // leave none, and at a rational scale the fill would take the next guest row's pixel.
    if (scale_.replicate) copy_constants.dest_relative.edram_info.fill_half_pixel_offset = 0;
    // The destination's unused rows left out: the copy runs over its host rows only (edram_resolve.hlsl).
    if (DestRowsSparse()) {
      const uint32_t first = (resolve_dest_origin_ >> 16) +
                             (uint32_t(info.copy_dest_coordinate_info.offset_y_div_8) << 3);
      copy_host_rows_ = scale_.y.Host(first + (info.height_div_8 << 3)) - scale_.y.Host(first);
      groups_y = (copy_host_rows_ + 7) / 8;  // 8 rows a group (every copy kind)
    }
  }
  // Guest units [start, end) of the extent, in dispatches of at most 65535 groups of 64 threads.
  auto run = [&](gfx::Pipeline* pipeline, uint32_t start, uint32_t end,
                 uint32_t threads_per_unit) {
    const uint32_t unit_first = (start - origin) >> 4, unit_end = (end - origin + 15) >> 4;
    list->SetComputeRootSignature(scaled_root_signature_.get());
    list->SetPipelineState(pipeline);
    list->SetComputeRootDescriptorTable(1, raw_views.gpu);
    const uint32_t chunk = 65535u * 64 / threads_per_unit;
    for (uint32_t first = unit_first; first < unit_end; first += chunk) {
      scaled_constants[0] = first;
      scaled_constants[1] = std::min(unit_end - first, chunk);
      list->SetComputeRoot32BitConstants(0, 8, scaled_constants, 0);
      list->Dispatch((scaled_constants[1] * threads_per_unit + 63) / 64, 1, 1);
    }
  };

  // Pages the copy and the downscale touch that hold no scaled bytes of this texel size: from the
  // guest bytes (the copy writes only its rectangle).
  const auto invalid = scaled_resolves_->InvalidRuns(*extent, extent_start, extent_end, texel_bytes_log2);
  if (!invalid.empty()) {
    const gfx::GpuPassTagScope seed_tag(list, gfx::GpuTagsOn() ? gfx::GpuTag("resolve seed") : list->pass_tag());
    for (const auto& [start, end] : invalid) run(seed_pipeline_.get(), start, end, area);
    list->ResourceBarrier(1, &uav_barrier);
  }
  scaled_resolves_->MarkValid(*extent, extent_start, extent_end, texel_bytes_log2);

  // The copy, into a typed view of the extent starting at the destination base.
  const draw_util::ResolveCopyShaderInfo& shader_info = draw_util::resolve_copy_shader_info[size_t(shader)];
  const uint32_t dest_log2 = std::min(uint32_t(shader_info.dest_bpe_log2), 4u);
  const DescriptorRange views = allocate(context, 2);
  const uint64_t first_element = (uint64_t(base - origin) * area) >> dest_log2;
  const gfx::ViewDesc uav = BufferView(UintPow2Format(dest_log2), first_element,
                                       uint32_t((extent_bytes >> dest_log2) - first_element));
  device_.CreateUnorderedAccessView(extent->buffer.get(), &uav, views.cpu);
  if (direct) {
    if (!DirectCopy(list, allocate, context, *direct, shader, copy_constants, 0, extent->buffer.get(), &uav,
                    groups_x, groups_y, host)) {
      return false;
    }
  } else if (fractional_) {
    // From the EDRAM buffer by edram_resolve.hlsl BUFFER_SOURCE: the direct copies' layout and
    // constants with no render target (t0 the buffer, raw; t1 unused), rows of unused slots left out.
    const DescriptorRange buffer_views = AllocateViews(list, allocate, context, 3, nullptr);
    const uint32_t source = unswapped_source ? kViewUnswappedRawSrv : kViewEdramRawSrv;
    CopyViews(buffer_views.cpu, source, 1);
    CopyViews({buffer_views.cpu.ptr + view_size_}, source, 1);
    device_.CreateUnorderedAccessView(extent->buffer.get(), &uav, {buffer_views.cpu.ptr + 2 * view_size_});
    uint32_t values[8 + sizeof(constants) / sizeof(uint32_t) + 4 + 5] = {};
    values[5] = (scale_.layout_x() << 12) | (scale_.layout_y() << 15) | (DestRowsSparse() ? 0x80u : 0u);
    std::memcpy(values + 8, &copy_constants, sizeof(copy_constants));
    const size_t host_values = 8 + sizeof(constants) / sizeof(uint32_t);
    values[host_values] = resolve_dest_origin_;
    values[host_values + 3] = copy_host_rows_;
    values[host_values + 4] = FractionRatio();
    values[host_values + 5] = copy_surface_origin_;
    list->SetComputeRootSignature(direct_root_signature_.get());
    list->SetPipelineState(buffer_pipelines_[size_t(shader)].get());
    list->SetComputeRoot32BitConstants(0, uint32_t(host_values + 9), values, 0);
    list->SetComputeRootDescriptorTable(1, buffer_views.gpu);
    list->Dispatch(groups_x, groups_y, 1);
    ++stats_.buffer_resolves;
  } else {
    CopyViews({views.cpu.ptr + view_size_}, SourceView(shader_info, unswapped_source), 1);
    list->SetComputeRootSignature(resolve_root_signature_.get());
    list->SetPipelineState(resolve_pipelines_[size_t(shader)].get());
    list->SetComputeRoot32BitConstants(0, sizeof(constants.dest_relative) / sizeof(uint32_t),
                                       &constants.dest_relative, 0);
    list->SetComputeRootDescriptorTable(1, views.gpu);
    list->SetComputeRootDescriptorTable(2, gfx::GpuDescriptor{views.gpu.ptr + view_size_});
    list->Dispatch(groups_x, groups_y, 1);
  }
  list->ResourceBarrier(1, &uav_barrier);

  // Signed 16-bit integers: clamped in the scaled bytes too (textures load them from here).
  if (info.clamp_signed_integer_16) {
    const DescriptorRange clamp_view = allocate(context, 1);
    const gfx::ViewDesc dwords = BufferView(Format::kR32Uint, 0, uint32_t(extent_bytes / 4));
    device_.CreateUnorderedAccessView(extent->buffer.get(), &dwords, clamp_view.cpu);
    // Its own layout's (a direct copy before it bound another).
    list->SetComputeRootSignature(resolve_root_signature_.get());
    list->SetPipelineState(clamp_signed_16_pipeline_.get());
    list->SetComputeRootDescriptorTable(1, clamp_view.gpu);
    const xenos::Endian128 endian = info.copy_dest_info.copy_dest_endian;
    const uint32_t byte_swapped =
        uint32_t(endian != xenos::Endian128::kNone && endian != xenos::Endian128::k16in32);
    const uint32_t dword_end = uint32_t((uint64_t(extent_end - origin) * area) >> 2);
    for (uint32_t first = uint32_t((uint64_t(extent_start - origin) * area) >> 2); first < dword_end;
         first += 65535 * 64) {
      const uint32_t clamp_constants[] = {first, std::min(dword_end - first, 65535u * 64), byte_swapped};
      list->SetComputeRoot32BitConstants(0, 3, clamp_constants, 0);
      list->Dispatch((clamp_constants[1] + 63) / 64, 1, 1);
    }
    list->ResourceBarrier(1, &uav_barrier);
  }

  // Back to guest bytes. FM4_DEBUG_GPU_TAGS: its time apart from the copy's.
  const gfx::GpuPassTagScope downscale_tag(list, gfx::GpuTagsOn() ? gfx::GpuTag("resolve 1x copy") : list->pass_tag());
  if (fractional_) {
    // scaled_fraction.hlsl downscale: the rectangle's texels, from their used slots (the rest of
    // the extent holds what the guest bytes there already are).
    const uint32_t width = uint32_t(info.coordinate_info.width_div_8) << 3, height = info.height_div_8 << 3;
    const uint32_t run_log2 = std::min(4u - texel_bytes_log2, 3u);
    const uint32_t downscale_constants[16] = {
        FractionRatio(),
        scale_.layout_x() | (scale_.layout_y() << 8),
        texel_bytes_log2,
        base - origin,
        info.copy_dest_info.value,
        info.copy_dest_coordinate_info.packed,
        width | (height << 16),
        resolve_dest_origin_,
        base,
        box_format,
        0, 0, 0, 0, 0, 0};
    list->SetComputeRootSignature(fraction_downscale_root_signature_.get());
    list->SetPipelineState(fraction_downscale_pipeline_.get());
    list->SetComputeRootDescriptorTable(1, raw_views.gpu);
    list->SetComputeRoot32BitConstants(0, 16, downscale_constants, 0);
    list->Dispatch((((width + (1u << run_log2) - 1) >> run_log2) + 7) / 8, (height + 7) / 8, 1);
  } else {
    run(box_format ? downscale_box_pipeline_.get() : downscale_pipeline_.get(), extent_start,
        extent_end, 1);
  }
  list->ResourceBarrier(1, &uav_barrier);
  return true;
}

void Edram::PrepareRows(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t base,
                        uint32_t row_length, uint32_t rows, uint32_t pitch, uint32_t samples_log2,
                        uint32_t surface_base, uint32_t surface_pitch) {
  if (!fractional_ || !sparse_rows_) return;  // no tile is left sparse then
  bool wrote = false;
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t t = 0; t < row_length;) {
      const uint32_t tile = (base + r * pitch + t) & (kTileCount - 1);
      const uint8_t writer = sparse_[tile];
      if (!writer || writer == RowKey(samples_log2, surface_base, surface_pitch, tile)) {
        ++t;
        continue;
      }
      // A run along the row of tiles left sparse by the same layout, read in another.
      uint32_t run = 1;
      while (t + run < row_length) {
        const uint32_t next = (tile + run) & (kTileCount - 1);
        if (sparse_[next] != writer || writer == RowKey(samples_log2, surface_base, surface_pitch, next)) break;
        ++run;
      }
      const GpuPassScope pass_scope(list, GpuPass::kEdramStore);
      if (!wrote) {
        ++state_epoch_;
        gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
      }
      const DescriptorRange views = AllocateViews(list, allocate, context, 3, nullptr);
      CopyViews(views.cpu, kViewEdramRawSrv, 1);
      CopyViews({views.cpu.ptr + view_size_}, kViewEdramRawSrv, 1);
      CopyViews({views.cpu.ptr + 2 * view_size_}, kViewEdramRawUav, 1);
      const uint32_t constants[10] = {tile, run, run, 1, uint32_t(writer - 1),
                                      (scale_.layout_x() << 12) | (scale_.layout_y() << 15), 0, 0,
                                      FractionRatio(), 0};
      list->SetComputeRootSignature(transfer_root_signature_.get());
      list->SetPipelineState(fill_rows_pipeline_.get());
      list->SetComputeRoot32BitConstants(0, 10, constants, 0);
      list->SetComputeRootDescriptorTable(1, views.gpu);
      list->Dispatch(run, 20 * scale_.area(), 1);
      for (uint32_t k = 0; k < run; ++k) sparse_[(tile + k) & (kTileCount - 1)] = 0;
      if (trace_) std::printf("  edram rows filled: tiles %u+%u (layout %u)\n", tile, run, uint32_t(writer - 1));
      stats_.sparse_filled_tiles += run;
      wrote = true;
      t += run;
    }
  }
  if (wrote) UavBarrier(list);
}

uint32_t Edram::ResolveSurfaceOrigin(const draw_util::ResolveInfo& info,
                                     const draw_util::ResolveEdramInfo& edram_info, uint32_t original_base) {
  // draw_util::GetResolveInfo: the resolve's base is the surface's moved by whole tiles of 80 x 16
  // 32bpp samples (twice the tiles at 64bpp), its offset within that tile in pixels.
  const uint32_t is_64bpp = edram_info.format_is_64bpp;
  const uint32_t offset = ((uint32_t(edram_info.base_tiles) - original_base) & (kTileCount - 1)) >> is_64bpp;
  const uint32_t pitch = std::max(uint32_t(edram_info.pitch_tiles) >> is_64bpp, 1u);
  const uint32_t samples = uint32_t(edram_info.msaa_samples);
  const uint32_t tile_width = 80u >> (samples >= 2 ? 1 : 0), tile_height = 16u >> (samples >= 1 ? 1 : 0);
  const uint32_t x = (offset % pitch) * tile_width + (uint32_t(info.coordinate_info.edram_offset_x_div_8) << 3);
  const uint32_t y = (offset / pitch) * tile_height + (uint32_t(info.coordinate_info.edram_offset_y_div_8) << 3);
  return (x & 0xFFFF) | (y << 16);
}
void Edram::UavBarrier(gfx::CommandList* list) {
  const gfx::Barrier barrier = gfx::Barrier::Uav(edram_.get());
  list->ResourceBarrier(1, &barrier);
}

Edram::RenderTarget* Edram::Find(bool depth, uint32_t base, uint32_t format, uint32_t samples_log2) {
  // Several pitches can share a base and format: the most recently bound one.
  RenderTarget* found = nullptr;
  for (const auto& rt : render_targets_) {
    if (rt->depth == depth && rt->base == base && rt->format == format && !rt->released &&
        rt->samples_log2 == samples_log2 && (!found || rt->bound_epoch > found->bound_epoch)) {
      found = rt.get();
    }
  }
  return found;
}

bool Edram::CreateResource(RenderTarget& rt, bool first) {
  gfx::TextureDesc desc;
  desc.format = rt.depth ? GetDepthFormats(xenos::DepthRenderTargetFormat(rt.format)).resource
                         : GetColorFormats(xenos::ColorRenderTargetFormat(rt.format)).resource;
  if (desc.format == Format::kUnknown) return false;
  desc.width = rt.host_width;
  desc.height = rt.host_height;
  desc.samples = 1u << rt.samples_log2;
  desc.usage = rt.depth ? gfx::kTextureDepthStencil : gfx::kTextureRenderTarget;
  gfx::ClearValue clear;
  clear.format = rt.draw_format;
  rt.state = rt.depth ? ResourceState::kDepthWrite : ResourceState::kRenderTarget;
  rt.resource = device_.CreateTexture(desc, rt.state, &clear);
  if (!rt.resource) return false;
  // The recording worker reads a view slot when it replays the bind or clear that names it: what was
  // recorded before a growth would draw into the new resource instead, and be missing from what is
  // copied out of the old one (decals of a car's livery; seen on Vulkan, Direct3D 12 reads them alike).
  if (!first && list_) list_->WaitReplayed();
  const bool msaa = rt.samples_log2 != 0;
  gfx::ViewDesc view;
  view.dimension = msaa ? gfx::ViewDimension::kTexture2DMS : gfx::ViewDimension::kTexture2D;
  if (rt.depth) {
    if (first) {
      rt.draw_view = {device_.CpuStart(dsv_heap_.get()).ptr + uint64_t(dsvs_used_++) * dsv_size_};
    }
    view.format = rt.draw_format;
    device_.CreateDepthStencilView(rt.resource.get(), &view, rt.draw_view);
    rt.load_view = rt.draw_view;
  } else {
    if (first) {
      const uint64_t start = device_.CpuStart(rtv_heap_.get()).ptr;
      rt.draw_view = {start + uint64_t(rtvs_used_++) * rtv_size_};
      rt.load_view = {start + uint64_t(rtvs_used_++) * rtv_size_};
    }
    view.format = rt.draw_format;
    device_.CreateRenderTargetView(rt.resource.get(), &view, rt.draw_view);
    view.format = rt.uint_format;
    device_.CreateRenderTargetView(rt.resource.get(), &view, rt.load_view);
  }
  // The shader resource views its dumps read: depth and stencil, or the UINT view twice.
  {
    const gfx::CpuDescriptor srvs = CpuView(kViewRenderTargets + 2 * rt.index);
    const gfx::CpuDescriptor second = {srvs.ptr + view_size_};
    view.mip_levels = 1;
    if (rt.depth) {
      const DepthFormats formats = GetDepthFormats(xenos::DepthRenderTargetFormat(rt.format));
      view.format = formats.depth;
      device_.CreateShaderResourceView(rt.resource.get(), &view, srvs);
      view.format = formats.stencil;
      if (!msaa) view.plane = 1;
      device_.CreateShaderResourceView(rt.resource.get(), &view, second);
    } else {
      view.format = rt.uint_format;
      device_.CreateShaderResourceView(rt.resource.get(), &view, srvs);
      device_.CreateShaderResourceView(rt.resource.get(), &view, second);
    }
  }
  return true;
}

uint64_t Edram::ReleaseIdle(uint32_t max_age, const std::vector<const RenderTarget*>& keep,
                            std::vector<gfx::Ref<gfx::Resource>>* releases) {
  std::vector<bool> owns(render_targets_.size(), false);
  for (const int32_t owner : owner_) {
    if (owner >= 0 && size_t(owner) < owns.size()) owns[size_t(owner)] = true;
  }
  uint64_t bytes = 0;
  for (const auto& rt : render_targets_) {
    if (rt->released || !rt->resource || owns[rt->index] || rt->last_used + max_age >= seconds_ ||
        std::find(keep.begin(), keep.end(), rt.get()) != keep.end()) {
      continue;
    }
    bytes += device_.TextureBytes(device_.TextureDescOf(rt->resource.get()));
    releases->push_back(std::move(rt->resource));
    rt->released = true;
    rt->pending_clear = false;  // its contents go with the resource
    rt->own_serials.clear();
    // What it held is no longer its own: a new resource starts as a new render target does.
    rt->bound_epoch = 0;
    rt->bound_length = 0;
    rt->cleared = false;
    rt->constant_rows[0] = rt->constant_rows[1] = 0;
    rt->constant_columns[0] = rt->constant_columns[1] = 0;
  }
  return bytes;
}

uint32_t Edram::FitHeight(const RenderTarget& rt, uint32_t rows) const {
  if (full_height_) return rt.max_height;
  return std::min(rt.max_height, std::max((rows + kFitRows - 1) / kFitRows, 1u) * kFitRows);
}

bool Edram::Fit(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                uint32_t rows) {
  if (std::min(rows, rt.max_height) <= rt.height) return true;
  ++content_serial_;
  const uint32_t height = FitHeight(rt, rows);
  if (rt.released || !rt.resource) {  // made at the new size when next looked up
    rt.height = height;
    rt.host_height = rt.raster_y.Host(height);
    return true;
  }
  bool owns = false;
  for (uint32_t t = 0; t < kTileCount && !owns; ++t) owns = owner_[t] == int32_t(rt.index);
  // Owned contents are the newest of their tiles. A single-sampled colour target's are copied into
  // the new resource; a copy of a depth or multisampled resource must be of the whole subresource
  // at the same size (another size copies nothing usable, with no error), so those go to the EDRAM
  // buffer first and the new resource loads them like any target taking the tiles over. Without
  // a list (or views for the dumps) the target keeps its size (a draw past it is clipped, as one
  // past max_height is).
  if (owns && (rt.depth || rt.samples_log2)) {
    if (!list || !allocate) return true;
    for (uint32_t t = 0; t < kTileCount;) {
      const uint32_t tile = (rt.base + t) & (kTileCount - 1);
      if (owner_[tile] != int32_t(rt.index)) {
        ++t;
        continue;
      }
      uint32_t run = 1;
      while (t + run < kTileCount && owner_[(tile + run) & (kTileCount - 1)] == int32_t(rt.index)) ++run;
      MakeEdramCurrent(list, allocate, context, tile, run);
      for (uint32_t k = 0; k < run; ++k) owner_[(tile + k) & (kTileCount - 1)] = kOwnerEdram;
      t += run;
    }
    ++ownership_epoch_;
    ++stats_.grown_dumped;
    owns = false;
  }
  if (owns && !list) return true;
  // A pending clear is part of what is copied; otherwise the old contents go with the old resource.
  if (owns) {
    Settle(list, rt);
  } else {
    rt.pending_clear = false;
  }
  gfx::Ref<gfx::Resource> old = std::move(rt.resource);
  ResourceState old_state = rt.state;
  const uint32_t old_height = rt.height, old_host_height = rt.host_height;
  rt.height = height;
  rt.host_height = rt.raster_y.Host(height);
  if (!CreateResource(rt, false)) {
    rt.resource = std::move(old);
    rt.state = old_state;
    rt.height = old_height;
    rt.host_height = old_host_height;
    return false;
  }
  ++state_epoch_;  // the target's views now name the new resource: bound views are stale
  ++stats_.grown;
  if (owns) {
    // A single-sampled colour target's old rows into the new resource, as they are.
    ++stats_.grown_copied;
    const ResourceState draw_state = rt.state;
    gfx::Transition(list, old.get(), old_state, ResourceState::kCopySource);
    gfx::Transition(list, rt.resource.get(), rt.state, ResourceState::kCopyDest);
    gfx::TextureCopyLocation source, destination;
    source.resource = old.get();
    destination.resource = rt.resource.get();
    const gfx::Box box = {0, 0, 0, rt.host_width, old_host_height, 1};
    list->CopyTextureRegion(destination, 0, 0, 0, source, &box);
    gfx::Transition(list, rt.resource.get(), rt.state, draw_state);
    if (trace_) {
      std::printf("  edram grow rt%u %s: rows %u -> %u, copied\n", rt.index,
                  rt.depth ? "depth" : "color", old_height, height);
    }
  } else {
    // What it held is no longer its own (as ReleaseIdle): it starts as a new render target does.
    rt.own_serials.clear();
    rt.bound_epoch = 0;
    rt.bound_length = 0;
    rt.cleared = false;
    rt.constant_rows[0] = rt.constant_rows[1] = 0;
    rt.constant_columns[0] = rt.constant_columns[1] = 0;
    if (trace_) {
      std::printf("  edram grow rt%u %s: rows %u -> %u\n", rt.index, rt.depth ? "depth" : "color",
                  old_height, height);
    }
  }
  if (releases_) {
    releases_->push_back(std::move(old));
  } else {
    retired_.push_back(std::move(old));
  }
  return true;
}

Edram::RenderTarget* Edram::GetRenderTarget(const Binding& binding, uint32_t rows) {
  for (const RecentTarget& recent : recent_targets_) {
    if (recent.rt && recent.binding.depth == binding.depth && recent.binding.base == binding.base &&
        recent.binding.format == binding.format &&
        recent.binding.samples_log2 == binding.samples_log2 &&
        recent.binding.pitch_pixels == binding.pitch_pixels &&
        recent.binding.raster_x == binding.raster_x && recent.binding.raster_y == binding.raster_y) {
      RenderTarget& rt = *recent.rt;
      rt.last_used = seconds_;
      if (rt.released) {
        if (!CreateResource(rt, false)) return nullptr;
        rt.released = false;
      }
      return &rt;
    }
  }
  RenderTarget* rt = GetRenderTargetSlow(binding, rows);
  if (rt) {
    recent_targets_[recent_next_] = {binding, rt};
    recent_next_ = (recent_next_ + 1) % uint32_t(recent_targets_.size());
  }
  return rt;
}

Edram::RenderTarget* Edram::GetRenderTargetSlow(const Binding& binding, uint32_t rows) {
  const uint32_t storage =
      binding.depth ? binding.format
                    : uint32_t(xenos::GetStorageColorFormat(xenos::ColorRenderTargetFormat(binding.format)));
  const bool is_64bpp =
      !binding.depth && xenos::IsColorRenderTargetFormat64bpp(xenos::ColorRenderTargetFormat(storage));
  const uint32_t pitch_tiles_32 = std::max(
      xenos::GetSurfacePitchTiles(binding.pitch_pixels, xenos::MsaaSamples(binding.samples_log2), false),
      1u);
  // The raster scale: the binding's (at most the resolution scale), else the scale's.
  const Ratio raster_x = binding.raster_x ? Min(binding.raster_x, scale_.x) : scale_.raster_x();
  const Ratio raster_y = binding.raster_y ? Min(binding.raster_y, scale_.y) : scale_.raster_y();
  const std::array<uint32_t, 6> key = {uint32_t(binding.depth), binding.base, storage,
                                       binding.samples_log2, pitch_tiles_32,
                                       RasterGroup(raster_x, raster_y)};
  if (auto it = render_target_map_.find(key); it != render_target_map_.end()) {
    RenderTarget& rt = *it->second;
    rt.last_used = seconds_;
    if (rt.released) {
      if (!CreateResource(rt, false)) return nullptr;
      rt.released = false;
    }
    return &rt;
  }
  if (render_targets_.size() >= kMaxRenderTargets) return nullptr;

  auto rt = std::make_unique<RenderTarget>();
  rt->depth = binding.depth;
  rt->base = binding.base;
  rt->format = storage;
  rt->samples_log2 = binding.samples_log2;
  rt->is_64bpp = is_64bpp;
  rt->pitch_tiles = pitch_tiles_32 << uint32_t(is_64bpp);
  rt->raster_x = raster_x;
  rt->raster_y = raster_y;
  const uint32_t sx = binding.samples_log2 >= 2 ? 1 : 0, sy = binding.samples_log2 >= 1 ? 1 : 0;
  // Whole tiles: the width of the tile row; at most every row the EDRAM can hold from the base (the
  // host resource at the raster scale, within Direct3D 12's 16384), made for the rows asked for.
  rt->width = (pitch_tiles_32 * 80) >> sx;
  rt->max_height = std::min({((kTileCount + pitch_tiles_32 - 1) / pitch_tiles_32) * (16u >> sy),
                             kMaxHeight, raster_y.Guest(16384u)});  // Host(rows) <= 16384
  rt->height = FitHeight(*rt, rows);
  rt->host_width = raster_x.Host(rt->width);
  rt->host_height = raster_y.Host(rt->height);
  rt->index = uint32_t(render_targets_.size());
  Format resource_format;
  if (binding.depth) {
    const DepthFormats formats = GetDepthFormats(xenos::DepthRenderTargetFormat(storage));
    resource_format = formats.resource;
    rt->draw_format = formats.dsv;
  } else {
    const ColorFormats formats = GetColorFormats(xenos::ColorRenderTargetFormat(storage));
    resource_format = formats.resource;
    rt->draw_format = formats.draw;
    rt->uint_format = formats.uint_view;
  }
  rt->last_used = seconds_;
  if (resource_format == Format::kUnknown || !CreateResource(*rt, true)) return nullptr;
  ++stats_.render_targets;
  RenderTarget* result = rt.get();
  render_targets_.push_back(std::move(rt));
  render_target_map_.emplace(key, result);
  return result;
}

// edram.hlsli FRACTION_TABLES: the layout's dwords.
static constexpr uint32_t kFractionSlots = 65536, kFractionPixels = 32768;
static constexpr uint32_t kFractionTableDwords = 4 * kFractionSlots + 4 * kFractionPixels;

void Edram::BuildFractionTables(const ResolutionScale& scale, Ratio raster_x, Ratio raster_y, uint32_t* out) {
  // As TransferConstants says a render target's raster: the scale itself, a whole one (the block's pixels
  // spread over its host pixels), or - a rational one on either axis - both axes by position.
  const bool rational = (raster_x != scale.x || raster_y != scale.y) && (!raster_x.whole() || !raster_y.whole());
  for (uint32_t axis = 0; axis < 2; ++axis) {
    const Ratio s = axis ? scale.y : scale.x, r = axis ? raster_y : raster_x;
    const uint64_t n = axis ? scale.layout_y() : scale.layout_x();
    const Ratio t = r / s;
    const uint64_t whole = !rational && r != s ? r.WholeOnly() : 0;
    uint32_t* slot_pixel = out + axis * kFractionSlots;
    uint32_t* pixel_slot = out + 2 * kFractionSlots + axis * kFractionPixels;
    uint32_t* scale_slot = out + 2 * kFractionSlots + 2 * kFractionPixels + axis * kFractionSlots;
    uint32_t* scale_pixel_slot = out + 4 * kFractionSlots + 2 * kFractionPixels + axis * kFractionPixels;
    for (uint64_t slot = 0; slot < kFractionSlots; ++slot) {
      // The slot's host pixel: its own, or for an unused slot its block's last (RasterPixelOfSlot).
      const uint64_t g = slot / n, first = s.Host(uint32_t(g)), b = s.Host(uint32_t(g) + 1) - first;
      const uint64_t o = std::min(slot - g * n, b - 1), own = first + o;
      scale_slot[slot] = uint32_t(own) | (slot - g * n >= b ? 0x80000000u : 0u);
      slot_pixel[slot] = uint32_t(rational ? ((2 * own + 1) * t.p) / (2 * uint64_t(t.q))
                                           : whole ? g * whole + (o * whole) / b : own);
    }
    auto slot_of_host = [&](uint64_t h) {
      const uint64_t g = s.Guest(uint32_t(h));
      return g * n + (h - s.Host(uint32_t(g)));
    };
    for (uint64_t pixel = 0; pixel < kFractionPixels; ++pixel) {
      scale_pixel_slot[pixel] = uint32_t(slot_of_host(pixel));
      uint64_t slot;
      if (rational) {
        // The first host pixel whose centre lies in this pixel (SlotOfRasterPixel).
        const uint64_t twice = 2 * pixel * t.q;
        slot = slot_of_host(twice >= t.p ? (twice + t.p - 1) / (2 * uint64_t(t.p)) : 0);
      } else if (whole) {
        const uint64_t g = pixel / whole, first = s.Host(uint32_t(g)), b = s.Host(uint32_t(g) + 1) - first;
        slot = g * n + ((pixel - g * whole) * b + whole - 1) / whole;
      } else {
        slot = slot_of_host(pixel);
      }
      pixel_slot[pixel] = uint32_t(slot);
    }
  }
}

gfx::Resource* Edram::FractionTablesFor(gfx::CommandList* list, Ratio raster_x, Ratio raster_y) {
  const uint64_t key = PackScale(raster_x, raster_y);
  auto it = fraction_tables_.find(key);
  if (it == fraction_tables_.end()) {
    // Built on the CPU, copied into video memory by this list (the copy's source lives as long).
    FractionTables tables;
    const uint64_t bytes = uint64_t(kFractionTableDwords) * 4;
    tables.upload = device_.CreateBuffer({bytes, gfx::HeapType::kUpload, false, ResourceState::kGenericRead});
    tables.buffer = device_.CreateBuffer({bytes, gfx::HeapType::kDefault, false, ResourceState::kCopyDest});
    uint8_t* mapped = tables.upload && tables.buffer ? device_.Map(tables.upload.get(), false) : nullptr;
    if (!mapped) {
      // No tables: the scale's own stand in (wrong pixels for another raster; said once).
      REXLOG_ERROR("[edram] the fraction tables for raster {}x{} could not be made", raster_x.ToString(),
                   raster_y.ToString());
      return fraction_tables_.empty() ? nullptr : fraction_tables_.begin()->second.buffer.get();
    }
    std::vector<uint32_t> dwords(kFractionTableDwords);
    BuildFractionTables(scale_, raster_x, raster_y, dwords.data());
    std::memcpy(mapped, dwords.data(), size_t(bytes));
    device_.Unmap(tables.upload.get());
    list->CopyBufferRegion(tables.buffer.get(), 0, tables.upload.get(), 0, bytes);
    gfx::ResourceState state = ResourceState::kCopyDest;
    gfx::Transition(list, tables.buffer.get(), state, ResourceState::kAllShaderResource);
    it = fraction_tables_.emplace(key, std::move(tables)).first;
  }
  return it->second.buffer.get();
}

DescriptorRange Edram::AllocateViews(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t count,
                                     const RenderTarget* rt) {
  if (!fractional_) return allocate(context, count);
  gfx::Resource* tables =
      FractionTablesFor(list, rt ? rt->raster_x : scale_.raster_x(), rt ? rt->raster_y : scale_.raster_y());
  const DescriptorRange views = allocate(context, count + 1);
  if (tables) {
    const gfx::ViewDesc raw = RawView(kFractionTableDwords);
    device_.CreateShaderResourceView(tables, &raw, {views.cpu.ptr + count * view_size_});
  }
  return views;
}

std::array<uint32_t, 13> Edram::TransferConstants(const RenderTarget& rt, uint32_t first_tile,
                                                  uint32_t tile_count) const {
  const uint32_t host_sample_of_guest_0 = draw_util::GetD3D10SampleIndexForGuest2xMSAA(0, true);
  // The raster: a whole one in the 3-bit fields; at a rational scale (FRACTIONAL, edram.hlsli) 0
  // stands for the scale itself, and a raster neither the scale nor whole (stage D) goes in the
  // fraction_raster constants (both axes then mapped by position; R / S is 1 on an axis at the scale).
  const bool rational = fractional_ && (rt.raster_x != scale_.x || rt.raster_y != scale_.y) &&
                        (!rt.raster_x.whole() || !rt.raster_y.whole());
  auto raster = [this, rational](Ratio raster, Ratio scale) -> uint32_t {
    if (fractional_ && (raster == scale || rational)) return 0;
    return raster.WholeOnly();
  };
  uint32_t raster_packed = 0, raster_x = 0, raster_y = 0;
  if (rational) {
    const Ratio tx = rt.raster_x / scale_.x, ty = rt.raster_y / scale_.y;
    raster_packed = (rt.raster_x.p & 0x1FF) | (((rt.raster_x.q - 1) & 0x3F) << 9) | ((rt.raster_y.p & 0x1FF) << 15) |
                    (((rt.raster_y.q - 1) & 0x3F) << 24);
    raster_x = (tx.p & 0xFFFF) | (tx.q << 16);
    raster_y = (ty.p & 0xFFFF) | (ty.q << 16);
  }
  return {rt.base,
          rt.pitch_tiles,
          first_tile,
          tile_count,
          rt.format,
          uint32_t(rt.depth) | (uint32_t(rt.is_64bpp) << 1) | (rt.samples_log2 << 2) |
              (host_sample_of_guest_0 << 4) | (scale_.layout_x() << 12) | (scale_.layout_y() << 15) |
              (raster(rt.raster_x, scale_.x) << 18) | (raster(rt.raster_y, scale_.y) << 21),
          rt.host_width,
          rt.host_height,
          fractional_ ? FractionRatio() : 0u,
          0u,
          raster_packed,
          raster_x,
          raster_y};
}

void Edram::Dump(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                 uint32_t first_tile, uint32_t tile_count, uint32_t run_length) {
  Settle(list, rt);
  const GpuPassScope pass_scope(list, GpuPass::kEdramStore);
  ++state_epoch_;
  // The dump writes every sample of its tiles but in rows past the render target's height: a value
  // only noted for those (virtual_) is written first.
  const uint32_t row_pixels = 16u >> (rt.samples_log2 >= 1 ? 1 : 0);
  for (uint32_t k = 0; k < tile_count; ++k) {
    const uint32_t relative =
        run_length ? first_tile + (k / run_length) * rt.pitch_tiles + k % run_length : first_tile + k;
    const uint32_t tile = (rt.base + relative) & (kTileCount - 1);
    if (virtual_[tile] && (relative / rt.pitch_tiles + 1) * row_pixels > rt.height) {
      Materialize(list, allocate, context, tile, 1, 1, 1);
    }
  }
  const DescriptorRange views = AllocateViews(list, allocate, context, 3, &rt);
  const bool msaa = rt.samples_log2 != 0;
  CopyViews(views.cpu, kViewRenderTargets + 2 * rt.index, 2);
  CopyViews({views.cpu.ptr + 2 * view_size_}, kViewEdramRawUav, 1);

  SetSamplePositions(list, rt.samples_log2);
  gfx::Transition(list, rt.resource.get(), rt.state,
             rt.depth ? ResourceState::kNonPixelShaderResource | ResourceState::kDepthRead
                      : ResourceState::kNonPixelShaderResource);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
  auto constants = TransferConstants(rt, first_tile, tile_count);
  constants[5] |= std::min(run_length, 255u) << 24;  // edram_dump.hlsl: tiles a row
  if (fractional_ && sparse_rows_) constants[5] |= 0x80u;  // rows of unused slots left out (sparse_)
  list->SetComputeRootSignature(transfer_root_signature_.get());
  list->SetPipelineState(dump_pipelines_[(rt.depth ? 2 : 0) + (msaa ? 1 : 0)].get());
  list->SetComputeRoot32BitConstants(0, TransferCount(), constants.data(), 0);
  list->SetComputeRootDescriptorTable(1, views.gpu);
  // 40x16-sample blocks per (scaled) tile.
  list->Dispatch(tile_count, (rt.is_64bpp ? 1 : 2) * scale_.area(), 1);
  // Dumps of a batch (MakeSpanCurrent) write tiles apart from each other: one barrier after them.
  if (dump_batch_) {
    uav_pending_ = true;
  } else {
    UavBarrier(list);
  }
  for (uint32_t k = 0; k < tile_count; ++k) {
    const uint32_t relative =
        run_length ? first_tile + (k / run_length) * rt.pitch_tiles + k % run_length : first_tile + k;
    const uint32_t tile = (rt.base + relative) & (kTileCount - 1);
    uniform_[tile] = false;
    virtual_[tile] = false;
    if (fractional_) sparse_[tile] = sparse_rows_ ? RowKey(rt.samples_log2, rt.base, rt.pitch_tiles, tile) : 0;
  }
  if (trace_) {
    std::printf("  edram dump rt%u %s base %u fmt %u s%u raster %s pitch %u: tiles %u+%u%s\n", rt.index,
                rt.depth ? "depth" : "color", rt.base, rt.format, 1u << rt.samples_log2,
                rt.raster_x.ToString().c_str(),
                rt.pitch_tiles, first_tile, tile_count,
                run_length ? fmt::format(" in rows of {}", run_length).c_str() : "");
  }
  ++stats_.dumps;
  stats_.dumped_tiles += tile_count;
}

// pass 0: color, or depth (with stencil when the pixel shader can output it; otherwise stencil
// becomes 0); passes 1-8: stencil bit pass - 1 where the EDRAM has it.
gfx::Pipeline* Edram::GetLoadPipeline(const RenderTarget& rt, uint32_t pass) {
  const Format format = rt.depth ? rt.draw_format : rt.uint_format;
  const std::array<uint32_t, 4> key = {uint32_t(rt.depth), uint32_t(format), rt.samples_log2, pass};
  {
    std::lock_guard lock(load_mutex_);
    if (auto it = load_pipelines_.find(key); it != load_pipelines_.end()) return it->second.get();
  }
  gfx::Ref<gfx::Pipeline> pipeline = CreateLoadPipeline(rt.depth, format, rt.samples_log2, pass);
  if (!pipeline) {
    ++stats_.load_pipeline_failures;
    return nullptr;
  }
  ++stats_.load_pipelines_built_on_draw;
  std::lock_guard lock(load_mutex_);
  return load_pipelines_.emplace(key, std::move(pipeline)).first->second.get();  // or the prebuild's
}

void Edram::PrebuildLoadPipelines() {
  // Below the game's threads: the draw thread never waits for this one.
  rex::thread::LowerCurrentThreadPriority();
  const auto start = std::chrono::steady_clock::now();
  std::vector<std::array<uint32_t, 4>> keys;
  using C = xenos::ColorRenderTargetFormat;
  for (C storage : {C::k_8_8_8_8, C::k_8_8_8_8_GAMMA, C::k_2_10_10_10, C::k_2_10_10_10_FLOAT,
                    C::k_16_16, C::k_16_16_16_16, C::k_16_16_FLOAT, C::k_16_16_16_16_FLOAT,
                    C::k_32_FLOAT, C::k_32_32_FLOAT}) {
    for (uint32_t samples_log2 = 0; samples_log2 < 3; ++samples_log2) {
      keys.push_back({0, uint32_t(GetColorFormats(storage).uint_view), samples_log2, 0});
    }
  }
  using D = xenos::DepthRenderTargetFormat;
  for (D storage : {D::kD24S8, D::kD24FS8}) {
    for (uint32_t samples_log2 = 0; samples_log2 < 3; ++samples_log2) {
      for (uint32_t pass = 0; pass < (stencil_reference_output_ ? 1u : 9u); ++pass) {
        keys.push_back({1, uint32_t(GetDepthFormats(storage).dsv), samples_log2, pass});
      }
    }
  }
  uint32_t built = 0, failed = 0;
  for (const auto& key : keys) {
    if (stop_prebuild_.load(std::memory_order_relaxed)) return;
    {
      std::lock_guard lock(load_mutex_);
      if (load_pipelines_.count(key)) continue;  // a duplicate format, or the draw thread's
    }
    gfx::Ref<gfx::Pipeline> pipeline = CreateLoadPipeline(key[0] != 0, Format(key[1]), key[2], key[3]);
    if (!pipeline) {
      ++failed;  // not every format / sample count is renderable everywhere: built at use, if ever
      continue;
    }
    std::lock_guard lock(load_mutex_);
    load_pipelines_.emplace(key, std::move(pipeline));
    ++built;
  }
  REXLOG_INFO("[edram] prebuilt {} EDRAM load pipelines in {:.0f} ms{}", built,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
              failed ? fmt::format(" ({} not supported)", failed) : std::string());
}

gfx::Ref<gfx::Pipeline> Edram::CreateLoadPipeline(bool depth, Format format, uint32_t samples_log2,
                                                  uint32_t pass) const {
  const bool msaa = samples_log2 != 0;
  // FM4ever's HLSL: DXIL, and SPIR-V for the Vulkan backend; at a rational scale the FRACTIONAL
  // variants (_f).
#define FM4_LOAD_CODE(name) \
  gfx::ShaderCode { shaders::name, sizeof(shaders::name), shaders::name##_spv, sizeof(shaders::name##_spv) }
#define FM4_LOAD_HLSL(single, multi)                                                     \
  (fractional_ ? (msaa ? FM4_LOAD_CODE(multi##_f_ps) : FM4_LOAD_CODE(single##_f_ps))     \
               : (msaa ? FM4_LOAD_CODE(multi##_ps) : FM4_LOAD_CODE(single##_ps)))
  gfx::GraphicsPipelineDesc desc;
  desc.layout = load_root_signature_.get();
  desc.vs = fractional_ ? FM4_LOAD_CODE(edram_load_f_vs) : FM4_LOAD_CODE(edram_load_vs);
  if (depth) {
    desc.depth_format = format;
    gfx::DepthStencilDesc& ds = desc.depth_stencil;
    ds.stencil_enable = 1;
    ds.stencil_read_mask = 0xFF;
    ds.front = {gfx::kStencilReplace, gfx::kStencilReplace, gfx::kStencilReplace, gfx::kCompareAlways};
    ds.back = ds.front;
    if (pass == 0) {
      ds.depth_enable = 1;
      ds.depth_write_mask = 1;
      ds.depth_func = gfx::kCompareAlways;
      ds.stencil_write_mask = 0xFF;
      desc.ps = stencil_reference_output_
                    ? FM4_LOAD_HLSL(edram_load_depth, edram_load_depth_ms)
                    : FM4_LOAD_HLSL(edram_load_depth_only, edram_load_depth_only_ms);
    } else {
      ds.stencil_write_mask = uint8_t(1u << (pass - 1));
      desc.ps = FM4_LOAD_HLSL(edram_load_stencil_bit, edram_load_stencil_bit_ms);
    }
  } else {
    desc.ps = FM4_LOAD_HLSL(edram_load_color, edram_load_color_ms);
#undef FM4_LOAD_HLSL
#undef FM4_LOAD_CODE
    desc.render_target_count = 1;
    desc.render_target_formats[0] = format;
    desc.blend.targets[0].write_mask = gfx::kWriteAll;
  }
  desc.sample_mask = UINT32_MAX;
  desc.rasterizer.fill = gfx::kFillSolid;
  desc.rasterizer.cull = gfx::kCullNone;
  desc.rasterizer.depth_clip = 0;
  desc.topology = gfx::TopologyType::kTriangle;
  desc.samples = 1u << samples_log2;
  return device_.CreateGraphicsPipeline(desc);
}

void Edram::LoadRange(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                      uint32_t first_tile, uint32_t tile_count) {
  if (!load_all_ && !rt.is_64bpp && tile_count) {
    // The value of the range's uniform tiles (the first one's), and which tiles hold it.
    uint32_t value = 0, same = 0;
    bool found = false;
    auto holds = [&](uint32_t k) {
      const uint32_t tile = (rt.base + first_tile + k) & (kTileCount - 1);
      return uniform_[tile] && uniform_value_[tile] == value;
    };
    for (uint32_t k = 0; k < tile_count; ++k) {
      const uint32_t tile = (rt.base + first_tile + k) & (kTileCount - 1);
      if (!found && uniform_[tile]) {
        value = uniform_value_[tile];
        found = true;
      }
      same += found && holds(k);
    }
    if (found && same == tile_count) {
      if (ClearTiles(list, rt, first_tile, tile_count, value)) return;
    } else if (found && same * 2 >= tile_count) {
      // A clear rectangle narrower than its tiles (the reflection faces: 256 pixels of a 280-pixel
      // pitch) leaves a band of columns [a, b) partly cleared: the range is cleared, then the band's
      // tiles in every row loaded over it - if the others are exactly that band.
      const uint32_t pitch = rt.pitch_tiles;
      uint32_t a = pitch, b = 0;
      for (uint32_t k = 0; k < tile_count; ++k) {
        if (holds(k)) continue;
        const uint32_t column = (first_tile + k) % pitch;
        a = std::min(a, column);
        b = std::max(b, column + 1);
      }
      const uint32_t last = first_tile + tile_count - 1;
      bool band = first_tile % pitch <= a && last % pitch + 1 >= b;
      for (uint32_t k = 0; band && k < tile_count; ++k) {
        const uint32_t column = (first_tile + k) % pitch;
        band = !(column >= a && column < b && holds(k));
      }
      if (band && ClearTiles(list, rt, first_tile, tile_count, value)) {
        const uint32_t row0 = first_tile / pitch, rows = last / pitch - row0 + 1;
        Load(list, allocate, context, rt, row0 * pitch + a, rows * (b - a), b - a);
        return;
      }
    }
    if (found && split_loads_ && LoadRows(list, allocate, context, rt, first_tile, tile_count)) return;
  }
  Load(list, allocate, context, rt, first_tile, tile_count);
}

bool Edram::LoadRows(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                     uint32_t first_tile, uint32_t tile_count) {
  // The range in parts along whole rows: rows whose tiles all hold one value (a run of such rows
  // with the same value one part), and the rest (partial rows included) - at most 8 parts.
  struct Part {
    uint32_t first, count, value;
    bool clear;
  };
  Part parts[8];
  uint32_t count = 0, cleared = 0;
  const uint32_t pitch = rt.pitch_tiles, end = first_tile + tile_count;
  for (uint32_t t = first_tile; t < end;) {
    const uint32_t row_end = std::min(end, (t / pitch + 1) * pitch);
    bool same = t % pitch == 0 && row_end - t == pitch;
    const uint32_t value = uniform_value_[(rt.base + t) & (kTileCount - 1)];
    for (uint32_t k = t; same && k < row_end; ++k) {
      const uint32_t tile = (rt.base + k) & (kTileCount - 1);
      same = uniform_[tile] && uniform_value_[tile] == value;
    }
    Part* last = count ? &parts[count - 1] : nullptr;
    if (last && last->clear == same && (!same || last->value == value)) {
      last->count += row_end - t;
    } else {
      if (count == 8) return false;
      parts[count++] = {t, row_end - t, value, same};
    }
    if (same) cleared += row_end - t;
    t = row_end;
  }
  if (!cleared || count < 2) return false;
  for (uint32_t i = 0; i < count; ++i) {
    const Part& part = parts[i];
    // A clear the format cannot give exactly is a load (ClearTiles: false).
    if (!part.clear || !ClearTiles(list, rt, part.first, part.count, part.value)) {
      Load(list, allocate, context, rt, part.first, part.count);
    }
  }
  ++stats_.split_loads;
  stats_.split_cleared_tiles += cleared;
  return true;
}

void Edram::LoadBand(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                     uint32_t first_tile, uint32_t columns, uint32_t rows) {
  if (rows == 1 || columns == rt.pitch_tiles || columns > 255) {
    if (rows == 1 || columns == rt.pitch_tiles) {
      LoadRange(list, allocate, context, rt, first_tile, rows * columns);
    } else {
      for (uint32_t r = 0; r < rows; ++r) {
        LoadRange(list, allocate, context, rt, first_tile + r * rt.pitch_tiles, columns);
      }
    }
    return;
  }
  // All one value (a resolve clear's or a constant's): a clear of the band.
  if (!load_all_ && !rt.is_64bpp) {
    const uint32_t value = uniform_value_[(rt.base + first_tile) & (kTileCount - 1)];
    bool same = true;
    for (uint32_t r = 0; same && r < rows; ++r) {
      for (uint32_t c = 0; same && c < columns; ++c) {
        const uint32_t tile = (rt.base + first_tile + r * rt.pitch_tiles + c) & (kTileCount - 1);
        same = uniform_[tile] && uniform_value_[tile] == value;
      }
    }
    if (same && ClearTiles(list, rt, first_tile, rows * columns, value, columns)) return;
  }
  Load(list, allocate, context, rt, first_tile, rows * columns, columns);
}

bool Edram::ClearTiles(gfx::CommandList* list, RenderTarget& rt, uint32_t first_tile, uint32_t tile_count,
                       uint32_t value, uint32_t run_length) {
  Settle(list, rt);
  stats_.uniform_tiles += tile_count;
  float color[4];
  float depth = 0.0f;
  if (rt.depth) {
    depth = UniformDepth(value, rt.format);
  } else if (!UniformColorTexel(value, rt.format, color)) {
    return false;
  }
  // The tiles' host pixels (load_vs's quads), a rectangle per run along a row of tiles.
  const uint32_t sx = rt.samples_log2 >= 2 ? 1 : 0, sy = rt.samples_log2 >= 1 ? 1 : 0;
  // Tile edges in guest pixels, then host edges through the raster (column * 80 * N when whole).
  const uint32_t tile_width = 80u >> sx, tile_height = 16u >> sy;
  const Ratio rx = rt.raster_x, ry = rt.raster_y;
  std::vector<gfx::Rect>& rects = uniform_rects_;
  rects.clear();
  if (run_length) {
    // Rows of run_length tiles a pitch apart: one rectangle.
    const uint32_t column = first_tile % rt.pitch_tiles, row = first_tile / rt.pitch_tiles;
    const uint32_t rows = tile_count / run_length;
    const gfx::Rect r = {int32_t(rx.Host(column * tile_width)), int32_t(ry.Host(row * tile_height)),
                         int32_t(std::min(rx.Host((column + run_length) * tile_width), rt.host_width)),
                         int32_t(std::min(ry.Host((row + rows) * tile_height), rt.host_height))};
    if (r.right > r.left && r.bottom > r.top) rects.push_back(r);
    tile_count = 0;
  }
  for (uint32_t k = 0; k < tile_count;) {
    const uint32_t tile = first_tile + k;
    const uint32_t column = tile % rt.pitch_tiles, row = tile / rt.pitch_tiles;
    // A run along a row, or from a row's start as many whole rows as the range has.
    uint32_t columns = std::min(tile_count - k, rt.pitch_tiles - column), rows = 1;
    if (!column && tile_count - k >= 2 * rt.pitch_tiles) {
      rows = (tile_count - k) / rt.pitch_tiles;
      columns = rt.pitch_tiles;
    }
    const gfx::Rect r = {int32_t(rx.Host(column * tile_width)), int32_t(ry.Host(row * tile_height)),
                         int32_t(std::min(rx.Host((column + columns) * tile_width), rt.host_width)),
                         int32_t(std::min(ry.Host((row + rows) * tile_height), rt.host_height))};
    if (r.right > r.left && r.bottom > r.top) rects.push_back(r);
    k += columns * rows;
  }
  if (rects.empty()) return true;
  const GpuPassScope pass_scope(list, GpuPass::kEdramLoad);
  // A clear call per rectangle: a colour clear of a 4x UINT view with several rectangles brought
  // the process down (in the driver, RTX 5080; one rectangle a call is fine).
  if (rt.depth) {
    SetSamplePositions(list, rt.samples_log2);
    gfx::Transition(list, rt.resource.get(), rt.state, ResourceState::kDepthWrite);
    for (const gfx::Rect& r : rects) {
      list->ClearDepthStencilView(rt.draw_view, gfx::ClearFlags::kDepthStencil, depth,
                                  uint8_t(value & 0xFF), 1, &r);
    }
  } else {
    gfx::Transition(list, rt.resource.get(), rt.state, ResourceState::kRenderTarget);
    for (const gfx::Rect& r : rects) list->ClearRenderTargetView(rt.load_view, color, 1, &r);
  }
  ++stats_.uniform_loads;
  if (trace_) {
    std::printf("  edram uniform load rt%u %s: tiles from %u = %08X (%zu rects)\n", rt.index,
                rt.depth ? "depth" : "color", first_tile, value, rects.size());
  }
  return true;
}

void Edram::Load(gfx::CommandList* list, ViewAllocator allocate, void* context,
                 RenderTarget& rt, uint32_t first_tile, uint32_t tile_count, uint32_t run_length) {
  Settle(list, rt);
  // What it reads must be in the EDRAM buffer.
  if (run_length) {
    Materialize(list, allocate, context, rt.base + first_tile, run_length, tile_count / run_length,
                rt.pitch_tiles);
    PrepareRows(list, allocate, context, rt.base + first_tile, run_length, tile_count / run_length,
                rt.pitch_tiles, rt.samples_log2, rt.base, rt.pitch_tiles);
  } else {
    Materialize(list, allocate, context, rt.base + first_tile, tile_count, 1, tile_count);
    PrepareRows(list, allocate, context, rt.base + first_tile, tile_count, 1, tile_count, rt.samples_log2,
                rt.base, rt.pitch_tiles);
  }
  const GpuPassScope pass_scope(list, GpuPass::kEdramLoad);
  ++state_epoch_;
  const DescriptorRange views = AllocateViews(list, allocate, context, 1, &rt);
  CopyViews(views.cpu, kViewEdramRawSrv, 1);

  SetSamplePositions(list, rt.samples_log2);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kPixelShaderResource);
  gfx::Transition(list, rt.resource.get(), rt.state,
             rt.depth ? ResourceState::kDepthWrite : ResourceState::kRenderTarget);
  if (rt.depth) {
    list->OMSetRenderTargets(0, nullptr, false, &rt.load_view);
  } else {
    list->OMSetRenderTargets(1, &rt.load_view, false, nullptr);
  }
  const gfx::Viewport viewport = {0.0f, 0.0f, float(rt.host_width), float(rt.host_height), 0.0f, 1.0f};
  const gfx::Rect scissor = {0, 0, int32_t(rt.host_width), int32_t(rt.host_height)};
  list->RSSetViewports(1, &viewport);
  list->RSSetScissorRects(1, &scissor);
  auto constants = TransferConstants(rt, first_tile, tile_count);
  constants[5] |= std::min(run_length, 255u) << 24;  // edram_load.hlsl: tiles a row
  list->SetGraphicsRootSignature(load_root_signature_.get());
  list->SetGraphicsRootDescriptorTable(1, views.gpu);
  list->IASetPrimitiveTopology(gfx::PrimitiveTopology::kTriangleList);
  const uint32_t passes = rt.depth && !stencil_reference_output_ ? 9 : 1;
  for (uint32_t pass = 0; pass < passes; ++pass) {
    gfx::Pipeline* pipeline = GetLoadPipeline(rt, pass);
    if (!pipeline) return;
    constants[5] = (constants[5] & ~(7u << 8)) | ((pass ? pass - 1 : 0) << 8);  // stencil bit
    list->SetPipelineState(pipeline);
    list->SetGraphicsRoot32BitConstants(0, TransferCount(), constants.data(), 0);
    if (rt.depth) list->OMSetStencilRef(pass ? 0xFF : 0);
    list->DrawInstanced(6, tile_count, 0, 0);
  }
  if (trace_) {
    std::printf("  edram load rt%u %s base %u fmt %u s%u raster %s pitch %u: tiles %u+%u (%u passes)%s\n",
                rt.index, rt.depth ? "depth" : "color", rt.base, rt.format, 1u << rt.samples_log2,
                rt.raster_x.ToString().c_str(), rt.pitch_tiles, first_tile, tile_count, passes,
                run_length ? fmt::format(" in rows of {}", run_length).c_str() : "");
  }
  ++stats_.loads;
  stats_.loaded_tiles += tile_count;
}

Edram::OwnRowsGroup& Edram::OwnGroupOf(const RenderTarget& rt) {
  for (OwnRowsGroup& g : own_groups_) {
    if (g.base == rt.base && g.pitch_tiles == rt.pitch_tiles && g.depth == rt.depth && g.is_64bpp == rt.is_64bpp &&
        g.raster_x == rt.raster_x && g.raster_y == rt.raster_y) {
      return g;
    }
  }
  OwnRowsGroup& g = own_groups_.emplace_back();
  g.base = rt.base;
  g.pitch_tiles = rt.pitch_tiles;
  g.depth = rt.depth;
  g.is_64bpp = rt.is_64bpp;
  g.raster_x = rt.raster_x;
  g.raster_y = rt.raster_y;
  g.writer.fill(-1);
  return g;
}

void Edram::WroteOwnRows(RenderTarget& rt, uint32_t row0, uint32_t row1) {
  if (!rt.oversized) return;
  const OwnTileRows rows = OwnTileRowsOf(row0, row1, 16u >> (rt.samples_log2 >= 1 ? 1 : 0), rt.tracked_tiles,
                                         rt.pitch_tiles, kOwnTileRows);
  if (rows.end <= rows.first) return;
  OwnRowsGroup& g = OwnGroupOf(rt);
  if (rt.own_serials.size() < kOwnTileRows) rt.own_serials.resize(kOwnTileRows, 0);
  const uint64_t serial = ++own_serial_;
  for (uint32_t t = rows.first; t < rows.end; ++t) {
    g.writer[t] = int32_t(rt.index);
    g.serial[t] = serial;
    rt.own_serials[t] = serial;
  }
}

void Edram::SyncOwnRows(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                        uint32_t row0, uint32_t row1) {
  if (!rt.oversized || rt.released || !rt.resource || !list || !allocate) return;
  const uint32_t row_pixels = 16u >> (rt.samples_log2 >= 1 ? 1 : 0);
  const OwnTileRows rows = OwnTileRowsOf(row0, row1, row_pixels, rt.tracked_tiles, rt.pitch_tiles, kOwnTileRows);
  if (rows.end <= rows.first) return;
  OwnRowsGroup& g = OwnGroupOf(rt);
  if (rt.own_serials.size() < kOwnTileRows) rt.own_serials.resize(kOwnTileRows, 0);
  // Runs of tile rows another target sharing them wrote since rt last held them (and still holds).
  for (uint32_t t = rows.first; t < rows.end;) {
    RenderTarget* source = nullptr;
    if (g.serial[t] > rt.own_serials[t] && g.writer[t] >= 0 && g.writer[t] != int32_t(rt.index)) {
      RenderTarget& writer = *render_targets_[size_t(g.writer[t])];
      if (OwnRowsShared(writer, rt) && writer.oversized && writer.resource && !writer.released &&
          writer.own_serials.size() > t && writer.own_serials[t] == g.serial[t]) {
        source = &writer;
      }
    }
    if (!source) {
      // Nothing to take: its own, a target not sharing it (one sample count, another format: kept apart),
      // or one that lost it (released, grown).
      rt.own_serials[t] = std::max(rt.own_serials[t], g.serial[t]);
      ++t;
      continue;
    }
    uint32_t end = t + 1;
    while (end < rows.end && g.writer[end] == g.writer[t] && g.serial[end] > rt.own_serials[end] &&
           source->own_serials[end] == g.serial[end]) {
      ++end;
    }
    // Its tiles of those rows past both one's tracked tiles, within both resources' rows.
    const uint32_t first = std::max({t * rt.pitch_tiles, rt.tracked_tiles, source->tracked_tiles});
    const uint32_t last = std::min({end * rt.pitch_tiles, (std::min(rt.height, source->height) / row_pixels) *
                                                              rt.pitch_tiles});
    if (last > first) CopyOwnTiles(list, allocate, context, *source, rt, first, std::min(last - first, kTileCount));
    for (uint32_t k = t; k < end; ++k) rt.own_serials[k] = g.serial[k];
    t = end;
  }
}

void Edram::CopyOwnTiles(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& source,
                         RenderTarget& rt, uint32_t first, uint32_t count) {
  if (!own_rows_) {
    own_rows_ = device_.CreateBuffer({edram_bytes_, gfx::HeapType::kDefault, true, ResourceState::kUnorderedAccess});
    if (!own_rows_) return;
    own_rows_state_ = ResourceState::kUnorderedAccess;
    const gfx::ViewDesc raw = RawView(edram_bytes_ / 4);
    device_.CreateUnorderedAccessView(own_rows_.get(), &raw, CpuView(kViewOwnRowsRawUav));
    device_.CreateShaderResourceView(own_rows_.get(), &raw, CpuView(kViewOwnRowsRawSrv));
  }
  // The source's tiles [first, first + count) into own_rows_ (Dump's dispatch, the EDRAM buffer's layout and
  // addresses; none of the EDRAM buffer's bookkeeping, whose tiles these are not).
  Settle(list, source);
  {
    const GpuPassScope pass_scope(list, GpuPass::kEdramStore);
    ++state_epoch_;
    const DescriptorRange views = AllocateViews(list, allocate, context, 3, &source);
    CopyViews(views.cpu, kViewRenderTargets + 2 * source.index, 2);
    CopyViews({views.cpu.ptr + 2 * view_size_}, kViewOwnRowsRawUav, 1);
    SetSamplePositions(list, source.samples_log2);
    gfx::Transition(list, source.resource.get(), source.state,
                    source.depth ? ResourceState::kNonPixelShaderResource | ResourceState::kDepthRead
                                 : ResourceState::kNonPixelShaderResource);
    gfx::Transition(list, own_rows_.get(), own_rows_state_, ResourceState::kUnorderedAccess);
    auto constants = TransferConstants(source, first, count);
    if (fractional_ && sparse_rows_) constants[5] |= 0x80u;  // as Dump: rows of unused slots left out
    list->SetComputeRootSignature(transfer_root_signature_.get());
    list->SetPipelineState(dump_pipelines_[(source.depth ? 2 : 0) + (source.samples_log2 ? 1 : 0)].get());
    list->SetComputeRoot32BitConstants(0, TransferCount(), constants.data(), 0);
    list->SetComputeRootDescriptorTable(1, views.gpu);
    list->Dispatch(count, (source.is_64bpp ? 1 : 2) * scale_.area(), 1);
    const gfx::Barrier barrier = gfx::Barrier::Uav(own_rows_.get());
    list->ResourceBarrier(1, &barrier);
  }
  // ... and loaded into rt (Load's draw, from own_rows_; the same row layout: OwnRowsShared).
  Settle(list, rt);
  {
    const GpuPassScope pass_scope(list, GpuPass::kEdramLoad);
    ++state_epoch_;
    const DescriptorRange views = AllocateViews(list, allocate, context, 1, &rt);
    CopyViews(views.cpu, kViewOwnRowsRawSrv, 1);
    SetSamplePositions(list, rt.samples_log2);
    gfx::Transition(list, own_rows_.get(), own_rows_state_, ResourceState::kPixelShaderResource);
    gfx::Transition(list, rt.resource.get(), rt.state,
                    rt.depth ? ResourceState::kDepthWrite : ResourceState::kRenderTarget);
    if (rt.depth) {
      list->OMSetRenderTargets(0, nullptr, false, &rt.load_view);
    } else {
      list->OMSetRenderTargets(1, &rt.load_view, false, nullptr);
    }
    const gfx::Viewport viewport = {0.0f, 0.0f, float(rt.host_width), float(rt.host_height), 0.0f, 1.0f};
    const gfx::Rect scissor = {0, 0, int32_t(rt.host_width), int32_t(rt.host_height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    auto constants = TransferConstants(rt, first, count);
    list->SetGraphicsRootSignature(load_root_signature_.get());
    list->SetGraphicsRootDescriptorTable(1, views.gpu);
    list->IASetPrimitiveTopology(gfx::PrimitiveTopology::kTriangleList);
    const uint32_t passes = rt.depth && !stencil_reference_output_ ? 9 : 1;
    for (uint32_t pass = 0; pass < passes; ++pass) {
      gfx::Pipeline* pipeline = GetLoadPipeline(rt, pass);
      if (!pipeline) return;
      constants[5] = (constants[5] & ~(7u << 8)) | ((pass ? pass - 1 : 0) << 8);  // stencil bit
      list->SetPipelineState(pipeline);
      list->SetGraphicsRoot32BitConstants(0, TransferCount(), constants.data(), 0);
      if (rt.depth) list->OMSetStencilRef(pass ? 0xFF : 0);
      list->DrawInstanced(6, count, 0, 0);
    }
  }
  ++content_serial_;
  ++stats_.own_row_handovers;
  stats_.own_row_tiles += count;
  if (trace_) {
    std::printf("  edram own rows rt%u -> rt%u %s base %u (s%u -> s%u, fmt %u -> %u): tiles %u+%u\n", source.index,
                rt.index, rt.depth ? "depth" : "color", rt.base, 1u << source.samples_log2, 1u << rt.samples_log2,
                source.format, rt.format, first, count);
  }
}

void Edram::TakeSpanFromView(gfx::CommandList* list, ViewAllocator allocate, void* context,
                             const draw_util::ResolveEdramInfo& edram_info, uint32_t base, uint32_t row_length,
                             uint32_t rows) {
  if (!row_length || !rows || !list || !allocate) return;
  const int32_t owner = owner_[base & (kTileCount - 1)];
  if (owner == kOwnerEdram) return;
  const RenderTarget& holder = *render_targets_[owner];
  const uint32_t samples = uint32_t(edram_info.msaa_samples);
  if (!holder.oversized || holder.samples_log2 == samples) return;  // read as it is (DirectSource)
  const bool depth = edram_info.is_depth != 0;
  const uint32_t storage =
      depth ? edram_info.format
            : uint32_t(xenos::GetStorageColorFormat(xenos::ColorRenderTargetFormat(edram_info.format)));
  // The surface of the resolve's own layout sharing the holder's rows.
  RenderTarget* target = nullptr;
  for (RenderTarget* other : oversized_targets_) {
    if (other != &holder && OwnRowsShared(*other, holder) && other->samples_log2 == samples &&
        other->depth == depth && other->pitch_tiles == edram_info.pitch_tiles && other->format == storage &&
        other->is_64bpp == (edram_info.format_is_64bpp != 0) && other->resource && !other->released) {
      target = other;
      break;
    }
  }
  if (!target) return;
  // The span's tiles it tracks, as the EDRAM buffer has them once current (the holder's dumped), loaded
  // into it and its own; the EDRAM buffer stays current for them.
  const uint32_t relative = (base - target->base) & (kTileCount - 1);
  const uint32_t pitch = edram_info.pitch_tiles;
  if (relative >= target->tracked_tiles) return;
  const uint32_t tracked_rows = std::min(rows, (target->tracked_tiles - relative + pitch - 1) / pitch);
  uint32_t taken_rows = 0;
  while (taken_rows < tracked_rows && relative + (taken_rows * pitch) + row_length <= target->tracked_tiles) {
    ++taken_rows;
  }
  if (!taken_rows) return;
  MakeSpanCurrent(list, allocate, context, base, row_length, taken_rows, pitch);
  if (row_length == pitch) {
    Load(list, allocate, context, *target, relative, taken_rows * pitch);
  } else {
    Load(list, allocate, context, *target, relative, taken_rows * row_length, row_length);
  }
  for (uint32_t r = 0; r < taken_rows; ++r) {
    for (uint32_t t = 0; t < row_length; ++t) {
      const uint32_t tile = (base + r * pitch + t) & (kTileCount - 1);
      owner_[tile] = int32_t(target->index);
      edram_current_[tile] = true;
    }
  }
  target->constant_rows[0] = target->constant_rows[1] = 0;  // what it noted as constant is replaced
  ++ownership_epoch_;
  ++content_serial_;
  if (trace_) {
    std::printf("  edram resolve over rt%u (s%u): its tiles %u+%u x %u rows taken by rt%u (s%u) to read directly\n",
                holder.index, 1u << holder.samples_log2, relative, row_length, taken_rows, target->index,
                1u << target->samples_log2);
  }
}

gfx::Pipeline* Edram::GetDirectLoadPipeline(const RenderTarget& rt, const RenderTarget& source, uint32_t pass) {
  const Format format = rt.depth ? rt.draw_format : rt.uint_format;
  const std::array<uint32_t, 5> key = {uint32_t(rt.depth), uint32_t(format), rt.samples_log2,
                                       source.samples_log2 ? 1u : 0u, pass};
  if (auto it = direct_load_pipelines_.find(key); it != direct_load_pipelines_.end()) return it->second.get();
  // edram_load.hlsl's DIRECT pixel shaders: 0 colour, 1 depth + stencil reference, 2 depth only, 3 a
  // stencil bit (the passes as CreateLoadPipeline's).
  const uint32_t kind = !rt.depth ? 0 : pass ? 3 : stencil_reference_output_ ? 1 : 2;
  gfx::Ref<gfx::Pipeline> pipeline;
  for (const shaders::EdramDirectLoadShader& s : shaders::kEdramDirectLoadShaders) {
    if (s.kind != kind || s.msaa != (rt.samples_log2 ? 1u : 0u) || s.source_msaa != key[3]) continue;
    gfx::GraphicsPipelineDesc desc;
    desc.layout = direct_load_root_signature_.get();
    desc.vs = {shaders::edram_load_vs, sizeof(shaders::edram_load_vs), shaders::edram_load_vs_spv,
               sizeof(shaders::edram_load_vs_spv)};
    desc.ps = {s.dxil, size_t(s.dxil_size), s.spirv, size_t(s.spirv_size)};
    if (rt.depth) {
      desc.depth_format = format;
      gfx::DepthStencilDesc& ds = desc.depth_stencil;
      ds.stencil_enable = 1;
      ds.stencil_read_mask = 0xFF;
      ds.front = {gfx::kStencilReplace, gfx::kStencilReplace, gfx::kStencilReplace, gfx::kCompareAlways};
      ds.back = ds.front;
      if (pass == 0) {
        ds.depth_enable = 1;
        ds.depth_write_mask = 1;
        ds.depth_func = gfx::kCompareAlways;
        ds.stencil_write_mask = 0xFF;
      } else {
        ds.stencil_write_mask = uint8_t(1u << (pass - 1));
      }
    } else {
      desc.render_target_count = 1;
      desc.render_target_formats[0] = format;
      desc.blend.targets[0].write_mask = gfx::kWriteAll;
    }
    desc.sample_mask = UINT32_MAX;
    desc.rasterizer.fill = gfx::kFillSolid;
    desc.rasterizer.cull = gfx::kCullNone;
    desc.rasterizer.depth_clip = 0;
    desc.topology = gfx::TopologyType::kTriangle;
    desc.samples = 1u << rt.samples_log2;
    pipeline = device_.CreateGraphicsPipeline(desc);
    break;
  }
  if (!pipeline) ++stats_.load_pipeline_failures;
  return direct_load_pipelines_.emplace(key, std::move(pipeline)).first->second.get();
}

bool Edram::DirectHandover(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                           uint32_t first_tile, uint32_t tile_count, uint32_t run_length) {
  if (!direct_handovers_ || !tile_count || scale_.scaled() || rt.is_64bpp || rt.raster_x != 1 ||
      rt.raster_y != 1) {
    return false;
  }
  auto relative = [&](uint32_t k) {
    return run_length ? first_tile + (k / run_length) * rt.pitch_tiles + k % run_length : first_tile + k;
  };
  const int32_t holder = owner_[(rt.base + relative(0)) & (kTileCount - 1)];
  if (holder == kOwnerEdram || holder == int32_t(rt.index)) return false;
  RenderTarget& source = *render_targets_[holder];
  if (source.depth != rt.depth || source.is_64bpp || source.raster_x != 1 || source.raster_y != 1 ||
      !source.resource || source.released) {
    return false;
  }
  // A depth target of the Xenos' own 2x sample positions on either side: not taken this way (its
  // barriers need its positions while the other's are set for the draw). Nor depth on a host without
  // stencil reference output: its load is 9 passes, each would read and pack the holder again (on
  // the RTX 5080 slower than the dump and load).
  if (rt.depth && ((!stencil_reference_output_ && !direct_depth_any_host_) ||
                   (programmable_sample_positions_ && (rt.samples_log2 == 1 || source.samples_log2 == 1)))) {
    return false;
  }
  // A value only noted for a tile (virtual_) is what the EDRAM buffer would hold of it. The holder's
  // dump writes every sample of its tiles but in rows past its height (Dump, which writes the noted
  // value first for those only), so a noted value under the holder's own rows is never read: such a
  // tile is taken like any other (the XDK's 4x-shaped clear before a 2x scene sits on
  // tiles a resolve's clear noted in a replay, and the hand-over was refused for all 1,024 of them).
  // In a row past the holder's height the samples come from the EDRAM buffer: not taken while only noted.
  const uint32_t source_row_pixels = 16u >> (source.samples_log2 >= 1 ? 1 : 0);
  for (uint32_t k = 0; k < tile_count; ++k) {
    const uint32_t tile = (rt.base + relative(k)) & (kTileCount - 1);
    const uint32_t source_tile = (tile - source.base) & (kTileCount - 1);
    const bool noted_read =
        virtual_[tile] && (direct_handover_noted_old_ ||
                           (source_tile / source.pitch_tiles + 1) * source_row_pixels > source.height);
    if (owner_[tile] != holder || edram_current_[tile] || noted_read ||
        (!load_all_ && source.Constant(source_tile))) {
      if (trace_) {
        std::printf("  edram direct hand-over rt%d -> rt%u not taken at tile %u: %s\n", holder, rt.index, tile,
                    owner_[tile] != holder ? "another holder"
                    : edram_current_[tile] ? "the EDRAM buffer is current"
                    : noted_read           ? "a noted value the holder's dump would not cover"
                                           : "a constant tile of the holder");
      }
      return false;
    }
  }
  gfx::Pipeline* pipelines[9] = {};
  const uint32_t passes = rt.depth && !stencil_reference_output_ ? 9 : 1;
  for (uint32_t pass = 0; pass < passes; ++pass) {
    pipelines[pass] = GetDirectLoadPipeline(rt, source, pass);
    if (!pipelines[pass]) return false;
  }
  Settle(list, source);
  Settle(list, rt);
  const GpuPassScope pass_scope(list, GpuPass::kEdramLoad);
  ++state_epoch_;
  const DescriptorRange views = allocate(context, 3);
  CopyViews(views.cpu, kViewEdramRawSrv, 1);
  CopyViews({views.cpu.ptr + view_size_}, kViewRenderTargets + 2 * source.index, 2);
  // The holder is read as its dump reads it (its sample positions for a depth target's barrier).
  SetSamplePositions(list, source.samples_log2);
  gfx::Transition(list, source.resource.get(), source.state,
                  source.depth ? ResourceState::kPixelShaderResource | ResourceState::kDepthRead
                               : ResourceState::kPixelShaderResource);
  SetSamplePositions(list, rt.samples_log2);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kPixelShaderResource);
  gfx::Transition(list, rt.resource.get(), rt.state,
                  rt.depth ? ResourceState::kDepthWrite : ResourceState::kRenderTarget);
  if (rt.depth) {
    list->OMSetRenderTargets(0, nullptr, false, &rt.load_view);
  } else {
    list->OMSetRenderTargets(1, &rt.load_view, false, nullptr);
  }
  const gfx::Viewport viewport = {0.0f, 0.0f, float(rt.host_width), float(rt.host_height), 0.0f, 1.0f};
  const gfx::Rect scissor = {0, 0, int32_t(rt.host_width), int32_t(rt.host_height)};
  list->RSSetViewports(1, &viewport);
  list->RSSetScissorRects(1, &scissor);
  const auto target = TransferConstants(rt, first_tile, tile_count);
  const auto held = TransferConstants(source, 0, 0);
  uint32_t constants[16];
  std::copy(target.begin(), target.begin() + 8, constants);  // scale 1: no fraction constants
  std::copy(held.begin(), held.begin() + 8, constants + 8);
  constants[5] |= std::min(run_length, 255u) << 24;  // edram_load.hlsl: tiles a row
  list->SetGraphicsRootSignature(direct_load_root_signature_.get());
  list->SetGraphicsRootDescriptorTable(1, views.gpu);
  list->IASetPrimitiveTopology(gfx::PrimitiveTopology::kTriangleList);
  for (uint32_t pass = 0; pass < passes; ++pass) {
    constants[5] = (constants[5] & ~(7u << 8)) | ((pass ? pass - 1 : 0) << 8);  // stencil bit
    list->SetPipelineState(pipelines[pass]);
    list->SetGraphicsRoot32BitConstants(0, 16, constants, 0);
    if (rt.depth) list->OMSetStencilRef(pass ? 0xFF : 0);
    list->DrawInstanced(6, tile_count, 0, 0);
  }
  // The EDRAM buffer has not been written: what it held of the tiles is no longer a value of theirs.
  for (uint32_t k = 0; k < tile_count; ++k) {
    const uint32_t tile = (rt.base + relative(k)) & (kTileCount - 1);
    uniform_[tile] = false;
    virtual_[tile] = false;
  }
  if (trace_) {
    std::printf("  edram direct hand-over rt%u -> rt%u %s base %u fmt %u s%u <- fmt %u s%u pitch %u: tiles %u+%u "
                "(%u passes)%s\n",
                source.index, rt.index, rt.depth ? "depth" : "color", rt.base, rt.format, 1u << rt.samples_log2,
                source.format, 1u << source.samples_log2, rt.pitch_tiles, first_tile, tile_count, passes,
                run_length ? fmt::format(" in rows of {}", run_length).c_str() : "");
  }
  ++stats_.direct_handovers;
  stats_.direct_handover_tiles += tile_count;
  return true;
}
void Edram::MakeEdramCurrent(gfx::CommandList* list, ViewAllocator allocate,
                             void* context, uint32_t start, uint32_t count) {
  count = std::min(count, kTileCount);
  uint32_t i = 0;
  while (i < count) {
    const uint32_t tile = (start + i) & (kTileCount - 1);
    const int32_t owner = owner_[tile];
    if (owner == kOwnerEdram || edram_current_[tile]) {
      ++i;
      continue;
    }
    // A run of tiles the same render target holds newer data for.
    uint32_t run = 1;
    while (i + run < count) {
      const uint32_t next = (start + i + run) & (kTileCount - 1);
      if (owner_[next] != owner || edram_current_[next]) break;
      ++run;
    }
    RenderTarget& rt = *render_targets_[owner];
    const uint32_t first = (tile - rt.base) & (kTileCount - 1);
    // A constant render target's tiles (a clear rectangle's): the value is noted, not dumped.
    for (uint32_t k = 0; k < run;) {
      const bool constant = !load_all_ && rt.Constant(first + k);
      uint32_t part = 1;
      while (k + part < run && (!load_all_ && rt.Constant(first + k + part)) == constant) ++part;
      if (constant) {
        for (uint32_t n = 0; n < part; ++n) {
          const uint32_t noted = (tile + k + n) & (kTileCount - 1);
          uniform_[noted] = virtual_[noted] = true;
          uniform_value_[noted] = rt.constant_value;
        }
        stats_.constant_dump_tiles += part;
        if (trace_) {
          std::printf("  edram constant rt%u: tiles %u+%u = %08X noted\n", rt.index, first + k, part,
                      rt.constant_value);
        }
      } else {
        Dump(list, allocate, context, rt, first + k, part);
      }
      k += part;
    }
    for (uint32_t k = 0; k < run; ++k) edram_current_[(tile + k) & (kTileCount - 1)] = true;
    ++ownership_epoch_;
    i += run;
  }
}

void Edram::MakeSpanCurrent(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t base,
                            uint32_t row_length, uint32_t rows, uint32_t pitch) {
  if (!rows || !row_length) return;
  if (load_all_) {
    for (uint32_t r = 0; r < rows; ++r) MakeEdramCurrent(list, allocate, context, base + r * pitch, row_length);
    return;
  }
  // One render target holding every tile, with newer data than the EDRAM buffer, at this pitch.
  const int32_t owner = owner_[base & (kTileCount - 1)];
  bool single = rows > 1 && row_length < pitch && row_length <= 255 && owner != kOwnerEdram &&
                render_targets_[owner]->pitch_tiles == pitch && !render_targets_[owner]->AnyConstant();
  for (uint32_t r = 0; single && r < rows; ++r) {
    for (uint32_t t = 0; single && t < row_length; ++t) {
      const uint32_t tile = (base + r * pitch + t) & (kTileCount - 1);
      single = owner_[tile] == owner && !edram_current_[tile];
    }
  }
  if (single) {
    RenderTarget& rt = *render_targets_[owner];
    Dump(list, allocate, context, rt, (base - rt.base) & (kTileCount - 1), rows * row_length, row_length);
    for (uint32_t r = 0; r < rows; ++r) {
      for (uint32_t t = 0; t < row_length; ++t) edram_current_[(base + r * pitch + t) & (kTileCount - 1)] = true;
    }
    ++ownership_epoch_;
    return;
  }
  // Every row held the same way: the same render targets over the same columns of each row,
  // at this pitch, none constant - the livery editor's bake clears a 2048-wide colour target and a 4x
  // depth target over the same tiles, leaving 25 columns of each row to one and 1 to the other. A dump of
  // each column run over all the rows (rows of its width, edram_dump.hlsl) instead of one a row: the same
  // tiles from the same targets, in fewer dispatches. FM4_DEBUG_EDRAM_COLUMN_DUMPS=0: one a row, as before.
  static const bool column_dumps = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_EDRAM_COLUMN_DUMPS");
    return !(v && std::atoi(v) == 0);
  }();
  if (column_dumps && rows > 1 && row_length <= pitch) {
    struct Segment {
      uint32_t column, length;
      int32_t owner;  // -1: nothing to dump there (the EDRAM buffer's own, or current)
    };
    std::vector<Segment> segments;
    auto holder = [&](uint32_t r, uint32_t t) {
      const uint32_t tile = (base + r * pitch + t) & (kTileCount - 1);
      return owner_[tile] == kOwnerEdram || edram_current_[tile] ? -1 : owner_[tile];
    };
    for (uint32_t t = 0; t < row_length;) {
      const int32_t o = holder(0, t);
      uint32_t length = 1;
      while (t + length < row_length && holder(0, t + length) == o) ++length;
      segments.push_back({t, length, o});
      t += length;
    }
    bool regular = segments.size() > 1 || segments[0].owner >= 0;
    for (const Segment& s : segments) {
      if (s.owner < 0) continue;
      const RenderTarget& rt = *render_targets_[s.owner];
      regular = regular && rt.pitch_tiles == pitch && s.length <= 255;
    }
    for (uint32_t r = 1; regular && r < rows; ++r) {
      for (const Segment& s : segments) {
        for (uint32_t t = s.column; regular && t < s.column + s.length; ++t) regular = holder(r, t) == s.owner;
      }
    }
    // A run's tiles all of a clear rectangle's constant (noted, as MakeEdramCurrent notes them) or none of them.
    std::vector<uint8_t> constant(segments.size(), 0);
    for (size_t i = 0; regular && i < segments.size(); ++i) {
      const Segment& s = segments[i];
      if (s.owner < 0) continue;
      const RenderTarget& rt = *render_targets_[s.owner];
      const uint32_t first = (base + s.column - rt.base) & (kTileCount - 1);
      const bool c0 = rt.Constant(first);
      for (uint32_t r = 0; regular && r < rows; ++r) {
        for (uint32_t t = 0; regular && t < s.length; ++t) regular = rt.Constant(first + r * pitch + t) == c0;
      }
      constant[i] = c0;
    }
    if (regular) {
      dump_batch_ = true;
      for (size_t i = 0; i < segments.size(); ++i) {
        const Segment& s = segments[i];
        if (s.owner < 0) continue;
        RenderTarget& rt = *render_targets_[s.owner];
        if (constant[i]) {
          for (uint32_t r = 0; r < rows; ++r) {
            for (uint32_t t = s.column; t < s.column + s.length; ++t) {
              const uint32_t noted = (base + r * pitch + t) & (kTileCount - 1);
              uniform_[noted] = virtual_[noted] = true;
              uniform_value_[noted] = rt.constant_value;
              edram_current_[noted] = true;
            }
          }
          stats_.constant_dump_tiles += rows * s.length;
          if (trace_) {
            std::printf("  edram constant rt%u: tiles %u+%u in rows of %u = %08X noted\n", rt.index,
                        (base + s.column - rt.base) & (kTileCount - 1), rows * s.length, s.length, rt.constant_value);
          }
          continue;
        }
        Dump(list, allocate, context, rt, (base + s.column - rt.base) & (kTileCount - 1), rows * s.length, s.length);
        for (uint32_t r = 0; r < rows; ++r) {
          for (uint32_t t = s.column; t < s.column + s.length; ++t) {
            edram_current_[(base + r * pitch + t) & (kTileCount - 1)] = true;
          }
        }
      }
      dump_batch_ = false;
      ++ownership_epoch_;
      if (uav_pending_) {
        UavBarrier(list);
        uav_pending_ = false;
      }
      return;
    }
  }
  dump_batch_ = true;
  if (row_length == pitch) {
    MakeEdramCurrent(list, allocate, context, base, rows * pitch);  // contiguous
  } else {
    for (uint32_t r = 0; r < rows; ++r) MakeEdramCurrent(list, allocate, context, base + r * pitch, row_length);
  }
  dump_batch_ = false;
  if (uav_pending_) {
    UavBarrier(list);
    uav_pending_ = false;
  }
}

void Edram::Materialize(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t base,
                        uint32_t row_length, uint32_t rows, uint32_t pitch) {
  bool wrote = false;
  // Every row the same (the bake's strips, 25 of each row's 26 tiles one constant): a fill of
  // each run over all the rows (edram_fill.hlsl's rows at a pitch) instead of one a row - the same dwords.
  // FM4_DEBUG_EDRAM_COLUMN_DUMPS=0: one a row, as before.
  static const bool column_fills = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_EDRAM_COLUMN_DUMPS");
    return !(v && std::atoi(v) == 0);
  }();
  bool regular = column_fills && rows > 1 && row_length <= pitch && row_length <= 255;
  for (uint32_t r = 1; regular && r < rows; ++r) {
    for (uint32_t t = 0; regular && t < row_length; ++t) {
      const uint32_t a = (base + t) & (kTileCount - 1), b = (base + r * pitch + t) & (kTileCount - 1);
      regular = virtual_[a] == virtual_[b] && (!virtual_[a] || uniform_value_[a] == uniform_value_[b]);
    }
  }
  if (regular) {
    for (uint32_t t = 0; t < row_length;) {
      const uint32_t tile = (base + t) & (kTileCount - 1);
      if (!virtual_[tile]) {
        ++t;
        continue;
      }
      const uint32_t value = uniform_value_[tile];
      uint32_t run = 1;
      while (t + run < row_length) {
        const uint32_t next = (tile + run) & (kTileCount - 1);
        if (!virtual_[next] || uniform_value_[next] != value) break;
        ++run;
      }
      const GpuPassScope pass_scope(list, GpuPass::kEdramStore);
      if (!wrote) {
        ++state_epoch_;
        gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
      }
      const DescriptorRange views = AllocateViews(list, allocate, context, 3, nullptr);
      CopyViews(views.cpu, kViewEdramRawSrv, 1);
      CopyViews({views.cpu.ptr + view_size_}, kViewEdramRawSrv, 1);
      CopyViews({views.cpu.ptr + 2 * view_size_}, kViewEdramRawUav, 1);
      const uint32_t constants[8] = {tile, pitch, run, rows, value, (scale_.layout_x() << 12) | (scale_.layout_y() << 15), 0, 0};
      list->SetComputeRootSignature(transfer_root_signature_.get());
      list->SetPipelineState(fill_pipeline_.get());
      list->SetComputeRoot32BitConstants(0, 8, constants, 0);
      list->SetComputeRootDescriptorTable(1, views.gpu);
      list->Dispatch(rows * run, 20 * scale_.area(), 1);
      for (uint32_t r = 0; r < rows; ++r) {
        for (uint32_t k = 0; k < run; ++k) {
          virtual_[(tile + r * pitch + k) & (kTileCount - 1)] = false;
          sparse_[(tile + r * pitch + k) & (kTileCount - 1)] = 0;  // every slot written
        }
      }
      if (trace_) std::printf("  edram materialize tiles %u+%u in rows of %u = %08X\n", tile, rows * run, run, value);
      stats_.materialized_tiles += rows * run;
      wrote = true;
      t += run;
    }
    if (wrote) UavBarrier(list);
    return;
  }
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t t = 0; t < row_length;) {
      const uint32_t tile = (base + r * pitch + t) & (kTileCount - 1);
      if (!virtual_[tile]) {
        ++t;
        continue;
      }
      const uint32_t value = uniform_value_[tile];
      uint32_t run = 1;
      while (t + run < row_length) {
        const uint32_t next = (tile + run) & (kTileCount - 1);
        if (!virtual_[next] || uniform_value_[next] != value) break;
        ++run;
      }
      const GpuPassScope pass_scope(list, GpuPass::kEdramStore);
      if (!wrote) {
        ++state_epoch_;
        gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
      }
      const DescriptorRange views = AllocateViews(list, allocate, context, 3, nullptr);
      CopyViews(views.cpu, kViewEdramRawSrv, 1);
      CopyViews({views.cpu.ptr + view_size_}, kViewEdramRawSrv, 1);
      CopyViews({views.cpu.ptr + 2 * view_size_}, kViewEdramRawUav, 1);
      const uint32_t constants[8] = {tile, run, run, 1, value, (scale_.layout_x() << 12) | (scale_.layout_y() << 15), 0, 0};
      list->SetComputeRootSignature(transfer_root_signature_.get());
      list->SetPipelineState(fill_pipeline_.get());
      list->SetComputeRoot32BitConstants(0, 8, constants, 0);
      list->SetComputeRootDescriptorTable(1, views.gpu);
      // 1280 * scale area dwords per tile, 64 per group.
      list->Dispatch(run, 20 * scale_.area(), 1);
      for (uint32_t k = 0; k < run; ++k) {
        virtual_[(tile + k) & (kTileCount - 1)] = false;
        sparse_[(tile + k) & (kTileCount - 1)] = 0;  // every slot written
      }
      if (trace_) std::printf("  edram materialize tiles %u+%u = %08X\n", tile, run, value);
      stats_.materialized_tiles += run;
      wrote = true;
      t += run;
    }
  }
  if (wrote) UavBarrier(list);
}

bool Edram::BindForDraw(gfx::CommandList* list, ViewAllocator allocate, void* context,
                        const Binding* bindings, size_t count, uint32_t rows, RenderTarget** out,
                        const Overwrite* overwrite) {
  if (load_all_) overwrite = nullptr;
  ++content_serial_;  // the draw that follows
  // Footprints: the rows the draw can reach, capped by the EDRAM, the render target and the next
  // base of another render target bound with it (they cannot overlap on the guest either).
  uint32_t lengths[5] = {};
  for (size_t i = 0; i < count; ++i) {
    out[i] = GetRenderTarget(bindings[i], rows);
    // The one-pass scene (SetOversized): a target may be drawn taller than the EDRAM holds it.
    if (out[i] && rows > out[i]->max_height && Oversized()) {
      out[i]->max_height = std::min({rows, kMaxHeight, out[i]->raster_y.Guest(16384u)});
    }
    if (!out[i] || !Fit(list, allocate, context, *out[i], rows)) return false;
    // FM4_DEBUG_RT_GROW_STRESS=<n> (test aid): every n-th binding grows its target a step. A
    // single-sampled colour target's copies leave every image as it was; a depth or multisampled
    // target's round trip through the EDRAM buffer can round its contents as any hand-over between
    // targets does (up to 1/255 in a few pixels).
    if (grow_stress_ && ++grow_stress_count_ % grow_stress_ == 0 &&
        !Fit(list, allocate, context, *out[i], out[i]->height + 1)) {
      return false;
    }
    // A depth buffer keeps the sample positions it was last cleared with, and its draws and
    // transitions must use the same ones (Xenos 2x; the debug layer's error #1080 otherwise). One
    // never cleared counts as having the standard positions, so a new one is cleared once with its
    // own (to its creation clear value, 0); its contents come from the EDRAM buffer anyway.
    if (RenderTarget& rt = *out[i]; rt.depth && !rt.cleared) {
      SetSamplePositions(list, rt.samples_log2);
      gfx::Transition(list, rt.resource.get(), rt.state, ResourceState::kDepthWrite);
      list->ClearDepthStencilView(rt.draw_view, gfx::ClearFlags::kDepthStencil, 0.0f, 0, 0, nullptr);
      rt.cleared = true;
    }
    // A pending resolve clear (an oversized target's, ClearOversized), before any load into it: left
    // out where this draw writes everything (the next frame's scene clear covers all its rows).
    if (RenderTarget& rt = *out[i]; rt.pending_clear) {
      gfx::Rect covered = {};
      if (overwrite && bindings[i].writes && overwrite->x1 > overwrite->x0 && overwrite->y1 > overwrite->y0) {
        covered = {int32_t(rt.raster_x.Host(overwrite->x0)), int32_t(rt.raster_y.Host(overwrite->y0)),
                   int32_t(std::min(rt.raster_x.Host(overwrite->x1), rt.host_width)),
                   int32_t(std::min(rt.raster_y.Host(overwrite->y1), rt.host_height))};
      }
      // Rows past those the draw can reach stay pending (the scene's resource rows 720-767: nothing
      // draws or resolves there, so their clear is done only if something ever does).
      Settle(list, rt, &covered, rt.raster_y.Host(std::min(rows, rt.height)));
    }
  }
  for (size_t i = 0; i < count; ++i) {
    RenderTarget& rt = *out[i];
    const uint32_t sy = rt.samples_log2 >= 1 ? 1 : 0;
    const uint32_t row_pixels = 16u >> sy;
    const uint32_t tile_rows = (std::min(rows, rt.height) + row_pixels - 1) / row_pixels;
    uint32_t length = std::min(tile_rows * rt.pitch_tiles, kTileCount);
    for (size_t j = 0; j < count; ++j) {
      if (j == i || out[j]->base == rt.base) continue;
      length = std::min(length, (out[j]->base - rt.base) & (kTileCount - 1));
    }
    // The one-pass scene (SetOversized): a footprint past the EDRAM or into the next target's tiles
    // makes the target oversized - only the tiles before the next oversized target's base (or the
    // one bound with it) are tracked; its other rows are its own.
    if (Oversized()) {
      const uint32_t natural = tile_rows * rt.pitch_tiles;
      // Kept clear of the other oversized targets' tiles only if it is one itself (drawn past its
      // partner's base or the EDRAM, now or before). A target that fits takes over what it draws
      // on, as on the 360: one-pass targets left oversized by an earlier scene must not cut the
      // next scene's bands short (the loading pages' 2x targets, cut at a stale
      // depth target's base, became oversized in turn and their resolves read grey).
      if (rt.oversized || natural > length) {
        for (const RenderTarget* other : oversized_targets_) {
          if (other == &rt || other->base == rt.base) continue;
          length = std::min(length, (other->base - rt.base) & (kTileCount - 1));
        }
      } else if (rt.base + natural > kTileCount) {
        // A footprint that wraps past the EDRAM's end (only the one-pass scene's taller targets do)
        // is kept clear of the oversized targets whose tiles lie in its wrapped part, and becomes
        // oversized itself if it reaches one (at AA 2X the XDK's depth clear draws the
        // 2X depth at base 1024 as a 4X target of half the width, 720 rows tall - 1440 tiles that
        // wrapped onto the colour target's first 416 and took them over, leaving the frame's
        // resolve only rows 208-511 of the colour).
        for (const RenderTarget* other : oversized_targets_) {
          if (other == &rt) continue;
          length = std::min(length, WrappedFootprintCap(rt.base, natural, other->base, kTileCount));
        }
      }
      if (natural <= length && rt.oversized) {
        // Drawn within the EDRAM now: what it reaches is in the model's tiles again.
        rt.tracked_tiles = std::max(rt.tracked_tiles, length);
      }
      if (natural > length) {
        if (!rt.oversized && trace_) {
          std::printf("  edram rt%u %s base %u: oversized, %u tiles drawn, %u tracked\n", rt.index,
                      rt.depth ? "depth" : "color", rt.base, natural, length);
        }
        rt.oversized = true;
        rt.tracked_tiles = length;
        if (std::find(oversized_targets_.begin(), oversized_targets_.end(), &rt) == oversized_targets_.end()) {
          oversized_targets_.push_back(&rt);
        }
      }
    }
    lengths[i] = length;
  }
  // The one-pass scene's own rows: the rows of them a draw can reach that a target sharing
  // them (the XDK's half-width 4x view of a 2x surface, or the surface itself) wrote since, taken from it
  // first; then what it writes is noted.
  if (Oversized()) {
    for (size_t i = 0; i < count; ++i) {
      RenderTarget& rt = *out[i];
      if (!rt.oversized) continue;
      const DrawRows reach = DrawRowsOf(overwrite != nullptr, overwrite ? overwrite->reach_y0 : 0,
                                        overwrite ? overwrite->reach_y1 : 0, std::min(rows, rt.height));
      // Rows it writes whole across the surface are not read: only the rest is taken.
      DrawRows whole = {reach.end, reach.end};
      if (overwrite && bindings[i].writes && overwrite->x0 == 0 && overwrite->x1 >= rt.width) {
        whole = WholeTileRows(overwrite->y0, overwrite->y1, 16u >> (rt.samples_log2 >= 1 ? 1 : 0), reach.first,
                              reach.end);
      }
      SyncOwnRows(list, allocate, context, rt, reach.first, whole.first);
      SyncOwnRows(list, allocate, context, rt, whole.end, reach.end);
      if (bindings[i].writes) WroteOwnRows(rt, reach.first, reach.end);
    }
  }
  for (size_t i = 0; i < count; ++i) {
    RenderTarget& rt = *out[i];
    const uint32_t length = lengths[i];
    const uint32_t pitch = rt.pitch_tiles;
    const uint32_t row_pixels = 16u >> (rt.samples_log2 >= 1 ? 1 : 0);
    const uint32_t column_pixels = (rt.is_64bpp ? 40u : 80u) >> (rt.samples_log2 >= 2 ? 1 : 0);
    // The tile columns [c0, c1) the draw can reach (all but for a narrow rectangle).
    uint32_t c0 = 0, c1 = pitch;
    if (overwrite) {
      c0 = std::min(pitch, overwrite->reach_x0 / column_pixels);
      c1 = std::min(pitch, (overwrite->reach_x1 + column_pixels - 1) / column_pixels);
    }
    const bool full = !c0 && c1 == pitch;
    // Whole tiles the draw overwrites, rows [r0, r1) x columns [o0, o1): taken over as they are
    // (what is there - in the EDRAM buffer or another render target - is never read again).
    uint32_t r0 = 0, r1 = 0, o0 = 0, o1 = 0;
    if (overwrite && overwrite->x1 > overwrite->x0) {
      r0 = (overwrite->y0 + row_pixels - 1) / row_pixels;
      r1 = std::min(overwrite->y1, rt.height) / row_pixels;
      o0 = std::min(pitch, (overwrite->x0 + column_pixels - 1) / column_pixels);
      o1 = std::min(pitch, overwrite->x1 / column_pixels);
      if (r1 <= r0 || o1 <= o0) r0 = r1 = o0 = o1 = 0;
    }
    // Tile k = row * pitch + column; the loops below keep the row and column as k advances (a
    // division per tile was ~5 % of the command thread on the Steam Deck).
    auto overwritten = [&](uint32_t row, uint32_t column) {
      return row >= r0 && row < r1 && column >= o0 && column < o1;
    };
    auto reached = [&](uint32_t k, uint32_t column) {
      return k < length && (full || (column >= c0 && column < c1));
    };
    auto next = [pitch](uint32_t& row, uint32_t& column) {
      if (++column == pitch) {
        column = 0;
        ++row;
      }
    };
    // After the draw: constant where it wrote one value everywhere (whole rows of its footprint),
    // else drawn on - unless it writes nothing there (as it was).
    const bool writes = load_all_ || bindings[i].writes;
    if (!writes) r0 = r1 = o0 = o1 = 0;
    if (writes) {
      const uint32_t constant_end = std::min(r1, length / pitch);
      const bool constant =
          constant_end > r0 && !rt.is_64bpp && (overwrite->constant_mask & (1u << i));
      rt.constant_rows[0] = constant ? r0 : 0;
      rt.constant_rows[1] = constant ? constant_end : 0;
      rt.constant_columns[0] = constant ? o0 : 0;
      rt.constant_columns[1] = constant ? o1 : 0;
      rt.constant_value = constant ? overwrite->constant_values[i] : 0;
    }
    // Nothing moved since this render target was made current for at least these tiles.
    if (rt.bound_epoch == ownership_epoch_ && length <= rt.bound_length && c0 >= rt.bound_columns[0] &&
        c1 <= rt.bound_columns[1]) {
      continue;
    }
    // Tiles other render targets hold newer data for go to the EDRAM buffer first, then every
    // tile this render target does not own is loaded from it. Those of a narrow draw in one band of
    // rows and columns: dumped and loaded as one.
    bool taken = false;
    uint32_t taken_count = 0;
    {
      uint32_t lr0 = UINT32_MAX, lr1 = 0, lc0 = UINT32_MAX, lc1 = 0, needed = 0;
      for (uint32_t k = 0, row = 0, column = 0; k < length; ++k, next(row, column)) {
        if (!reached(k, column) || overwritten(row, column) ||
            owner_[(rt.base + k) & (kTileCount - 1)] == int32_t(rt.index)) {
          continue;
        }
        lr0 = std::min(lr0, row);
        lr1 = std::max(lr1, row + 1);
        lc0 = std::min(lc0, column);
        lc1 = std::max(lc1, column + 1);
        ++needed;
      }
      // The rows from the first that need every column of the bounds (the others - a last row
      // the footprint ends in - go tile by tile below).
      uint32_t band_rows = 0;
      if (needed) {
        for (uint32_t r = lr0; r < lr1; ++r) {
          bool whole = true;
          for (uint32_t c = lc0; whole && c < lc1; ++c) {
            const uint32_t k = r * pitch + c;
            whole = reached(k, c) && !overwritten(r, c) &&
                    owner_[(rt.base + k) & (kTileCount - 1)] != int32_t(rt.index);
          }
          if (!whole) break;
          ++band_rows;
        }
      }
      if (band_rows >= 2 || (needed && needed == band_rows * (lc1 - lc0))) {
        lr1 = lr0 + band_rows;
        const uint32_t first = lr0 * pitch + lc0;
        // Straight from the render target holding them all, if one does (no dump into the EDRAM
        // buffer first: it does not hold them then).
        const uint32_t columns = lc1 - lc0, band = lr1 - lr0;
        const bool direct =
            (columns == pitch || band == 1)
                ? DirectHandover(list, allocate, context, rt, first, band * columns)
                : columns <= 255 && DirectHandover(list, allocate, context, rt, first, band * columns, columns);
        if (!direct) {
          MakeSpanCurrent(list, allocate, context, rt.base + first, columns, band, pitch);
          LoadBand(list, allocate, context, rt, first, columns, band);
        }
        for (uint32_t r = lr0; r < lr1; ++r) {
          for (uint32_t c = lc0; c < lc1; ++c) {
            const uint32_t loaded = (rt.base + r * pitch + c) & (kTileCount - 1);
            owner_[loaded] = int32_t(rt.index);
            edram_current_[loaded] = !direct;
          }
        }
        ++ownership_epoch_;
      }
    }
    for (uint32_t k = 0, row = 0, column = 0; k < length;) {
      if (!reached(k, column)) {
        // Into the reached columns of this row or the next.
        k = column < c0 ? row * pitch + c0 : (row + 1) * pitch + c0;
        row = k / pitch;
        column = k % pitch;
        continue;
      }
      const uint32_t tile = (rt.base + k) & (kTileCount - 1);
      if (overwritten(row, column)) {
        taken = taken || owner_[tile] != int32_t(rt.index);
        owner_[tile] = int32_t(rt.index);
        ++taken_count;
        ++k;
        next(row, column);
        continue;
      }
      if (owner_[tile] == int32_t(rt.index)) {
        ++k;
        next(row, column);
        continue;
      }
      uint32_t run = 1;
      uint32_t run_row = row, run_column = column;  // of tile k + run
      next(run_row, run_column);
      while (reached(k + run, run_column) && !overwritten(run_row, run_column) &&
             owner_[(rt.base + k + run) & (kTileCount - 1)] != int32_t(rt.index)) {
        ++run;
        next(run_row, run_column);
      }
      const bool direct = DirectHandover(list, allocate, context, rt, k, run);
      if (!direct) {
        MakeEdramCurrent(list, allocate, context, tile, run);
        LoadRange(list, allocate, context, rt, k, run);
      }
      for (uint32_t t = 0; t < run; ++t) {
        const uint32_t loaded = (tile + t) & (kTileCount - 1);
        owner_[loaded] = int32_t(rt.index);
        edram_current_[loaded] = !direct;
      }
      ++ownership_epoch_;
      k += run;
      row = run_row;
      column = run_column;
    }
    if (taken) ++ownership_epoch_;
    if (taken_count) {
      if (trace_) {
        std::printf("  edram overwrite rt%u: %u tiles (rows %u-%u, columns %u-%u) not loaded\n",
                    rt.index, taken_count, r0, r1, o0, o1);
      }
      stats_.overwritten_tiles += taken_count;
    }
    // The draw may change any of them (one that only tests leaves the EDRAM buffer's copy current,
    // and this render target unmarked, so the next draw that writes marks them).
    if (!writes) continue;
    for (uint32_t k = 0, row = 0, column = 0; k < length; ++k, next(row, column)) {
      if (reached(k, column)) edram_current_[(rt.base + k) & (kTileCount - 1)] = false;
    }
    rt.bound_epoch = ownership_epoch_;
    rt.bound_length = length;
    rt.bound_columns[0] = c0;
    rt.bound_columns[1] = c1;
  }
  return true;
}

void Edram::TakeOver(RenderTarget& rt, uint32_t rows) {
  ++content_serial_;
  rt.constant_rows[0] = rt.constant_rows[1] = 0;  // the caller writes it
  const uint32_t row_pixels = 16u >> (rt.samples_log2 >= 1 ? 1 : 0);
  const uint32_t tile_rows = (std::min(rows, rt.height) + row_pixels - 1) / row_pixels;
  const uint32_t length = std::min(tile_rows * rt.pitch_tiles, kTileCount);
  for (uint32_t t = 0; t < length; ++t) {
    const uint32_t tile = (rt.base + t) & (kTileCount - 1);
    owner_[tile] = int32_t(rt.index);
    edram_current_[tile] = false;
  }
  ++ownership_epoch_;
  rt.bound_epoch = ownership_epoch_;
  rt.bound_length = length;
  rt.bound_columns[0] = 0;
  rt.bound_columns[1] = rt.pitch_tiles;
}

void Edram::Settle(gfx::CommandList* list, RenderTarget& rt, const gfx::Rect* covered, uint32_t reach) {
  if (!rt.pending_clear) return;
  const int32_t w = int32_t(rt.host_width), h = int32_t(rt.host_height);
  // The rows still pending, [top, h); of them only those above `reach` now, the rest stay pending.
  const int32_t top = std::min(int32_t(rt.pending_top), h);
  const int32_t bottom = int32_t(std::min<uint64_t>(reach, uint64_t(h)));
  if (bottom <= top) return;  // the work reaches no pending row
  if (bottom < h) {
    rt.pending_top = uint32_t(bottom);
  } else {
    rt.pending_clear = false;
    rt.pending_top = 0;
  }
  ++content_serial_;
  if (rt.released || !rt.resource || !list) return;
  // Rows [top, bottom) but the covered rectangle: above it, below it, left and right of it.
  gfx::Rect rects[4];
  uint32_t count = 0;
  const bool all = top == 0 && bottom == h;
  bool whole = all;
  if (!all) rects[count++] = {0, top, w, bottom};
  if (covered) {
    const int32_t l = std::clamp(covered->left, 0, w), r = std::clamp(covered->right, 0, w);
    const int32_t t = std::clamp(covered->top, top, bottom), b = std::clamp(covered->bottom, top, bottom);
    if (r > l && b > t) {
      whole = false;
      count = 0;
      if (t > top) rects[count++] = {0, top, w, t};
      if (b < bottom) rects[count++] = {0, b, w, bottom};
      if (l > 0) rects[count++] = {0, t, l, b};
      if (r < w) rects[count++] = {r, t, w, b};
    }
  }
  if (!whole && !count) {
    ++stats_.pending_dropped;
    if (trace_) std::printf("  edram pending clear of rt%u left out: a draw writes all of it\n", rt.index);
    return;
  }
  const GpuPassScope pass_scope(list, GpuPass::kClear);
  // One rectangle a call (ClearTiles: several on a 4x UINT view brought the driver down); all of it
  // as the clear always was (no rectangles).
  const uint32_t calls = whole ? 1 : count;
  if (rt.depth) {
    SetSamplePositions(list, rt.samples_log2);
    gfx::Transition(list, rt.resource.get(), rt.state, ResourceState::kDepthWrite);
    for (uint32_t k = 0; k < calls; ++k) {
      list->ClearDepthStencilView(rt.draw_view, gfx::ClearFlags::kDepthStencil, rt.pending_depth,
                                  rt.pending_stencil, whole ? 0 : 1, whole ? nullptr : &rects[k]);
    }
  } else {
    gfx::Transition(list, rt.resource.get(), rt.state, ResourceState::kRenderTarget);
    for (uint32_t k = 0; k < calls; ++k) {
      list->ClearRenderTargetView(rt.load_view, rt.pending_color, whole ? 0 : 1, whole ? nullptr : &rects[k]);
    }
  }
  ++(whole ? stats_.pending_settled : stats_.pending_partial);
  if (trace_) {
    std::printf("  edram pending clear of rt%u %s done: %s\n", rt.index, rt.depth ? "depth" : "color",
                whole ? "all of it" : fmt::format("{} rectangles around a draw", count).c_str());
  }
}

bool Edram::ClearOversized(gfx::CommandList* list, const draw_util::ResolveEdramInfo& edram_info,
                           uint32_t span_base, uint32_t span_rows, uint32_t value) {
  const int32_t owner = owner_[span_base & (kTileCount - 1)];
  if (owner == kOwnerEdram) return false;
  RenderTarget& rt = *render_targets_[owner];
  if (!rt.oversized || rt.released || !rt.resource || rt.is_64bpp || rt.depth != (edram_info.is_depth != 0) ||
      rt.samples_log2 != uint32_t(edram_info.msaa_samples) || rt.pitch_tiles != edram_info.pitch_tiles ||
      span_base != rt.base) {
    return false;
  }
  const uint32_t storage =
      rt.depth ? edram_info.format
               : uint32_t(xenos::GetStorageColorFormat(xenos::ColorRenderTargetFormat(edram_info.format)));
  float color[4] = {};
  if (storage != rt.format || (!rt.depth && !UniformColorTexel(value, rt.format, color))) return false;
  // Rows the clear reaches that the resource does not hold (the front end's one-pass scene draws
  // with a 1280x719 scissor, so its colour target was made 719 rows tall, then cleared and resolved over 720
  // - a resolve past its rows cannot read it directly and took the EDRAM buffer's tiles, the depth target's
  // for rows 256-511). Grown first; nothing of it is kept, the clear writes every sample.
  const uint32_t clear_rows = span_rows * (16u >> (rt.samples_log2 >= 1 ? 1 : 0));
  if (grow_oversized_clears_ && clear_rows > rt.height) {
    rt.max_height = std::max(rt.max_height, std::min({clear_rows, kMaxHeight, rt.raster_y.Guest(16384u)}));
    for (uint32_t k = 0; k < rt.tracked_tiles; ++k) {
      const uint32_t tile = (rt.base + k) & (kTileCount - 1);
      if (owner_[tile] == int32_t(rt.index)) owner_[tile] = kOwnerEdram;
    }
    ++ownership_epoch_;
    if (!Fit(list, nullptr, nullptr, rt, clear_rows) || !rt.resource) return false;
  }
  // All of it - the tiles tracked and its own rows past them - with the texel the clear's
  // dword loads as; the tracked tiles stay its own, constant (their dump is the value,
  // noted). Left pending: the next frame's scene starts with a clear rectangle that writes
  // every sample of it again, so this one is done by Settle only where something reads or
  // partly draws the resource first (a newer clear of all of it replaces a pending one).
  rt.pending_clear = true;
  rt.pending_top = 0;
  std::memcpy(rt.pending_color, color, sizeof(color));
  rt.pending_depth = rt.depth ? UniformDepth(value, rt.format) : 0.0f;
  rt.pending_stencil = uint8_t(value & 0xFF);
  WroteOwnRows(rt, 0, rt.height);  // its own rows too (SyncOwnRows)
  ++stats_.pending_clears;
  if (!lazy_clears_) Settle(list, rt);
  for (uint32_t k = 0; k < rt.tracked_tiles; ++k) {
    const uint32_t tile = (rt.base + k) & (kTileCount - 1);
    owner_[tile] = int32_t(rt.index);
    edram_current_[tile] = false;
  }
  rt.constant_rows[0] = 0;
  rt.constant_rows[1] = rt.tracked_tiles / rt.pitch_tiles;
  rt.constant_columns[0] = 0;
  rt.constant_columns[1] = rt.pitch_tiles;
  rt.constant_value = value;
  ++ownership_epoch_;
  ++stats_.noted_clears;
  if (trace_) {
    std::printf("  edram clear of oversized rt%u %s: a host clear of all %u rows, value %08X%s\n", rt.index,
                rt.depth ? "depth" : "color", rt.height, value, rt.pending_clear ? " (pending)" : "");
  }
  return true;
}

bool Edram::Resolve(gfx::CommandList* list, ViewAllocator allocate, void* context,
                    const draw_util::ResolveInfo& info, gfx::Resource* shared_memory,
                    gfx::ResourceState& shared_memory_state, const Textures::HostTexture* host,
                    bool* host_written, bool repeat_ok) {
  ++state_epoch_;  // compute pipelines
  if (host_written) *host_written = false;
  // FM4_DEBUG_GPU_TAGS: this resolve's GPU time under its own label (kind, size, samples, format).
  std::string tag_label;
  if (gfx::GpuTagsOn()) {
    const bool depth = info.IsCopyingDepth();
    const draw_util::ResolveEdramInfo& e = depth ? info.depth_edram_info : info.color_edram_info;
    tag_label = fmt::format("{} {}x{} {}x fmt {}", info.copy_dest_extent_length ? (depth ? "depth" : "color") : "clear",
                            uint32_t(info.coordinate_info.width_div_8) << 3, info.height_div_8 << 3,
                            1u << uint32_t(e.msaa_samples), uint32_t(info.copy_dest_info.copy_dest_format));
  }
  const gfx::GpuPassTagScope tag_scope(list, tag_label.empty() ? uint16_t(0) : gfx::GpuTag(tag_label));
  auto make_span_current = [&](const draw_util::ResolveEdramInfo& edram_info) {
    uint32_t base, row_length, rows;
    draw_util::GetResolveEdramTileSpan(edram_info, info.coordinate_info, info.height_div_8, base,
                                       row_length, rows);
    MakeSpanCurrent(list, allocate, context, base, row_length, rows, edram_info.pitch_tiles);
    Materialize(list, allocate, context, base, row_length, rows, edram_info.pitch_tiles);
    return std::array<uint32_t, 3>{base, row_length, rows};
  };

  // Copy.
  if (info.copy_dest_extent_length) {
    const GpuPassScope pass_scope(list, GpuPass::kResolve);
    const bool is_depth = info.IsCopyingDepth();
    const draw_util::ResolveEdramInfo& copy_edram_info =
        is_depth ? info.depth_edram_info : info.color_edram_info;
    draw_util::ResolveCopyShaderConstants constants;
    uint32_t groups_x, groups_y;
    // The copies work on the slots of the N layout (re-scope 1.1); at a
    // rational scale by edram_resolve.hlsl's FRACTIONAL variants, from the render target or the
    // EDRAM buffer (ScaledCopy), never the SDK's.
    const draw_util::ResolveCopyShaderIndex shader =
        info.GetCopyShader(scale_.layout_x(), scale_.layout_y(), constants, groups_x, groups_y);
    // Straight from the render target that holds every tile of the span: its
    // tiles are not dumped and stay its own; the EDRAM buffer gets them only if something reads
    // them there later.
    std::array<uint32_t, 3> copy_span;
    draw_util::GetResolveEdramTileSpan(copy_edram_info, info.coordinate_info, info.height_div_8,
                                       copy_span[0], copy_span[1], copy_span[2]);
    // A resolve of a surface whose tiles the XDK's 4x view of it holds, or the other way round:
    // its tiles handed to the target of the resolve's own layout first, which can then be read directly,
    // its own rows past the tracked tiles too (the EDRAM buffer has none of those).
    if (Oversized() && shader != draw_util::ResolveCopyShaderIndex::kUnknown && groups_x && groups_y) {
      TakeSpanFromView(list, allocate, context, copy_edram_info, copy_span[0], copy_span[1], copy_span[2]);
    }
    RenderTarget* direct = shader != draw_util::ResolveCopyShaderIndex::kUnknown && groups_x && groups_y
                               ? DirectSource(copy_edram_info, copy_span[0], copy_span[1], copy_span[2])
                               : nullptr;
    // The one-pass scene (SetOversized): a resolve over tiles an oversized target holds that cannot
    // read it directly (another sample count, pitch or format) gets only what the EDRAM buffer has
    // of them - its tracked rows, never its own rows past them. Noted once a target, counted: the
    // game should not do this (the scenes that did keep the Xbox 360's bands, scene_tiling.cpp).
    if (!tag_label.empty()) list->SetPassTag(gfx::GpuTag(tag_label + (direct ? " direct" : " edram")));
    if (!direct && Oversized()) {
      const int32_t holder = owner_[copy_span[0] & (kTileCount - 1)];
      if (holder != kOwnerEdram && render_targets_[holder]->oversized) {
        ++stats_.oversized_mismatches;
        static std::vector<uint32_t> noted;
        if (std::find(noted.begin(), noted.end(), uint32_t(holder)) == noted.end()) {
          noted.push_back(uint32_t(holder));
          const RenderTarget& o = *render_targets_[holder];
          REXLOG_WARN("[edram] a {} resolve ({}x, pitch {} tiles) over oversized rt{} ({}x, pitch {}): "
                      "read from the EDRAM buffer, its rows past the {} tracked tiles not there",
                      is_depth ? "depth" : "colour", 1u << uint32_t(copy_edram_info.msaa_samples),
                      copy_edram_info.pitch_tiles, o.index, 1u << o.samples_log2, o.pitch_tiles,
                      o.tracked_tiles);
        }
      }
    }
    if (!direct) {
      const auto span = make_span_current(copy_edram_info);
      // Read from the EDRAM buffer in the resolve's surface's row layout (fractional scales).
      PrepareRows(list, allocate, context, span[0], span[1], span[2], copy_edram_info.pitch_tiles,
                  uint32_t(copy_edram_info.msaa_samples),
                  is_depth ? info.depth_original_base : info.color_original_base, copy_edram_info.pitch_tiles);
    }
    // It reads the span's rows of the resource (a pending clear's rows past them stay pending).
    if (direct) {
      const uint32_t tile_rows = 16u >> (direct->samples_log2 >= 1 ? 1 : 0);
      // Its own rows, if the copy reads them, the newest of a target sharing them.
      const uint32_t relative = (copy_span[0] - direct->base) & (kTileCount - 1);
      if (direct->oversized) {
        const uint32_t row0 = (relative / direct->pitch_tiles) * tile_rows;
        SyncOwnRows(list, allocate, context, *direct, row0, row0 + copy_span[2] * tile_rows);
      }
      Settle(list, *direct, nullptr, direct->raster_y.Host(copy_span[2] * tile_rows));
    }
    if (trace_) {
      std::printf("  edram resolve copy %s base %u span %u x %u rows, %ux%u to %08X+%X fmt %u%s\n",
                  is_depth ? "depth" : "color", copy_span[0], copy_span[1], copy_span[2],
                  uint32_t(info.coordinate_info.width_div_8) << 3, info.height_div_8 << 3,
                  info.copy_dest_extent_start & 0x1FFFFFFF, info.copy_dest_extent_length,
                  uint32_t(info.copy_dest_info.copy_dest_format),
                  direct ? fmt::format(", direct from rt{} (shader {})", direct->index, uint32_t(shader)).c_str()
                         : "");
    }
    // The SDK's fast 4x MSAA copy reads 8 pixels (16 samples) per thread from the address of the
    // first, depth halves swapped there - but a 4x depth half is 20 * scale pixels wide, so at
    // odd scales (1 included) the group of pixels 16-23 of a tile straddles it and pixels 20-23
    // read the next sample row. The copy reads a copy of the span with the halves back in order
    // instead, as color (the depth flag only selects the swap). A direct copy reads the render
    // target in sample order the same way, with no copy of the span.
    bool unswapped_depth = false;
    if (is_depth && shader == draw_util::ResolveCopyShaderIndex::kFast32bpp4xMSAA) {
      if (!direct && !UnswapDepthSpan(list, allocate, context, info.depth_edram_info, info)) return false;
      constants.dest_relative.edram_info.is_depth = 0;
      unswapped_depth = !direct;
    }
    // A repeat of the copy before it (the scene's depth is resolved twice in a row):
    // the same resolve from the same render target into the same texture, nothing drawn, loaded,
    // cleared or taken over since and nothing else written (repeat_ok) - it would write the same
    // bytes over themselves. The caller's bookkeeping (versions, the texture's write record) is as for
    // a copy made.
    const Textures::HostTexture* repeat_host = direct && host && HostCopy(shader) ? host : nullptr;
    const bool repeated = direct && repeat_ok && repeat_copies_ && last_copy_.valid && !scale_.scaled() &&
                          !info.clamp_signed_integer_16 && last_copy_.source == direct &&
                          last_copy_.host == (repeat_host ? repeat_host->resource : nullptr) &&
                          last_copy_.ownership_epoch == ownership_epoch_ &&
                          last_copy_.content_serial == content_serial_ &&
                          std::memcmp(&last_copy_.info, &info, sizeof(info)) == 0;
    if (trace_ && direct && last_copy_.valid && !repeated) {
      std::printf("  edram resolve copy not a repeat: caller %d, source %d, texture %d, epochs %d %d, info %d\n",
                  int(repeat_ok), int(last_copy_.source == direct),
                  int(last_copy_.host == (repeat_host ? repeat_host->resource : nullptr)),
                  int(last_copy_.ownership_epoch == ownership_epoch_),
                  int(last_copy_.content_serial == content_serial_),
                  int(std::memcmp(&last_copy_.info, &info, sizeof(info)) == 0));
    }
    last_copy_.valid = false;
    if (repeated) {
      ++stats_.repeated_copies;
      if (repeat_host && host_written) *host_written = true;
      last_copy_.valid = true;
      if (trace_) std::printf("  edram resolve copy left out: a repeat of the one before\n");
    }
    if (!repeated && shader != draw_util::ResolveCopyShaderIndex::kUnknown && groups_x && groups_y) {
      const draw_util::ResolveCopyShaderInfo& shader_info =
          draw_util::resolve_copy_shader_info[size_t(shader)];
      PrepareSharedMemoryViews(shared_memory);
      if (!direct) gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kNonPixelShaderResource);
      gfx::Transition(list, shared_memory, shared_memory_state, gfx::ResourceState::kUnorderedAccess);
      const gfx::Barrier barrier = gfx::Barrier::Uav(shared_memory);
      if (direct) {
        ++stats_.direct_resolves;
        stats_.direct_tiles += uint64_t(copy_span[1]) * copy_span[2];
      }
      // A texture that samples the destination written too: direct 32bpp copies.
      const Textures::HostTexture* host_target = direct && host && HostCopy(shader) ? host : nullptr;
      if (scale_.scaled()) {
        if (!ScaledCopy(list, allocate, context, info, shader, constants, groups_x, groups_y,
                        unswapped_depth, direct, host_target)) {
          return false;
        }
      } else if (direct) {
        if (!DirectCopy(list, allocate, context, *direct, shader, constants,
                        kViewSharedUav + std::min(uint32_t(shader_info.dest_bpe_log2), 4u), nullptr,
                        nullptr, groups_x, groups_y, host_target)) {
          return false;
        }
        list->ResourceBarrier(1, &barrier);
      } else {
        const DescriptorRange views = allocate(context, 2);
        CopyViews(views.cpu, kViewSharedUav + std::min(uint32_t(shader_info.dest_bpe_log2), 4u), 1);
        CopyViews({views.cpu.ptr + view_size_}, SourceView(shader_info, unswapped_depth), 1);
        list->SetComputeRootSignature(resolve_root_signature_.get());
        list->SetPipelineState(resolve_pipelines_[size_t(shader)].get());
        list->SetComputeRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
        list->SetComputeRootDescriptorTable(1, views.gpu);
        list->SetComputeRootDescriptorTable(2, gfx::GpuDescriptor{views.gpu.ptr + view_size_});
        list->Dispatch(groups_x, groups_y, 1);
        list->ResourceBarrier(1, &barrier);
      }
      ++stats_.resolve_copies;
      if (host_target && host_written) *host_written = true;
      if (direct && !scale_.scaled()) {
        last_copy_.valid = true;
        std::memcpy(&last_copy_.info, &info, sizeof(info));
        last_copy_.source = direct;
        last_copy_.host = host_target ? host_target->resource : nullptr;
        last_copy_.ownership_epoch = ownership_epoch_;
        last_copy_.content_serial = content_serial_;
      }
      if (info.clamp_signed_integer_16) {
        // Signed 16-bit integers were packed as unsigned ones: clamp to 32767 (as the SDK's
        // D3D12RenderTargetCache::Resolve does).
        const DescriptorRange clamp_view = allocate(context, 1);
        CopyViews(clamp_view.cpu, kViewSharedClampUav, 1);
        list->SetComputeRootSignature(resolve_root_signature_.get());
        list->SetPipelineState(clamp_signed_16_pipeline_.get());
        list->SetComputeRootDescriptorTable(1, clamp_view.gpu);
        const xenos::Endian128 endian = info.copy_dest_info.copy_dest_endian;
        const uint32_t byte_swapped =
            uint32_t(endian != xenos::Endian128::kNone && endian != xenos::Endian128::k16in32);
        const uint32_t extent_start = info.copy_dest_extent_start & 0x1FFFFFFF;
        const uint32_t dword_end = (extent_start + info.copy_dest_extent_length) >> 2;
        for (uint32_t first = extent_start >> 2; first < dword_end;
             first += 65535 * 64) {
          const uint32_t clamp_constants[] = {first, std::min(dword_end - first, 65535u * 64),
                                              byte_swapped};
          list->SetComputeRoot32BitConstants(0, 3, clamp_constants, 0);
          list->Dispatch((clamp_constants[1] + 63) / 64, 1, 1);
        }
        list->ResourceBarrier(1, &barrier);
        ++stats_.resolve_clamps;
      }
    }
  }

  // Clears, on the EDRAM buffer; the cleared tiles then belong to it.
  const bool clear_depth = info.IsClearingDepth(), clear_color = info.IsClearingColor();
  if (clear_depth || clear_color) {
    const auto [clear_x, clear_y] = info.GetClearShaderGroupCount(scale_.layout_x(), scale_.layout_y());
    auto clear = [&](const draw_util::ResolveClearShaderConstants& constants, bool is_64bpp,
                     const draw_util::ResolveEdramInfo& edram_info) {
      const GpuPassScope pass_scope(list, GpuPass::kClear);
      // The tiles of the span the clear covers whole (columns [c0, c1), rows [r0, r1) of it): their
      // samples all get the clear value, so what render targets hold for them newer than the EDRAM
      // buffer is not dumped first, and they are uniform afterwards.
      std::array<uint32_t, 3> span;
      draw_util::GetResolveEdramTileSpan(edram_info, info.coordinate_info, info.height_div_8,
                                         span[0], span[1], span[2]);
      if (Oversized() &&
          ClearOversized(list, edram_info, span[0], span[2], constants.rt_specific.clear_value[0])) {
        ++stats_.resolve_clears;
        return;
      }
      uint32_t c0 = 0, c1 = 0, r0 = 0, r1 = 0;
      if (!load_all_) {
        const uint32_t xs = 3 + uint32_t(edram_info.msaa_samples >= xenos::MsaaSamples::k4X) +
                            edram_info.format_is_64bpp;
        const uint32_t ys = 3 + uint32_t(edram_info.msaa_samples >= xenos::MsaaSamples::k2X);
        const uint32_t ox = info.coordinate_info.edram_offset_x_div_8;
        const uint32_t oy = info.coordinate_info.edram_offset_y_div_8;
        const uint32_t x0 = (ox << xs) / xenos::kEdramTileWidthSamples;
        const uint32_t y0 = (oy << ys) / xenos::kEdramTileHeightSamples;
        c0 = ((ox << xs) + xenos::kEdramTileWidthSamples - 1) / xenos::kEdramTileWidthSamples - x0;
        c1 = ((ox + info.coordinate_info.width_div_8) << xs) / xenos::kEdramTileWidthSamples - x0;
        r0 = ((oy << ys) + xenos::kEdramTileHeightSamples - 1) / xenos::kEdramTileHeightSamples - y0;
        r1 = ((oy + info.height_div_8) << ys) / xenos::kEdramTileHeightSamples - y0;
        if (c1 <= c0 || r1 <= r0) c0 = c1 = r0 = r1 = 0;
      }
      // Rows above, the columns left and right of the covered block, rows below: their samples
      // outside the rectangle stay, so the EDRAM buffer must hold them.
      const uint32_t pitch = edram_info.pitch_tiles;
      auto keep = [&](uint32_t base, uint32_t row_length, uint32_t rows) {
        MakeSpanCurrent(list, allocate, context, base, row_length, rows, pitch);
        Materialize(list, allocate, context, base, row_length, rows, pitch);
      };
      if (r1 > r0) {
        keep(span[0], span[1], r0);
        keep(span[0] + r0 * pitch, c0, r1 - r0);
        keep(span[0] + r0 * pitch + c1, span[1] - c1, r1 - r0);
        keep(span[0] + r1 * pitch, span[1], span[2] - r1);
        stats_.clear_dumps_skipped += (c1 - c0) * (r1 - r0);
      } else {
        keep(span[0], span[1], span[2]);
      }
      if (trace_) {
        std::printf("  edram clear %s base %u span %u x %u rows, whole %u-%u x %u-%u, value %08X\n",
                    &edram_info == &info.depth_edram_info ? "depth" : "color", span[0], span[1],
                    span[2], c0, c1, r0, r1, constants.rt_specific.clear_value[0]);
      }
      // A 32bpp clear of whole tiles only writes one dword into every sample of them: the value
      // is noted (virtual_, as a constant render target's dump is), written into the EDRAM buffer
      // only if something reads it there; the next draw's load of them is a
      // host clear anyway.
      const bool noted = direct_ && !is_64bpp && r0 == 0 && r1 == span[2] && c0 == 0 && c1 == span[1];
      if (!noted && fractional_ && sparse_rows_) {
        // edram_fill.hlsl clear: the rectangle's samples in its rows of used slots (sparse_rows_), the
        // span's tiles made whole first where another row layout left them sparse; they are then the
        // clear's sparse layout.
        const bool depth = &edram_info == &info.depth_edram_info;
        const uint32_t surface_base = depth ? info.depth_original_base : info.color_original_base;
        PrepareRows(list, allocate, context, span[0], span[1], span[2], pitch, uint32_t(edram_info.msaa_samples),
                    surface_base, pitch);
        const uint32_t samples = uint32_t(edram_info.msaa_samples);
        const uint32_t width = ((uint32_t(info.coordinate_info.width_div_8) << 3) << (samples >= 2 ? 1 : 0)) *
                               scale_.layout_x();
        const uint32_t height = ((info.height_div_8 << 3) << (samples >= 1 ? 1 : 0)) * scale_.layout_y();
        const uint32_t values[10] = {edram_info.packed,
                                     constants.coordinate_info.packed,
                                     info.height_div_8,
                                     constants.rt_specific.clear_value[0],
                                     constants.rt_specific.clear_value[1],
                                     (scale_.layout_x() << 12) | (scale_.layout_y() << 15) |
                                         (sparse_rows_ ? 0x80u : 0u),
                                     0,
                                     0,
                                     FractionRatio(),
                                     ResolveSurfaceOrigin(info, edram_info, surface_base)};
        const DescriptorRange views = AllocateViews(list, allocate, context, 3, nullptr);
        CopyViews(views.cpu, kViewEdramRawSrv, 1);
        CopyViews({views.cpu.ptr + view_size_}, kViewEdramRawSrv, 1);
        CopyViews({views.cpu.ptr + 2 * view_size_}, kViewEdramRawUav, 1);
        gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
        list->SetComputeRootSignature(transfer_root_signature_.get());
        list->SetPipelineState(fraction_clear_pipeline_.get());
        list->SetComputeRoot32BitConstants(0, 10, values, 0);
        list->SetComputeRootDescriptorTable(1, views.gpu);
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        UavBarrier(list);
        ++stats_.fraction_clears;
        if (sparse_rows_) {
          for (uint32_t r = 0; r < span[2]; ++r) {
            for (uint32_t t = 0; t < span[1]; ++t) {
              const uint32_t tile = (span[0] + r * pitch + t) & (kTileCount - 1);
              sparse_[tile] = RowKey(uint32_t(edram_info.msaa_samples), surface_base, pitch, tile);
            }
          }
        }
      } else if (!noted) {
        const DescriptorRange views = allocate(context, 1);
        CopyViews(views.cpu, kViewEdramClearUav, 1);
        gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
        list->SetComputeRootSignature(clear_root_signature_.get());
        list->SetPipelineState(clear_pipelines_[is_64bpp ? 1 : 0].get());
        list->SetComputeRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
        list->SetComputeRootDescriptorTable(1, views.gpu);
        list->Dispatch(clear_x, clear_y, 1);
        UavBarrier(list);
      } else {
        ++stats_.noted_clears;
        if (trace_) std::printf("  edram clear noted, not written\n");
      }
      for (uint32_t r = 0; r < span[2]; ++r) {
        for (uint32_t t = 0; t < span[1]; ++t) {
          const uint32_t tile = (span[0] + r * edram_info.pitch_tiles + t) & (kTileCount - 1);
          owner_[tile] = kOwnerEdram;
          edram_current_[tile] = true;
          uniform_[tile] = !is_64bpp && r >= r0 && r < r1 && t >= c0 && t < c1;
          uniform_value_[tile] = constants.rt_specific.clear_value[0];
          virtual_[tile] = noted;
        }
      }
      ++ownership_epoch_;
      ++stats_.resolve_clears;
    };
    if (clear_depth) {
      draw_util::ResolveClearShaderConstants constants;
      info.GetDepthClearShaderConstants(constants);
      clear(constants, false, info.depth_edram_info);
    }
    if (clear_color) {
      draw_util::ResolveClearShaderConstants constants;
      info.GetColorClearShaderConstants(constants);
      // Test aid (one model part alone): colour clears to black.
      if (DrawOnlyBlack()) {
        for (uint32_t& word : constants.rt_specific.clear_value) word = 0;
      }
      clear(constants, info.color_edram_info.format_is_64bpp != 0, info.color_edram_info);
    }
  }
  return true;
}

uint32_t Edram::DebugRoundTrip(gfx::CommandList* list, ViewAllocator allocate,
                               void* context, const Binding& binding, uint32_t rows,
                               gfx::Resource* pattern, gfx::Resource* readback) {
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kCopyDest);
  list->CopyBufferRegion(edram_.get(), 0, pattern, 0, edram_bytes_);
  uniform_.fill(false);
  virtual_.fill(false);
  sparse_.fill(0);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
  owner_.fill(kOwnerEdram);
  edram_current_.fill(true);
  ++ownership_epoch_;
  RenderTarget* rt = nullptr;
  if (!BindForDraw(list, allocate, context, &binding, 1, rows, &rt) || !rt) return 0;
  const uint32_t length = rt->bound_length;
  // Poison, so that anything the dump misses shows.
  const DescriptorRange views = allocate(context, 1);
  CopyViews(views.cpu, kViewEdramClearUav, 1);
  const uint32_t poison[4] = {0xCDCDCDCDu, 0xCDCDCDCDu, 0xCDCDCDCDu, 0xCDCDCDCDu};
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);  // loads read it
  list->ClearUnorderedAccessViewUint(views.gpu, CpuView(kViewEdramClearUav), edram_.get(), poison, 0,
                                     nullptr);
  UavBarrier(list);
  MakeEdramCurrent(list, allocate, context, binding.base, length);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kCopySource);
  list->CopyBufferRegion(readback, 0, edram_.get(), 0, edram_bytes_);
  gfx::Transition(list, edram_.get(), edram_state_, ResourceState::kUnorderedAccess);
  return length;
}

}  // namespace renderer::exec
