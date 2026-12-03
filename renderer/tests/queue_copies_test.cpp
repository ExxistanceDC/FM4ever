// Copy-on-write for the split command thread (capture\queue_copies.h): a queued draw reads each page as
// it was at the first write after the draw was queued, other draws and pages read the live bytes, a range put
// together across pages, the stamps as of a draw, and a clear.
#include <cstdint>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "capture/queue_copies.h"

using renderer::capture::QueueCopies;

namespace {
constexpr uint32_t kPage = QueueCopies::kPageSize;
std::vector<uint8_t> Filled(uint8_t value) { return std::vector<uint8_t>(kPage, value); }
}  // namespace

TEST_CASE("queue copies give a queued draw the bytes from before the first write after it") {
  QueueCopies copies;
  std::vector<uint8_t> live(3 * kPage, 0);  // pages 10, 11, 12 (address 10 * kPage)
  const uint32_t base = 10 * kPage;
  CHECK(copies.empty());
  std::vector<uint8_t> out;
  CHECK_FALSE(copies.Assemble(base, 3 * kPage, 5, live.data(), &out));

  // Draws 3 and 5 read page 11 (mark 5); the guest writes it: the bytes before (0xAA) are kept.
  const std::vector<uint8_t> before = Filled(0xAA);
  copies.Add(11, 5, 100, before.data());
  std::fill(live.begin() + kPage, live.begin() + 2 * kPage, 0xBB);  // the write
  // Draw 8 reads page 11 again (mark 8); the guest writes it again: 0xBB kept for it.
  const std::vector<uint8_t> second = Filled(0xBB);
  copies.Add(11, 8, 200, second.data());
  std::fill(live.begin() + kPage, live.begin() + 2 * kPage, 0xCC);

  for (uint32_t seq : {3u, 5u}) {
    REQUIRE(copies.Assemble(base, 3 * kPage, seq, live.data(), &out));
    CHECK(out.size() == 3 * kPage);
    CHECK(out[0] == 0);              // page 10: live
    CHECK(out[kPage] == 0xAA);       // page 11: the first copy
    CHECK(out[2 * kPage - 1] == 0xAA);
    CHECK(out[2 * kPage] == 0);      // page 12: live
  }
  for (uint32_t seq : {6u, 8u}) {
    REQUIRE(copies.Assemble(base, 3 * kPage, seq, live.data(), &out));
    CHECK(out[kPage] == 0xBB);
  }
  // A draw queued after both writes reads the live bytes.
  CHECK_FALSE(copies.Assemble(base, 3 * kPage, 9, live.data(), &out));
  // A range not touching page 11.
  CHECK_FALSE(copies.Assemble(base, kPage, 3, live.data(), &out));
  // A part of a page: the copy's bytes at the same offsets.
  REQUIRE(copies.Assemble(base + kPage + 100, 16, 4, live.data() + kPage + 100, &out));
  CHECK(out.size() == 16);
  CHECK(out[0] == 0xAA);

  // Stamps as of a draw: the copy's stamp where one applies, the live one elsewhere.
  auto live_stamp = [](uint32_t page) { return uint64_t(page == 11 ? 300 : 50); };
  CHECK(copies.StampAsOf(10, 12, 4, live_stamp) == 100);
  CHECK(copies.StampAsOf(10, 12, 7, live_stamp) == 200);
  CHECK(copies.StampAsOf(10, 12, 9, live_stamp) == 300);
  CHECK(copies.StampAsOf(10, 10, 4, live_stamp) == 50);

  CHECK(copies.size() == 2u);
  CHECK(copies.added() == 2u);
  copies.Clear();
  CHECK(copies.empty());
  CHECK_FALSE(copies.Assemble(base, 3 * kPage, 3, live.data(), &out));
  CHECK(copies.added() == 2u);
}

TEST_CASE("queue copies follow queue numbers across their wrap") {
  QueueCopies copies;
  const std::vector<uint8_t> before = Filled(0x11);
  copies.Add(1, 2u, 7, before.data());  // marked by draw 2, after the numbers wrapped
  std::vector<uint8_t> live(kPage, 0x22), out;
  REQUIRE(copies.Assemble(kPage, kPage, 0xFFFFFFF0u, live.data(), &out));  // a draw just before the wrap
  CHECK(out[0] == 0x11);
  CHECK_FALSE(copies.Assemble(kPage, kPage, 3u, live.data(), &out));  // one after the mark
}
