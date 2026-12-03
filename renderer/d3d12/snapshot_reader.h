// SnapshotReader: the D3D12 gfx::BufferReader (gfx\device.h) - brings a buffer in video memory into
// the CPU's reach (a resolve write-back's copy kept there, that the guest touches). Any
// thread: it records the copy on a copy queue of its own (so it does not wait behind the frames
// queued on the direct queue), once the direct queue's fence says the source is made, and waits
// for it.
#pragma once

#include <cstdint>
#include <mutex>

#include <d3d12.h>
#include <wrl/client.h>

#include "gfx/device.h"

namespace renderer::d3d12 {

class SnapshotReader final : public gfx::BufferReader {
 public:
  explicit SnapshotReader(ID3D12Device* device) : device_(device) {}
  ~SnapshotReader() override;
  SnapshotReader(const SnapshotReader&) = delete;
  SnapshotReader& operator=(const SnapshotReader&) = delete;

  bool Read(gfx::Resource* source, uint64_t offset, uint32_t length, gfx::Fence* ready,
            uint64_t ready_value, uint8_t* out) override;

 private:
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  bool Initialize();  // mutex_ held
  ID3D12Device* device_;
  std::mutex mutex_;
  bool initialized_ = false, failed_ = false;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12Fence> fence_;
  HANDLE event_ = nullptr;
  uint64_t fence_value_ = 0;
  ComPtr<ID3D12Resource> readback_;
  uint8_t* mapped_ = nullptr;
  uint64_t readback_size_ = 0;
};

}  // namespace renderer::d3d12
