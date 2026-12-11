// FramePacket: usage masks, serialization round trip, rejection of damaged or inconsistent input,
// and register lookup through packed blocks.
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "ir/frame_packet.h"

using namespace renderer::ir;

namespace {

// Vertex shader: float constants c0, c5, c64; vertex fetch 0 (fetch dwords 0-1).
ShaderUsage VertexUsage() {
  ShaderUsage u;
  u.float_constants[0] = (1ull << 0) | (1ull << 5);
  u.float_constants[1] = 1ull << 0;  // c64
  u.vertex_fetch[0] = 1u << 0;
  u.bool_constants[0] = 1u;
  return u;
}

// Pixel shader: float constant c2; texture fetch 1 (fetch dwords 6-11).
ShaderUsage PixelUsage() {
  ShaderUsage u;
  u.float_constants[0] = 1ull << 2;
  u.texture_fetch = 1u << 1;
  return u;
}

// Appends a block whose dwords are seed, seed+1, ...
uint32_t AddBlock(FramePacket& p, BlockKind kind, uint32_t count, uint32_t seed) {
  const uint32_t index = uint32_t(p.blocks.size());
  p.blocks.push_back({kind, 0x1000u + seed, uint32_t(p.block_dwords.size()), count});
  for (uint32_t i = 0; i < count; ++i) p.block_dwords.push_back(seed + i);
  return index;
}

FramePacket MakePacket() {
  FramePacket p;
  p.frame = 7000;
  p.frontbuffer = 0x1E000000;
  p.width = 1280;
  p.height = 720;
  p.frontbuffer_fetch = {0x12345678, 0x1E000002, 0x0059F4FF, 0x00000D10, 0x00000A00, 0x00000200};
  p.shaders.push_back({0x1111222233334444ull, VertexUsage(), {0xC0000000, 0x12345678}});
  p.shaders.push_back({0x5555666677778888ull, PixelUsage(), {0x00000001}});
  p.paths.push_back({0, 2});
  p.path_addresses = {0x113EC580, 0x1142B9C0};

  const uint32_t context = AddBlock(p, BlockKind::kContext, kContextCount, 0);
  const uint32_t bool_loop = AddBlock(p, BlockKind::kBoolLoop, kBoolLoopCount, 0x50000);

  Draw indexed;
  indexed.primitive_type = 4;  // triangle list
  indexed.index_count = 48;
  indexed.source_select = 0;
  indexed.flags = kDrawMajorModeExplicit;
  indexed.index_base = 0x0C000000;
  indexed.index_length_bytes = 96;
  indexed.index_endianness = 1;
  indexed.vertex_shader = 0;
  indexed.pixel_shader = 1;
  indexed.blocks[size_t(BlockKind::kContext)] = context;
  indexed.blocks[size_t(BlockKind::kVertexFloat)] = AddBlock(p, BlockKind::kVertexFloat, 12, 0x10000);
  indexed.blocks[size_t(BlockKind::kPixelFloat)] = AddBlock(p, BlockKind::kPixelFloat, 4, 0x20000);
  indexed.blocks[size_t(BlockKind::kFetch)] = AddBlock(p, BlockKind::kFetch, 8, 0x30000);
  indexed.blocks[size_t(BlockKind::kBoolLoop)] = bool_loop;
  indexed.buffer_path = 0;
  indexed.memory_offset = uint32_t(p.memory_refs.size());
  p.memory_refs.push_back({0x0C000000, 96, MemoryKind::kIndexBuffer, 0, 5});
  p.memory_refs.push_back({0x0C100000, 0x800, MemoryKind::kVertexBuffer, 0, 7});
  p.memory_refs.push_back({0x0D000000, 0x10000, MemoryKind::kTextureBase, 1, 9});
  indexed.memory_count = 3;
  indexed.viz_query_condition = 0x13D;  // renders if viz query 3D found something visible
  p.draws.push_back(indexed);
  p.viz_queries.push_back({0, 0x3D, false});
  p.viz_queries.push_back({1, 0x3D, true});

  // No pixel shader: no pixel-float block, and only the vertex fetch dwords.
  Draw rects;
  rects.primitive_type = 8;  // rect list
  rects.index_count = 24;
  rects.source_select = 2;
  rects.vertex_shader = 0;
  rects.blocks[size_t(BlockKind::kContext)] = context;
  rects.blocks[size_t(BlockKind::kVertexFloat)] = AddBlock(p, BlockKind::kVertexFloat, 12, 0x40000);
  rects.blocks[size_t(BlockKind::kFetch)] = AddBlock(p, BlockKind::kFetch, 2, 0x60000);
  rects.blocks[size_t(BlockKind::kBoolLoop)] = bool_loop;
  rects.flags = kDrawResolve;
  rects.memory_offset = uint32_t(p.memory_refs.size());
  p.memory_refs.push_back({0x0C100000, 0x800, MemoryKind::kVertexBuffer, 0, 7});
  p.memory_refs.push_back({0x0E000000, 0x2000, MemoryKind::kResolveDestination, 0, 12});
  rects.memory_count = 2;
  p.draws.push_back(rects);

  MemorySnapshot index_data{0x0C000000, 96, 5, {}};
  for (uint32_t i = 0; i < 96; ++i) index_data.bytes.push_back(uint8_t(i));
  p.memory_snapshots.push_back(index_data);
  p.memory_snapshots.push_back({0x0D000000, 0x10000, 9, {}});  // overwritten before the dump
  return p;
}

bool Rejects(const FramePacket& p) {
  FramePacket loaded;
  std::string error;
  const bool ok = Deserialize(Serialize(p), &loaded, &error);
  INFO(error);
  return !ok && !error.empty();
}

}  // namespace

