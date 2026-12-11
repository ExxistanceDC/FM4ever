#include "capture/frame_recorder.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

#include <xxhash.h>

#include <rex/graphics/registers.h>
#include <rex/logging.h>
#include <rex/system/xmemory.h>

#include "exec/path_text.h"

#if !defined(_WIN32)
#include "app/win32_shim.h"  // localtime_s (fm4\src\app)
#endif

namespace renderer::capture {

namespace {

using Clock = std::chrono::steady_clock;

uint64_t VersionKey(const ir::MemoryRef& m) {
  const uint64_t parts[3] = {m.address, m.length, m.version};
  return XXH3_64bits(parts, sizeof(parts));
}

// A range's bytes from guest physical memory, cut at the end of its 512 MB as MemoryTracker::Pages
// cuts it (a range from the guest's registers can name any length).
ir::MemorySnapshot Snapshot(rex::memory::Memory* memory, uint32_t address, uint32_t length, uint64_t version) {
  const uint32_t at = address & (MemoryTracker::kPhysicalSize - 1);
  const uint32_t kept = uint32_t(std::min<uint64_t>(length, uint64_t(MemoryTracker::kPhysicalSize) - at));
  memory->ProvidePhysicalMemory(address, kept);
  const uint8_t* data = memory->TranslatePhysical(address);
  return {address, kept, version, std::vector<uint8_t>(data, data + kept)};
}

// Measures the time spent inside the recorder.
class Timed {
 public:
  explicit Timed(Clock::duration& total) : total_(total), start_(Clock::now()) {}
  ~Timed() { total_ += Clock::now() - start_; }

 private:
  Clock::duration& total_;
  Clock::time_point start_;
};

}  // namespace

// Writes a sequence's frames on a thread of its own, so the command processor only hands each
// frame over (a race frame's first packet is 100-200 MB; writing it in place stalled the game for
// a second, and the frames after were no longer the game's steady state).
class FrameRecorder::SequenceWriter {
 public:
  SequenceWriter(std::filesystem::path directory, std::string info, uint32_t count)
      : directory_(std::move(directory)), count_(count) {
    std::error_code ec;
    std::filesystem::create_directories(directory_, ec);
    std::ofstream(directory_ / "sequence.txt", std::ios::binary) << info;
    std::ofstream(directory_ / "frames.tsv", std::ios::binary) << ir::SequenceFramesHeader() << "\n";
    thread_ = std::thread([this] { Main(); });
  }
  ~SequenceWriter() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    ready_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  void Add(ir::FramePacket packet, std::string line) {
    pending_.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard lock(mutex_);
      queue_.push_back({std::move(packet), std::move(line)});
    }
    ready_.notify_one();
  }
  // Frames handed over and not written yet.
  bool Busy() const { return pending_.load(std::memory_order_acquire) != 0; }

 private:
  struct Item {
    ir::FramePacket packet;
    std::string line;
  };
  void Main() {
    for (;;) {
      Item item;
      {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return stop_ || !queue_.empty(); });
        if (queue_.empty()) return;
        item = std::move(queue_.front());
        queue_.pop_front();
      }
      size_t stored = 0;
      for (const ir::MemorySnapshot& s : item.packet.memory_snapshots) stored += s.bytes.size();
      const std::vector<uint8_t> bytes = ir::Serialize(item.packet);
      const auto path = directory_ / ("frame-" + std::to_string(item.packet.frame) + ".fpk");
      std::ofstream out(path, std::ios::binary);
      out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
      out.close();
      if (!out && !failed_) {
        failed_ = true;
        REXLOG_ERROR("[sequence] {} could not be written (is the drive full?)", PathText(path));
      }
      std::ofstream(directory_ / "frames.tsv", std::ios::binary | std::ios::app) << item.line << "\n";
      if (!written_) first_ = item.packet.frame;
      ++written_;
      bytes_ += bytes.size();
      snapshot_bytes_ += stored;
      draws_ += item.packet.draws.size();
      if (written_ == 1) first_snapshot_mb_ = stored / 1048576.0;
      // The first frame, then every 100th: a key's sequence is up to 600 frames.
      if (written_ == 1 || written_ % 100 == 0) {
        REXLOG_INFO("[sequence] frame {} ({} of {}): {} draws, {} new memory versions ({:.1f} MB), "
                    "{:.1f} MB written",
                    item.packet.frame, written_, count_, item.packet.draws.size(),
                    item.packet.memory_snapshots.size(), stored / 1048576.0, bytes.size() / 1048576.0);
      }
      if (written_ == count_) {
        char when[32] = {};
        const std::time_t now = std::time(nullptr);
        std::tm local;
        localtime_s(&local, &now);
        std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &local);
        std::ofstream(directory_ / "sequence.txt", std::ios::binary | std::ios::app)
            << "# written " << when << "\nframes=" << written_ << "\nfirst_frame=" << first_
            << "\nlast_frame=" << item.packet.frame << "\nbytes=" << bytes_
            << "\nsnapshot_bytes=" << snapshot_bytes_ << "\ndraws=" << draws_ << "\ncomplete=1\n";
        REXLOG_INFO("[sequence] {} frames ({} to {}) written to {}: {:.1f} MB ({:.1f} MB of memory "
                    "versions, the first frame {:.1f} of them)",
                    written_, first_, item.packet.frame, PathText(directory_), bytes_ / 1048576.0,
                    snapshot_bytes_ / 1048576.0, first_snapshot_mb_);
      }
      pending_.fetch_sub(1, std::memory_order_release);
    }
  }

  std::filesystem::path directory_;
  uint32_t count_ = 0;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<Item> queue_;
  bool stop_ = false;
  std::atomic<uint32_t> pending_{0};
  // Writer thread only.
  uint64_t written_ = 0, first_ = 0, bytes_ = 0, snapshot_bytes_ = 0, draws_ = 0;
  double first_snapshot_mb_ = 0;
  bool failed_ = false;
};

