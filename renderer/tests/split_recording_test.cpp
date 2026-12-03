// The split command thread's hand-over (live\split_recording.h): items reach the
// consumer in order, a drain returns only once every item is finished, a consumer that sleeps is
// woken by a drain or an urgent item even below the wake batch, and items are reused without loss
// across many wraps of the ring.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "live/split_recording.h"

using renderer::live::SplitItem;
using renderer::live::SplitQueue;

namespace {
constexpr double kTicksPerUs = 3000.0;  // any rate: only the spins' lengths depend on it
}

TEST_CASE("split queue hands items over in order, drained at will") {
  SplitQueue queue(16, kTicksPerUs);
  std::vector<uint64_t> seen;
  std::atomic<uint64_t> handled{0};
  queue.Start(nullptr, [&](SplitItem& item) {
    seen.push_back(item.index);
    CHECK(item.lines.size() == item.index % 5);
    handled.fetch_add(1, std::memory_order_relaxed);
  });
  uint64_t published = 0;
  for (uint32_t round = 0; round < 200; ++round) {
    // A few draws (fewer than the wake batch now and then), then a drain as at a resolve.
    const uint32_t count = 1 + round % 23;
    for (uint32_t i = 0; i < count; ++i) {
      SplitItem& item = queue.Next();
      item.kind = SplitItem::Kind::kDraw;
      item.index = published++;
      item.lines.assign(item.index % 5, uint16_t(7));
      queue.Publish(round % 7 == 0);
    }
    queue.Drain();
    REQUIRE(handled.load() == published);
  }
  REQUIRE(seen.size() == published);
  for (uint64_t i = 0; i < seen.size(); ++i) CHECK(seen[i] == i);
  CHECK(queue.finished().load() == uint32_t(published));
  const SplitQueue::ProducerStats stats = queue.TakeProducerStats();
  CHECK(stats.items == published);
  CHECK(stats.drains == 200u);
  CHECK(stats.max_depth <= 16u);
  queue.Stop();
}

TEST_CASE("split queue wakes a sleeping consumer without a drain for an urgent item") {
  SplitQueue queue(8, kTicksPerUs);
  SplitQueue::Tuning tuning;
  tuning.consumer_spin_us = 0;  // sleeps at once
  tuning.wake_batch = 1000;     // never woken by the queue's depth
  queue.set_tuning(tuning);
  std::atomic<uint32_t> handled{0};
  queue.Start(nullptr, [&](SplitItem&) { handled.fetch_add(1); });
  // Give the consumer time to fall asleep, then one urgent item: it must be handled without Drain.
  for (int i = 0; i < 1000 && queue.finished().load() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    if (i == 10) {
      queue.Next().kind = SplitItem::Kind::kSubmitBeforeWait;
      queue.Publish(true);
    }
  }
  CHECK(handled.load() == 1u);
  queue.Stop();
}

TEST_CASE("split register lines keep the recording thread's copy equal to the live file") {
  using renderer::live::ApplyRegisterLines;
  using renderer::live::DiffRegisterLines;
  using renderer::live::kRegisterFileDwords;
  using renderer::live::kRegisterLineDwords;
  using renderer::live::kRegisterLines;
  std::vector<uint32_t> live(kRegisterFileDwords, 0), shadow(kRegisterFileDwords, 0), mirror(kRegisterFileDwords, 0);
  std::vector<uint16_t> lines;
  std::vector<uint32_t> values;
  uint32_t state = 12345;
  auto next = [&state] { return state = state * 1664525u + 1013904223u; };
  // The first draw: every line compared (no notes yet).
  for (uint32_t r = 0; r < kRegisterFileDwords; r += 7) live[r] = next();
  DiffRegisterLines(live.data(), shadow.data(), nullptr, 0, &lines, &values);
  ApplyRegisterLines(mirror.data(), lines, values);
  CHECK(mirror == live);
  for (int draw = 0; draw < 500; ++draw) {
    // Some registers written (some with the same value), noted as their lines; the last line too.
    std::vector<uint64_t> written((kRegisterLines + 63) / 64, 0);
    for (int i = 0; i < 40; ++i) {
      const uint32_t r = next() % kRegisterFileDwords;
      live[r] = (next() & 3) ? next() : live[r];
      written[(r / kRegisterLineDwords) / 64] |= uint64_t(1) << ((r / kRegisterLineDwords) % 64);
    }
    lines.clear();
    values.clear();
    const uint32_t changed = DiffRegisterLines(live.data(), shadow.data(), written.data(), kRegisterLines, &lines, &values);
    CHECK(changed == lines.size());
    CHECK(values.size() == lines.size() * kRegisterLineDwords);
    ApplyRegisterLines(mirror.data(), lines, values);
    REQUIRE(mirror == live);
    REQUIRE(shadow == live);
  }
  // A line written with its old values is not sent.
  std::vector<uint64_t> written((kRegisterLines + 63) / 64, ~uint64_t(0));
  lines.clear();
  values.clear();
  CHECK(DiffRegisterLines(live.data(), shadow.data(), written.data(), kRegisterLines, &lines, &values) == 0);
}

TEST_CASE("split queue stops with items still queued") {
  SplitQueue queue(4, kTicksPerUs);
  queue.Start(nullptr, [](SplitItem&) {});
  for (int i = 0; i < 3; ++i) {
    queue.Next();
    queue.Publish();
  }
  queue.Stop();  // returns: the consumer is woken and leaves
  SUCCEED();
}
