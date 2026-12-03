// DrawRegisters: rebuilds the GPU register file a recorded draw ran with, from its FramePacket, so
// the SDK's draw helpers (draw_util, Shader analysis, the translators' modification logic) can be
// used on a packet unchanged. Registers the packet did not capture for a draw (constants its
// shaders do not read) keep whatever earlier draws left there.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <rex/graphics/register_file.h>

#include "ir/frame_packet.h"

namespace renderer::exec {

class DrawRegisters {
 public:
  DrawRegisters();

  // Applies the draw's blocks and per-draw registers; returns the register file.
  const rex::graphics::RegisterFile& Apply(const ir::FramePacket& packet, const ir::Draw& draw);
  const rex::graphics::RegisterFile& regs() const { return *regs_; }

 private:
  std::unique_ptr<rex::graphics::RegisterFile> regs_;
  // What was applied last, to skip unchanged blocks (packed blocks also depend on the shaders).
  const ir::FramePacket* packet_ = nullptr;
  std::array<uint32_t, ir::kBlockKindCount> block_{};
  std::array<uint32_t, ir::kBlockKindCount> block_shaders_{};
};

}  // namespace renderer::exec
