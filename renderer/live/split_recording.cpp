// The hand-over between the packet thread and the recording thread: split_recording.h.
#include "live/split_recording.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#else
#include <pthread.h>
#include <x86intrin.h>
#endif

namespace renderer::live {

SplitQueue::SplitQueue(uint32_t capacity, double ticks_per_us)
    : items_(capacity), mask_(capacity - 1), ticks_per_us_(ticks_per_us) {
  set_tuning(Tuning{});
}

SplitQueue::~SplitQueue() { Stop(); }

void SplitQueue::set_tuning(const Tuning& tuning) {
  consumer_spin_ = uint64_t(tuning.consumer_spin_us * ticks_per_us_);
  producer_spin_ = uint64_t(tuning.producer_spin_us * ticks_per_us_);
  wake_batch_ = tuning.wake_batch ? tuning.wake_batch : 1;
}

void SplitQueue::Start(std::function<void()> on_start, std::function<void(SplitItem&)> handler) {
  thread_ = std::thread([this, on_start = std::move(on_start), handler = std::move(handler)]() mutable {
    Run(std::move(on_start), std::move(handler));
  });
}

void SplitQueue::Stop() {
  if (!thread_.joinable()) return;
  stop_.store(true, std::memory_order_seq_cst);
  consumer_.wake.fetch_add(1, std::memory_order_seq_cst);
  consumer_.wake.notify_all();
  thread_.join();
}

bool SplitQueue::Wake(Sleeper& other) {
  // (A plain load first: the line stays shared while the other side runs.)
  if (!other.sleeping.load(std::memory_order_seq_cst) ||
      !other.sleeping.exchange(0, std::memory_order_seq_cst)) {
    return false;
  }
  other.wake.fetch_add(1, std::memory_order_seq_cst);
  other.wake.notify_one();
  return true;
}

template <typename Ready>
void SplitQueue::WaitFor(Ready ready, Sleeper& self, uint64_t spin, uint64_t* spin_ticks,
                         uint64_t* sleep_ticks) {
  if (ready()) return;
  const uint64_t start = __rdtsc();
  for (;;) {
    _mm_pause();
    if (ready()) {
      *spin_ticks += __rdtsc() - start;
      return;
    }
    if (__rdtsc() - start >= spin) break;
  }
  const uint64_t slept = __rdtsc();
  *spin_ticks += slept - start;
  for (;;) {
    // The wake word first, then the flag, then the test: the other side changes what ready() reads
    // before it reads the flag, so either this test sees the change or the other side sees the flag
    // and raises the wake word, which the wait then finds changed.
    const uint32_t seen = self.wake.load(std::memory_order_seq_cst);
    self.sleeping.store(1, std::memory_order_seq_cst);
    if (ready()) break;
    self.wake.wait(seen, std::memory_order_seq_cst);
    if (ready()) break;
  }
  self.sleeping.store(0, std::memory_order_relaxed);
  *sleep_ticks += __rdtsc() - slept;
}

SplitItem& SplitQueue::Next() {
  const uint32_t published = published_.load(std::memory_order_relaxed);
  // The count read last is a lower bound: read again only when it says the queue is full.
  if (published - finished_seen_ >= uint32_t(items_.size())) {
    auto room = [&] {
      finished_seen_ = finished_.load(std::memory_order_acquire);
      return published - finished_seen_ < uint32_t(items_.size());
    };
    if (!room()) {
      ++producer_stats_.full_waits;
      if (Wake(consumer_)) ++producer_stats_.wakes;  // a full queue: whatever is queued
      const uint64_t start = __rdtsc();
      WaitFor(room, producer_, producer_spin_, &producer_stats_.spin_ticks, &producer_stats_.sleep_ticks);
      producer_stats_.full_wait_ticks += __rdtsc() - start;
    }
  }
  return items_[published & mask_];
}

void SplitQueue::Publish(bool urgent) {
  const uint32_t published = published_.load(std::memory_order_relaxed) + 1;
  items_[(published - 1) & mask_].seq = published;
  published_.store(published, std::memory_order_seq_cst);
  ++producer_stats_.items;
  const uint32_t depth = published - finished_seen_;  // at most this many queued
  if (depth > producer_stats_.max_depth) producer_stats_.max_depth = depth;
  if ((urgent || depth >= wake_batch_) && Wake(consumer_)) ++producer_stats_.wakes;
}

void SplitQueue::Drain() {
  ++producer_stats_.drains;
  const uint32_t target = published_.load(std::memory_order_relaxed);
  auto done = [&] {
    finished_seen_ = finished_.load(std::memory_order_acquire);
    return finished_seen_ == target;
  };
  if (done()) return;
  ++producer_stats_.drain_waits;
  if (Wake(consumer_)) ++producer_stats_.wakes;
  WaitFor(done, producer_, producer_spin_, &producer_stats_.spin_ticks, &producer_stats_.sleep_ticks);
}

void SplitQueue::Run(std::function<void()> on_start, std::function<void(SplitItem&)> handler) {
#if defined(_WIN32)
  SetThreadDescription(GetCurrentThread(), L"fm4 recording");
#else
  pthread_setname_np(pthread_self(), "fm4 recording");
#endif
  if (on_start) on_start();
  auto available = [&] {
    return published_.load(std::memory_order_acquire) != taken_ || stop_.load(std::memory_order_relaxed);
  };
  for (;;) {
    uint64_t spin = 0, sleep = 0;
    WaitFor(available, consumer_, consumer_spin_, &spin, &sleep);
    consumer_spin_ticks_.fetch_add(spin, std::memory_order_relaxed);
    if (sleep) {
      consumer_sleep_ticks_.fetch_add(sleep, std::memory_order_relaxed);
      consumer_sleeps_.fetch_add(1, std::memory_order_relaxed);
    }
    if (stop_.load(std::memory_order_relaxed)) return;
    const uint32_t end = published_.load(std::memory_order_acquire);
    uint64_t busy = 0, items = 0;
    // Hands the count over (the counters first: a drain that ends with it sees their time).
    auto finish = [&] {
      consumer_busy_.fetch_add(busy, std::memory_order_relaxed);
      consumer_items_.fetch_add(items, std::memory_order_relaxed);
      busy = items = 0;
      finished_.store(taken_, std::memory_order_seq_cst);
      Wake(producer_);
    };
    while (taken_ != end) {
      const uint64_t start = __rdtsc();
      handler(items_[taken_ & mask_]);
      ++taken_;
      busy += __rdtsc() - start;
      ++items;
      if (taken_ == end || items == kFinishBatch) finish();
      if (stop_.load(std::memory_order_relaxed)) return;
    }
  }
}

SplitQueue::ProducerStats SplitQueue::TakeProducerStats() {
  ProducerStats stats = producer_stats_;
  producer_stats_ = {};
  return stats;
}

SplitQueue::ConsumerStats SplitQueue::TakeConsumerStats() {
  ConsumerStats stats;
  stats.items = consumer_items_.exchange(0, std::memory_order_relaxed);
  stats.busy_ticks = consumer_busy_.exchange(0, std::memory_order_relaxed);
  stats.spin_ticks = consumer_spin_ticks_.exchange(0, std::memory_order_relaxed);
  stats.sleep_ticks = consumer_sleep_ticks_.exchange(0, std::memory_order_relaxed);
  stats.sleeps = consumer_sleeps_.exchange(0, std::memory_order_relaxed);
  return stats;
}

}  // namespace renderer::live
