// Unit test of the make tiles' kept "new car" answers (new_car_marks_core.h): which statement texts count
// as a plain SELECT (everything else moves the generation), and the cache's rules: an answer is used only in the
// generation it was read in, a read that a change overlapped is not kept, and many threads asking and changing at
// once never get an answer older than the last change they saw.
//   cmake --build out\fm4 --target fm4_new_car_marks_test, then out\fm4\fm4_new_car_marks_test.exe
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "game/new_car_marks_core.h"

using fm4::new_car_marks::Cache;
using fm4::new_car_marks::IsPlainSelect;

namespace {

int g_failures = 0;
#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                               \
    }                                                             \
  } while (0)

bool Select(const char* s) { return IsPlainSelect(s, 0x10000); }

void TestStatements() {
  // The make tiles' own statement, as the game formats it.
  CHECK(Select("SELECT COUNT() FROM Data_Car WHERE MakeID=90 AND IsCarOnDisc(Id)=0 AND IsCarVisible(Id) AND "
               "IsDrivableCar(Id)=1 AND Id NOT IN  (SELECT rowid & 4294967295 FROM Profile0_ContentSeen WHERE "
               "(rowid >> 32)=1) "));
  CHECK(Select("select * from t"));
  CHECK(Select("  \n\tSeLeCt 1"));
  CHECK(Select("SELECT\n1"));
  CHECK(Select("SELECT(1)"));
  CHECK(Select("SELECT 1;"));
  CHECK(Select("SELECT 1 ; \n ;"));
  CHECK(Select("SELECT 'a;b'") == false);  // a semicolon in a literal: called a write (safe side)
  // Writes and everything else.
  CHECK(!Select("INSERT INTO Profile0_ContentSeen VALUES (4294967297)"));
  CHECK(!Select("insert or replace into t values (1)"));
  CHECK(!Select("UPDATE Profile0_Career_Garage SET Flags=1"));
  CHECK(!Select("DELETE FROM t"));
  CHECK(!Select("REPLACE INTO t VALUES (1)"));
  CHECK(!Select("CREATE TABLE t (a)"));
  CHECK(!Select("DROP TABLE t"));
  CHECK(!Select("ATTACH DATABASE 'x' AS y"));
  CHECK(!Select("DETACH y"));
  CHECK(!Select("PRAGMA cache_size=10"));
  CHECK(!Select("BEGIN"));
  CHECK(!Select("COMMIT"));
  CHECK(!Select("VACUUM"));
  CHECK(!Select("EXPLAIN SELECT 1"));
  CHECK(!Select("SELECT 1; DELETE FROM t"));
  CHECK(!Select("SELECT 1;DELETE FROM t"));
  CHECK(!Select("SELECTED"));
  CHECK(!Select("SELECT_1"));
  CHECK(!Select("SELEC"));
  CHECK(!Select(""));
  CHECK(!Select("   "));
  CHECK(!IsPlainSelect(nullptr, 100));
  CHECK(!Select("-- comment\nSELECT 1"));
  // A text that does not end within the limit.
  const std::string long_text = "SELECT " + std::string(200, 'x');
  CHECK(IsPlainSelect(long_text.c_str(), long_text.size() + 1));
  CHECK(!IsPlainSelect(long_text.c_str(), 100));
  CHECK(!IsPlainSelect("SELECT", 6));    // the end is not within the limit
  CHECK(IsPlainSelect("SELECT", 7));
}

void TestCache() {
  Cache c;
  uint64_t v = 0;
  CHECK(!c.Lookup(90, &v));
  uint64_t g = c.Generation();
  CHECK(c.Store(90, 3, g));
  CHECK(c.Lookup(90, &v) && v == 3);
  CHECK(!c.Lookup(91, &v));
  // A change drops every answer.
  c.Bump();
  CHECK(!c.Lookup(90, &v));
  // A read that a change overlapped is not kept.
  g = c.Generation();
  c.Bump();
  CHECK(!c.Store(90, 4, g));
  CHECK(!c.Lookup(90, &v));
  // Read again in the new generation: kept, and the newer answer replaces the old one.
  g = c.Generation();
  CHECK(c.Store(90, 5, g));
  CHECK(c.Lookup(90, &v) && v == 5);
  CHECK(c.Store(90, 6, g));
  CHECK(c.Lookup(90, &v) && v == 6);
  // The full 64-bit register value is given back as it was read.
  CHECK(c.Store(7, 0xFFFFFFFF00000002ull, g));
  CHECK(c.Lookup(7, &v) && v == 0xFFFFFFFF00000002ull);
  // Keys are independent.
  CHECK(c.Store(1, 0, g));
  CHECK(c.Lookup(1, &v) && v == 0);
  CHECK(c.Lookup(90, &v) && v == 6);
  // The size bound: past it the map starts again, never answers wrong.
  for (uint32_t k = 1000; k < 1000 + 5000; ++k) CHECK(c.Store(k, k * 2, g));
  CHECK(c.Size() <= 4096);
  CHECK(c.Lookup(5999, &v) && v == 5999 * 2);
}

// A writer changes a value table and bumps around each change, as the hooks do; readers "query" the table (read the
// value under the same lock the database holds) and cache by the rules. A reader must never get a kept answer that
// differs from the table at a moment when no change is under way (an ask during another thread's statement may
// still get the answer from before it, as the game's own ask could have run just before that statement).
void TestThreads() {
  Cache c;
  std::mutex db;
  std::vector<uint64_t> table(16, 0);
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> stale{0}, hits{0}, reads{0};
  std::atomic<int> writing{0};
  std::thread writer([&] {
    for (int i = 0; i < 20000; ++i) {
      // `writing` covers the whole change, both bumps included: a statement under way on another thread.
      writing.fetch_add(1);
      c.Bump();
      {
        std::lock_guard lock(db);
        table[i % 16] += 1;
      }
      c.Bump();
      writing.fetch_sub(1);
      if (i % 64 == 0) std::this_thread::yield();
    }
    stop = true;
  });
  std::vector<std::thread> readers;
  for (int r = 0; r < 4; ++r) {
    readers.emplace_back([&, r] {
      uint32_t key = static_cast<uint32_t>(r);
      while (!stop) {
        key = (key + 5) % 16;
        uint64_t v = 0;
        if (c.Lookup(key, &v)) {
          hits.fetch_add(1);
          // Check against the table while no change is under way.
          std::lock_guard lock(db);
          if (writing.load() == 0 && c.Lookup(key, &v) && v != table[key]) stale.fetch_add(1);
          continue;
        }
        const uint64_t started = c.Generation();
        uint64_t read;
        {
          std::lock_guard lock(db);
          read = table[key];
        }
        reads.fetch_add(1);
        c.Store(key, read, started);
      }
    });
  }
  writer.join();
  for (auto& t : readers) t.join();
  std::printf("threads: %llu reads, %llu kept answers used, %llu stale\n",
              static_cast<unsigned long long>(reads.load()), static_cast<unsigned long long>(hits.load()),
              static_cast<unsigned long long>(stale.load()));
  CHECK(stale.load() == 0);
  CHECK(reads.load() > 0);
}

}  // namespace

int main() {
  TestStatements();
  TestCache();
  TestThreads();
  if (g_failures) {
    std::printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("new_car_marks: all checks passed\n");
  return 0;
}
