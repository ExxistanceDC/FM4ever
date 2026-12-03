#include "capture/memory_tracker.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "app/win32_shim.h"  // QueryPerformanceCounter (fm4\src\app)
#endif

#include <rex/logging.h>
#include <rex/system/xmemory.h>

namespace renderer::capture {

namespace {

// FM4_DEBUG_WATCH_RANGE=<address>:<length> (hex, a test aid): the guest writes the
// tracker hears of in that range, logged with the thread and the time (QueryPerformanceCounter).
std::pair<uint32_t, uint32_t> DebugWatchRange() {
  static const std::pair<uint32_t, uint32_t> range = [] {
    std::pair<uint32_t, uint32_t> r{0, 0};
    if (const char* v = FM4_TEST_ENV("FM4_DEBUG_WATCH_RANGE")) std::sscanf(v, "%x:%x", &r.first, &r.second);
    return r;
  }();
  return range;
}

// Raises `slot` to `value` if it is lower (stamps from different threads may race).
void StoreMax(std::atomic<uint64_t>& slot, uint64_t value) {
  uint64_t current = slot.load(std::memory_order_relaxed);
  while (current < value &&
         !slot.compare_exchange_weak(current, value, std::memory_order_release,
                                     std::memory_order_relaxed)) {
  }
}

}  // namespace

MemoryTracker::MemoryTracker(rex::memory::Memory& memory)
    : memory_(memory),
      page_stamp_(new std::atomic<uint64_t>[kPageCount]),
      block_stamp_(new std::atomic<uint64_t>[kBlockCount]),
      page_armed_(new std::atomic<uint8_t>[kPageCount]),
      block_unarmed_(new std::atomic<uint32_t>[kBlockCount]),
      page_quiet_(new std::atomic<uint8_t>[kPageCount]) {
  for (uint32_t p = 0; p < kPageCount; ++p) {
    page_stamp_[p].store(0, std::memory_order_relaxed);
    page_armed_[p].store(0, std::memory_order_relaxed);
    page_quiet_[p].store(kQuietNone, std::memory_order_relaxed);
  }
  for (uint32_t b = 0; b < kBlockCount; ++b) {
    block_stamp_[b].store(0, std::memory_order_relaxed);
    block_unarmed_[b].store(1u << kBlockShift, std::memory_order_relaxed);
  }
  // Split statistics: made before the callback can run.
  if (FM4_TEST_ENV("FM4_DEBUG_SPLIT_STATS")) {
    seq_info_ = std::make_unique<SeqInfo[]>(kSeqRing);
    page_seq_.reset(new std::atomic<uint32_t>[kPageCount]);
    for (uint32_t p = 0; p < kPageCount; ++p) page_seq_[p].store(0, std::memory_order_relaxed);
  }
  callback_handle_ = memory_.RegisterPhysicalMemoryInvalidationCallback(InvalidationCallback, this);
}

MemoryTracker::~MemoryTracker() {
  if (callback_handle_) memory_.UnregisterPhysicalMemoryInvalidationCallback(callback_handle_);
}

bool MemoryTracker::Pages(uint32_t address, uint32_t length, uint32_t* first, uint32_t* last) {
  address &= kPhysicalSize - 1;
  if (!length) return false;
  const uint64_t end = std::min<uint64_t>(uint64_t(address) + length, kPhysicalSize);
  *first = address >> kPageShift;
  *last = uint32_t((end - 1) >> kPageShift);
  return true;
}

std::pair<uint32_t, uint32_t> MemoryTracker::InvalidationCallback(void* context, uint32_t address,
                                                                  uint32_t length, bool) {
  auto* self = static_cast<MemoryTracker*>(context);
  uint32_t first, last;
  if (!Pages(address, length, &first, &last)) return {0, UINT32_MAX};
  if (const auto watch = DebugWatchRange(); watch.second && address < watch.first + watch.second &&
                                            address + length > watch.first) {
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 20000) {
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      REXLOG_INFO("[tracker] write {:08X}+{:X} (thread {:X}, quiet {}) at qpc {}", address, length,
                  GetCurrentThreadId(), uint32_t(self->page_quiet_[first].load()), now.QuadPart);
    }
  }
  if (self->seq_info_) self->SplitStatsWrite(first, last);
  if (self->queue_finished_.load(std::memory_order_acquire)) self->QueueCollisionWrite(first, last);
  // A resolve's own write-back only unwatches its pages; other writes stamp them.
  uint32_t run = first;
  for (uint32_t p = first; p <= last + 1; ++p) {
    uint8_t expected = kQuietExpected;
    if (p <= last &&
        !self->page_quiet_[p].compare_exchange_strong(expected, kQuietWritten,
                                                      std::memory_order_acq_rel)) {
      continue;
    }
    if (run < p) self->Stamp(run, p - 1, true);
    if (p <= last && self->page_armed_[p].exchange(0, std::memory_order_acq_rel)) {
      self->block_unarmed_[p >> kBlockShift].fetch_add(1, std::memory_order_acq_rel);
    }
    run = p + 1;
  }
  self->write_notifications_.fetch_add(1, std::memory_order_relaxed);
  self->written_pages_.fetch_add(last - first + 1, std::memory_order_relaxed);
  // Unwatch exactly the touched pages: anything larger would leave pages unwatched that this
  // tracker still considers armed.
  return {first << kPageShift, (last - first + 1) << kPageShift};
}