namespace {
std::atomic<uint8_t> g_scene_mode{uint8_t(ir::SceneMode::kUnknown)};  // SetSceneMode
}  // namespace

void FrameRecorder::SetSceneMode(ir::SceneMode mode) { g_scene_mode.store(uint8_t(mode), std::memory_order_relaxed); }

FrameRecorder::FrameRecorder(Options options) : options_(std::move(options)) {
  last_block_.fill(ir::kNone);
  if (options_.memory) tracker_ = std::make_unique<MemoryTracker>(*options_.memory);
  resolve_dump_armed_ = options_.dump_on_resolve_format >= 0;
  dump_this_frame_ = options_.dump_frame == 1;
  if (options_.sequence_count && !options_.sequence_after_start) {
    sequence_first_ = std::max<uint64_t>(options_.sequence_first, 1);
    sequence_frame_ = sequence_first_ == 1;
  }
  dumping_ = dump_this_frame_ || resolve_dump_armed_ || sequence_frame_;
}

FrameRecorder::~FrameRecorder() = default;

bool FrameRecorder::SequenceBusy() const {
  return (options_.sequence_count && !sequence_done_) || (sequence_writer_ && sequence_writer_->Busy());
}

bool FrameRecorder::RequestSequence(uint64_t first, uint32_t count, std::filesystem::path directory,
                                    std::string info) {
  if (SequenceBusy() || !count || first < frames_ + 2) return false;
  sequence_writer_.reset();  // the last sequence's, all written: its thread ends
  options_.sequence_count = count;
  options_.sequence_first = first;
  options_.sequence_after_start = false;
  options_.sequence_directory = std::move(directory);
  options_.sequence_info = std::move(info);
  sequence_first_ = first;
  sequence_done_ = false;
  sequence_versions_.clear();
  sequence_writes_.clear();
  sequence_noted_valid_ = false;
  return true;
}

bool FrameRecorder::SequenceNeedsBytes(const ir::MemoryRef& ref) {
  if (sequence_versions_.count(VersionKey(ref))) return false;  // held already
  // The parts of the range the executor would copy (Executor::UploadMemory, chain mode): all of
  // it but its own resolve output of a version no newer than the read's that nothing has written
  // over since (the live executor asks its memory tracker; so does this, with its own).
  std::vector<std::pair<uint32_t, uint32_t>> parts = {{ref.address, ref.address + ref.length}};
  for (const SequenceWrite& w : sequence_writes_) {
    if (w.end <= ref.address || w.start >= ref.address + ref.length || w.version > ref.version) {
      continue;
    }
    if (tracker_->Version(w.start, w.end - w.start) != w.version) continue;
    std::vector<std::pair<uint32_t, uint32_t>> remaining;
    for (const auto& [start, end] : parts) {
      if (w.end <= start || w.start >= end) {
        remaining.push_back({start, end});
        continue;
      }
      if (start < w.start) remaining.push_back({start, w.start});
      if (w.end < end) remaining.push_back({w.end, end});
    }
    parts = std::move(remaining);
    if (parts.empty()) return false;  // all of it the executor's own: no bytes
  }
  sequence_versions_.insert(VersionKey(ref));
  return true;
}

