// ScaledResolves: what the executor's resolves wrote at a resolution scale, kept at that scale
// (4.4). The shared memory always holds the guest bytes of a
// resolve (downscaled); an extent here holds the scaled bytes of a guest address range - the SDK's
// scaled destination layout, every 16-byte unit expanded to scale.area() units - for textures to
// load at scale.
//
// Extents never overlap; a resolve touching or overlapping extents merges them into one (so the
// bands of a texture, its mip levels and cube faces end up in one, which a texture load needs).
// Every 4 KB page records the texel size its scaled bytes were written with, or kInvalid: never
// written, or the shared memory got other bytes there since (an upload of guest memory). A texture
// loads scaled only if every page of its range is valid with its texel size.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "exec/scale.h"
#include "gfx/command_list.h"
#include "gfx/device.h"

namespace renderer::exec {

class ScaledResolves {
 public:
  static constexpr uint32_t kPageShift = 12;
  static constexpr uint8_t kInvalid = 0xFF;

  struct Extent {
    uint32_t start = 0, end = 0;  // guest addresses, 4 KB aligned
    gfx::Ref<gfx::Resource> buffer;  // (end - start) * area bytes
    gfx::ResourceState state = gfx::ResourceState::kUnorderedAccess;
    std::vector<uint8_t> pages;  // texel bytes log2 per page, or kInvalid
    uint32_t last_used = 0;      // seconds (Prune)
  };

  ScaledResolves(gfx::Device& device, ResolutionScale scale) : device_(device), scale_(scale) {}
  const ResolutionScale& scale() const { return scale_; }
  // The executor's clock (seconds), for last_used and Prune.
  void set_seconds(uint32_t seconds) { seconds_ = seconds; }

  // The extent for a resolve writing into guest [start, end): an existing one containing it, or a
  // new one merging every extent it overlaps or touches (their scaled bytes copied on `list`).
  // Null if the buffer cannot be created.
  Extent* Acquire(gfx::CommandList* list, uint32_t start, uint32_t end);
  // The runs of pages of [start, end) not valid with this texel size (the caller seeds them from
  // the shared memory, then marks them valid).
  std::vector<std::pair<uint32_t, uint32_t>> InvalidRuns(const Extent& extent, uint32_t start,
                                                         uint32_t end, uint32_t texel_bytes_log2) const;
  void MarkValid(Extent& extent, uint32_t start, uint32_t end, uint32_t texel_bytes_log2);
  // The shared memory got other bytes in [start, end).
  void Invalidate(uint32_t start, uint32_t end);
  // Pages Invalidate turned from valid to invalid so far (unchanged: every texture finds the same
  // scaled bytes it found before).
  uint64_t invalidations() const { return invalidations_; }
  // Extents Prune dropped so far (a texture's scaled bytes loaded before may not be made again alike).
  uint64_t prunes() const { return prunes_; }
  // The extent holding all of [start, end) valid with this texel size, or null.
  Extent* Find(uint32_t start, uint32_t end, uint32_t texel_bytes_log2);
  void Transition(gfx::CommandList* list, Extent& extent, gfx::ResourceState state) {
    gfx::Transition(list, extent.buffer.get(), extent.state, state);
  }

  // Buffers merged away, for the caller to release once the GPU is done with the submission.
  std::vector<gfx::Ref<gfx::Resource>> TakeReleases() { return std::move(releases_); }
  // Extents no resolve wrote for `max_age` seconds are dropped (textures then load at 1x).
  void Prune(uint32_t max_age);

  size_t count() const { return extents_.size(); }
  uint64_t bytes() const { return bytes_; }
  // Debugging: the extents overlapping [start, end) and their page states there.
  std::string Describe(uint32_t start, uint32_t end) const;

 private:
  gfx::Device& device_;
  ResolutionScale scale_;
  std::map<uint32_t, Extent> extents_;  // by start
  std::vector<gfx::Ref<gfx::Resource>> releases_;
  uint64_t bytes_ = 0;
  uint32_t seconds_ = 0;
  uint64_t invalidations_ = 0;
  uint64_t prunes_ = 0;
};

}  // namespace renderer::exec