void MemoryTracker::Stamp(uint32_t first, uint32_t last, bool unarm) {
  const uint64_t generation = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
  for (uint32_t p = first; p <= last; ++p) {
    StoreMax(page_stamp_[p], generation);
    if (unarm && page_armed_[p].exchange(0, std::memory_order_acq_rel)) {
      block_unarmed_[p >> kBlockShift].fetch_add(1, std::memory_order_acq_rel);
    }
  }
  for (uint32_t b = first >> kBlockShift; b <= last >> kBlockShift; ++b) {
    StoreMax(block_stamp_[b], generation);
  }
  stamps_done_.fetch_add(1, std::memory_order_release);
}

void MemoryTracker::Arm(uint32_t first, uint32_t last) {
  // Mark first, protect second, stamp last: a write after the protection faults and stamps
  // (and unarms) again; one that lands before it is covered by this stamp.
  for (uint32_t p = first; p <= last; ++p) {
    if (!page_armed_[p].exchange(1, std::memory_order_acq_rel)) {
      block_unarmed_[p >> kBlockShift].fetch_sub(1, std::memory_order_acq_rel);
    }
  }
  const auto t0 = std::chrono::steady_clock::now();
  memory_.EnablePhysicalMemoryAccessCallbacks(first << kPageShift, (last - first + 1) << kPageShift,
                                              true, false);
  arm_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  Stamp(first, last, false);
  ++arm_calls_;
  armed_pages_ += last - first + 1;
}