void FrameRecorder::NoteSequenceResolve(uint32_t start, uint32_t end, uint64_t version) {
  // As Executor::Resolve: the writes it overlaps are dropped (their bytes outside it included).
  std::erase_if(sequence_writes_, [&](const SequenceWrite& w) { return w.start < end && w.end > start; });
  sequence_writes_.push_back({start, end, version});
}

bool FrameRecorder::OnOcclusionQuery(uint32_t sample_counts_address, bool) {
  if (sequence_frame_) {
    sequence_occlusion_.emplace_back(uint32_t(packet_.draws.size()), sample_counts_address);
  }
  return false;
}

void FrameRecorder::NoteSequenceFrame(const ir::SequenceFrame& frame) {
  sequence_noted_ = frame;
  sequence_noted_valid_ = true;
}

void FrameRecorder::FinishSequenceFrame(const rex::system::GpuSwapInfo& swap) {
  ir::SequenceFrame line;
  if (sequence_noted_valid_ && sequence_noted_.frame == packet_.frame) {
    line = sequence_noted_;
  } else {
    REXLOG_WARN("[sequence] frame {}: the renderer's view of it is missing (noted frame {}); "
                "written with defaults",
                packet_.frame, sequence_noted_valid_ ? sequence_noted_.frame : 0);
    line.frame = packet_.frame;
  }
  sequence_noted_valid_ = false;
  line.occlusion = std::move(sequence_occlusion_);
  sequence_occlusion_.clear();
  // The frontbuffer: its version, and its bytes when no resolve of the sequence made them (a
  // frontbuffer the CPU filled).
  const rex::system::GpuMemoryRange& fb = swap.frontbuffer_texture;
  if (tracker_ && fb.length) {
    tracker_->BeginDraw();
    const ir::MemoryRef ref = {fb.address, fb.length, ir::MemoryKind::kTextureBase, 0,
                               tracker_->Version(fb.address, fb.length)};
    line.frontbuffer_address = fb.address;
    line.frontbuffer_length = fb.length;
    line.frontbuffer_version = ref.version;
    if (SequenceNeedsBytes(ref)) {
      packet_.memory_snapshots.push_back(Snapshot(options_.memory, fb.address, fb.length, ref.version));
    }
  }
  if (!sequence_writer_) {
    sequence_writer_ = std::make_unique<SequenceWriter>(options_.sequence_directory,
                                                        options_.sequence_info,
                                                        options_.sequence_count);
    REXLOG_INFO("[sequence] recording {} frames from frame {} to {}", options_.sequence_count,
                packet_.frame, PathText(options_.sequence_directory));
  }
  const std::string text = ir::FormatSequenceFrame(line);
  const uint64_t frame = packet_.frame;
  sequence_writer_->Add(std::move(packet_), text);
  packet_ = {};
  packet_.frame = frame;
  if (frame + 1 >= sequence_first_ + options_.sequence_count) {
    sequence_done_ = true;
    // The sets are not needed any more.
    sequence_versions_ = {};
    sequence_writes_ = {};
  }
}

