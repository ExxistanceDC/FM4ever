// MemoryTracker: versions guest physical memory by page, through the SDK's write watches, so the
// memory a draw reads can be identified by (range, version) without hashing it every frame.
//
// Each 4 KB page carries a stamp from a global generation counter, raised whenever the page is
// written (the SDK invalidation callback, or MarkWritten for GPU writes such as resolves). The
// version of a range is the newest stamp among its pages: equal versions mean equal contents.
//
// A page is watched ("armed") the first time a range containing it is versioned, and again after
// each write, because a write fault unwatches it. Arming also stamps the page: while a page is not
// watched, writes go unseen, so its contents are treated as new. The callback asks the SDK to
// unwatch exactly the pages that were touched, so a page this tracker considers armed is really
// watched even when other watchers (the Xenos texture cache) would release a larger range.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "capture/queue_copies.h"

namespace rex::memory {
class Memory;
}

namespace renderer::capture {

class MemoryTracker {
 public:
  static constexpr uint32_t kPageShift = 12;
  static constexpr uint32_t kPhysicalSize = 0x20000000;  // 512 MB
  static constexpr uint32_t kPageCount = kPhysicalSize >> kPageShift;
  static constexpr uint32_t kBlockShift = 6;  // 64 pages (256 KB) per block
  static constexpr uint32_t kBlockCount = kPageCount >> kBlockShift;

  explicit MemoryTracker(rex::memory::Memory& memory);
  ~MemoryTracker();
  MemoryTracker(const MemoryTracker&) = delete;
  MemoryTracker& operator=(const MemoryTracker&) = delete;

  // Version of [address, address + length) (guest physical); watches its pages. Call from one
  // thread (the command processor's). `mark`: the pages count as read by the queued draw SetQueueSeq
  // named (a question asked for a draw already queued - the recording thread's - marks nothing).
  uint64_t Version(uint32_t address, uint32_t length, bool mark = true);
  // Asks the cache for the line Version(address, length) reads first,
  // ahead of the call: a draw's ranges are asked for together before the
  // first is versioned, so their cache misses overlap. No other effect.
  void Prefetch(uint32_t address, uint32_t length) const {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(&recent_[RecentIndex(address, length)]);
#else
    (void)address;
    (void)length;
#endif
  }
  // Records a write the CPU watches cannot see (e.g. a resolve into guest memory). Any thread.
  void MarkWritten(uint32_t address, uint32_t length);
  // A resolve into guest memory (MarkWritten), after which the SDK may copy the same bytes into
  // guest memory itself (readback_resolve): that write-back unwatches the pages without a new
  // stamp. Command processor thread, before versioning the destination.
  void MarkResolved(uint32_t address, uint32_t length);
  // Before versioning a draw's memory: watches again, without a stamp, the pages the last
  // resolve's write-back unwatched, and ends its quiet period. Command processor thread.
  void BeginDraw();

  // (FM4_DEBUG_SPLIT_STATS set, a test aid; read in the constructor): which draw
  // last versioned each page, and the guest's writes to armed pages a recent draw read - what a
  // command thread split in two would have to keep (copy-on-write) for draws still queued. Read-only:
  // versions and watches are as without it.
  bool split_stats() const { return seq_info_ != nullptr; }
  // A draw is about to be versioned / a swap (command processor thread).
  void SplitStatsDraw();
  void SplitStatsFrame(uint64_t frame) { split_frame_.store(uint32_t(frame), std::memory_order_relaxed); }
  struct SplitStats {
    uint64_t events = 0;  // write notifications with at least one such page
    uint64_t pages = 0;   // armed pages written that a draw had versioned
    // By draws since that draw: up to 64, 256, 1,024, 4,096, more.
    std::array<uint64_t, 5> by_draws{};
    // By frames since: the same frame, the one before, two before (older: not counted here).
    std::array<uint64_t, 3> by_frames{};
    // By time since: up to 1, 2, 5, 16.7 ms.
    std::array<uint64_t, 4> by_ms{};
  };
  SplitStats TakeSplitStats();

  // (the split command thread, live\split_recording.h): the guest's writes to armed pages a
  // draw still queued for the recording thread reads ("collisions"), counted, and each such page's
  // bytes kept from before the write (copy-on-write). Each Version call marks the range's pages with the queue number set
  // by SetQueueSeq (0: no queued draw); a write to a page whose mark is past `finished` (the items
  // the recording thread has finished) is a collision. Enable before the first queued draw.
  void EnableQueueCollisions(const std::atomic<uint32_t>* finished);
  void SetQueueSeq(uint32_t seq) { split_seq_.store(seq, std::memory_order_relaxed); }
  // Collisions so far: write notifications with at least one such page, and the pages.
  uint64_t queue_collision_events() const { return queue_events_.load(std::memory_order_relaxed); }
  uint64_t queue_collision_pages() const { return queue_pages_.load(std::memory_order_relaxed); }
  // Copy-on-write (queue_copies.h): each colliding page's bytes before the write, for the queued draws that read it.
  // The bytes of a range as queued draw `seq` read it (false: the live bytes are right; recording thread).
  bool QueuedBytes(uint32_t address, uint32_t length, uint32_t seq, std::vector<uint8_t>* out) const;
  // The range's version as queued draw `seq` saw it, for a range Version just answered (recording thread): the
  // stamps of the pages written since come from their copies.
  uint64_t VersionAsOf(uint32_t address, uint32_t length, uint32_t seq) const;
  bool queue_copies_empty() const { return queue_copies_.empty(); }
  uint64_t queue_copies_added() const { return queue_copies_.added(); }  // pages copied so far
  // Every queued draw is finished (packet thread, after a drain): the copies go.
  void ClearQueueCopies() { queue_copies_.Clear(); }

