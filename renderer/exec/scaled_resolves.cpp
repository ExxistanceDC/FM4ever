#include "exec/scaled_resolves.h"

#include <algorithm>

namespace renderer::exec {

ScaledResolves::Extent* ScaledResolves::Acquire(gfx::CommandList* list, uint32_t start,
                                                uint32_t end) {
  const uint32_t page = 1u << kPageShift;
  start &= ~(page - 1);
  end = (end + page - 1) & ~(page - 1);
  // Extents overlapping or touching [start, end).
  auto first = extents_.upper_bound(start);
  if (first != extents_.begin() && std::prev(first)->second.end >= start) --first;
  auto last = first;
  uint32_t merged_start = start, merged_end = end;
  size_t found = 0;
  while (last != extents_.end() && last->second.start <= end) {
    merged_start = std::min(merged_start, last->second.start);
    merged_end = std::max(merged_end, last->second.end);
    ++last;
    ++found;
  }
  if (found == 1 && first->second.start <= start && first->second.end >= end) {
    first->second.last_used = seconds_;
    return &first->second;
  }

  const uint32_t area = scale_.area();
  Extent merged;
  merged.start = merged_start;
  merged.end = merged_end;
  merged.pages.assign((merged_end - merged_start) >> kPageShift, kInvalid);
  merged.last_used = seconds_;
  merged.state = found ? gfx::ResourceState::kCopyDest : gfx::ResourceState::kUnorderedAccess;
  merged.buffer = device_.CreateBuffer(
      {uint64_t(merged_end - merged_start) * area, gfx::HeapType::kDefault, true, merged.state});
  if (!merged.buffer) return nullptr;
  // Carry the merged extents' scaled bytes and page states over.
  for (auto it = first; it != last; ++it) {
    Extent& old = it->second;
    Transition(list, old, gfx::ResourceState::kCopySource);
    list->CopyBufferRegion(merged.buffer.get(), uint64_t(old.start - merged_start) * area,
                           old.buffer.get(), 0, uint64_t(old.end - old.start) * area);
    std::copy(old.pages.begin(), old.pages.end(),
              merged.pages.begin() + ((old.start - merged_start) >> kPageShift));
    bytes_ -= uint64_t(old.end - old.start) * area;
    releases_.push_back(std::move(old.buffer));
  }
  extents_.erase(first, last);
  Transition(list, merged, gfx::ResourceState::kUnorderedAccess);
  bytes_ += uint64_t(merged_end - merged_start) * area;
  return &extents_.emplace(merged_start, std::move(merged)).first->second;
}

std::vector<std::pair<uint32_t, uint32_t>> ScaledResolves::InvalidRuns(
    const Extent& extent, uint32_t start, uint32_t end, uint32_t texel_bytes_log2) const {
  std::vector<std::pair<uint32_t, uint32_t>> runs;
  if (end <= start) return runs;
  const uint32_t first = (std::max(start, extent.start) - extent.start) >> kPageShift;
  const uint32_t last = (std::min(end, extent.end) - 1 - extent.start) >> kPageShift;
  for (uint32_t p = first; p <= last; ++p) {
    if (extent.pages[p] == texel_bytes_log2) continue;
    const uint32_t page_start = extent.start + (p << kPageShift);
    if (!runs.empty() && runs.back().second == page_start) {
      runs.back().second += 1u << kPageShift;
    } else {
      runs.push_back({page_start, page_start + (1u << kPageShift)});
    }
  }
  return runs;
}

void ScaledResolves::MarkValid(Extent& extent, uint32_t start, uint32_t end,
                               uint32_t texel_bytes_log2) {
  if (end <= start) return;
  const uint32_t first = (std::max(start, extent.start) - extent.start) >> kPageShift;
  const uint32_t last = (std::min(end, extent.end) - 1 - extent.start) >> kPageShift;
  for (uint32_t p = first; p <= last; ++p) extent.pages[p] = uint8_t(texel_bytes_log2);
}

void ScaledResolves::Invalidate(uint32_t start, uint32_t end) {
  if (end <= start || extents_.empty()) return;
  auto it = extents_.upper_bound(start);
  if (it != extents_.begin()) --it;
  for (; it != extents_.end() && it->second.start < end; ++it) {
    Extent& extent = it->second;
    if (extent.end <= start) continue;
    const uint32_t first = (std::max(start, extent.start) - extent.start) >> kPageShift;
    const uint32_t last = (std::min(end, extent.end) - 1 - extent.start) >> kPageShift;
    for (uint32_t p = first; p <= last; ++p) {
      if (extent.pages[p] != kInvalid) ++invalidations_;
      extent.pages[p] = kInvalid;
    }
  }
}

ScaledResolves::Extent* ScaledResolves::Find(uint32_t start, uint32_t end,
                                             uint32_t texel_bytes_log2) {
  if (end <= start || extents_.empty()) return nullptr;
  auto it = extents_.upper_bound(start);
  if (it == extents_.begin()) return nullptr;
  Extent& extent = std::prev(it)->second;
  if (extent.start > start || extent.end < end) return nullptr;
  const uint32_t first = (start - extent.start) >> kPageShift;
  const uint32_t last = (end - 1 - extent.start) >> kPageShift;
  for (uint32_t p = first; p <= last; ++p) {
    if (extent.pages[p] != texel_bytes_log2) return nullptr;
  }
  return &extent;
}

std::string ScaledResolves::Describe(uint32_t start, uint32_t end) const {
  std::string text;
  char line[160];
  for (const auto& [extent_start, extent] : extents_) {
    if (extent.end <= start || extent.start >= end) continue;
    const uint32_t first = (std::max(start, extent.start) - extent.start) >> kPageShift;
    const uint32_t last = (std::min(end, extent.end) - 1 - extent.start) >> kPageShift;
    uint32_t counts[6] = {};  // texel log2 0-4, invalid
    for (uint32_t p = first; p <= last; ++p) {
      ++counts[extent.pages[p] == kInvalid ? 5 : std::min<uint32_t>(extent.pages[p], 4)];
    }
    std::snprintf(line, sizeof(line),
                  "extent [%08X, %08X): pages %u-%u here: 1B %u, 2B %u, 4B %u, 8B %u, 16B %u, "
                  "invalid %u; ",
                  extent.start, extent.end, first, last, counts[0], counts[1], counts[2], counts[3],
                  counts[4], counts[5]);
    text += line;
  }
  return text.empty() ? "no extent" : text;
}

void ScaledResolves::Prune(uint32_t max_age) {
  for (auto it = extents_.begin(); it != extents_.end();) {
    if (it->second.last_used + max_age >= seconds_) {
      ++it;
      continue;
    }
    bytes_ -= uint64_t(it->second.end - it->second.start) * scale_.area();
    releases_.push_back(std::move(it->second.buffer));
    it = extents_.erase(it);
    ++prunes_;
  }
}

}  // namespace renderer::exec