void FrameRecorder::RecordMemory(const rex::system::GpuDrawInfo& info, ir::Draw& draw) {
  using Kind = rex::system::GpuMemoryRange::Kind;
  draw.memory_offset = uint32_t(packet_.memory_refs.size());
  tracker_->BeginDraw();
  // Reads first; a resolve writes its destination after reading everything else.
  const rex::system::GpuMemoryRange* destination = nullptr;
  for (uint32_t i = 0; i < info.memory_range_count; ++i) {
    const rex::system::GpuMemoryRange& r = info.memory_ranges[i];
    if (r.kind == Kind::kResolveDestination) {
      destination = &r;
      continue;
    }
    packet_.memory_refs.push_back({r.address, r.length, ir::MemoryKind(r.kind), r.slot,
                                   tracker_->Version(r.address, r.length)});
    totals_.memory_bytes += r.length;
    // In the frame being dumped, keep each version's bytes as the draw sees them: the game may
    // rewrite a buffer later in the same frame.
    if (dumping_) {
      const ir::MemoryRef& m = packet_.memory_refs.back();
      if (sequence_frame_ ? SequenceNeedsBytes(m) : dump_versions_.emplace(VersionKey(m), true).second) {
        packet_.memory_snapshots.push_back(Snapshot(options_.memory, m.address, m.length, m.version));
      }
    }
  }
  if (destination && sequence_frame_ && options_.sequence_destination_before) {
    // The live renderer, rendering for the guest, has its executor copy the destination as it is
    // before the resolve (its bytes outside the resolved rectangle go back to guest memory with the
    // output): the same reference, kind vertex buffer, slot Executor::kDestinationBeforeSlot (0xFF).
    packet_.memory_refs.push_back({destination->address, destination->length,
                                   ir::MemoryKind::kVertexBuffer, 0xFF,
                                   tracker_->Version(destination->address, destination->length)});
    const ir::MemoryRef& m = packet_.memory_refs.back();
    if (SequenceNeedsBytes(m)) {
      packet_.memory_snapshots.push_back(Snapshot(options_.memory, m.address, m.length, m.version));
    }
  }
  if (destination) {
    // The SDK's readback write-back of these bytes keeps this version (chained replays keep
    // the executor's own resolve output for it).
    tracker_->MarkResolved(destination->address, destination->length);
    packet_.memory_refs.push_back(
        {destination->address, destination->length, ir::MemoryKind::kResolveDestination, 0,
         tracker_->Version(destination->address, destination->length)});
    totals_.resolves++;
    // A sequence's executor makes this version itself: reads within it need no bytes.
    if (sequence_frame_) {
      NoteSequenceResolve(destination->address, destination->address + destination->length,
                          packet_.memory_refs.back().version);
    }
  }
  draw.memory_count = uint32_t(packet_.memory_refs.size()) - draw.memory_offset;
  totals_.memory_refs += draw.memory_count;
}

void FrameRecorder::OnIndirectBufferBegin(uint32_t guest_physical_address, uint32_t, uint32_t) {
  Timed timed(totals_.time);
  path_stack_.push_back(guest_physical_address);
  current_path_ = ir::kNone;
}

void FrameRecorder::OnIndirectBufferEnd(uint32_t) {
  Timed timed(totals_.time);
  if (!path_stack_.empty()) path_stack_.pop_back();
  current_path_ = ir::kNone;
}

uint32_t FrameRecorder::InternBlock(ir::BlockKind kind, const std::vector<uint32_t>& data) {
  if (data.empty()) return ir::kNone;
  const size_t k = size_t(kind);
  const size_t bytes = data.size() * 4;
  auto same = [&](uint32_t block) {
    const ir::StateBlock& b = packet_.blocks[block];
    return b.count == data.size() &&
           !std::memcmp(packet_.block_dwords.data() + b.offset, data.data(), bytes);
  };

  // Most consecutive draws share most state: compare with the previous draw's block first.
  if (last_block_[k] != ir::kNone && same(last_block_[k])) return last_block_[k];
  const uint64_t hash = XXH3_64bits(data.data(), bytes);
  auto& index = block_index_[k];
  if (auto it = index.find(hash); it != index.end()) {
    if (same(it->second)) return last_block_[k] = it->second;
    REXLOG_WARN("[renderer] block hash collision ({}, {:016X}); storing both", k, hash);
  }
  const uint32_t block = uint32_t(packet_.blocks.size());
  packet_.blocks.push_back(
      {kind, hash, uint32_t(packet_.block_dwords.size()), uint32_t(data.size())});
  packet_.block_dwords.insert(packet_.block_dwords.end(), data.begin(), data.end());
  index.try_emplace(hash, block);
  return last_block_[k] = block;
}

uint32_t FrameRecorder::InternShader(uint64_t hash, const uint32_t* ucode, uint32_t dwords,
                                     const rex::system::GpuShaderUsage& u) {
  if (!ucode) return ir::kNone;
  if (auto it = shader_index_.find(hash); it != shader_index_.end()) return it->second;
  ir::ShaderUsage usage;
  std::copy(std::begin(u.float_constants), std::end(u.float_constants),
            usage.float_constants.begin());
  usage.float_dynamic_addressing = u.float_dynamic_addressing;
  std::copy(std::begin(u.bool_constants), std::end(u.bool_constants),
            usage.bool_constants.begin());
  usage.loop_constants = u.loop_constants;
  std::copy(std::begin(u.vertex_fetch), std::end(u.vertex_fetch), usage.vertex_fetch.begin());
  usage.texture_fetch = u.texture_fetch;
  const uint32_t shader = uint32_t(packet_.shaders.size());
  packet_.shaders.push_back({hash, usage, std::vector<uint32_t>(ucode, ucode + dwords)});
  shader_index_.emplace(hash, shader);
  return shader;
}

