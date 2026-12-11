// FrameRecorder: turns the command stream a GPU plugin executes into FramePackets
// (renderer\ir\frame_packet.h), one per guest frame. It observes only (Shadow mode): register it
// with IGraphicsSystem::AddObserver while another backend renders. All callbacks arrive on the
// command processor thread, so the recorder needs no locking. Only frames it writes are recorded
// (every frame while verifying or waiting for dump_on_resolve_format); of the others it counts
// the draws.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <unordered_set>

#include <rex/system/interfaces/gpu_observer.h>

#include "capture/memory_tracker.h"
#include "ir/frame_packet.h"
#include "ir/frame_sequence.h"

namespace rex::memory {
class Memory;
}

namespace renderer::capture {

class FrameRecorder final : public rex::system::IGpuObserver {
 public:
  struct Options {
    uint32_t report_every_frames = 0;  // log a summary every N frames; 0 = never
    uint64_t dump_frame = 0;           // write the packet of this frame; 0 = never
    uint32_t dump_count = 1;           // and of the frames after it, this many in all
    // Or: write the packet of the frame after the first one with at least this many draws (for
    // "a frame of the race" without guessing frame numbers); 0 = never.
    uint32_t dump_min_draws = 0;
    // Or: write the first frame with a resolve to this xenos::TextureFormat (a one-off, e.g. the
    // car select's reflection bake). Until then every frame keeps its memory bytes (slow);
    // -1 = never.
    int32_t dump_on_resolve_format = -1;
    std::filesystem::path dump_directory;
    // Every Nth draw, rebuild each captured register from the packet and compare it with the
    // live register file, and check that the draw's memory versions still mean the same bytes
    // they meant before; 0 = never.
    uint32_t verify_every_draws = 0;
    // Guest memory, for versioning what draws read; null = record no memory references.
    rex::memory::Memory* memory = nullptr;
    // After each packet is written (command processor thread): its file, its frame, and the name
    // it was requested under (RequestDump; empty for frame-<N>.fpk).
    std::function<void(const std::filesystem::path&, uint64_t, const std::string&)> on_written;
    // A frame sequence (ir\frame_sequence.h): `sequence_count` consecutive frames
    // written to `sequence_directory` by a worker thread, each packet with only the memory versions
    // the sequence does not hold yet (and none a resolve of the sequence wrote). They start at frame
    // `sequence_first`, or with `sequence_after_start` that many frames after the first swap at
    // which `sequence_start` returns true. 0 frames = none. `sequence_info`: sequence.txt's lines.
    uint32_t sequence_count = 0;
    uint64_t sequence_first = 0;
    bool sequence_after_start = false;
    std::function<bool()> sequence_start;
    std::filesystem::path sequence_directory;
    std::string sequence_info;
    // The live renderer renders for the guest with resolve write-backs (ShadowRenderer,
    // authoritative): each resolve also lists its destination as it is before it, as the live
    // executor's input does.
    bool sequence_destination_before = false;
  };

  explicit FrameRecorder(Options options);
  ~FrameRecorder() override;

  // How the game draws its MSAA scene (fm4\src\game\scene_tiling.cpp at its first scene set-up), stamped
  // on every packet from then on (ir::FramePacket::scene_mode) so fpk renders a capture the way it was drawn. Any
  // thread; process-wide.
  static void SetSceneMode(ir::SceneMode mode);

  void OnIndirectBufferBegin(uint32_t guest_physical_address, uint32_t dwords,
                             uint32_t depth) override;
  void OnIndirectBufferEnd(uint32_t depth) override;
  void OnDraw(const rex::system::GpuDrawInfo& draw) override;
  void OnVizQuery(uint32_t id, bool end) override;
  // Sequence frames note the game's occlusion queries (never claimed: the renderer answers them).
  bool OnOcclusionQuery(uint32_t sample_counts_address, bool end) override;
  void OnSwap(const rex::system::GpuSwapInfo& swap) override;
  // Sequence recording: what the live renderer asked the game at this swap, before this recorder's
  // OnSwap for the same swap (command processor thread).
  void NoteSequenceFrame(const ir::SequenceFrame& frame);
  // Whether the current frame is recorded into the sequence; whether `frame` is (or was) one of
  // its frames, and its first frame (0 while not known).
  bool SequenceFrameNow() const { return sequence_frame_; }
  bool SequenceHas(uint64_t frame) const {
    return sequence_first_ && frame >= sequence_first_ &&
           frame < sequence_first_ + options_.sequence_count;
  }
  uint64_t sequence_first() const { return sequence_first_; }
  // The sequence's folder and its frame count (Options::sequence_directory, sequence_count).
  const std::filesystem::path& sequence_directory() const { return options_.sequence_directory; }
  uint32_t sequence_count() const { return options_.sequence_count; }
  // A sequence started while the game runs (a key press): `count` frames from frame
  // `first` into `directory`, as Options::sequence_* describe, `info` its sequence.txt lines.
  // `first` is at least frames() + 2 - whether the frame after the current one is recorded was
  // decided at its swap. False, and nothing changes, while a sequence is still to come, being
  // recorded or its frames being written (SequenceBusy), or for a `first` too early. Command
  // processor thread.
  bool RequestSequence(uint64_t first, uint32_t count, std::filesystem::path directory,
                       std::string info);
  bool SequenceBusy() const;
  // The swaps seen so far (the number of the frame whose swap came last).
  uint64_t frames() const { return frames_; }

