// The command thread split in two, stage 1 (5 and 8): a test
// aid of the development build, FM4_DEBUG_SPLIT_RECORDING=1.
//
// The command processor's thread (the "packet thread") keeps the SDK's packet processing, every
// guest-visible write and the memory versions of each draw; the draws themselves go, in order, to a
// recording thread that runs the executor (Executor::Draw, unchanged) on its own copy of the register
// file. Each draw is handed over as a SplitItem: the draw as Executor::Draw takes it, its memory
// ranges with their versions, and the register lines (16 registers each) whose values changed since
// the last item - the SDK names the lines written between draws (GpuDrawInfo::written_register_lines),
// the packet thread compares those with its own copy. The few other events the executor needs (viz
// query begin / end, occlusion query points, "submit before the command processor sleeps", the end
// of a frame) go in the same order as markers.
//
// SplitQueue is that hand-over: a single-producer, single-consumer ring of reused items (no
// allocation once warm), and the consumer thread. Each side spins briefly, then sleeps; a sleeping
// consumer is woken by the next item (or a set batch of them), an urgent item or a drain. The two
// counters each side writes sit on cache lines of their own, and the consumer hands its count over
// in batches, so the two threads pass few lines back and forth per draw.
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

#include "ir/frame_packet.h"  // ir::MemoryRef

namespace renderer::live {

// The register file (rex::graphics::RegisterFile::kRegisterCount registers; shadow_renderer.cpp
// checks) as lines of 16 registers (64 bytes); the last line is partly outside the file.
inline constexpr uint32_t kRegisterFileDwords = 0x5003;
inline constexpr uint32_t kRegisterLineDwords = 16;
inline constexpr uint32_t kRegisterLines =
    (kRegisterFileDwords + kRegisterLineDwords - 1) / kRegisterLineDwords;

// The register lines whose values in `live` differ from `shadow`, among the lines `written` names (bit n of word n / 64;
// null: every line): each such line is copied into `shadow` and appended to `lines` / `values` (16 registers a line,
// the part past the file zero). Returns how many.
inline uint32_t DiffRegisterLines(const uint32_t* live, uint32_t* shadow, const uint64_t* written, uint32_t written_lines,
                                  std::vector<uint16_t>* lines, std::vector<uint32_t>* values) {
  uint32_t changed = 0;
  auto line = [&](uint32_t n) {
    if (n >= kRegisterLines) return;
    const uint32_t first = n * kRegisterLineDwords;
    const uint32_t count = std::min<uint32_t>(kRegisterLineDwords, kRegisterFileDwords - first);
    if (std::memcmp(live + first, shadow + first, count * sizeof(uint32_t)) == 0) return;
    std::memcpy(shadow + first, live + first, count * sizeof(uint32_t));
    lines->push_back(uint16_t(n));
    const size_t at = values->size();
    values->resize(at + kRegisterLineDwords);
    std::memcpy(values->data() + at, live + first, count * sizeof(uint32_t));
    ++changed;
  };
  if (!written) {
    for (uint32_t n = 0; n < kRegisterLines; ++n) line(n);
    return changed;
  }
  const uint32_t count = std::min(written_lines, kRegisterLines);
  for (uint32_t w = 0; w < (count + 63) / 64; ++w) {
    for (uint64_t bits = written[w]; bits; bits &= bits - 1) line(w * 64 + uint32_t(std::countr_zero(bits)));
  }
  return changed;
}

// DiffRegisterLines' lines into `mirror` (the recording thread's copy of the register file).
inline void ApplyRegisterLines(uint32_t* mirror, const std::vector<uint16_t>& lines,
                               const std::vector<uint32_t>& values) {
  for (size_t i = 0; i < lines.size(); ++i) {
    const uint32_t first = uint32_t(lines[i]) * kRegisterLineDwords;
    const uint32_t count = std::min<uint32_t>(kRegisterLineDwords, kRegisterFileDwords - first);
    std::memcpy(mirror + first, values.data() + i * kRegisterLineDwords, count * sizeof(uint32_t));
  }
}

// A shader as exec::ShaderSource gives it (host byte order; the SDK keeps the microcode).
struct SplitShader {
  uint64_t hash = 0;
  const uint32_t* ucode = nullptr;
  uint32_t dwords = 0;
};

struct SplitItem {
  enum class Kind : uint8_t {
    kDraw,
    kVizQuery,          // value: the query, flag: its end
    kSampleCounts,      // value: the occlusion counters' address (Executor::SampleCountEvent)
    kSubmitBeforeWait,  // value: submit (else only a wake-up), flag: the ring is empty
    kFrameEnd,          // the frame's last item (its swap drains the queue)
  };
  Kind kind = Kind::kDraw;
  uint32_t value = 0;
  bool flag = false;
  // The item's number in the queue (1 the first; SplitQueue::Publish).
  uint32_t seq = 0;
  // kDraw: DrawInput's fields (regs: the recording thread's copy once `lines` are in).
  uint64_t index = 0;
  uint32_t buffer = 0;
  SplitShader vertex_shader, pixel_shader;
  uint32_t viz_query_condition = 0;
  bool regs_unchanged = false;
  std::vector<ir::MemoryRef> refs;
  // The lines whose values changed, and their 16 registers each (the part past the file: zero).
  std::vector<uint16_t> lines;
  std::vector<uint32_t> line_values;
  // Verification (FM4_DEBUG_SPLIT_VERIFY): the whole live register file at the draw (empty: not
  // checked), and per memory range checked (index in refs) the hash of its bytes at the draw, with
  // the write-back landings counted then, and whether a guest write to a queued page came while it was versioned.
  std::vector<uint32_t> verify_registers;
  std::vector<std::pair<uint32_t, uint64_t>> verify_hashes;
  uint64_t verify_landings = 0;
  bool verify_raced = false;
};

class SplitQueue {
 public:
  // `capacity`: a power of two. `ticks_per_us`: the time stamp counter's rate.
  SplitQueue(uint32_t capacity, double ticks_per_us);
  ~SplitQueue();
  SplitQueue(const SplitQueue&) = delete;
  SplitQueue& operator=(const SplitQueue&) = delete;

