#include "ir/frame_packet.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <type_traits>

namespace renderer::ir {

namespace {

constexpr uint32_t kMagic = 0x50344D46;  // "FM4P" in memory on little-endian hosts
// 2: blocks hold only what the shaders read. 3: memory references and snapshots. 4:
// frontbuffer fetch constant. 5: viz queries (draw conditions and the begin/end events). 6:
// the scene mode (FramePacket::scene_mode). Versions 4 and 5 still load (scene mode unknown).
constexpr uint32_t kVersion = 6;

class Writer {
 public:
  template <typename T>
  void Put(T value) {
    static_assert(std::is_trivially_copyable_v<T>);
    const size_t at = bytes_.size();
    bytes_.resize(at + sizeof(T));
    std::memcpy(bytes_.data() + at, &value, sizeof(T));
  }
  template <typename T, size_t N>
  void Put(const std::array<T, N>& values) {
    for (const T& v : values) Put(v);
  }
  void PutDwords(const std::vector<uint32_t>& dwords) {
    Put(uint32_t(dwords.size()));
    const size_t at = bytes_.size();
    bytes_.resize(at + dwords.size() * sizeof(uint32_t));
    if (!dwords.empty()) std::memcpy(bytes_.data() + at, dwords.data(), dwords.size() * 4);
  }
  void PutBytes(const std::vector<uint8_t>& bytes) {
    Put(uint32_t(bytes.size()));
    bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  }
  std::vector<uint8_t> Take() { return std::move(bytes_); }

 private:
  std::vector<uint8_t> bytes_;
};

class Reader {
 public:
  explicit Reader(std::span<const uint8_t> bytes) : bytes_(bytes) {}
  template <typename T>
  bool Get(T* value) {
    if (bytes_.size() - at_ < sizeof(T)) return false;
    std::memcpy(value, bytes_.data() + at_, sizeof(T));
    at_ += sizeof(T);
    return true;
  }
  template <typename T, size_t N>
  bool Get(std::array<T, N>* values) {
    for (T& v : *values) {
      if (!Get(&v)) return false;
    }
    return true;
  }
  bool GetDwords(std::vector<uint32_t>* dwords) {
    uint32_t count;
    if (!Get(&count) || (bytes_.size() - at_) / 4 < count) return false;
    dwords->resize(count);
    if (count) std::memcpy(dwords->data(), bytes_.data() + at_, size_t(count) * 4);
    at_ += size_t(count) * 4;
    return true;
  }
  bool GetBytes(std::vector<uint8_t>* bytes) {
    uint32_t count;
    if (!Get(&count) || bytes_.size() - at_ < count) return false;
    bytes->assign(bytes_.begin() + at_, bytes_.begin() + at_ + count);
    at_ += count;
    return true;
  }
  // Rejects counts that could not fit in the remaining bytes (at least min_size bytes each).
  bool GetCount(uint32_t* count, size_t min_size) {
    return Get(count) && (bytes_.size() - at_) / min_size >= *count;
  }
  bool AtEnd() const { return at_ == bytes_.size(); }