  // The packet being recorded (the current frame so far).
  const ir::FramePacket& current() const { return packet_; }
  // Writes the packet of the frame after the current one (e.g. on a key press); command
  // processor thread. `name`: the file in the dump folder without ".fpk" (it may name a
  // subfolder), e.g. a panorama capture's faces; empty = frame-<N>.fpk.
  void RequestDump(std::string name = {}) {
    dump_requested_ = true;
    requested_name_ = std::move(name);
  }

 private:
  // Stores `data` as a block of `kind` unless an identical one exists this frame; kNone if empty.
  uint32_t InternBlock(ir::BlockKind kind, const std::vector<uint32_t>& data);
  uint32_t InternShader(uint64_t hash, const uint32_t* ucode, uint32_t dwords,
                        const rex::system::GpuShaderUsage& usage);
  uint32_t InternPath();
  void RecordMemory(const rex::system::GpuDrawInfo& info, ir::Draw& draw);
  void FinishFrame();
  void Dump();
  // Writes a packet to frame-<N>.fpk (or <name>.fpk) and checks it reads back the same.
  void Write(const ir::FramePacket& packet, const std::string& name = {});
  std::string requested_name_;  // RequestDump's name, for the next frame
  std::string dump_name_;       // the name of the frame being dumped
  std::vector<ir::FramePacket> pending_dumps_;  // a series' frames before its last
  void Verify(const ir::Draw& draw, const uint32_t* registers);
  void VerifyMemory(const ir::Draw& draw);
  // Whether the current frame is recorded into packet_.
  bool Recording() const { return dumping_ || options_.verify_every_draws; }

  // Sequence recording (Options::sequence_*).
  class SequenceWriter;
  std::unique_ptr<SequenceWriter> sequence_writer_;
  bool sequence_frame_ = false;   // the current frame goes into the sequence
  bool sequence_done_ = false;    // all its frames were handed to the writer
  uint64_t sequence_first_ = 0;   // its first frame, once known
  // (range, version) keys the sequence holds the bytes of; and the resolve output a chained
  // executor replaying the sequence holds, kept as Executor::Resolve keeps its native writes (a
  // resolve drops the ones it overlaps). A read the executor would copy nothing of - all of it
  // its own unchanged output (UploadMemory) - needs no bytes; any other read does, as the live
  // executor then copies guest memory into the parts it does not hold.
  struct SequenceWrite {
    uint32_t start, end;
    uint64_t version;
  };
  std::unordered_set<uint64_t> sequence_versions_;
  std::vector<SequenceWrite> sequence_writes_;
  ir::SequenceFrame sequence_noted_;
  bool sequence_noted_valid_ = false;
  std::vector<std::pair<uint32_t, uint32_t>> sequence_occlusion_;
  // Whether a memory version read by a sequence frame needs its bytes in the packet (and notes it
  // held from now on).
  bool SequenceNeedsBytes(const ir::MemoryRef& ref);
  void NoteSequenceResolve(uint32_t start, uint32_t end, uint64_t version);
  void FinishSequenceFrame(const rex::system::GpuSwapInfo& swap);

  Options options_;
  std::unique_ptr<MemoryTracker> tracker_;
  ir::FramePacket packet_;
  uint64_t frames_ = 0;
  // Content hash seen for each (range, version) key, for VerifyMemory.
  std::unordered_map<uint64_t, uint64_t> version_hashes_;
  // (range, version) keys already snapshotted in the frame being dumped.
  std::unordered_map<uint64_t, bool> dump_versions_;
  bool dumping_ = false;  // this frame will be dumped: keep memory bytes as draws read them
  bool dumped_by_draws_ = false;
  bool dump_requested_ = false;
  bool dump_this_frame_ = false;       // requested (F10, dump_frame, dump_min_draws)
  bool resolve_dump_armed_ = false;    // waiting for dump_on_resolve_format
  bool resolve_dump_matched_ = false;  // this frame has such a resolve
  uint64_t unrecorded_draws_ = 0;      // draws of the current frame while not recording

  // Per-frame deduplication, cleared with the packet.
  std::array<std::unordered_map<uint64_t, uint32_t>, ir::kBlockKindCount> block_index_;
  std::array<uint32_t, ir::kBlockKindCount> last_block_{};
  std::unordered_map<uint64_t, uint32_t> shader_index_;
  std::unordered_map<uint64_t, uint32_t> path_index_;
  std::vector<uint32_t> path_stack_;  // addresses of the indirect buffers now executing
  uint32_t current_path_ = ir::kNone;  // interned path_stack_, or kNone if not yet interned
  std::vector<uint32_t> scratch_;      // a block being gathered

  // Report accumulators.
  uint64_t draws_seen_ = 0;
  struct Totals {
    uint64_t frames = 0, recorded = 0, draws = 0, bytes = 0, shaders = 0, paths = 0;
    uint64_t verified_draws = 0, verified_registers = 0, mismatches = 0;
    uint64_t memory_refs = 0, memory_bytes = 0, resolves = 0;
    uint64_t verified_ranges = 0, stale_versions = 0;
    std::array<uint64_t, ir::kBlockKindCount> blocks{};
    std::chrono::steady_clock::duration time{};
  } totals_;
};

}  // namespace renderer::capture