  // How long each side spins before it sleeps, and how many queued items wake a sleeping consumer
  // (1: the first; a consumer that keeps up spins between items instead of sleeping).
  struct Tuning {
    double consumer_spin_us = 20.0;
    double producer_spin_us = 30.0;
    uint32_t wake_batch = 1;
  };
  void set_tuning(const Tuning& tuning);

  // Starts the consumer thread: `on_start` once on it, then `handler` for each item in order.
  void Start(std::function<void()> on_start, std::function<void(SplitItem&)> handler);
  // The consumer finishes the item it is in and stops; later items are dropped. Joins it.
  void Stop();

  // Producer. The next item to fill (waits while the queue is full); Publish hands it over (an
  // urgent item wakes the consumer at once).
  SplitItem& Next();
  void Publish(bool urgent = false);
  // Waits until the consumer has finished every item published.
  void Drain();
  // Items published so far: the next item's number is published() + 1.
  uint32_t published() const { return published_.load(std::memory_order_relaxed); }
  // Items the consumer has finished (any thread; the memory tracker's collision test).
  const std::atomic<uint32_t>& finished() const { return finished_; }

  // Counters in time stamp counter ticks. The producer's are the packet thread's own; the consumer's
  // are read after a drain.
  struct ProducerStats {
    uint64_t items = 0, drains = 0, drain_waits = 0, full_waits = 0;
    uint64_t spin_ticks = 0, sleep_ticks = 0;  // waiting for the consumer (drains, a full queue)
    uint64_t full_wait_ticks = 0;               // of which for a full queue
    uint64_t wakes = 0;                         // sleeping consumers woken
    uint32_t max_depth = 0;
  };
  struct ConsumerStats {
    uint64_t items = 0, busy_ticks = 0, spin_ticks = 0, sleep_ticks = 0, sleeps = 0;
  };
  ProducerStats TakeProducerStats();
  ConsumerStats TakeConsumerStats();  // after Drain

 private:
  // A side that may sleep: whether it does now, and the word it sleeps on (raised to wake it). Each
  // on a cache line of its own: the other side reads `sleeping` at every item.
  struct alignas(64) Sleeper {
    std::atomic<uint32_t> sleeping{0};
    std::atomic<uint32_t> wake{0};
  };
  // Spins up to `spin` ticks, then sleeps (as `self`) until ready(); the ticks of each added.
  template <typename Ready>
  void WaitFor(Ready ready, Sleeper& self, uint64_t spin, uint64_t* spin_ticks, uint64_t* sleep_ticks);
  // Wakes `other` if it sleeps (one waker a sleep); true if it did.
  static bool Wake(Sleeper& other);
  void Run(std::function<void()> on_start, std::function<void(SplitItem&)> handler);
  // The consumer hands its count of finished items over every this many items (and at the end of
  // what it found queued): fewer stores to a line the producer reads.
  static constexpr uint32_t kFinishBatch = 16;

  std::vector<SplitItem> items_;
  uint32_t mask_;
  double ticks_per_us_;
  uint64_t consumer_spin_ = 0, producer_spin_ = 0;
  uint32_t wake_batch_ = 1;
  std::thread thread_;
  // Counters of items (wrapping): published by the producer, finished by the consumer; each on a
  // line of its own, written by one side only.
  alignas(64) std::atomic<uint32_t> published_{0};
  alignas(64) std::atomic<uint32_t> finished_{0};
  Sleeper producer_;
  Sleeper consumer_;
  alignas(64) std::atomic<bool> stop_{false};
  // The producer's own: its last read of finished_ (a lower bound), and its counters.
  alignas(64) uint32_t finished_seen_ = 0;
  ProducerStats producer_stats_;
  // The consumer's: items taken, and its counters (handed over with finished_, read by the producer
  // after a drain).
  alignas(64) uint32_t taken_ = 0;
  std::atomic<uint64_t> consumer_items_{0}, consumer_busy_{0}, consumer_spin_ticks_{0},
      consumer_sleep_ticks_{0}, consumer_sleeps_{0};
};

}  // namespace renderer::live
