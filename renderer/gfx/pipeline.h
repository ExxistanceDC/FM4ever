// The gfx layer's pipeline descriptions (-3): pipeline layouts
// (D3D12 root signatures) and graphics and compute pipelines.
//
// Shaped like Direct3D 12's, field for field, with its numbers as the canonical codes (blend
// factors and ops, comparison and stencil ops, cull and fill modes, topology types, strip cut
// values, filters and address modes); every value defaults to zero, as a zeroed D3D12 description.
// A Vulkan backend maps a layout's tables to push descriptor sets, its constants to push
// constants and its constant buffers to dynamic uniform buffers; the shader bytes are DXBC, which
// it converts (section 9b: dxbc-spirv), or DXIL for FM4ever's own HLSL, which comes as SPIR-V too.
#pragma once

#include <cstddef>
#include <cstdint>

#include "gfx/types.h"

namespace renderer::gfx {

struct ShaderCode {
  const void* data = nullptr;  // DXBC, or DXIL for FM4ever's own HLSL
  size_t size = 0;
  // FM4ever's own HLSL as SPIR-V too (DXC -spirv at build time, renderer\CMakeLists.txt), for the
  // Vulkan backend; null for DXBC, which it converts.
  const void* spirv = nullptr;
  size_t spirv_size = 0;
};

// FM4ever's own HLSL's code from its two generated headers (<name>.h DXIL, <name>_spv.h SPIR-V), both
// included into namespace `shaders` of the file that uses it.
#define FM4_OWN_SHADER(name)                                                                       \
  ::renderer::gfx::ShaderCode {                                                                    \
    shaders::name, sizeof(shaders::name), shaders::name##_spv, sizeof(shaders::name##_spv)         \
  }

// Pipeline layouts. D3D12_SHADER_VISIBILITY, D3D12_DESCRIPTOR_RANGE_TYPE and
// D3D12_ROOT_PARAMETER_TYPE numbers.
enum class ShaderVisibility : uint32_t { kAll = 0, kVertex = 1, kGeometry = 4, kPixel = 5 };
enum class DescriptorRangeType : uint32_t { kSrv = 0, kUav = 1, kCbv = 2, kSampler = 3 };
// A range of a descriptor table: `count` descriptors of a type for registers from `base_register`
// in `space`, `offset` descriptors from the table's start.
struct DescriptorRange {
  DescriptorRangeType type = DescriptorRangeType::kSrv;
  uint32_t count = 0, base_register = 0, space = 0, offset = 0;
};
enum class LayoutParameterType : uint32_t { kTable = 0, kConstants = 1, kConstantBuffer = 2 };
struct LayoutParameter {
  LayoutParameterType type = LayoutParameterType::kTable;
  ShaderVisibility visibility = ShaderVisibility::kAll;
  const DescriptorRange* ranges = nullptr;  // kTable
  uint32_t range_count = 0;
  uint32_t shader_register = 0, space = 0;  // kConstants, kConstantBuffer
  uint32_t values = 0;                      // kConstants: 32-bit values
};
// A sampler fixed in the layout (D3D12_STATIC_SAMPLER_DESC's fields and numbers).
struct StaticSampler {
  uint32_t filter = 0;
  uint32_t address_u = 0, address_v = 0, address_w = 0;
  float mip_lod_bias = 0.0f;
  uint32_t max_anisotropy = 0;
  uint32_t comparison = 0;
  uint32_t border_color = 0;
  float min_lod = 0.0f, max_lod = 0.0f;
  uint32_t shader_register = 0, space = 0;
  ShaderVisibility visibility = ShaderVisibility::kAll;
};
struct PipelineLayoutDesc {
  const LayoutParameter* parameters = nullptr;
  uint32_t parameter_count = 0;
  const StaticSampler* static_samplers = nullptr;
  uint32_t static_sampler_count = 0;
  bool vertex_input = false;  // vertex buffers through an input layout (D3D12's IA flag)
};

// The numbers of the state the code names (D3D12's: D3D12_FILL_MODE, D3D12_CULL_MODE,
// D3D12_COMPARISON_FUNC, D3D12_STENCIL_OP, D3D12_BLEND, D3D12_BLEND_OP, D3D12_COLOR_WRITE_ENABLE).
constexpr uint32_t kFillWireframe = 2, kFillSolid = 3;
constexpr uint32_t kCullNone = 1, kCullFront = 2, kCullBack = 3;
constexpr uint32_t kCompareNever = 1, kCompareLess = 2, kCompareEqual = 3, kCompareLessEqual = 4,
                   kCompareGreater = 5, kCompareNotEqual = 6, kCompareGreaterEqual = 7,
                   kCompareAlways = 8;
constexpr uint32_t kStencilKeep = 1, kStencilZero = 2, kStencilReplace = 3;
constexpr uint32_t kBlendZero = 1, kBlendOne = 2, kBlendSrcAlpha = 5, kBlendInvSrcAlpha = 6,
                   kBlendDestAlpha = 7, kBlendInvDestAlpha = 8;
constexpr uint32_t kBlendOpAdd = 1;
constexpr uint8_t kWriteAll = 0xF;

// Graphics pipelines (the D3D12_* state descriptions' layouts: BOOLs as int32).
struct BlendTarget {
  int32_t enable = 0, logic_op_enable = 0;
  uint32_t src = 0, dest = 0, op = 0, src_alpha = 0, dest_alpha = 0, op_alpha = 0, logic_op = 0;
  uint8_t write_mask = 0;  // bits R, G, B, A
};
struct BlendDesc {
  int32_t alpha_to_coverage = 0, independent = 0;
  BlendTarget targets[8];
};
struct RasterizerDesc {
  uint32_t fill = 0, cull = 0;  // fill: 2 wireframe, 3 solid; cull: 1 none, 2 front, 3 back
  int32_t front_counter_clockwise = 0;
  int32_t depth_bias = 0;
  float depth_bias_clamp = 0.0f, slope_scaled_depth_bias = 0.0f;
  int32_t depth_clip = 0, multisample = 0, antialiased_line = 0;
  uint32_t forced_sample_count = 0, conservative = 0;
};
struct StencilFace {
  uint32_t fail = 0, depth_fail = 0, pass = 0, func = 0;
};
struct DepthStencilDesc {
  int32_t depth_enable = 0;
  uint32_t depth_write_mask = 0;  // 0 none, 1 all
  uint32_t depth_func = 0;
  int32_t stencil_enable = 0;
  uint8_t stencil_read_mask = 0, stencil_write_mask = 0;
  StencilFace front, back;
};
// D3D12_PRIMITIVE_TOPOLOGY_TYPE numbers.
enum class TopologyType : uint32_t { kUndefined = 0, kPoint = 1, kLine = 2, kTriangle = 3 };
struct GraphicsPipelineDesc {
  PipelineLayout* layout = nullptr;
  ShaderCode vs, ps, gs;
  BlendDesc blend;
  uint32_t sample_mask = 0;
  RasterizerDesc rasterizer;
  DepthStencilDesc depth_stencil;
  uint32_t strip_cut = 0;  // D3D12_INDEX_BUFFER_STRIP_CUT_VALUE: 0 off, 1 0xFFFF, 2 0xFFFFFFFF
  TopologyType topology = TopologyType::kUndefined;
  uint32_t render_target_count = 0;
  Format render_target_formats[8] = {};
  Format depth_format = Format::kUnknown;
  uint32_t samples = 1, sample_quality = 0;
  // Test aids only: the guest shaders' microcode hashes and translator
  // modifications (vertex, vertex modification, pixel, pixel modification; 0 for other pipelines).
  // The Vulkan backend names its FM4_VULKAN_SPIRV_DIR files and FM4_VULKAN_PIPELINE_STATS lines by
  // them; nothing else reads them.
  uint64_t debug_ids[4] = {};
  // With the translator's cylindrical-wrap geometry shader (gs): host interpolator j's wrapped
  // components in bits 4j-4j+3 (the pipeline key's interpolator_wrap); 0 otherwise. The Vulkan
  // backend may wrap in the vertex and pixel shaders instead (FM4_VULKAN_WRAP_PS, a test switch).
  uint32_t interpolator_wrap = 0;
  // Which of the backend's pipeline caches on disk it goes into (Vulkan, vulkan\driver_cache.h):
  // 0 the renderer's own pipelines, (x << 8) | y the game's at raster XxY (exec\pipelines.h). Changes
  // nothing about the pipeline itself.
  uint32_t cache_group = 0;
};

}  // namespace renderer::gfx