uint32_t FrameRecorder::InternPath() {
  if (path_stack_.empty()) return ir::kNone;
  if (current_path_ != ir::kNone) return current_path_;
  const size_t bytes = path_stack_.size() * 4;
  const uint64_t hash = XXH3_64bits(path_stack_.data(), bytes);
  if (auto it = path_index_.find(hash); it != path_index_.end()) {
    const ir::BufferPath& p = packet_.paths[it->second];
    if (p.count == path_stack_.size() &&
        !std::memcmp(packet_.path_addresses.data() + p.offset, path_stack_.data(), bytes)) {
      return current_path_ = it->second;
    }
  }
  const uint32_t path = uint32_t(packet_.paths.size());
  packet_.paths.push_back({uint32_t(packet_.path_addresses.size()), uint32_t(path_stack_.size())});
  packet_.path_addresses.insert(packet_.path_addresses.end(), path_stack_.begin(),
                                path_stack_.end());
  path_index_.try_emplace(hash, path);
  return current_path_ = path;
}

void FrameRecorder::OnVizQuery(uint32_t id, bool end) {
  if (!Recording()) return;
  packet_.viz_queries.push_back({uint32_t(packet_.draws.size()), uint8_t(id & 63), end});
}

void FrameRecorder::OnDraw(const rex::system::GpuDrawInfo& info) {
  if (!Recording()) {
    ++unrecorded_draws_;
    return;
  }
  Timed timed(totals_.time);
  if (!info.registers || info.register_count < ir::kRegisterFileMinimum) return;
  ir::Draw& d = packet_.draws.emplace_back();
  d.primitive_type = info.primitive_type;
  d.index_count = info.index_count;
  d.source_select = info.source_select;
  d.flags = info.major_mode_explicit ? ir::kDrawMajorModeExplicit : 0;
  d.index_base = info.index_base;
  d.index_length_bytes = info.index_length_bytes;
  d.index_format = info.index_format;
  d.index_endianness = info.index_endianness;
  d.vertex_shader = InternShader(info.vertex_shader_hash, info.vertex_shader_ucode,
                                 info.vertex_shader_dwords, info.vertex_shader_usage);
  d.pixel_shader = InternShader(info.pixel_shader_hash, info.pixel_shader_ucode,
                                info.pixel_shader_dwords, info.pixel_shader_usage);
  const ir::ShaderUsage* vs = packet_.VertexUsage(d);
  const ir::ShaderUsage* ps = packet_.PixelUsage(d);
  const uint32_t* regs = info.registers;

  // Context: the whole range minus the per-draw registers (their meaning is in the Draw).
  scratch_.assign(regs + ir::kContextFirst, regs + ir::kContextFirst + ir::kContextCount);
  for (uint32_t reg : ir::kPerDrawRegisters) scratch_[reg - ir::kContextFirst] = 0;
  d.blocks[size_t(ir::BlockKind::kContext)] = InternBlock(ir::BlockKind::kContext, scratch_);

  // Float constants the shaders read, packed in bit order.
  auto gather_floats = [&](const ir::ShaderUsage* usage, uint32_t first) {
    scratch_.clear();
    if (!usage) return;
    for (uint32_t word = 0; word < usage->float_constants.size(); ++word) {
      for (uint64_t bits = usage->float_constants[word]; bits; bits &= bits - 1) {
        const uint32_t reg = first + 4 * (word * 64 + uint32_t(std::countr_zero(bits)));
        scratch_.insert(scratch_.end(), regs + reg, regs + reg + 4);
      }
    }
  };
  gather_floats(vs, ir::kVertexFloatFirst);
  d.blocks[size_t(ir::BlockKind::kVertexFloat)] = InternBlock(ir::BlockKind::kVertexFloat, scratch_);
  gather_floats(ps, ir::kPixelFloatFirst);
  d.blocks[size_t(ir::BlockKind::kPixelFloat)] = InternBlock(ir::BlockKind::kPixelFloat, scratch_);

  // Fetch-constant dwords the shaders read.
  scratch_.clear();
  const ir::FetchMask mask = ir::FetchDwordMask(vs, ps);
  for (uint32_t word = 0; word < mask.size(); ++word) {
    for (uint64_t bits = mask[word]; bits; bits &= bits - 1) {
      scratch_.push_back(regs[ir::kFetchFirst + word * 64 + uint32_t(std::countr_zero(bits))]);
    }
  }
  d.blocks[size_t(ir::BlockKind::kFetch)] = InternBlock(ir::BlockKind::kFetch, scratch_);

  scratch_.assign(regs + ir::kBoolLoopFirst, regs + ir::kBoolLoopFirst + ir::kBoolLoopCount);
  d.blocks[size_t(ir::BlockKind::kBoolLoop)] = InternBlock(ir::BlockKind::kBoolLoop, scratch_);

  d.buffer_path = InternPath();
  if (info.is_resolve) d.flags |= ir::kDrawResolve;
  if (info.is_resolve && resolve_dump_armed_) {
    rex::graphics::reg::RB_COPY_DEST_INFO dest;
    dest.value = regs[rex::graphics::XE_GPU_REG_RB_COPY_DEST_INFO];
    if (int32_t(dest.copy_dest_format) == options_.dump_on_resolve_format) {
      resolve_dump_matched_ = true;
    }
  }
  d.viz_query_condition = info.viz_query_condition;
  if (tracker_) RecordMemory(info, d);

  if (options_.verify_every_draws && ++draws_seen_ % options_.verify_every_draws == 0) {
    Verify(d, regs);
    if (tracker_) VerifyMemory(d);
  }
}