uint64_t MemoryTracker::Version(uint32_t address, uint32_t length, bool mark) {
  uint32_t first, last;
  if (!Pages(address, length, &first, &last)) return 0;
  ++version_calls_;
  if (block_seq_ && mark) {
    // Queue collisions: whole blocks marked as blocks (a large texture: a few stores, not one a
    // page), the pages of blocks the range covers in part one by one.
    const uint32_t seq = split_seq_.load(std::memory_order_relaxed);
    for (uint32_t b = first >> kBlockShift; b <= last >> kBlockShift; ++b) {
      const uint32_t p_first = std::max(first, b << kBlockShift);
      const uint32_t p_last = std::min(last, ((b + 1) << kBlockShift) - 1);
      if (p_first == (b << kBlockShift) && p_last == ((b + 1) << kBlockShift) - 1) {
        block_seq_[b].store(seq, std::memory_order_relaxed);
      } else {
        for (uint32_t p = p_first; p <= p_last; ++p) page_seq_[p].store(seq, std::memory_order_relaxed);
      }
    }
  } else if (page_seq_ && !block_seq_) {
    const uint32_t seq = split_seq_.load(std::memory_order_relaxed);
    for (uint32_t p = first; p <= last; ++p) page_seq_[p].store(seq, std::memory_order_relaxed);
  }
  // Before reading any stamp: a stamp completing from here on makes the result below stale.
  const uint64_t stamps_done = stamps_done_.load(std::memory_order_acquire);
  RecentVersion& recent = recent_[RecentIndex(address, length)];
  if (recent.address == address && recent.length == length) {
    if (recent.stamps_done == stamps_done) {
      ++version_hits_;
      return recent.version;
    }
    // Stamps completed since, but none of them on this range's
    // blocks (FM4_DEBUG_VERSION_BLOCKS=0, a test aid: not checked).
    static const bool blocks = [] {
      const char* v = FM4_TEST_ENV("FM4_DEBUG_VERSION_BLOCKS");
      return !(v && std::strcmp(v, "0") == 0);
    }();
    if (blocks && recent.generation != UINT64_MAX) {
      bool unchanged = true;
      for (uint32_t b = first >> kBlockShift; b <= last >> kBlockShift && unchanged; ++b) {
        unchanged = block_stamp_[b].load(std::memory_order_acquire) <= recent.generation;
      }
      if (unchanged) {
        recent.stamps_done = stamps_done;
        ++version_hits_;
        ++version_block_hits_;
        return recent.version;
      }
    }
  }
  // Every stamp up to `generation` complete (none in progress), for the block test above.
  const uint64_t generation = generation_.load(std::memory_order_acquire);
  const uint64_t settled = generation == stamps_done ? generation : UINT64_MAX;

  // Watch whatever is not watched yet (skipping blocks with every page armed).
  for (uint32_t b = first >> kBlockShift; b <= last >> kBlockShift; ++b) {
    if (!block_unarmed_[b].load(std::memory_order_acquire)) continue;
    const uint32_t p_first = std::max(first, b << kBlockShift);
    const uint32_t p_last = std::min(last, ((b + 1) << kBlockShift) - 1);
    uint32_t p = p_first;
    while (p <= p_last) {
      if (page_armed_[p].load(std::memory_order_acquire)) {
        ++p;
        continue;
      }
      uint32_t run_last = p;
      while (run_last < p_last && !page_armed_[run_last + 1].load(std::memory_order_acquire)) {
        ++run_last;
      }
      Arm(p, run_last);
      p = run_last + 1;
    }
  }

  // The newest stamp: whole blocks through their summary, partial ones page by page.
  uint64_t version = 0;
  for (uint32_t b = first >> kBlockShift; b <= last >> kBlockShift; ++b) {
    const uint32_t p_first = std::max(first, b << kBlockShift);
    const uint32_t p_last = std::min(last, ((b + 1) << kBlockShift) - 1);
    if (p_first == (b << kBlockShift) && p_last == ((b + 1) << kBlockShift) - 1) {
      version = std::max(version, block_stamp_[b].load(std::memory_order_acquire));
      continue;
    }
    for (uint32_t p = p_first; p <= p_last; ++p) {
      version = std::max(version, page_stamp_[p].load(std::memory_order_acquire));
    }
  }
  // If this call armed pages, it stamped them: stamps_done_ moved on and the entry stays unused
  // until a call finds every page armed.
  recent = {address, length, stamps_done, version, settled};
  return version;
}

void MemoryTracker::MarkWritten(uint32_t address, uint32_t length) {
  uint32_t first, last;
  if (Pages(address, length, &first, &last)) Stamp(first, last, false);
}

void MemoryTracker::MarkResolved(uint32_t address, uint32_t length) {
  uint32_t first, last;
  if (!Pages(address, length, &first, &last)) return;
  for (uint32_t p = first; p <= last; ++p) {
    page_quiet_[p].store(kQuietExpected, std::memory_order_release);
  }
  quiet_pages_.push_back({first, last});
  Stamp(first, last, false);
}