  struct Stats {
    uint64_t write_notifications = 0, written_pages = 0, arm_calls = 0, armed_pages = 0;
    uint64_t versions = 0, version_hits = 0;  // Version calls, and those answered from recent_
    uint64_t arm_ns = 0;  // time in the SDK's watch calls (page protection), Arm and BeginDraw
  };
  Stats TakeStats();

 private:
  static std::pair<uint32_t, uint32_t> InvalidationCallback(void* context, uint32_t address,
                                                            uint32_t length, bool exact_range);
  // Page range of [address, address + length), clamped to physical memory; false if empty.
  static bool Pages(uint32_t address, uint32_t length, uint32_t* first, uint32_t* last);
  void Stamp(uint32_t first_page, uint32_t last_page, bool unarm);
  void Arm(uint32_t first_page, uint32_t last_page);

  rex::memory::Memory& memory_;
  void* callback_handle_ = nullptr;
  std::atomic<uint64_t> generation_{0};
  std::unique_ptr<std::atomic<uint64_t>[]> page_stamp_;
  std::unique_ptr<std::atomic<uint64_t>[]> block_stamp_;     // newest stamp in the block
  std::unique_ptr<std::atomic<uint8_t>[]> page_armed_;
  std::unique_ptr<std::atomic<uint32_t>[]> block_unarmed_;   // pages of the block not armed
  // Resolve write-backs: kQuietExpected until the write lands, then kQuietWritten until BeginDraw.
  enum : uint8_t { kQuietNone, kQuietExpected, kQuietWritten };
  std::unique_ptr<std::atomic<uint8_t>[]> page_quiet_;
  std::vector<std::pair<uint32_t, uint32_t>> quiet_pages_;   // [first, last] per resolve

  std::atomic<uint64_t> write_notifications_{0}, written_pages_{0};
  uint64_t arm_calls_ = 0, armed_pages_ = 0, arm_ns_ = 0;  // command processor thread only

  // Stamps completed (raised after a stamp's pages are stored; generation_ is raised before).
  std::atomic<uint64_t> stamps_done_{0};
  // Ranges versioned lately, direct-mapped: a range's version cannot have changed while no stamp
  // completed since it was worked out (and its pages were all armed then - arming stamps, so a
  // call that armed pages is not answered from here). Command processor thread only.
  // Nor while stamps completed since only on other blocks: every stamp up to
  // `generation` had completed when the version was worked out, and a later stamp of any of the
  // range's pages raises its block's stamp past it (arming stamps too).
  // (32 bytes, aligned: an entry is never across two cache lines.)
  struct alignas(32) RecentVersion {
    uint32_t address = 0, length = 0;
    uint64_t stamps_done = UINT64_MAX;  // stamps_done_ before the version was worked out
    uint64_t version = 0;
    uint64_t generation = UINT64_MAX;  // generation_ then, if no stamp was in progress; else none
  };
  static_assert(sizeof(RecentVersion) == 32);
  uint64_t version_block_hits_ = 0;
  // 32,768 (then 8,192: a frame versions ~15,000 ranges of some
  // thousands - 18,000 of more in a crowded race - and a range that
  // shares its slot with another goes the long way every time).
  static constexpr uint32_t kRecentVersionBits = 15;
  static constexpr uint32_t kRecentVersions = 1u << kRecentVersionBits;
  static size_t RecentIndex(uint32_t address, uint32_t length) {
    return size_t(((uint64_t(address) << 32 | length) * 0x9E3779B97F4A7C15ull) >> (64 - kRecentVersionBits)) &
           (kRecentVersions - 1);
  }
  std::unique_ptr<RecentVersion[]> recent_ = std::make_unique<RecentVersion[]>(kRecentVersions);
  uint64_t version_calls_ = 0, version_hits_ = 0;

  // Split statistics (EnableSplitStats): per page the draw that last versioned it (0 none), the
  // draws' times and frames in a ring, the counters (written from the guest's threads).
  void SplitStatsWrite(uint32_t first, uint32_t last);
  std::unique_ptr<std::atomic<uint32_t>[]> page_seq_;
  static constexpr uint32_t kSeqRing = 1u << 16;
  struct SeqInfo {
    std::atomic<int64_t> ns{0};
    std::atomic<uint32_t> frame{0};
  };
  std::unique_ptr<SeqInfo[]> seq_info_;
  std::atomic<uint32_t> split_seq_{0}, split_frame_{0};
  std::atomic<uint64_t> split_events_{0}, split_pages_{0};
  std::array<std::atomic<uint64_t>, 5> split_by_draws_{};
  std::array<std::atomic<uint64_t>, 3> split_by_frames_{};
  std::array<std::atomic<uint64_t>, 4> split_by_ms_{};
  // Queue collisions (EnableQueueCollisions): page_seq_ holds the queue numbers then, and
  // block_seq_ those of ranges that covered whole blocks.
  void QueueCollisionWrite(uint32_t first, uint32_t last);
  std::unique_ptr<std::atomic<uint32_t>[]> block_seq_;
  std::atomic<const std::atomic<uint32_t>*> queue_finished_{nullptr};
  std::atomic<uint64_t> queue_events_{0}, queue_pages_{0};
  QueueCopies queue_copies_;
};

}  // namespace renderer::capture