void FrameRecorder::VerifyMemory(const ir::Draw& draw) {
  // A version must always stand for the same bytes. If a (range, version) seen before now hashes
  // differently, a write reached the range without raising its version.
  if (version_hashes_.size() > (1u << 18)) version_hashes_.clear();
  for (uint32_t i = 0; i < draw.memory_count; ++i) {
    const ir::MemoryRef& m = packet_.memory_refs[draw.memory_offset + i];
    if (m.kind == ir::MemoryKind::kResolveDestination) continue;  // not written yet
    const uint32_t at = m.address & (MemoryTracker::kPhysicalSize - 1);
    const uint32_t kept = uint32_t(std::min<uint64_t>(m.length, uint64_t(MemoryTracker::kPhysicalSize) - at));
    options_.memory->ProvidePhysicalMemory(m.address, kept);
    const uint64_t hash = XXH3_64bits(options_.memory->TranslatePhysical(m.address), kept);
    auto [it, inserted] = version_hashes_.try_emplace(VersionKey(m), hash);
    totals_.verified_ranges++;
    if (!inserted && it->second != hash) {
      if (totals_.stale_versions++ < 8) {
        REXLOG_WARN("[renderer] verify: memory {:08X}+{:X} (kind {}, slot {}) changed without a "
                    "new version ({})",
                    m.address, m.length, uint32_t(m.kind), m.slot, m.version);
      }
      it->second = hash;
    }
  }
}

void FrameRecorder::Verify(const ir::Draw& draw, const uint32_t* registers) {
  // Every register the packet claims to hold must read back as the live value, and every
  // register the draw's shaders read must be held.
  const ir::ShaderUsage* vs = packet_.VertexUsage(draw);
  const ir::ShaderUsage* ps = packet_.PixelUsage(draw);
  const ir::FetchMask fetch = ir::FetchDwordMask(vs, ps);
  auto used = [&](uint32_t reg) {
    if (reg >= ir::kContextFirst && reg < ir::kContextFirst + ir::kContextCount) {
      return !ir::IsPerDrawRegister(reg);
    }
    auto float_used = [](const ir::ShaderUsage* u, uint32_t constant) {
      return u && ((u->float_constants[constant >> 6] >> (constant & 63)) & 1);
    };
    if (reg >= ir::kVertexFloatFirst && reg < ir::kPixelFloatFirst) {
      return float_used(vs, (reg - ir::kVertexFloatFirst) / 4);
    }
    if (reg >= ir::kPixelFloatFirst && reg < ir::kFetchFirst) {
      return float_used(ps, (reg - ir::kPixelFloatFirst) / 4);
    }
    if (reg >= ir::kFetchFirst && reg < ir::kFetchFirst + ir::kFetchCount) {
      const uint32_t dword = reg - ir::kFetchFirst;
      return ((fetch[dword >> 6] >> (dword & 63)) & 1) != 0;
    }
    return reg >= ir::kBoolLoopFirst && reg < ir::kBoolLoopFirst + ir::kBoolLoopCount;
  };
  totals_.verified_draws++;
  for (uint32_t reg = ir::kContextFirst; reg < ir::kRegisterFileMinimum; ++reg) {
    uint32_t value;
    const bool held = packet_.RegisterValue(draw, reg, &value);
    if (held != used(reg) || (held && value != registers[reg])) {
      if (totals_.mismatches++ < 8) {
        REXLOG_WARN("[renderer] verify: register {:04X} held={} used={} value {:08X} live {:08X}",
                    reg, held, used(reg), held ? value : 0, registers[reg]);
      }
    }
    if (held) totals_.verified_registers++;
  }
}