void MemoryTracker::BeginDraw() {
  for (const auto& [first, last] : quiet_pages_) {
    // Watch the written-back pages again with their stamps unchanged (the write-back carried the
    // resolve's data); pages no write-back reached just leave the quiet state.
    uint32_t p = first;
    while (p <= last) {
      if (page_quiet_[p].exchange(kQuietNone, std::memory_order_acq_rel) != kQuietWritten) {
        ++p;
        continue;
      }
      uint32_t run_last = p;
      while (run_last < last && page_quiet_[run_last + 1].load(std::memory_order_acquire) ==
                                    kQuietWritten) {
        page_quiet_[++run_last].store(kQuietNone, std::memory_order_release);
      }
      for (uint32_t q = p; q <= run_last; ++q) {
        if (!page_armed_[q].exchange(1, std::memory_order_acq_rel)) {
          block_unarmed_[q >> kBlockShift].fetch_sub(1, std::memory_order_acq_rel);
        }
      }
      const auto t0 = std::chrono::steady_clock::now();
      memory_.EnablePhysicalMemoryAccessCallbacks(p << kPageShift, (run_last - p + 1) << kPageShift,
                                                  true, false);
      arm_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
      p = run_last + 1;
    }
  }
  quiet_pages_.clear();
}

void MemoryTracker::SplitStatsDraw() {
  if (!seq_info_) return;
  const uint32_t seq = split_seq_.load(std::memory_order_relaxed) + 1;
  SeqInfo& info = seq_info_[seq & (kSeqRing - 1)];
  info.ns.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
  info.frame.store(split_frame_.load(std::memory_order_relaxed), std::memory_order_relaxed);
  split_seq_.store(seq, std::memory_order_release);
}

void MemoryTracker::SplitStatsWrite(uint32_t first, uint32_t last) {
  const uint32_t now_seq = split_seq_.load(std::memory_order_acquire);
  const uint32_t now_frame = split_frame_.load(std::memory_order_relaxed);
  const int64_t now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
  uint64_t pages = 0;
  for (uint32_t p = first; p <= last; ++p) {
    const uint32_t seq = page_seq_[p].load(std::memory_order_relaxed);
    if (!seq || !page_armed_[p].load(std::memory_order_acquire)) continue;
    ++pages;
    const uint32_t draws = now_seq - seq;
    const size_t d = draws <= 64 ? 0 : draws <= 256 ? 1 : draws <= 1024 ? 2 : draws <= 4096 ? 3 : 4;
    split_by_draws_[d].fetch_add(1, std::memory_order_relaxed);
    if (draws < kSeqRing) {
      const SeqInfo& info = seq_info_[seq & (kSeqRing - 1)];
      const uint32_t frames = now_frame - info.frame.load(std::memory_order_relaxed);
      if (frames < 3) split_by_frames_[frames].fetch_add(1, std::memory_order_relaxed);
      const double ms = double(now_ns - info.ns.load(std::memory_order_relaxed)) / 1e6;
      if (ms <= 16.7) {
        split_by_ms_[ms <= 1.0 ? 0 : ms <= 2.0 ? 1 : ms <= 5.0 ? 2 : 3].fetch_add(
            1, std::memory_order_relaxed);
      }
    }
  }
  if (pages) {
    split_events_.fetch_add(1, std::memory_order_relaxed);
    split_pages_.fetch_add(pages, std::memory_order_relaxed);
  }
}

void MemoryTracker::EnableQueueCollisions(const std::atomic<uint32_t>* finished) {
  if (seq_info_ || queue_finished_.load(std::memory_order_relaxed)) return;  // (one use of page_seq_)
  page_seq_.reset(new std::atomic<uint32_t>[kPageCount]);
  for (uint32_t p = 0; p < kPageCount; ++p) page_seq_[p].store(0, std::memory_order_relaxed);
  block_seq_.reset(new std::atomic<uint32_t>[kBlockCount]);
  for (uint32_t b = 0; b < kBlockCount; ++b) block_seq_[b].store(0, std::memory_order_relaxed);
  split_seq_.store(0, std::memory_order_relaxed);
  queue_finished_.store(finished, std::memory_order_release);  // the callback reads page_seq_ from now on
}

