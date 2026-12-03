// PipelineKey: everything a draw's pipeline state object is made of, in host terms,
// with the shaders named by microcode hash and translator modification. No pointers, no
// translator output and no resolution scale - the slope-scaled depth bias is kept per
// guest pixel and Pipelines multiplies it by its raster scale - so one key describes
// the pipeline at every scale, and a key written by an older build still describes a
// valid pipeline. The cache key of Pipelines and the record of the pipeline store.
//
// Plain C++ (the store and its unit tests use it without Direct3D). The small enum fields hold the
// Direct3D 12 values themselves (D3D12_PRIMITIVE_TOPOLOGY_TYPE, D3D12_CULL_MODE, ...), unused
// fields are 0: the key is compared and hashed as bytes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace renderer::exec {

struct PipelineKey {
  uint64_t vertex_shader_hash = 0;
  uint64_t vertex_modification = 0;   // DxbcShaderTranslator::Modification::value
  uint64_t pixel_shader_hash = 0;     // 0 without a pixel shader on the host (kRasterPixelShader)
  uint64_t pixel_modification = 0;
  int32_t depth_bias = 0;              // RasterizerState.DepthBias
  uint32_t slope_scaled_depth_bias = 0;  // float bits per guest pixel; -0 stored as +0
  uint32_t raster = 0;         // kRaster* fields
  uint32_t depth_stencil = 0;  // kDepth* / kStencil* fields
  uint32_t stencil_ops = 0;    // front face bits 0-15, back face 16-31: kStencilOp* fields
  // Cylindrical wrapping of interpolated coordinates (SQ_WRAPPING_0/1) for a triangle
  // draw without another geometry shader: DxbcGeometryShaderKey::interpolator_wrap (4 bits per
  // host interpolator, the first 8). Non-zero = DxbcGeometryShaderType::kTriangleWrap. Keys stored
  // earlier (always 0 here, the field was reserved) still describe valid pipelines.
  uint32_t interpolator_wrap = 0;
  struct Target {
    uint8_t format = 0;  // DXGI_FORMAT of the render target view (all used values < 256); 0: unbound
    uint8_t write_mask = 0;
    // D3D12_BLEND / D3D12_BLEND_OP; 0 when the write mask is 0.
    uint8_t src = 0, dest = 0, op = 0, src_alpha = 0, dest_alpha = 0, op_alpha = 0;
  } targets[4];

  // raster
  static constexpr uint32_t kRasterTopologyShift = 0;        // 2 bits: D3D12_PRIMITIVE_TOPOLOGY_TYPE
  static constexpr uint32_t kRasterGeometryShaderShift = 2;  // 2 bits: DxbcGeometryShaderType
  static constexpr uint32_t kRasterStripCutShift = 4;        // 2 bits: D3D12_INDEX_BUFFER_STRIP_CUT_VALUE
  static constexpr uint32_t kRasterWireframe = 1u << 6;
  static constexpr uint32_t kRasterCullShift = 7;            // 2 bits: D3D12_CULL_MODE
  static constexpr uint32_t kRasterFrontCounterClockwise = 1u << 9;
  static constexpr uint32_t kRasterDepthClip = 1u << 10;
  static constexpr uint32_t kRasterSamplesLog2Shift = 11;    // 2 bits
  static constexpr uint32_t kRasterDsvShift = 13;            // 2 bits: kDsv*
  static constexpr uint32_t kRasterPixelShader = 1u << 15;
  // Lines widened in a geometry shader (DxbcGeometryShaderType::kLineList,
  // which does not fit the 2-bit field; that field is 0 then). Keys of line
  // draws stored without it still describe valid pipelines of 1-pixel lines.
  static constexpr uint32_t kRasterLineGeometryShader = 1u << 16;
  static constexpr uint32_t kDsvNone = 0, kDsvD24S8 = 1, kDsvD32S8 = 2;
  // depth_stencil
  static constexpr uint32_t kDepthEnable = 1u << 0;
  static constexpr uint32_t kDepthWrite = 1u << 1;
  static constexpr uint32_t kDepthFuncShift = 2;  // 4 bits: D3D12_COMPARISON_FUNC (0 when disabled)
  static constexpr uint32_t kStencilEnable = 1u << 6;
  static constexpr uint32_t kStencilReadMaskShift = 8;   // 8 bits
  static constexpr uint32_t kStencilWriteMaskShift = 16;  // 8 bits
  // stencil_ops, per face (the back face 16 bits higher): D3D12_STENCIL_OP / D3D12_COMPARISON_FUNC
  static constexpr uint32_t kStencilOpFailShift = 0, kStencilOpDepthFailShift = 4,
                            kStencilOpPassShift = 8, kStencilFuncShift = 12, kStencilBackShift = 16;

  static constexpr uint32_t Field(uint32_t value, uint32_t shift, uint32_t bits) {
    return (value >> shift) & ((1u << bits) - 1);
  }

  bool operator==(const PipelineKey& other) const {
    return std::memcmp(this, &other, sizeof(*this)) == 0;
  }
};
static_assert(sizeof(PipelineKey) == 88, "PipelineKey is stored as 88 bytes without padding");
static_assert(std::is_trivially_copyable_v<PipelineKey>);

struct PipelineKeyHash {
  size_t operator()(const PipelineKey& key) const noexcept {
    uint64_t words[sizeof(PipelineKey) / 8];
    std::memcpy(words, &key, sizeof(words));
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (const uint64_t w : words) {
      h = (h ^ w) * 0xFF51AFD7ED558CCDull;
      h ^= h >> 32;
    }
    return size_t(h);
  }
};

}  // namespace renderer::exec
