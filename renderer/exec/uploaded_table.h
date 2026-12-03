// The executor's table of uploaded memory ranges (executor.h, UploadMemory), on its own so that it can be tested
// (tests\uploaded_table_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace renderer::exec {

// The version uploaded for an (address, length) range, and the invalidation stamp then.
struct Uploaded {
  uint64_t version = 0, stamp = 0;
  uint32_t last_used = 0;  // seconds_ when a draw last read the range
  uint32_t uploaded = 0;   // seconds_ at the upload
};
// The ranges' table: open addressing with linear probing, a range's key and its entry in one
// 32-byte slot (half a cache line, never across two), so a lookup reads one line and that line can
// be asked for ahead (Prefetch) - where a map behind a direct-mapped front read the front's slot,
// then the map's node, then the map itself whenever two ranges shared a front slot (13 %
// of the command thread on the Steam Deck, nearly all of it cache misses one after another).
// Entries leave only in Prune and PruneSome; a pointer to an entry is good until the next Insert or
// prune.
class UploadedTable {
 public:
  explicit UploadedTable(uint32_t initial_bits = kInitialBits) { Reset(initial_bits); }
  size_t size() const { return size_; }
  void Prefetch(uint64_t key) const {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(&slots_[Home(key)]);
#else
    (void)key;
#endif
  }
  Uploaded* Find(uint64_t key) {
    for (size_t i = Home(key);; i = (i + 1) & mask_) {
      Slot& slot = slots_[i];
      if (slot.key == key) return &slot.entry;
      if (slot.key == kNoKey) return nullptr;
    }
  }
  // The entry of `key`, made (value-initialised) when the table does not hold it yet.
  Uploaded& Insert(uint64_t key) {
    if ((size_ + 1) * 2 > slots_.size()) Grow();
    for (size_t i = Home(key);; i = (i + 1) & mask_) {
      Slot& slot = slots_[i];
      if (slot.key == key) return slot.entry;
      if (slot.key == kNoKey) {
        slot.key = key;
        slot.entry = Uploaded{};
        ++size_;
        return slot.entry;
      }
    }
  }
  // Drops the entries `drop` names, in place: one pass over the slots, each dropped entry's
  // place closed by moving up the entries of its run that may (linear probing's deletion without
  // markers). The table keeps its size. (Building it again at every prune - every ten seconds
  // once a session holds 100,000 ranges - stalled the command thread for some hundreds of ms on
  // the Steam Deck: the table is then 8-16 MB, written and read at random several times over.)
  template <typename Predicate>
  void Prune(Predicate drop) {
    PruneSlots(0, slots_.size(), drop);
    cursor_ = 0;
  }
  // The same over the next `slots` slots only, from where the last call stopped: a prune spread
  // over many calls (one pass over a session's table is 32 MB and took up to 6 ms on the Steam
  // Deck's command thread, every ten seconds). True when the walk reached the table's end
  // (the next call starts at its beginning). Over one whole walk, every entry the table held at the
  // walk's start that `drop` names throughout is gone, and no other: an entry a closed hole moves
  // comes from a slot further on (looked at later, or again), or from the table's beginning to its
  // end when a run goes round (looked at twice). A growing table starts the walk again.
  template <typename Predicate>
  bool PruneSome(size_t slots, Predicate drop) {
    const size_t end = cursor_ + slots < slots_.size() ? cursor_ + slots : slots_.size();
    PruneSlots(cursor_, end, drop);
    cursor_ = end == slots_.size() ? 0 : end;
    return cursor_ == 0;
  }
  size_t slots() const { return slots_.size(); }

 private:
  template <typename Predicate>
  void PruneSlots(size_t begin, size_t end, Predicate drop) {
    for (size_t i = begin; i < end;) {
      if (slots_[i].key == kNoKey || !drop(slots_[i].entry)) {
        ++i;
        continue;
      }
      // Slot i is freed; the entries after it in the run whose home is at or before the hole move
      // into it, and the hole with them. Slot i is then looked at again (it may hold a moved entry).
      size_t hole = i;
      for (size_t j = (hole + 1) & mask_; slots_[j].key != kNoKey; j = (j + 1) & mask_) {
        const size_t home = Home(slots_[j].key);
        // The entry at j stays if its home lies in (hole, j], going round.
        const bool stays = hole <= j ? (hole < home && home <= j) : (hole < home || home <= j);
        if (stays) continue;
        slots_[hole] = slots_[j];
        hole = j;
      }
      slots_[hole].key = kNoKey;
      slots_[hole].entry = Uploaded{};
      --size_;
    }
  }

  static constexpr uint64_t kNoKey = ~0ull;  // no range has this key
  static constexpr uint32_t kInitialBits = 15;
  struct alignas(32) Slot {
    uint64_t key = kNoKey;
    Uploaded entry;
  };
  static_assert(sizeof(Slot) == 32);
  size_t Home(uint64_t key) const { return size_t((key * 0x9E3779B97F4A7C15ull) >> shift_); }
  void Reset(uint32_t bits) {
    slots_.assign(size_t(1) << bits, Slot{});
    mask_ = slots_.size() - 1;
    shift_ = 64 - bits;
    size_ = 0;
    cursor_ = 0;
  }
  void Grow() {
    std::vector<Slot> old = std::move(slots_);
    Reset(uint32_t(64 - shift_) + 1);
    for (const Slot& slot : old) {
      if (slot.key != kNoKey) Insert(slot.key) = slot.entry;
    }
  }
  std::vector<Slot> slots_;
  size_t mask_ = 0, size_ = 0;
  size_t cursor_ = 0;  // PruneSome's place
  uint32_t shift_ = 64;
};

}  // namespace renderer::exec
