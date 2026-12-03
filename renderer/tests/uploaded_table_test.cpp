// The executor's table of uploaded ranges (exec\uploaded_table.h) against a map: inserts, finds, growth, and
// prunes in place - in a table small enough for its runs to go round the end.
#include <cstdint>
#include <unordered_map>

#include <catch2/catch_test_macros.hpp>

#include "exec/uploaded_table.h"

using renderer::exec::Uploaded;
using renderer::exec::UploadedTable;

namespace {

// xorshift: the same sequence every run.
struct Random {
  uint64_t state;
  uint64_t Next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  }
};

// Every entry of `want` is in `table` with its values, and the table holds no more.
void CheckSame(UploadedTable& table, const std::unordered_map<uint64_t, Uploaded>& want) {
  REQUIRE(table.size() == want.size());
  for (const auto& [key, entry] : want) {
    const Uploaded* found = table.Find(key);
    REQUIRE(found != nullptr);
    CHECK(found->version == entry.version);
    CHECK(found->stamp == entry.stamp);
    CHECK(found->last_used == entry.last_used);
    CHECK(found->uploaded == entry.uploaded);
  }
}

}  // namespace

TEST_CASE("uploaded table: inserts, finds and growth match a map") {
  UploadedTable table(4);  // 16 slots: grows several times
  std::unordered_map<uint64_t, Uploaded> want;
  Random random{0x9E3779B97F4A7C15ull};
  for (uint32_t i = 0; i < 5000; ++i) {
    const uint64_t key = (random.Next() % 3000) << 32 | (random.Next() % 7 + 1);
    const Uploaded entry = {random.Next(), random.Next(), i, i / 2};
    table.Insert(key) = entry;
    want[key] = entry;
  }
  CheckSame(table, want);
  CHECK(table.Find(0xFFFFFFFF00000001ull) == nullptr);
}

TEST_CASE("uploaded table: a prune in place drops exactly what it is told to") {
  Random random{0xD1B54A32D192ED03ull};
  for (uint32_t round = 0; round < 40; ++round) {
    // Half full at most (the table grows past that), so the runs are long and some go round the end.
    UploadedTable table(6);
    std::unordered_map<uint64_t, Uploaded> want;
    const uint32_t count = 8 + uint32_t(random.Next() % 24);
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t key = random.Next() >> 8;
      const Uploaded entry = {random.Next(), random.Next(), uint32_t(random.Next() % 100), i};
      table.Insert(key) = entry;
      want[key] = entry;
    }
    // Several prunes with inserts between them, as a session does.
    for (uint32_t pass = 0; pass < 6; ++pass) {
      const uint32_t limit = uint32_t(random.Next() % 100);
      table.Prune([limit](const Uploaded& entry) { return entry.last_used < limit; });
      std::erase_if(want, [limit](const auto& item) { return item.second.last_used < limit; });
      CheckSame(table, want);
      for (uint32_t i = 0; i < 6; ++i) {
        const uint64_t key = random.Next() >> 8;
        const Uploaded entry = {random.Next(), random.Next(), uint32_t(random.Next() % 100), i};
        table.Insert(key) = entry;
        want[key] = entry;
      }
      CheckSame(table, want);
    }
    // Nothing named: nothing leaves. Everything named: the table is empty and takes entries again.
    table.Prune([](const Uploaded&) { return false; });
    CheckSame(table, want);
    table.Prune([](const Uploaded&) { return true; });
    CHECK(table.size() == 0);
    for (const auto& [key, entry] : want) CHECK(table.Find(key) == nullptr);
    table.Insert(42) = {1, 2, 3, 4};
    REQUIRE(table.Find(42) != nullptr);
    CHECK(table.Find(42)->version == 1);
  }
}

TEST_CASE("uploaded table: a prune in slices drops what one pass drops") {
  Random random{0x94D049BB133111EBull};
  for (uint32_t round = 0; round < 60; ++round) {
    UploadedTable table(6);  // 64 slots: runs go round the end
    std::unordered_map<uint64_t, Uploaded> want;
    const uint32_t count = 8 + uint32_t(random.Next() % 24);
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t key = random.Next() >> 8;
      const Uploaded entry = {random.Next(), random.Next(), uint32_t(random.Next() % 100), i};
      table.Insert(key) = entry;
      want[key] = entry;
    }
    for (uint32_t walk = 0; walk < 4; ++walk) {
      const uint32_t limit = uint32_t(random.Next() % 100);
      const size_t slice = 1 + size_t(random.Next() % 9);
      std::erase_if(want, [limit](const auto& item) { return item.second.last_used < limit; });
      uint32_t calls = 0;
      for (bool done = false; !done; ++calls) {
        REQUIRE(calls < 200);
        done = table.PruneSome(slice, [limit](const Uploaded& entry) { return entry.last_used < limit; });
        // Between the slices the session goes on: entries the walk keeps come in (while the table
        // does not grow, which starts the walk again), and the ones it holds are still found.
        if (table.size() < 28 && random.Next() % 3 == 0) {
          const uint64_t key = random.Next() >> 8;
          const Uploaded entry = {random.Next(), random.Next(), 100 + uint32_t(random.Next() % 100), calls};
          table.Insert(key) = entry;
          want[key] = entry;
        }
        for (const auto& [key, entry] : want) REQUIRE(table.Find(key) != nullptr);
      }
      CHECK(calls == (table.slots() + slice - 1) / slice);
      CheckSame(table, want);
    }
  }
}

TEST_CASE("uploaded table: a prune in slices across a growth") {
  UploadedTable table(5);
  std::unordered_map<uint64_t, Uploaded> want;
  Random random{0xBF58476D1CE4E5B9ull};
  for (uint32_t i = 0; i < 12; ++i) {
    const uint64_t key = random.Next() >> 8;
    table.Insert(key) = {i, i, i % 2 ? 10u : 90u, i};
    want[key] = {i, i, i % 2 ? 10u : 90u, i};
  }
  const auto old = [](const Uploaded& entry) { return entry.last_used < 50; };
  CHECK(!table.PruneSome(10, old));
  // The table grows (several times) in the middle of the walk: it starts again, over all of it.
  for (uint32_t i = 0; i < 300; ++i) {
    const uint64_t key = random.Next() >> 8;
    table.Insert(key) = {i, i, i % 3 ? 10u : 90u, i};
    want[key] = {i, i, i % 3 ? 10u : 90u, i};
  }
  std::erase_if(want, [](const auto& item) { return item.second.last_used < 50; });
  uint32_t calls = 0;
  while (!table.PruneSome(10, old)) ++calls;
  CHECK(calls + 1 == (table.slots() + 9) / 10);
  CheckSame(table, want);
}

TEST_CASE("uploaded table: a large table pruned in place") {
  UploadedTable table;
  std::unordered_map<uint64_t, Uploaded> want;
  Random random{0x2545F4914F6CDD1Dull};
  for (uint32_t i = 0; i < 150000; ++i) {
    const uint64_t key = uint64_t(0x10000000 + (random.Next() % 0x4000000)) << 32 | (random.Next() % 0x10000 + 1);
    const Uploaded entry = {i, i, uint32_t(random.Next() % 200), i};
    table.Insert(key) = entry;
    want[key] = entry;
  }
  CheckSame(table, want);
  table.Prune([](const Uploaded& entry) { return entry.last_used < 80; });
  std::erase_if(want, [](const auto& item) { return item.second.last_used < 80; });
  CheckSame(table, want);
}