void FrameRecorder::OnSwap(const rex::system::GpuSwapInfo& swap) {
  {
    Timed timed(totals_.time);
    packet_.frame = ++frames_;
    packet_.frontbuffer = swap.frontbuffer_address;
    packet_.width = swap.width;
    packet_.height = swap.height;
    packet_.scene_mode = ir::SceneMode(g_scene_mode.load(std::memory_order_relaxed));
    if (swap.registers && swap.register_count >= ir::kFetchFirst + 6) {
      std::copy_n(swap.registers + ir::kFetchFirst, 6, packet_.frontbuffer_fetch.begin());
    }
    // The presented image, for comparing a renderer against this frame.
    const rex::system::GpuMemoryRange& fb = swap.frontbuffer_texture;
    if (dumping_ && !sequence_frame_ && options_.memory && fb.length) {
      packet_.memory_snapshots.push_back(Snapshot(options_.memory, fb.address, fb.length,
                                                  tracker_ ? tracker_->Version(fb.address, fb.length) : 0));
    }
    totals_.frames++;
    if (Recording()) totals_.recorded++;
    totals_.draws += packet_.draws.size() + unrecorded_draws_;
    totals_.bytes += packet_.ByteSize();
    totals_.shaders += packet_.shaders.size();
    totals_.paths += packet_.paths.size();
    for (const ir::StateBlock& b : packet_.blocks) totals_.blocks[size_t(b.kind)]++;
  }
  if (sequence_frame_) {
    FinishSequenceFrame(swap);
    dumping_ = false;
  } else if (dumping_) {
    if (resolve_dump_armed_ && !resolve_dump_matched_ && !dump_this_frame_) {
      dump_versions_.clear();  // not the frame waited for: its bytes go with the packet
    } else {
      if (resolve_dump_matched_) {
        REXLOG_INFO("[renderer] frame {} resolves to texture format {}: writing it",
                    packet_.frame, options_.dump_on_resolve_format);
        resolve_dump_armed_ = false;
      }
      Dump();
      dumping_ = false;
    }
  }
  resolve_dump_matched_ = false;
  dump_this_frame_ = false;
  // Decide whether the next frame is dumped.
  if (options_.dump_frame && packet_.frame + 1 >= options_.dump_frame &&
      packet_.frame + 1 < options_.dump_frame + std::max<uint32_t>(options_.dump_count, 1)) {
    dump_this_frame_ = true;
  }
  dump_name_.clear();
  if (dump_requested_) {
    dump_requested_ = false;
    dump_this_frame_ = true;
    dump_name_ = std::move(requested_name_);
    requested_name_.clear();
  }
  if (options_.dump_min_draws && !dumped_by_draws_ &&
      packet_.draws.size() + unrecorded_draws_ >= options_.dump_min_draws) {
    dumped_by_draws_ = true;
    dump_this_frame_ = true;
  }
  // A sequence: its first frame once its start is known, then every frame up to its last.
  sequence_frame_ = false;
  if (options_.sequence_count && !sequence_done_) {
    if (!sequence_first_ && options_.sequence_after_start && options_.sequence_start &&
        options_.sequence_start()) {
      sequence_first_ = packet_.frame + 1 + options_.sequence_first;
      REXLOG_INFO("[sequence] started at frame {}: recording from frame {}", packet_.frame,
                  sequence_first_);
    }
    sequence_frame_ = sequence_first_ && packet_.frame + 1 >= sequence_first_ &&
                      packet_.frame + 1 < sequence_first_ + options_.sequence_count;
    if (sequence_frame_) sequence_occlusion_.clear();
  }
  dumping_ = dump_this_frame_ || resolve_dump_armed_ || sequence_frame_;
  if (options_.report_every_frames && totals_.frames >= options_.report_every_frames) {
    const double n = double(totals_.frames);
    const double ms = std::chrono::duration<double, std::milli>(totals_.time).count();
    // Per recorded frame, except the draw count.
    const double r = double(std::max<uint64_t>(totals_.recorded, 1));
    REXLOG_INFO(
        "[renderer] over {} frames ({} recorded): draws {:.1f} per frame; per recorded frame: "
        "unique state blocks context {:.1f} vs-float {:.1f} ps-float {:.1f} fetch {:.1f} bool/loop "
        "{:.1f}; shaders {:.1f}; buffer paths {:.1f}; packet {:.0f} KB; recorder {:.2f} ms per "
        "frame overall; verified {} draws / {} registers, {} mismatches",
        totals_.frames, totals_.recorded, totals_.draws / n, totals_.blocks[0] / r,
        totals_.blocks[1] / r, totals_.blocks[2] / r, totals_.blocks[3] / r, totals_.blocks[4] / r,
        totals_.shaders / r, totals_.paths / r, totals_.bytes / r / 1024.0, ms / n,
        totals_.verified_draws, totals_.verified_registers, totals_.mismatches);
    if (tracker_) {
      const MemoryTracker::Stats t = tracker_->TakeStats();
      REXLOG_INFO(
          "[renderer] memory per frame: {:.1f} references ({:.1f} MB read), {:.1f} resolves; "
          "write notifications {:.1f} ({:.1f} pages), arms {:.1f} ({:.1f} pages); verified {} "
          "ranges, {} stale versions",
          totals_.memory_refs / n, totals_.memory_bytes / n / 1048576.0, totals_.resolves / n,
          t.write_notifications / n, t.written_pages / n, t.arm_calls / n, t.armed_pages / n,
          totals_.verified_ranges, totals_.stale_versions);
    }
    totals_ = {};
  }
  FinishFrame();
}

