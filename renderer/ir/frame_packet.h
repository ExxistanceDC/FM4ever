// FramePacket: the native renderer's record of one guest frame, built from the executed command
// stream (see renderer\capture\frame_recorder.h). It holds everything a draw needs from the GPU's
// register state, so executing or replaying a packet never reads the live register file. Guest
// memory the draw reads (index and vertex buffers, textures) is referenced by physical range and
// version; a dump also carries the bytes of each version.
//
// Layout: draws refer by index to deduplicated pieces stored once per frame - state blocks,
// shader microcode (with what each shader reads), and command-buffer paths (the chain of indirect
// buffers a draw ran in, which identifies an object across frames).
//
// State blocks hold only what the draw's shaders can read:
//   kContext      registers 0x2000-0x23FF, with the per-draw registers (kPerDrawRegisters)
//                 zeroed - their values are in the Draw itself
//   kVertexFloat  the vertex shader's float constants, packed in bit order of its usage bitmap
//                 (constant i is registers 0x4000 + 4i .. +3)
//   kPixelFloat   the same for the pixel shader (constant i at 0x4400 + 4i)
//   kFetch        the fetch-constant dwords the shaders read (FetchDwordMask), packed in order
//   kBoolLoop     registers 0x4900-0x4927: 8 bool dwords and 32 loop constants
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace renderer::ir {

enum class BlockKind : uint8_t { kContext, kVertexFloat, kPixelFloat, kFetch, kBoolLoop };
inline constexpr size_t kBlockKindCount = 5;

inline constexpr uint32_t kContextFirst = 0x2000, kContextCount = 0x400;
inline constexpr uint32_t kVertexFloatFirst = 0x4000, kPixelFloatFirst = 0x4400;
inline constexpr uint32_t kFetchFirst = 0x4800, kFetchCount = 0xC0;
inline constexpr uint32_t kBoolLoopFirst = 0x4900, kBoolLoopCount = 0x28;
// Register files passed to the recorder must be at least this long.
inline constexpr uint32_t kRegisterFileMinimum = kBoolLoopFirst + kBoolLoopCount;

// Context registers that change with every draw; the Draw record carries their meaning.
inline constexpr std::array<uint32_t, 5> kPerDrawRegisters = {
    0x21F9,  // VGT_EVENT_INITIATOR
    0x21FA,  // VGT_DMA_BASE
    0x21FB,  // VGT_DMA_SIZE
    0x21FC,  // VGT_DRAW_INITIATOR
    0x21FD,  // VGT_IMMED_DATA
};
bool IsPerDrawRegister(uint32_t reg);

// What a shader reads (the SDK's microcode analysis).
struct ShaderUsage {
  std::array<uint64_t, 4> float_constants{};  // bit i: float constant i of the shader's bank
  bool float_dynamic_addressing = false;
  std::array<uint32_t, 8> bool_constants{};
  uint32_t loop_constants = 0;
  std::array<uint32_t, 3> vertex_fetch{};  // bit i: vertex fetch i = fetch dwords 2i, 2i+1
  uint32_t texture_fetch = 0;              // bit i: texture fetch i = fetch dwords 6i .. 6i+5
  bool operator==(const ShaderUsage&) const = default;
  uint32_t FloatCount() const;  // float constants read
};

// Bit d: fetch dword d (register kFetchFirst + d) is read by one of the shaders (null = none).
using FetchMask = std::array<uint64_t, 3>;
FetchMask FetchDwordMask(const ShaderUsage* vertex, const ShaderUsage* pixel);
uint32_t MaskCount(const FetchMask& mask);

struct StateBlock {
  BlockKind kind;
  uint64_t hash;    // XXH3 of the block's dwords
  uint32_t offset;  // first dword in FramePacket::block_dwords
  uint32_t count;   // dwords
  bool operator==(const StateBlock&) const = default;
};

struct ShaderRecord {
  uint64_t hash;                // the backends' microcode hash
  ShaderUsage usage;
  std::vector<uint32_t> ucode;  // guest microcode in host byte order (as the SDK's Shader keeps it)
  bool operator==(const ShaderRecord&) const = default;
};

inline constexpr uint32_t kNone = 0xFFFFFFFFu;

// Guest memory a draw reads (or, for a resolve, writes): a physical range and its version. Equal
// (address, length, version) means equal contents (renderer\capture\memory_tracker.h).
enum class MemoryKind : uint8_t {
  kIndexBuffer,
  kVertexBuffer,        // slot: vertex fetch constant
  kTextureBase,         // slot: texture fetch constant
  kTextureMips,         // slot: texture fetch constant
  kResolveDestination,  // written by the draw (a resolve)
};
inline constexpr uint32_t kMemoryKindCount = 5;

struct MemoryRef {
  uint32_t address = 0;  // guest physical
  uint32_t length = 0;   // bytes
  MemoryKind kind = MemoryKind::kIndexBuffer;
  uint8_t slot = 0;
  uint64_t version = 0;
  bool operator==(const MemoryRef&) const = default;
};

// The bytes of a memory version as the frame's draws read it; kept only for dumps.
struct MemorySnapshot {
  uint32_t address = 0;
  uint32_t length = 0;
  uint64_t version = 0;
  std::vector<uint8_t> bytes;  // empty if the bytes were not kept
  bool operator==(const MemorySnapshot&) const = default;
};

struct Draw {
  uint32_t primitive_type = 0;  // xenos::PrimitiveType
  uint32_t index_count = 0;
  uint32_t source_select = 0;   // xenos::SourceSelect: 0 indexed, 2 auto-index
  uint32_t flags = 0;           // kDrawMajorModeExplicit, kDrawResolve
  // Indexed draws: guest physical address, bytes, xenos::IndexFormat, xenos::Endian.
  uint32_t index_base = 0;
  uint32_t index_length_bytes = 0;
  uint32_t index_format = 0;
  uint32_t index_endianness = 0;
  uint32_t vertex_shader = kNone;  // index into FramePacket::shaders
  uint32_t pixel_shader = kNone;
  // Index into FramePacket::blocks by kind; kNone when the draw reads nothing of that kind.
  std::array<uint32_t, kBlockKindCount> blocks{kNone, kNone, kNone, kNone, kNone};
  uint32_t buffer_path = kNone;  // index into FramePacket::paths
  // FramePacket::memory_refs[memory_offset .. + memory_count]
  uint32_t memory_offset = 0;
  uint32_t memory_count = 0;
  // PM4_DRAW_INDX's viz query token: bits 0-5 a query ID, bit 8 set when the draw renders only if
  // that query found something visible (0: unconditional).
  uint32_t viz_query_condition = 0;
  bool operator==(const Draw&) const = default;
};
inline constexpr uint32_t kDrawMajorModeExplicit = 1u << 0;
inline constexpr uint32_t kDrawResolve = 1u << 1;  // an EDRAM copy to guest memory

// A command-buffer path: offset/count into FramePacket::path_addresses, outermost first (depth 1
// = called from the ring). Draws issued directly from the ring have no path.
struct BufferPath {
  uint32_t offset;
  uint32_t count;
  bool operator==(const BufferPath&) const = default;
};

// A viz query begin or end (PM4_VIZ_QUERY), issued before draw `draw` (draws.size(): after the
// last draw). Between them, draws with PA_SC_VIZ_QUERY enabled count towards query `id`; draws
// with kill_pix_post_hi_z too only feed it (the Xenos plugin does not render them).
struct VizQueryEvent {
  uint32_t draw = 0;
  uint8_t id = 0;  // 0-63
  bool end = false;
  bool operator==(const VizQueryEvent&) const = default;
};

// How the game drew its MSAA scene when the packet was recorded (fm4\src\game\scene_tiling.cpp): in one
// pass at its full size (render targets taller than the EDRAM, exec::Edram::SetOversized) or in the Xbox 360's bands.
// kUnknown: recorded before the first scene set-up, or by a build before format version 6.
enum class SceneMode : uint8_t { kUnknown = 0, kBands = 1, kOnePass = 2 };

struct FramePacket {
  uint64_t frame = 0;  // guest swap count at the end of this frame
  uint32_t frontbuffer = 0, width = 0, height = 0;
  SceneMode scene_mode = SceneMode::kUnknown;
  // Texture fetch constant 0 at the swap: the texture the frame presents. A dump also stores its
  // base level among memory_snapshots.
  std::array<uint32_t, 6> frontbuffer_fetch{};

  std::vector<Draw> draws;
  std::vector<StateBlock> blocks;
  std::vector<uint32_t> block_dwords;
  std::vector<ShaderRecord> shaders;
  std::vector<BufferPath> paths;
  std::vector<uint32_t> path_addresses;
  std::vector<MemoryRef> memory_refs;
  std::vector<MemorySnapshot> memory_snapshots;  // dumps only
  std::vector<VizQueryEvent> viz_queries;        // in order

  void Clear();
  bool operator==(const FramePacket&) const = default;

  std::span<const uint32_t> BlockData(uint32_t block_index) const;
  const ShaderUsage* VertexUsage(const Draw& draw) const;
  const ShaderUsage* PixelUsage(const Draw& draw) const;
  // The value `reg` had for a draw, if the packet captured it (the draw's shaders read it, or it
  // is a context register other than the per-draw ones).
  bool RegisterValue(const Draw& draw, uint32_t reg, uint32_t* value) const;
  // Approximate memory the packet's contents occupy.
  size_t ByteSize() const;
};

// Binary serialization (host-endian; versioned). Serialize/Deserialize round-trip exactly, and
// Deserialize checks that every index and block size is consistent.
std::vector<uint8_t> Serialize(const FramePacket& packet);
bool Deserialize(std::span<const uint8_t> bytes, FramePacket* packet, std::string* error = nullptr);

}  // namespace renderer::ir