TEST_CASE("Usage masks count what the shaders read", "[ir]") {
  const ShaderUsage vs = VertexUsage(), ps = PixelUsage();
  CHECK(vs.FloatCount() == 3);
  CHECK(ps.FloatCount() == 1);
  const FetchMask both = FetchDwordMask(&vs, &ps);
  CHECK(both[0] == 0b1111'1100'0011ull);  // dwords 0-1 (vertex fetch 0) and 6-11 (texture 1)
  CHECK(MaskCount(both) == 8);
  CHECK(MaskCount(FetchDwordMask(&vs, nullptr)) == 2);
  CHECK(MaskCount(FetchDwordMask(nullptr, nullptr)) == 0);
  CHECK(IsPerDrawRegister(0x21FC));
  CHECK_FALSE(IsPerDrawRegister(0x2208));
}

TEST_CASE("FramePacket serialization round-trips exactly", "[ir]") {
  const FramePacket p = MakePacket();
  const std::vector<uint8_t> bytes = Serialize(p);
  FramePacket loaded;
  std::string error;
  REQUIRE(Deserialize(bytes, &loaded, &error));
  CHECK(error.empty());
  CHECK(loaded == p);
  CHECK(Serialize(loaded) == bytes);
}

TEST_CASE("An empty FramePacket round-trips", "[ir]") {
  FramePacket p, loaded;
  REQUIRE(Deserialize(Serialize(p), &loaded));
  CHECK(loaded == p);
}

TEST_CASE("Deserialize rejects every truncation", "[ir]") {
  const std::vector<uint8_t> bytes = Serialize(MakePacket());
  for (size_t length = 0; length < bytes.size(); ++length) {
    FramePacket loaded;
    std::string error;
    INFO("length " << length);
    CHECK_FALSE(Deserialize(std::span(bytes.data(), length), &loaded, &error));
    CHECK_FALSE(error.empty());
  }
}

TEST_CASE("Deserialize rejects trailing bytes and a bad header", "[ir]") {
  std::vector<uint8_t> bytes = Serialize(MakePacket());
  FramePacket loaded;
  bytes.push_back(0);
  CHECK_FALSE(Deserialize(bytes, &loaded));
  bytes.pop_back();
  bytes[0] ^= 0xFF;  // magic
  CHECK_FALSE(Deserialize(bytes, &loaded));
}

TEST_CASE("Deserialize rejects inconsistent packets", "[ir]") {
  const size_t vs_float = size_t(BlockKind::kVertexFloat);
  const size_t ps_float = size_t(BlockKind::kPixelFloat);
  const size_t fetch = size_t(BlockKind::kFetch);
  {
    FramePacket p = MakePacket();
    p.draws[0].blocks[0] = uint32_t(p.blocks.size());  // no such block
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[0].blocks[vs_float] = p.draws[0].blocks[0];  // a context block in a float slot
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[1].blocks[ps_float] = p.draws[0].blocks[ps_float];  // block without a pixel shader
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[0].blocks[fetch] = p.draws[1].blocks[fetch];  // 2 fetch dwords where 8 are read
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[0].blocks[vs_float] = kNone;  // the vertex shader reads constants
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[1].pixel_shader = 2;
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[0].buffer_path = 1;
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.blocks.back().offset = uint32_t(p.block_dwords.size());
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.paths[0].count = 3;
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.draws[1].memory_count = 3;  // past the end of memory_refs
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.memory_snapshots[0].bytes.pop_back();  // bytes shorter than the range
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    p.viz_queries[1].draw = 3;  // past the end of the frame
    CHECK(Rejects(p));
  }
  {
    FramePacket p = MakePacket();
    std::swap(p.viz_queries[0], p.viz_queries[1]);  // out of order
    CHECK(Rejects(p));
  }
}

TEST_CASE("Viz queries survive the round trip", "[ir]") {
  const FramePacket p = MakePacket();
  FramePacket loaded;
  REQUIRE(Deserialize(Serialize(p), &loaded));
  CHECK(loaded.draws[0].viz_query_condition == 0x13D);
  REQUIRE(loaded.viz_queries.size() == 2);
  CHECK(loaded.viz_queries[0].id == 0x3D);
  CHECK(!loaded.viz_queries[0].end);
  CHECK(loaded.viz_queries[1].draw == 1);
  CHECK(loaded.viz_queries[1].end);
}