void FrameRecorder::FinishFrame() {
  packet_.Clear();
  unrecorded_draws_ = 0;
  for (auto& index : block_index_) index.clear();
  last_block_.fill(ir::kNone);
  shader_index_.clear();
  path_index_.clear();
  current_path_ = ir::kNone;
  // path_stack_ is not cleared: a swap can arrive inside an indirect buffer.
}

void FrameRecorder::Dump() {
  dump_versions_.clear();
  // A series of frames (dump_count): kept until its last frame, then written - writing stalls the
  // command processor for a second or more, after which the game skips frames to catch up, and
  // the series would not be consecutive frames.
  const uint64_t series_end =
      options_.dump_frame ? options_.dump_frame + std::max<uint32_t>(options_.dump_count, 1) : 0;
  if (options_.dump_count > 1 && packet_.frame >= options_.dump_frame &&
      packet_.frame + 1 < series_end) {
    const uint64_t frame = packet_.frame;
    pending_dumps_.push_back(std::move(packet_));
    packet_ = {};
    packet_.frame = frame;  // the next frame is numbered from it
    return;
  }
  for (const ir::FramePacket& pending : pending_dumps_) Write(pending);
  pending_dumps_.clear();
  Write(packet_, dump_name_);
}

void FrameRecorder::Write(const ir::FramePacket& packet, const std::string& name) {
  const auto path =
      options_.dump_directory /
      (name.empty() ? "frame-" + std::to_string(packet.frame) + ".fpk" : name + ".fpk");
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  // The bytes of every memory version the frame read were kept as the draws read them.
  size_t stored = 0;
  for (const ir::MemorySnapshot& s : packet.memory_snapshots) stored += s.bytes.size();
  const std::vector<uint8_t> bytes = ir::Serialize(packet);
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  }
  // Read it back and check the round trip.
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> read((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  ir::FramePacket loaded;
  std::string error;
  const bool ok = ir::Deserialize(read, &loaded, &error);
  const bool equal = ok && loaded == packet;
  REXLOG_INFO(
      "[renderer] frame {}: {} draws, {} blocks, {} shaders, {} paths, {} memory refs, {} memory "
      "versions ({:.1f} MB), {} bytes -> {} ({})",
      packet.frame, packet.draws.size(), packet.blocks.size(), packet.shaders.size(),
      packet.paths.size(), packet.memory_refs.size(), packet.memory_snapshots.size(),
      stored / 1048576.0, bytes.size(), PathText(path),
      equal ? "round trip OK" : ok ? "round trip MISMATCH" : "unreadable: " + error);
  if (options_.on_written) options_.on_written(path, packet.frame, name);
}

}  // namespace renderer::capture
