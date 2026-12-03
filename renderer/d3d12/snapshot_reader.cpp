#include "d3d12/snapshot_reader.h"

#include <cstring>

#include "d3d12/native.h"

namespace renderer::d3d12 {

SnapshotReader::~SnapshotReader() {
  if (event_) CloseHandle(event_);
}

bool SnapshotReader::Initialize() {
  initialized_ = true;
  D3D12_COMMAND_QUEUE_DESC desc = {};
  desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
  event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!event_ || FAILED(device_->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue_))) ||
      FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY,
                                             IID_PPV_ARGS(&allocator_))) ||
      FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, allocator_.Get(), nullptr,
                                        IID_PPV_ARGS(&list_))) ||
      FAILED(list_->Close()) ||
      FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
    failed_ = true;
    return false;
  }
  queue_->SetName(L"FM4ever write-back reader");
  return true;
}

bool SnapshotReader::Read(gfx::Resource* source, uint64_t offset, uint32_t length,
                          gfx::Fence* ready, uint64_t ready_value, uint8_t* out) {
  if (!length) return true;
  // The source first (its copy is on the direct queue, handed over already).
  ready->Wait(ready_value);
  std::lock_guard lock(mutex_);
  if (!initialized_) Initialize();
  if (failed_) return false;
  if (readback_size_ < length) {
    if (readback_) readback_->Unmap(0, nullptr);
    readback_.Reset();
    mapped_ = nullptr;
    readback_size_ = 0;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = (uint64_t(length) + 0xFFFFF) & ~uint64_t(0xFFFFF);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK};
    const D3D12_RANGE range = {0, SIZE_T(desc.Width)};
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&readback_))) ||
        FAILED(readback_->Map(0, &range, reinterpret_cast<void**>(&mapped_)))) {
      readback_.Reset();
      mapped_ = nullptr;
      return false;
    }
    readback_size_ = desc.Width;
  }
  // A buffer goes back to the common state after each submission on any queue, and a copy
  // queue's use of it promotes it again: no barrier.
  if (FAILED(allocator_->Reset()) || FAILED(list_->Reset(allocator_.Get(), nullptr))) return false;
  list_->CopyBufferRegion(readback_.Get(), 0, Native(source), offset, length);
  if (FAILED(list_->Close())) return false;
  ID3D12CommandList* lists[] = {list_.Get()};
  queue_->ExecuteCommandLists(1, lists);
  if (FAILED(queue_->Signal(fence_.Get(), ++fence_value_)) ||
      FAILED(fence_->SetEventOnCompletion(fence_value_, event_))) {
    return false;
  }
  WaitForSingleObject(event_, INFINITE);
  std::memcpy(out, mapped_, length);
  return true;
}

}  // namespace renderer::d3d12
