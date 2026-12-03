// The texture heaps' range allocator: best fit, merging on free, refusing bad frees, and a random
// workload checked against a reference map of the units in use.
#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "exec/range_allocator.h"

using renderer::exec::RangeAllocator;

TEST_CASE("range allocator hands out the space in order and refuses what does not fit") {
  RangeAllocator ranges(16);
  CHECK(ranges.Allocate(4) == 0u);
  CHECK(ranges.Allocate(8) == 4u);
  CHECK(ranges.Allocate(5) == std::nullopt);
  CHECK(ranges.Allocate(4) == 12u);
  CHECK(ranges.Allocate(1) == std::nullopt);
  CHECK(ranges.Allocate(0) == std::nullopt);
  CHECK(ranges.used() == 16u);
  CHECK(ranges.largest_free() == 0u);
}

TEST_CASE("range allocator picks the smallest free range that fits") {
  RangeAllocator ranges(32);
  const uint32_t a = *ranges.Allocate(8);   // 0-7
  const uint32_t b = *ranges.Allocate(2);   // 8-9
  const uint32_t c = *ranges.Allocate(4);   // 10-13
  const uint32_t d = *ranges.Allocate(2);   // 14-15
  CHECK(ranges.Free(a, 8));                 // free 0-7 (8) and 16-31 (16)
  CHECK(ranges.Free(c, 4));                 // and 10-13 (4)
  CHECK(ranges.Allocate(3) == 10u);         // the 4-unit hole, not the bigger ones
  CHECK(ranges.Allocate(8) == 0u);          // exactly the 8-unit hole
  CHECK(ranges.Allocate(1) == 13u);         // the leftover unit of the 4-unit hole
  CHECK(ranges.Allocate(16) == 16u);
  CHECK(ranges.used() == 32u);
  (void)b;
  (void)d;
}

TEST_CASE("range allocator merges a freed range with both neighbours") {
  RangeAllocator ranges(12);
  const uint32_t a = *ranges.Allocate(4);
  const uint32_t b = *ranges.Allocate(4);
  const uint32_t c = *ranges.Allocate(4);
  CHECK(ranges.Free(a, 4));
  CHECK(ranges.Free(c, 4));
  CHECK(ranges.free_ranges() == 2u);
  CHECK(ranges.Free(b, 4));
  CHECK(ranges.free_ranges() == 1u);
  CHECK(ranges.largest_free() == 12u);
  CHECK(ranges.empty());
  CHECK(ranges.Allocate(12) == 0u);
}

TEST_CASE("range allocator refuses frees of space that is not in use") {
  RangeAllocator ranges(16);
  const uint32_t a = *ranges.Allocate(8);
  CHECK_FALSE(ranges.Free(8, 4));       // free already
  CHECK_FALSE(ranges.Free(6, 4));       // overlaps the free part
  CHECK_FALSE(ranges.Free(14, 4));      // past the end
  CHECK_FALSE(ranges.Free(0, 0));
  CHECK(ranges.used() == 8u);
  CHECK(ranges.Free(a, 8));
  CHECK_FALSE(ranges.Free(a, 8));       // twice
  CHECK(ranges.empty());
}

TEST_CASE("range allocator survives a random workload") {
  constexpr uint32_t kUnits = 4096;
  RangeAllocator ranges(kUnits);
  std::vector<int> owner(kUnits, -1);  // reference: which allocation holds each unit
  struct Allocation {
    uint32_t offset, count;
  };
  std::vector<Allocation> live;
  std::mt19937 random(20261002);
  for (int step = 0; step < 20000; ++step) {
    if (live.empty() || random() % 3 != 0) {
      const uint32_t count = 1 + random() % 64;
      const auto offset = ranges.Allocate(count);
      if (!offset) {
        // Only refused when no free run of `count` units exists.
        uint32_t run = 0, best = 0;
        for (uint32_t u = 0; u < kUnits; ++u) {
          run = owner[u] < 0 ? run + 1 : 0;
          best = std::max(best, run);
        }
        REQUIRE(best < count);
        continue;
      }
      REQUIRE(*offset + count <= kUnits);
      for (uint32_t u = *offset; u < *offset + count; ++u) {
        REQUIRE(owner[u] < 0);
        owner[u] = step;
      }
      live.push_back({*offset, count});
    } else {
      const size_t pick = random() % live.size();
      const Allocation freed = live[pick];
      live[pick] = live.back();
      live.pop_back();
      REQUIRE(ranges.Free(freed.offset, freed.count));
      for (uint32_t u = freed.offset; u < freed.offset + freed.count; ++u) owner[u] = -1;
    }
  }
  uint32_t used = 0;
  for (int o : owner) used += o >= 0;
  CHECK(ranges.used() == used);
  for (const Allocation& a : live) REQUIRE(ranges.Free(a.offset, a.count));
  CHECK(ranges.empty());
  CHECK(ranges.free_ranges() == 1u);
}