void MemoryTracker::QueueCollisionWrite(uint32_t first, uint32_t last) {
  const uint32_t finished = queue_finished_.load(std::memory_order_relaxed)->load(std::memory_order_acquire);
  uint64_t pages = 0;
  auto queued = [finished](uint32_t seq) { return seq && int32_t(seq - finished) > 0; };
  for (uint32_t p = first; p <= last; ++p) {
    // Marked (by page or by its block) by a queued draw the recording thread has not finished
    // (numbers wrap). The fault comes before the write lands (and the SDK's file reads call it
    // before the read too): the page's bytes now are the ones the queued draws read.
    const uint32_t page_mark = page_seq_[p].load(std::memory_order_relaxed);
    const uint32_t block_mark = block_seq_[p >> kBlockShift].load(std::memory_order_relaxed);
    if (!(queued(page_mark) || queued(block_mark)) || !page_armed_[p].load(std::memory_order_acquire)) continue;
    ++pages;
    const uint32_t mark = !queued(block_mark) ? page_mark
                          : !queued(page_mark) ? block_mark
                          : int32_t(page_mark - block_mark) > 0 ? page_mark : block_mark;
    // Not a page being released or decommitted: the heap calls this after its pages are gone (reading one would
    // fault here, under the SDK's lock). A queued draw reading such a page reads nothing as without the split.
    const uint32_t address = p << kPageShift;
    if (memory_.GetPhysicalHeap()->QueryRangeAccess(address, address + QueueCopies::kPageSize - 1) ==
        rex::memory::PageAccess::kNoAccess) {
      continue;
    }
    if (const uint8_t* bytes = memory_.TranslatePhysical(address)) {
      queue_copies_.Add(p, mark, page_stamp_[p].load(std::memory_order_acquire), bytes);
    }
  }
  if (pages) {
    queue_events_.fetch_add(1, std::memory_order_relaxed);
    queue_pages_.fetch_add(pages, std::memory_order_relaxed);
  }
}

bool MemoryTracker::QueuedBytes(uint32_t address, uint32_t length, uint32_t seq, std::vector<uint8_t>* out) const {
  if (queue_copies_.empty() || !length) return false;
  const uint8_t* live = memory_.TranslatePhysical(address);
  return live && queue_copies_.Assemble(address, length, seq, live, out);
}

uint64_t MemoryTracker::VersionAsOf(uint32_t address, uint32_t length, uint32_t seq) const {
  uint32_t first, last;
  if (!Pages(address, length, &first, &last)) return 0;
  return queue_copies_.StampAsOf(first, last, seq,
                                 [this](uint32_t p) { return page_stamp_[p].load(std::memory_order_acquire); });
}

MemoryTracker::SplitStats MemoryTracker::TakeSplitStats() {
  SplitStats s;
  s.events = split_events_.exchange(0, std::memory_order_relaxed);
  s.pages = split_pages_.exchange(0, std::memory_order_relaxed);
  for (size_t i = 0; i < s.by_draws.size(); ++i) s.by_draws[i] = split_by_draws_[i].exchange(0, std::memory_order_relaxed);
  for (size_t i = 0; i < s.by_frames.size(); ++i) s.by_frames[i] = split_by_frames_[i].exchange(0, std::memory_order_relaxed);
  for (size_t i = 0; i < s.by_ms.size(); ++i) s.by_ms[i] = split_by_ms_[i].exchange(0, std::memory_order_relaxed);
  return s;
}

MemoryTracker::Stats MemoryTracker::TakeStats() {
  Stats s;
  s.write_notifications = write_notifications_.exchange(0, std::memory_order_relaxed);
  s.written_pages = written_pages_.exchange(0, std::memory_order_relaxed);
  s.arm_calls = arm_calls_;
  s.armed_pages = armed_pages_;
  s.versions = version_calls_;
  s.version_hits = version_hits_;
  s.arm_ns = arm_ns_;
  arm_calls_ = armed_pages_ = version_calls_ = version_hits_ = arm_ns_ = 0;
  return s;
}

}  // namespace renderer::capture