TEST_CASE("The scene mode survives the round trip; a version 5 packet loads as unknown", "[ir]") {
  FramePacket p = MakePacket();
  for (const SceneMode mode : {SceneMode::kUnknown, SceneMode::kBands, SceneMode::kOnePass}) {
    p.scene_mode = mode;
    FramePacket loaded;
    REQUIRE(Deserialize(Serialize(p), &loaded));
    CHECK(loaded.scene_mode == mode);
  }
  // Version 5: the same bytes without the mode's dword after the header (magic, version, frame, frontbuffer,
  // width, height, the fetch constant: 52 bytes).
  p.scene_mode = SceneMode::kOnePass;
  std::vector<uint8_t> bytes = Serialize(p);
  bytes.erase(bytes.begin() + 52, bytes.begin() + 56);
  const uint32_t five = 5;
  std::memcpy(bytes.data() + 4, &five, 4);
  FramePacket loaded;
  REQUIRE(Deserialize(bytes, &loaded));
  CHECK(loaded.scene_mode == SceneMode::kUnknown);
  CHECK(loaded.draws == p.draws);
  // A mode past the known ones is refused.
  bytes = Serialize(p);
  const uint32_t bad = 3;
  std::memcpy(bytes.data() + 52, &bad, 4);
  CHECK_FALSE(Deserialize(bytes, &loaded));
}

TEST_CASE("Memory references and snapshots survive the round trip", "[ir]") {
  const FramePacket p = MakePacket();
  FramePacket loaded;
  REQUIRE(Deserialize(Serialize(p), &loaded));
  REQUIRE(loaded.memory_refs.size() == 5);
  CHECK(loaded.memory_refs[2].kind == MemoryKind::kTextureBase);
  CHECK(loaded.memory_refs[2].slot == 1);
  CHECK(loaded.memory_refs[4].kind == MemoryKind::kResolveDestination);
  CHECK(loaded.draws[1].flags == kDrawResolve);
  REQUIRE(loaded.memory_snapshots.size() == 2);
  CHECK(loaded.memory_snapshots[0].bytes.size() == 96);
  CHECK(loaded.memory_snapshots[0].bytes[95] == 95);
  CHECK(loaded.memory_snapshots[1].bytes.empty());
}

TEST_CASE("RegisterValue reads through packed blocks", "[ir]") {
  const FramePacket p = MakePacket();
  const Draw& indexed = p.draws[0];
  const Draw& rects = p.draws[1];
  uint32_t v = 0;

  // Context (seed 0: register 0x2000 + i holds i), except the per-draw registers.
  REQUIRE(p.RegisterValue(indexed, 0x2208, &v));
  CHECK(v == 0x208);
  CHECK_FALSE(p.RegisterValue(indexed, 0x21FC, &v));

  // Vertex floats c0, c5, c64 packed in that order (seed 0x10000).
  REQUIRE(p.RegisterValue(indexed, 0x4000 + 5 * 4 + 1, &v));  // c5.y
  CHECK(v == 0x10000 + 4 * 1 + 1);
  REQUIRE(p.RegisterValue(indexed, 0x4000 + 64 * 4 + 3, &v));  // c64.w
  CHECK(v == 0x10000 + 4 * 2 + 3);
  CHECK_FALSE(p.RegisterValue(indexed, 0x4000 + 1 * 4, &v));   // c1: not read
  REQUIRE(p.RegisterValue(rects, 0x4000, &v));                 // the other draw's own block
  CHECK(v == 0x40000);

  // Pixel float c2 (seed 0x20000); none for the draw without a pixel shader.
  REQUIRE(p.RegisterValue(indexed, 0x4400 + 2 * 4, &v));
  CHECK(v == 0x20000);
  CHECK_FALSE(p.RegisterValue(rects, 0x4400 + 2 * 4, &v));

  // Fetch dwords 0,1,6..11 (seed 0x30000): dword 7 is the 4th held.
  REQUIRE(p.RegisterValue(indexed, 0x4807, &v));
  CHECK(v == 0x30000 + 3);
  CHECK_FALSE(p.RegisterValue(indexed, 0x4802, &v));
  CHECK_FALSE(p.RegisterValue(rects, 0x4807, &v));  // texture 1 belongs to the pixel shader
  REQUIRE(p.RegisterValue(rects, 0x4801, &v));
  CHECK(v == 0x60000 + 1);

  // Bool/loop (seed 0x50000) and outside every range.
  REQUIRE(p.RegisterValue(indexed, 0x4927, &v));
  CHECK(v == 0x50000 + 0x27);
  CHECK_FALSE(p.RegisterValue(indexed, 0x0100, &v));
  CHECK_FALSE(p.RegisterValue(indexed, 0x4928, &v));
}