 private:
  std::span<const uint8_t> bytes_;
  size_t at_ = 0;
};

bool Fail(std::string* error, const char* what) {
  if (error) *error = what;
  return false;
}

bool Bit(std::span<const uint64_t> bits, uint32_t index) {
  return (bits[index >> 6] >> (index & 63)) & 1;
}

// Number of set bits below `index`: the packed position of element `index`.
uint32_t Rank(std::span<const uint64_t> bits, uint32_t index) {
  uint32_t rank = 0;
  for (uint32_t i = 0; i < (index >> 6); ++i) rank += uint32_t(std::popcount(bits[i]));
  if (index & 63) rank += uint32_t(std::popcount(bits[index >> 6] & ((1ull << (index & 63)) - 1)));
  return rank;
}

// Dwords a draw's block of `kind` must have (0 = the draw has no such block).
uint32_t ExpectedCount(const FramePacket& p, const Draw& d, BlockKind kind) {
  const ShaderUsage* vs = p.VertexUsage(d);
  const ShaderUsage* ps = p.PixelUsage(d);
  switch (kind) {
    case BlockKind::kContext:
      return kContextCount;
    case BlockKind::kVertexFloat:
      return vs ? 4 * vs->FloatCount() : 0;
    case BlockKind::kPixelFloat:
      return ps ? 4 * ps->FloatCount() : 0;
    case BlockKind::kFetch:
      return MaskCount(FetchDwordMask(vs, ps));
    case BlockKind::kBoolLoop:
      return kBoolLoopCount;
  }
  return 0;
}

// Every index points at something that exists and every block has the size its draw implies.
bool Validate(const FramePacket& p, std::string* error) {
  for (const StateBlock& b : p.blocks) {
    if (size_t(b.kind) >= kBlockKindCount) return Fail(error, "block kind out of range");
    if (uint64_t(b.offset) + b.count > p.block_dwords.size()) {
      return Fail(error, "block past block_dwords");
    }
  }
  for (const BufferPath& path : p.paths) {
    if (uint64_t(path.offset) + path.count > p.path_addresses.size()) {
      return Fail(error, "path past path_addresses");
    }
  }
  for (const Draw& d : p.draws) {
    if (d.vertex_shader != kNone && d.vertex_shader >= p.shaders.size()) {
      return Fail(error, "draw vertex shader out of range");
    }
    if (d.pixel_shader != kNone && d.pixel_shader >= p.shaders.size()) {
      return Fail(error, "draw pixel shader out of range");
    }
    if (d.buffer_path != kNone && d.buffer_path >= p.paths.size()) {
      return Fail(error, "draw buffer path out of range");
    }
    if (uint64_t(d.memory_offset) + d.memory_count > p.memory_refs.size()) {
      return Fail(error, "draw memory references out of range");
    }
    for (size_t k = 0; k < kBlockKindCount; ++k) {
      const uint32_t expected = ExpectedCount(p, d, BlockKind(k));
      if (!expected) {
        if (d.blocks[k] != kNone) return Fail(error, "draw has a block its shaders do not read");
        continue;
      }
      if (d.blocks[k] >= p.blocks.size()) return Fail(error, "draw block index out of range");
      const StateBlock& b = p.blocks[d.blocks[k]];
      if (size_t(b.kind) != k) return Fail(error, "draw block of the wrong kind");
      if (b.count != expected) return Fail(error, "draw block size does not match its shaders");
    }
  }
  for (const MemoryRef& m : p.memory_refs) {
    if (uint32_t(m.kind) >= kMemoryKindCount) return Fail(error, "memory kind out of range");
  }
  for (const MemorySnapshot& s : p.memory_snapshots) {
    if (!s.bytes.empty() && s.bytes.size() != s.length) {
      return Fail(error, "memory snapshot size does not match its range");
    }
  }
  for (size_t i = 0; i < p.viz_queries.size(); ++i) {
    const VizQueryEvent& e = p.viz_queries[i];
    if (e.draw > p.draws.size() || e.id > 63) return Fail(error, "viz query out of range");
    if (i && e.draw < p.viz_queries[i - 1].draw) return Fail(error, "viz queries out of order");
  }
  return true;
}

void PutUsage(Writer& w, const ShaderUsage& u) {
  w.Put(u.float_constants);
  w.Put(uint32_t(u.float_dynamic_addressing));
  w.Put(u.bool_constants);
  w.Put(u.loop_constants);
  w.Put(u.vertex_fetch);
  w.Put(u.texture_fetch);
}

bool GetUsage(Reader& r, ShaderUsage* u) {
  uint32_t dynamic;
  if (!r.Get(&u->float_constants) || !r.Get(&dynamic) || !r.Get(&u->bool_constants) ||
      !r.Get(&u->loop_constants) || !r.Get(&u->vertex_fetch) || !r.Get(&u->texture_fetch)) {
    return false;
  }
  u->float_dynamic_addressing = dynamic != 0;
  return true;
}

}  // namespace

bool IsPerDrawRegister(uint32_t reg) {
  return std::find(kPerDrawRegisters.begin(), kPerDrawRegisters.end(), reg) !=
         kPerDrawRegisters.end();
}

uint32_t ShaderUsage::FloatCount() const {
  uint32_t count = 0;
  for (uint64_t bits : float_constants) count += uint32_t(std::popcount(bits));
  return count;
}

FetchMask FetchDwordMask(const ShaderUsage* vertex, const ShaderUsage* pixel) {
  FetchMask mask{};
  auto set = [&mask](uint32_t dword) { mask[dword >> 6] |= 1ull << (dword & 63); };
  for (const ShaderUsage* u : {vertex, pixel}) {
    if (!u) continue;
    for (uint32_t i = 0; i < 96; ++i) {
      if ((u->vertex_fetch[i >> 5] >> (i & 31)) & 1) {
        set(2 * i);
        set(2 * i + 1);
      }
    }
    for (uint32_t i = 0; i < 32; ++i) {
      if ((u->texture_fetch >> i) & 1) {
        for (uint32_t j = 0; j < 6; ++j) set(6 * i + j);
      }
    }
  }
  return mask;
}

uint32_t MaskCount(const FetchMask& mask) {
  uint32_t count = 0;
  for (uint64_t bits : mask) count += uint32_t(std::popcount(bits));
  return count;
}

void FramePacket::Clear() {
  frame = 0;
  frontbuffer = width = height = 0;
  frontbuffer_fetch = {};
  scene_mode = SceneMode::kUnknown;
  draws.clear();
  blocks.clear();
  block_dwords.clear();
  shaders.clear();
  paths.clear();
  path_addresses.clear();
  memory_refs.clear();
  memory_snapshots.clear();
  viz_queries.clear();
}

std::span<const uint32_t> FramePacket::BlockData(uint32_t block_index) const {
  const StateBlock& b = blocks[block_index];
  return {block_dwords.data() + b.offset, b.count};
}

const ShaderUsage* FramePacket::VertexUsage(const Draw& draw) const {
  return draw.vertex_shader == kNone ? nullptr : &shaders[draw.vertex_shader].usage;
}

const ShaderUsage* FramePacket::PixelUsage(const Draw& draw) const {
  return draw.pixel_shader == kNone ? nullptr : &shaders[draw.pixel_shader].usage;
}

bool FramePacket::RegisterValue(const Draw& draw, uint32_t reg, uint32_t* value) const {
  auto block = [&](BlockKind kind) -> std::span<const uint32_t> {
    const uint32_t index = draw.blocks[size_t(kind)];
    return index == kNone ? std::span<const uint32_t>() : BlockData(index);
  };
  if (reg >= kContextFirst && reg < kContextFirst + kContextCount) {
    if (IsPerDrawRegister(reg) || block(BlockKind::kContext).empty()) return false;
    *value = block(BlockKind::kContext)[reg - kContextFirst];
    return true;
  }
  if (reg >= kVertexFloatFirst && reg < kFetchFirst) {
    const bool pixel = reg >= kPixelFloatFirst;
    const ShaderUsage* usage = pixel ? PixelUsage(draw) : VertexUsage(draw);
    const uint32_t relative = reg - (pixel ? kPixelFloatFirst : kVertexFloatFirst);
    const uint32_t constant = relative / 4;
    if (!usage || !Bit(usage->float_constants, constant)) return false;
    *value = block(pixel ? BlockKind::kPixelFloat : BlockKind::kVertexFloat)
        [4 * Rank(usage->float_constants, constant) + relative % 4];
    return true;
  }
  if (reg >= kFetchFirst && reg < kFetchFirst + kFetchCount) {
    const FetchMask mask = FetchDwordMask(VertexUsage(draw), PixelUsage(draw));
    const uint32_t dword = reg - kFetchFirst;
    if (!Bit(mask, dword)) return false;
    *value = block(BlockKind::kFetch)[Rank(mask, dword)];
    return true;
  }
  if (reg >= kBoolLoopFirst && reg < kBoolLoopFirst + kBoolLoopCount) {
    if (block(BlockKind::kBoolLoop).empty()) return false;
    *value = block(BlockKind::kBoolLoop)[reg - kBoolLoopFirst];
    return true;
  }
  return false;
}

size_t FramePacket::ByteSize() const {
  size_t size = draws.size() * sizeof(Draw) + blocks.size() * sizeof(StateBlock) +
                block_dwords.size() * 4 + paths.size() * sizeof(BufferPath) +
                path_addresses.size() * 4 + memory_refs.size() * sizeof(MemoryRef) +
                viz_queries.size() * sizeof(VizQueryEvent);
  for (const ShaderRecord& s : shaders) size += sizeof(ShaderRecord) + s.ucode.size() * 4;
  for (const MemorySnapshot& s : memory_snapshots) size += sizeof(MemorySnapshot) + s.bytes.size();
  return size;
}

std::vector<uint8_t> Serialize(const FramePacket& p) {
  Writer w;
  w.Put(kMagic);
  w.Put(kVersion);
  w.Put(p.frame);
  w.Put(p.frontbuffer);
  w.Put(p.width);
  w.Put(p.height);
  w.Put(p.frontbuffer_fetch);
  w.Put(uint32_t(p.scene_mode));

  w.Put(uint32_t(p.draws.size()));
  for (const Draw& d : p.draws) {
    w.Put(d.primitive_type);
    w.Put(d.index_count);
    w.Put(d.source_select);
    w.Put(d.flags);
    w.Put(d.index_base);
    w.Put(d.index_length_bytes);
    w.Put(d.index_format);
    w.Put(d.index_endianness);
    w.Put(d.vertex_shader);
    w.Put(d.pixel_shader);
    w.Put(d.blocks);
    w.Put(d.buffer_path);
    w.Put(d.memory_offset);
    w.Put(d.memory_count);
    w.Put(d.viz_query_condition);
  }
  w.Put(uint32_t(p.blocks.size()));
  for (const StateBlock& b : p.blocks) {
    w.Put(uint32_t(b.kind));
    w.Put(b.hash);
    w.Put(b.offset);
    w.Put(b.count);
  }
  w.PutDwords(p.block_dwords);
  w.Put(uint32_t(p.shaders.size()));
  for (const ShaderRecord& s : p.shaders) {
    w.Put(s.hash);
    PutUsage(w, s.usage);
    w.PutDwords(s.ucode);
  }
  w.Put(uint32_t(p.paths.size()));
  for (const BufferPath& path : p.paths) {
    w.Put(path.offset);
    w.Put(path.count);
  }
  w.PutDwords(p.path_addresses);
  w.Put(uint32_t(p.memory_refs.size()));
  for (const MemoryRef& m : p.memory_refs) {
    w.Put(m.address);
    w.Put(m.length);
    w.Put(uint32_t(m.kind) | uint32_t(m.slot) << 8);
    w.Put(m.version);
  }
  w.Put(uint32_t(p.memory_snapshots.size()));
  for (const MemorySnapshot& s : p.memory_snapshots) {
    w.Put(s.address);
    w.Put(s.length);
    w.Put(s.version);
    w.PutBytes(s.bytes);
  }
  w.Put(uint32_t(p.viz_queries.size()));
  for (const VizQueryEvent& e : p.viz_queries) {
    w.Put(e.draw);
    w.Put(uint32_t(e.id) | uint32_t(e.end) << 8);
  }
  return w.Take();
}

bool Deserialize(std::span<const uint8_t> bytes, FramePacket* out, std::string* error) {
  Reader r(bytes);
  FramePacket p;
  uint32_t magic, version, count;
  if (!r.Get(&magic) || magic != kMagic) return Fail(error, "not a frame packet");
  if (!r.Get(&version) || version < 4 || version > kVersion) {
    return Fail(error, "unsupported version");
  }
  if (!r.Get(&p.frame) || !r.Get(&p.frontbuffer) || !r.Get(&p.width) || !r.Get(&p.height) ||
      !r.Get(&p.frontbuffer_fetch)) {
    return Fail(error, "truncated header");
  }
  if (version >= 6) {
    uint32_t mode;
    if (!r.Get(&mode)) return Fail(error, "truncated header");
    if (mode > uint32_t(SceneMode::kOnePass)) return Fail(error, "bad scene mode");
    p.scene_mode = SceneMode(mode);
  }

  const bool viz = version >= 5;
  const size_t draw_bytes = (viz ? 14 : 13) * 4 + kBlockKindCount * 4;
  if (!r.GetCount(&count, draw_bytes)) return Fail(error, "bad draw count");
  p.draws.resize(count);
  for (Draw& d : p.draws) {
    if (!r.Get(&d.primitive_type) || !r.Get(&d.index_count) || !r.Get(&d.source_select) ||
        !r.Get(&d.flags) || !r.Get(&d.index_base) || !r.Get(&d.index_length_bytes) ||
        !r.Get(&d.index_format) || !r.Get(&d.index_endianness) || !r.Get(&d.vertex_shader) ||
        !r.Get(&d.pixel_shader) || !r.Get(&d.blocks) || !r.Get(&d.buffer_path) ||
        !r.Get(&d.memory_offset) || !r.Get(&d.memory_count) ||
        (viz && !r.Get(&d.viz_query_condition))) {
      return Fail(error, "truncated draw");
    }
  }
  if (!r.GetCount(&count, 20)) return Fail(error, "bad block count");
  p.blocks.resize(count);
  for (StateBlock& b : p.blocks) {
    uint32_t kind;
    if (!r.Get(&kind) || !r.Get(&b.hash) || !r.Get(&b.offset) || !r.Get(&b.count)) {
      return Fail(error, "truncated block");
    }
    if (kind >= kBlockKindCount) return Fail(error, "block kind out of range");
    b.kind = BlockKind(kind);
  }
  if (!r.GetDwords(&p.block_dwords)) return Fail(error, "truncated block data");
  constexpr size_t kShaderBytes = 8 + 32 + 4 + 32 + 4 + 12 + 4 + 4;
  if (!r.GetCount(&count, kShaderBytes)) return Fail(error, "bad shader count");
  p.shaders.resize(count);
  for (ShaderRecord& s : p.shaders) {
    if (!r.Get(&s.hash) || !GetUsage(r, &s.usage) || !r.GetDwords(&s.ucode)) {
      return Fail(error, "truncated shader");
    }
  }
  if (!r.GetCount(&count, 8)) return Fail(error, "bad path count");
  p.paths.resize(count);
  for (BufferPath& path : p.paths) {
    if (!r.Get(&path.offset) || !r.Get(&path.count)) return Fail(error, "truncated path");
  }
  if (!r.GetDwords(&p.path_addresses)) return Fail(error, "truncated path data");
  if (!r.GetCount(&count, 20)) return Fail(error, "bad memory reference count");
  p.memory_refs.resize(count);
  for (MemoryRef& m : p.memory_refs) {
    uint32_t kind_slot;
    if (!r.Get(&m.address) || !r.Get(&m.length) || !r.Get(&kind_slot) || !r.Get(&m.version)) {
      return Fail(error, "truncated memory reference");
    }
    if ((kind_slot & 0xFF) >= kMemoryKindCount || kind_slot >> 16) {
      return Fail(error, "memory kind out of range");
    }
    m.kind = MemoryKind(kind_slot & 0xFF);
    m.slot = uint8_t(kind_slot >> 8);
  }
  if (!r.GetCount(&count, 20)) return Fail(error, "bad memory snapshot count");
  p.memory_snapshots.resize(count);
  for (MemorySnapshot& s : p.memory_snapshots) {
    if (!r.Get(&s.address) || !r.Get(&s.length) || !r.Get(&s.version) || !r.GetBytes(&s.bytes)) {
      return Fail(error, "truncated memory snapshot");
    }
  }
  if (viz) {
    if (!r.GetCount(&count, 8)) return Fail(error, "bad viz query count");
    p.viz_queries.resize(count);
    for (VizQueryEvent& e : p.viz_queries) {
      uint32_t id_end;
      if (!r.Get(&e.draw) || !r.Get(&id_end)) return Fail(error, "truncated viz query");
      if ((id_end & 0xFF) > 63 || id_end >> 9) return Fail(error, "viz query out of range");
      e.id = uint8_t(id_end);
      e.end = (id_end >> 8) != 0;
    }
  }
  if (!r.AtEnd()) return Fail(error, "trailing bytes");
  if (!Validate(p, error)) return false;
  *out = std::move(p);
  return true;
}

}  // namespace renderer::ir
