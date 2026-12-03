#include "d3d12/texture_heaps.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <vector>

#include <rex/logging.h>

#include "d3d12/native.h"
#include "exec/range_allocator.h"

namespace renderer::d3d12 {

using exec::RangeAllocator;

namespace {

// The private data a placed texture carries its range under.
constexpr GUID kRangeGuid = {0x7a1f3c52, 0x9d0e, 0x4b8e, {0xa3, 0xf1, 0x5c, 0x2d, 0x6e, 0x8f, 0x0a, 0x41}};

struct PoolInfo {
  uint64_t unit;        // placement alignment, and the allocator's unit
  uint64_t heap_bytes;  // size of each heap
};
// Small textures (most of FM4's: up to 64 KB with their mips) and the rest. A texture over a
// quarter of a heap is committed instead, so one never strands most of a heap.
constexpr PoolInfo kPools[] = {
    {D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT, 32ull << 20},
    {D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT, 128ull << 20},
};

}  // namespace

struct TextureHeaps::State {
  struct Heap {
    ComPtr<ID3D12Heap> heap;
    RangeAllocator ranges;
  };
  struct Pool {
    std::vector<std::unique_ptr<Heap>> heaps;  // stable addresses: ranges point at their heap
  };

  void Free(Heap* heap, uint64_t unit, uint32_t offset, uint32_t units) {
    std::lock_guard lock(mutex);
    if (heap->ranges.Free(offset, units)) {
      stats.used_bytes -= units * unit;
    } else {
      REXLOG_ERROR("[textures] heap range {}+{} freed but not in use", offset, units);
    }
  }

  mutable std::mutex mutex;
  Pool pools[std::size(kPools)];
  Stats stats;
};

namespace {

// A placed texture's range, as COM private data: the last Release (the resource's destruction)
// gives the range back.
class Range final : public IUnknown {
 public:
  Range(std::shared_ptr<TextureHeaps::State> state, TextureHeaps::State::Heap* heap, uint64_t unit,
        uint32_t offset, uint32_t units)
      : state_(std::move(state)), heap_(heap), unit_(unit), offset_(offset), units_(units) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (!object) return E_POINTER;
    if (riid == __uuidof(IUnknown)) {
      *object = static_cast<IUnknown*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --references_;
    if (!left) {
      state_->Free(heap_, unit_, offset_, units_);
      delete this;
    }
    return left;
  }

 private:
  std::atomic<ULONG> references_{1};
  std::shared_ptr<TextureHeaps::State> state_;
  TextureHeaps::State::Heap* heap_;
  uint64_t unit_;
  uint32_t offset_, units_;
};

}  // namespace

TextureHeaps::TextureHeaps(Device& device)
    : device_(device), state_(std::make_shared<State>()) {
  const char* committed = FM4_TEST_ENV("FM4_TEXTURE_COMMITTED");
  enabled_ = !(committed && committed[0] == '1');
}

TextureHeaps::~TextureHeaps() = default;

gfx::Ref<gfx::Resource> TextureHeaps::Create(const gfx::TextureDesc& texture,
                                             gfx::ResourceState initial, uint64_t* bytes) {
  ID3D12Device* device = device_.device();
  const D3D12_RESOURCE_DESC desc = Native(texture);
  const D3D12_RESOURCE_STATES state = Native(initial);
  ComPtr<ID3D12Resource> resource;
  ComPtr<ID3D12Resource>* out = &resource;
  if (enabled_) {
    // Small textures may sit at 4 KB alignment; the runtime says whether this one may.
    D3D12_RESOURCE_DESC placed = desc;
    placed.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
    D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo(0, 1, &placed);
    if (info.SizeInBytes == UINT64_MAX || info.Alignment != placed.Alignment) {
      placed.Alignment = 0;
      info = device->GetResourceAllocationInfo(0, 1, &placed);
    }
    size_t pool_index = std::size(kPools);
    for (size_t i = 0; i < std::size(kPools); ++i) {
      if (info.Alignment == kPools[i].unit) pool_index = i;
    }
    if (pool_index < std::size(kPools) && info.SizeInBytes != UINT64_MAX &&
        info.SizeInBytes <= kPools[pool_index].heap_bytes / 4) {
      const PoolInfo& pool_info = kPools[pool_index];
      const uint32_t units = uint32_t((info.SizeInBytes + pool_info.unit - 1) / pool_info.unit);
      State::Heap* heap = nullptr;
      std::optional<uint32_t> offset;
      {
        std::lock_guard lock(state_->mutex);
        State::Pool& pool = state_->pools[pool_index];
        for (const auto& candidate : pool.heaps) {
          offset = candidate->ranges.Allocate(units);
          if (offset) {
            heap = candidate.get();
            break;
          }
        }
        if (!heap) {
          D3D12_HEAP_DESC heap_desc = {};
          heap_desc.SizeInBytes = pool_info.heap_bytes;
          heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
          heap_desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
          heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
          ComPtr<ID3D12Heap> created;
          if (SUCCEEDED(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&created)))) {
            pool.heaps.push_back(std::make_unique<State::Heap>(
                State::Heap{created, RangeAllocator(uint32_t(pool_info.heap_bytes / pool_info.unit))}));
            ++state_->stats.heaps;
            state_->stats.heap_bytes += pool_info.heap_bytes;
            heap = pool.heaps.back().get();
            offset = heap->ranges.Allocate(units);
          }
        }
        if (heap && offset) state_->stats.used_bytes += units * pool_info.unit;
      }
      if (heap && offset) {
        HRESULT result = device->CreatePlacedResource(heap->heap.Get(), *offset * pool_info.unit,
                                                      &placed, state, nullptr, IID_PPV_ARGS(out->ReleaseAndGetAddressOf()));
        if (SUCCEEDED(result)) {
          auto* range = new Range(state_, heap, pool_info.unit, *offset, units);
          result = (*out)->SetPrivateDataInterface(kRangeGuid, range);
          range->Release();  // the resource holds it now (or, on failure, nobody: freed)
          if (SUCCEEDED(result)) {
            *bytes = uint64_t(units) * pool_info.unit;
            std::lock_guard lock(state_->mutex);
            ++state_->stats.placed;
            return gfx::Ref<gfx::Resource>::Adopt(ToGfx(resource.Detach()));
          }
          out->Reset();
        } else {
          state_->Free(heap, pool_info.unit, *offset, units);
        }
      }
    }
  }
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  const HRESULT result = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                         nullptr, IID_PPV_ARGS(out->ReleaseAndGetAddressOf()));
  if (FAILED(result)) return nullptr;
  *bytes = device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
  std::lock_guard lock(state_->mutex);
  ++state_->stats.committed;
  return gfx::Ref<gfx::Resource>::Adopt(ToGfx(resource.Detach()));
}

TextureHeaps::Stats TextureHeaps::stats() const {
  std::lock_guard lock(state_->mutex);
  return state_->stats;
}

}  // namespace renderer::d3d12
