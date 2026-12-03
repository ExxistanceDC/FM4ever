// QueueCopies: copy-on-write for the split command thread ((iv) and 9). The packet thread versions a
// draw's guest memory and queues the draw; the recording thread reads the bytes later. When the guest
// writes a page a queued draw still reads, the write fault - which comes before the write lands - keeps
// the page's bytes as they were, with the queue number of the newest queued draw that read it ("mark") and
// the page's stamp before the write. A queued draw `seq` then reads, for each page, the first copy (in the
// order made) whose mark is at least `seq` - the page as it was when the first write after that draw came
// - and the live page where there is none: exactly the bytes the draw would have read without the split.
//
// Plain C++ (unit-tested): the caller supplies the live bytes and the lock order. Thread use: Add from the guest's
// threads (the memory tracker's write callback, under the SDK's global lock), Assemble / StampAsOf from the
// recording thread, Clear from the packet thread once every queued draw is finished. One mutex inside.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace renderer::capture {

class QueueCopies {
 public:
  static constexpr uint32_t kPageShift = 12;
  static constexpr uint32_t kPageSize = 1u << kPageShift;

  // A page about to be written: its bytes now (kPageSize), the newest queued draw that reads it, its stamp now.
  void Add(uint32_t page, uint32_t mark, uint64_t stamp, const uint8_t* bytes) {
    std::lock_guard lock(mutex_);
    Copy& c = pages_[page].emplace_back();
    c.mark = mark;
    c.stamp = stamp;
    std::memcpy(c.bytes.data(), bytes, kPageSize);
    count_.fetch_add(1, std::memory_order_release);
    added_.fetch_add(1, std::memory_order_relaxed);
  }

  // Whether any copy is kept (a cheap test first: none almost always).
  bool empty() const { return count_.load(std::memory_order_acquire) == 0; }
  size_t size() const { return count_.load(std::memory_order_acquire); }
  // Copies made since the start (a counter for reports).
  uint64_t added() const { return added_.load(std::memory_order_relaxed); }

  // [address, address + length) as queued draw `seq` read it: false when no page of it has a copy that applies (the
  // live bytes are right). Else `out` gets the bytes - the copies' where they apply, `live`'s (the range's live bytes,
  // address first) elsewhere.
  bool Assemble(uint32_t address, uint32_t length, uint32_t seq, const uint8_t* live, std::vector<uint8_t>* out) const {
    if (!length || empty()) return false;
    std::lock_guard lock(mutex_);
    const uint32_t first = address >> kPageShift, last = uint32_t((uint64_t(address) + length - 1) >> kPageShift);
    bool any = false;
    for (uint32_t p = first; p <= last && !any; ++p) any = Find(p, seq) != nullptr;
    if (!any) return false;
    out->assign(live, live + length);
    for (uint32_t p = first; p <= last; ++p) {
      const Copy* c = Find(p, seq);
      if (!c) continue;
      const uint64_t page_begin = uint64_t(p) << kPageShift;
      const uint64_t begin = std::max<uint64_t>(page_begin, address);
      const uint64_t end = std::min<uint64_t>(page_begin + kPageSize, uint64_t(address) + length);
      std::memcpy(out->data() + (begin - address), c->bytes.data() + (begin - page_begin), size_t(end - begin));
    }
    return true;
  }

  // The newest stamp of [first page, last page] as queued draw `seq` saw it: a page's copy's stamp where one applies,
  // `stamp(page)` (the live one) elsewhere.
  template <typename Stamp>
  uint64_t StampAsOf(uint32_t first, uint32_t last, uint32_t seq, Stamp stamp) const {
    std::lock_guard lock(mutex_);
    uint64_t newest = 0;
    for (uint32_t p = first; p <= last; ++p) {
      const Copy* c = Find(p, seq);
      newest = std::max(newest, c ? c->stamp : uint64_t(stamp(p)));
    }
    return newest;
  }

  // Every queued draw finished: no copy can apply any more.
  void Clear() {
    if (empty()) return;
    std::lock_guard lock(mutex_);
    pages_.clear();
    count_.store(0, std::memory_order_release);
  }

 private:
  struct Copy {
    uint32_t mark = 0;
    uint64_t stamp = 0;
    std::array<uint8_t, kPageSize> bytes;
  };
  // The first copy of `page` (in the order made) whose mark is at least `seq` (numbers wrap). Mutex held.
  const Copy* Find(uint32_t page, uint32_t seq) const {
    auto it = pages_.find(page);
    if (it == pages_.end()) return nullptr;
    for (const Copy& c : it->second) {
      if (int32_t(c.mark - seq) >= 0) return &c;
    }
    return nullptr;
  }
  mutable std::mutex mutex_;
  std::unordered_map<uint32_t, std::vector<Copy>> pages_;
  std::atomic<size_t> count_{0};
  std::atomic<uint64_t> added_{0};
};

}  // namespace renderer::capture
