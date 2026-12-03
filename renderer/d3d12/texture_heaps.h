// TextureHeaps: the D3D12 gfx::TexturePool (gfx\device.h) - the resources of guest textures, placed in a few large heaps instead of each in an
// allocation of its own. CreateCommittedResource makes a video memory allocation per
// texture, ~0.3 ms each; a race frame that meets 35-69 new textures spent 10-19 ms on it and missed
// its refresh (the hitch report). CreatePlacedResource in an existing heap is much cheaper.
//
// Two pools, by placement alignment: small textures (4 KB, D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT,
// when the runtime allows it for the texture) and the rest (64 KB). A heap's space is a
// RangeAllocator in units of its pool's alignment, so every range starts aligned. A placed resource
// carries its range as private data (SetPrivateDataInterface): the range goes back to its heap when
// the resource is destroyed - for retired and evicted textures, once the GPU is done with them
// (Textures::TakeReleases), with no bookkeeping in the executor. Heaps are kept for the session and
// their space is reused. A texture too big for a heap, or a placement that fails, gets a committed
// resource as before; FM4_TEXTURE_COMMITTED=1 makes every texture committed (for comparisons).
#pragma once

#include <cstdint>
#include <memory>

#include "d3d12/device.h"

namespace renderer::d3d12 {

class TextureHeaps final : public gfx::TexturePool {
 public:
  explicit TextureHeaps(Device& device);
  ~TextureHeaps() override;
  TextureHeaps(const TextureHeaps&) = delete;
  TextureHeaps& operator=(const TextureHeaps&) = delete;

  gfx::Ref<gfx::Resource> Create(const gfx::TextureDesc& desc, gfx::ResourceState initial,
                                 uint64_t* bytes) override;
  Stats stats() const override;

  struct State;  // shared with the placed resources' ranges (texture_heaps.cpp)

 private:
  Device& device_;
  std::shared_ptr<State> state_;
  bool enabled_ = true;
};

}  // namespace renderer::d3d12
