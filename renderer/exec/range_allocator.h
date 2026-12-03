// RangeAllocator: the free ranges of a fixed-size space (a texture heap, in units of its placement
// alignment). Best fit - the smallest free range that holds the request, the lowest offset among
// equals - and a freed range merges with its free neighbours. Plain C++, so the unit tests cover it
// without Direct3D (tests\range_allocator_test.cpp).
#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace renderer::exec {

class RangeAllocator {
 public:
  explicit RangeAllocator(uint32_t units) : units_(units) {
    if (units) Insert(0, units);
  }

  // The offset of `count` free units, now in use; nullopt when no free range holds them.
  std::optional<uint32_t> Allocate(uint32_t count) {
    if (!count) return std::nullopt;
    auto fit = by_size_.lower_bound({count, 0});
    if (fit == by_size_.end()) return std::nullopt;
    const auto [size, start] = *fit;
    Erase(start, size);
    if (size > count) Insert(start + count, size - count);
    used_ += count;
    return start;
  }

  // Gives back units Allocate handed out. False (and nothing changes) when the range is not wholly
  // in use: outside the space, or overlapping a free range.
  bool Free(uint32_t offset, uint32_t count) {
    if (!count || offset > units_ || count > units_ - offset) return false;
    uint32_t start = offset, end = offset + count;
    auto next = by_offset_.lower_bound(offset);
    if (next != by_offset_.end() && next->first < end) return false;
    if (next != by_offset_.begin()) {
      auto previous = std::prev(next);
      const uint32_t previous_end = previous->first + previous->second;
      if (previous_end > offset) return false;
      if (previous_end == offset) {
        start = previous->first;
        Erase(previous->first, previous->second);
      }
    }
    if (next != by_offset_.end() && next->first == end) {
      end += next->second;
      Erase(next->first, next->second);
    }
    Insert(start, end - start);
    used_ -= count;
    return true;
  }

  uint32_t units() const { return units_; }
  uint32_t used() const { return used_; }
  bool empty() const { return used_ == 0; }
  uint32_t largest_free() const { return by_size_.empty() ? 0 : by_size_.rbegin()->first; }
  size_t free_ranges() const { return by_offset_.size(); }

 private:
  void Insert(uint32_t start, uint32_t size) {
    by_offset_.emplace(start, size);
    by_size_.emplace(size, start);
  }
  void Erase(uint32_t start, uint32_t size) {
    by_offset_.erase(start);
    by_size_.erase({size, start});
  }

  uint32_t units_ = 0;
  uint32_t used_ = 0;
  std::map<uint32_t, uint32_t> by_offset_;        // start -> size
  std::set<std::pair<uint32_t, uint32_t>> by_size_;  // (size, start)
};

}  // namespace renderer::exec
