#include "exec/draw_registers.h"

#include <bit>
#include <cstring>

#include <rex/graphics/registers.h>

namespace renderer::exec {

namespace {

using namespace rex::graphics;

constexpr uint32_t kUnset = 0xFFFFFFFEu;

// Scatters a packed float block to the registers of the constants set in the usage bitmap.
void ScatterFloats(uint32_t* regs, uint32_t first, const ir::ShaderUsage& usage,
                   std::span<const uint32_t> data) {
  size_t at = 0;
  for (uint32_t word = 0; word < usage.float_constants.size(); ++word) {
    for (uint64_t bits = usage.float_constants[word]; bits; bits &= bits - 1) {
      const uint32_t reg = first + 4 * (word * 64 + uint32_t(std::countr_zero(bits)));
      std::memcpy(regs + reg, data.data() + at, 4 * sizeof(uint32_t));
      at += 4;
    }
  }
}

}  // namespace

DrawRegisters::DrawRegisters() : regs_(std::make_unique<RegisterFile>()) {
  std::memset(regs_->values, 0, sizeof(regs_->values));
  block_.fill(kUnset);
  block_shaders_.fill(kUnset);
}

const RegisterFile& DrawRegisters::Apply(const ir::FramePacket& packet, const ir::Draw& draw) {
  if (packet_ != &packet) {
    packet_ = &packet;
    block_.fill(kUnset);
    block_shaders_.fill(kUnset);
  }
  uint32_t* regs = regs_->values;
  auto changed = [&](ir::BlockKind kind, uint32_t shaders) {
    const size_t k = size_t(kind);
    if (block_[k] == draw.blocks[k] && block_shaders_[k] == shaders) return false;
    block_[k] = draw.blocks[k];
    block_shaders_[k] = shaders;
    return draw.blocks[k] != ir::kNone;
  };

  if (changed(ir::BlockKind::kContext, 0)) {
    const auto data = packet.BlockData(draw.blocks[size_t(ir::BlockKind::kContext)]);
    std::memcpy(regs + ir::kContextFirst, data.data(), data.size_bytes());
  }
  // The per-draw registers the packet keeps in the Draw instead of the context block.
  reg::VGT_DRAW_INITIATOR initiator;
  initiator.value = 0;
  initiator.prim_type = xenos::PrimitiveType(draw.primitive_type);
  initiator.source_select = xenos::SourceSelect(draw.source_select);
  initiator.major_mode = (draw.flags & ir::kDrawMajorModeExplicit) ? xenos::MajorMode::kExplicit
                                                                   : xenos::MajorMode::kImplicit;
  initiator.index_size = xenos::IndexFormat(draw.index_format);
  initiator.num_indices = draw.index_count;
  regs[XE_GPU_REG_VGT_DRAW_INITIATOR] = initiator.value;
  regs[XE_GPU_REG_VGT_DMA_BASE] = draw.index_base;
  reg::VGT_DMA_SIZE dma_size;
  dma_size.value = 0;
  dma_size.num_words = draw.index_length_bytes >> (draw.index_format ? 2 : 1);
  dma_size.swap_mode = xenos::Endian(draw.index_endianness);
  regs[XE_GPU_REG_VGT_DMA_SIZE] = dma_size.value;

  const ir::ShaderUsage* vs = packet.VertexUsage(draw);
  const ir::ShaderUsage* ps = packet.PixelUsage(draw);
  if (changed(ir::BlockKind::kVertexFloat, draw.vertex_shader)) {
    ScatterFloats(regs, ir::kVertexFloatFirst, *vs,
                  packet.BlockData(draw.blocks[size_t(ir::BlockKind::kVertexFloat)]));
  }
  if (changed(ir::BlockKind::kPixelFloat, draw.pixel_shader)) {
    ScatterFloats(regs, ir::kPixelFloatFirst, *ps,
                  packet.BlockData(draw.blocks[size_t(ir::BlockKind::kPixelFloat)]));
  }
  if (changed(ir::BlockKind::kFetch, draw.vertex_shader ^ (draw.pixel_shader << 16))) {
    const auto data = packet.BlockData(draw.blocks[size_t(ir::BlockKind::kFetch)]);
    const ir::FetchMask mask = ir::FetchDwordMask(vs, ps);
    size_t at = 0;
    for (uint32_t word = 0; word < mask.size(); ++word) {
      for (uint64_t bits = mask[word]; bits; bits &= bits - 1) {
        regs[ir::kFetchFirst + word * 64 + uint32_t(std::countr_zero(bits))] = data[at++];
      }
    }
  }
  if (changed(ir::BlockKind::kBoolLoop, 0)) {
    const auto data = packet.BlockData(draw.blocks[size_t(ir::BlockKind::kBoolLoop)]);
    std::memcpy(regs + ir::kBoolLoopFirst, data.data(), data.size_bytes());
  }
  return *regs_;
}

}  // namespace renderer::exec
