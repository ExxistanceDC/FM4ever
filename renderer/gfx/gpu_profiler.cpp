#include "gfx/gpu_profiler.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <cstdlib>

#include <iterator>

#include "gfx/command_list.h"

namespace renderer::gfx {

const char* GpuPassName(GpuPass pass) {
  static constexpr const char* kNames[] = {
      "other",   "upload",     "textures", "edram_store", "edram_load", "resolve",
      "clear",   "scene",      "views",    "post",        "hud",        "wheels",
      "reactive", "upscaler",  "present",  "readback"};
  static_assert(std::size(kNames) == size_t(GpuPass::kCount));
  return size_t(pass) < std::size(kNames) ? kNames[size_t(pass)] : "?";
}

bool GpuProfiler::Initialize() {
  heap_ = device_.CreateQueryHeap(QueryType::kTimestamp, kSlots);
  readback_ = device_.CreateBuffer({uint64_t(kSlots) * sizeof(uint64_t), HeapType::kReadback, false,
                                    ResourceState::kCopyDest});
  const uint64_t frequency = device_.timestamp_frequency();
  if (!heap_ || !readback_ || !frequency) return false;
  mapped_ = reinterpret_cast<const uint64_t*>(device_.Map(readback_.get(), true));
  if (!mapped_) return false;
  ns_per_tick_ = 1e9 / double(frequency);
  return true;
}

int GpuProfiler::Open(CommandSink& list, uint32_t frame) {
  int found = -1;
  {
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < kBlocks; ++i) {
      const uint32_t b = (next_ + i) % kBlocks;
      if (blocks_[b].state.load(std::memory_order_acquire) == kFree) {
        found = int(b);
        next_ = (b + 1) % kBlocks;
        blocks_[b].state.store(kOpen, std::memory_order_relaxed);
        break;
      }
    }
  }
  if (found < 0) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return -1;
  }
  Block& block = blocks_[size_t(found)];
  block.frame = frame;
  block.used = 0;
  block.fence = 0;
  Mark(found, list, GpuPass::kOther);
  return found;
}

void GpuProfiler::Mark(int index, CommandSink& list, GpuPass pass, uint16_t tag) {
  if (index < 0) return;
  Block& block = blocks_[size_t(index)];
  if (block.used + 1 >= kBlockSlots) {  // the last slot is the list's end
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  // Two marks with nothing between: the second replaces the first.
  if (block.used && block.passes[block.used - 1] == pass && block.tags[block.used - 1] == tag) return;
  list.EndQuery(heap_.get(), QueryType::kTimestamp, uint32_t(index) * kBlockSlots + block.used);
  block.tags[block.used] = tag;
  block.passes[block.used++] = pass;
  marks_.fetch_add(1, std::memory_order_relaxed);
}

void GpuProfiler::Close(int index, CommandSink& list, uint64_t fence) {
  if (index < 0) return;
  Block& block = blocks_[size_t(index)];
  const uint32_t base = uint32_t(index) * kBlockSlots;
  list.EndQuery(heap_.get(), QueryType::kTimestamp, base + block.used);
  block.tags[block.used] = 0;
  block.passes[block.used++] = GpuPass::kCount;  // the end
  list.ResolveQueryData(heap_.get(), QueryType::kTimestamp, base, block.used, readback_.get(),
                        uint64_t(base) * sizeof(uint64_t));
  block.fence = fence;
  block.state.store(kClosed, std::memory_order_release);
}

void GpuProfiler::Collect(uint64_t completed, std::vector<Sample>* out) {
  for (uint32_t b = 0; b < kBlocks; ++b) {
    Block& block = blocks_[b];
    if (block.state.load(std::memory_order_acquire) != kClosed || block.fence > completed) continue;
    const uint64_t* t = mapped_ + size_t(b) * kBlockSlots;
    for (uint32_t i = 0; i + 1 < block.used; ++i) {
      if (t[i + 1] < t[i]) continue;  // not ordered (should not happen on one queue)
      out->push_back({block.frame, block.passes[i], block.tags[i],
                      int64_t(double(t[i + 1] - t[i]) * ns_per_tick_)});
    }
    block.state.store(kFree, std::memory_order_release);
  }
}

namespace {
std::mutex g_tag_mutex;
std::vector<std::string> g_tag_labels{""};
}  // namespace

bool GpuTagsOn() {
  static const bool on = FM4_TEST_ENV("FM4_DEBUG_GPU_TAGS") != nullptr || GpuDrawTagsOn();
  return on;
}

bool GpuDrawTagsOn() {
  static const bool on = FM4_TEST_ENV("FM4_DEBUG_GPU_DRAW_TAGS") != nullptr;
  return on;
}

uint16_t GpuTag(const std::string& label) {
  std::lock_guard lock(g_tag_mutex);
  for (size_t i = 1; i < g_tag_labels.size(); ++i) {
    if (g_tag_labels[i] == label) return uint16_t(i);
  }
  if (g_tag_labels.size() >= 0xFFFF) return 0;
  g_tag_labels.push_back(label);
  return uint16_t(g_tag_labels.size() - 1);
}

std::vector<std::string> GpuTagLabels() {
  std::lock_guard lock(g_tag_mutex);
  return g_tag_labels;
}
}  // namespace renderer::gfx
