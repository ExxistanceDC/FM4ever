// Device: the Direct3D 12 device and queue the native executor uses - a headless device of its
// own (offline tools, Shadow mode) or the SDK's (native presentation through its presenter).
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include "gfx/device.h"

namespace renderer::d3d12 {

using Microsoft::WRL::ComPtr;

class Fence final : public gfx::Fence {
 public:
  explicit Fence(ComPtr<ID3D12Fence> fence) : fence_(std::move(fence)) {}
  uint64_t completed() const override { return fence_->GetCompletedValue(); }
  // No event: the runtime blocks the calling thread itself, so several threads may wait at once.
  void Wait(uint64_t value) override {
    if (fence_->GetCompletedValue() < value) fence_->SetEventOnCompletion(value, nullptr);
  }
  ID3D12Fence* native() const { return fence_.Get(); }

 private:
  ComPtr<ID3D12Fence> fence_;
};
// The native fence behind a fence of this backend.
inline ID3D12Fence* NativeFence(gfx::Fence* fence) { return static_cast<Fence*>(fence)->native(); }

class Device final : public gfx::Device {
 public:
  ~Device() override;

  // Picks the hardware adapter with the most dedicated video memory. debug_layer enables the D3D12
  // debug layer when it is installed (Windows "Graphics Tools"); ignored otherwise. gpu_validation
  // adds its GPU-based validation (resource states and descriptors as shaders access them; slow).
  bool Initialize(bool debug_layer, bool gpu_validation = false);
  // Uses another component's device and direct queue (the SDK's, so resources can be handed to
  // its presenter and work is ordered on one queue).
  bool InitializeShared(ID3D12Device* device, ID3D12CommandQueue* queue);

  // The native objects (the escape hatch for what the gfx layer does not cover).
  ID3D12Device* device() const { return device_.Get(); }
  ID3D12CommandQueue* queue() const { return queue_.Get(); }

  gfx::Api api() const override { return gfx::Api::kD3D12; }
  const std::string& adapter_name() const override { return adapter_name_; }
  uint32_t vendor_id() const override { return vendor_id_; }
  uint64_t timestamp_frequency() const override { return timestamp_frequency_; }
  const gfx::DeviceFeatures& features() const override { return features_; }

  bool SubmitAndWait(const std::function<void(gfx::CommandSink&)>& record) override;
  // Waits for the GPU to finish everything executed on the queue so far - on a shared queue the
  // other component's work too (the SDK presenting the renderer's last images). False on a removed device.
  bool WaitIdle() override;

  // The warnings and errors the debug layer queued since the last call, one per line with severity
  // and message ID (empty without the debug layer).
  std::string TakeDebugMessages() override;

  // Whether the device has been removed (a driver reset, a GPU fault or hang, RemoveDevice).
  bool Removed() const override { return device_ && device_->GetDeviceRemovedReason() != S_OK; }
  // A removed device: the reason, and what DRED recorded when it is on (the SDK enables it) - the
  // command lists the GPU had not finished with the operation each stopped at, and a GPU page
  // fault's address and the allocations around it. Several lines; empty if not removed.
  std::string RemovalReport() const override;

  gfx::Ref<gfx::Resource> CreateBuffer(const gfx::BufferDesc& desc) override;
  uint8_t* Map(gfx::Resource* buffer, bool read) override;
  void Unmap(gfx::Resource* buffer) override;
  gfx::GpuAddress GpuAddressOf(gfx::Resource* buffer) override;
  gfx::Ref<gfx::QueryHeap> CreateQueryHeap(gfx::QueryType type, uint32_t count) override;
  std::unique_ptr<gfx::Fence> CreateFence() override;
  gfx::Ref<gfx::CommandPool> CreateCommandPool() override;
  std::unique_ptr<gfx::CommandSink> CreateCommandSink(gfx::CommandPool* pool, gfx::Fence* fence) override;
  std::unique_ptr<gfx::BufferReader> CreateBufferReader() override;

  gfx::Ref<gfx::Resource> CreateTexture(const gfx::TextureDesc& desc, gfx::ResourceState initial,
                                        const gfx::ClearValue* clear = nullptr) override;
  gfx::TextureDesc TextureDescOf(gfx::Resource* texture) override;
  uint64_t TextureBytes(const gfx::TextureDesc& desc) override;
  uint64_t CopyableFootprints(const gfx::TextureDesc& desc, uint32_t first, uint32_t count,
                              uint64_t offset, gfx::SubresourceFootprint* out) override;
  bool ShaderWritable(gfx::Format format) override;
  std::unique_ptr<gfx::TexturePool> CreateTexturePool() override;

  gfx::Ref<gfx::PipelineLayout> CreatePipelineLayout(const gfx::PipelineLayoutDesc& desc) override;
  gfx::Ref<gfx::Pipeline> CreateGraphicsPipeline(const gfx::GraphicsPipelineDesc& desc) override;
  gfx::Ref<gfx::Pipeline> CreateComputePipeline(gfx::PipelineLayout* layout, gfx::ShaderCode cs) override;

  gfx::Ref<gfx::DescriptorHeap> CreateDescriptorHeap(gfx::DescriptorHeapType type, uint32_t count,
                                                     bool shader_visible) override;
  gfx::CpuDescriptor CpuStart(gfx::DescriptorHeap* heap) override;
  gfx::GpuDescriptor GpuStart(gfx::DescriptorHeap* heap) override;
  uint32_t DescriptorSize(gfx::DescriptorHeapType type) override;
  void CreateShaderResourceView(gfx::Resource* resource, const gfx::ViewDesc* desc,
                                gfx::CpuDescriptor at) override;
  void CreateUnorderedAccessView(gfx::Resource* resource, const gfx::ViewDesc* desc,
                                 gfx::CpuDescriptor at) override;
  void CreateRenderTargetView(gfx::Resource* resource, const gfx::ViewDesc* desc,
                              gfx::CpuDescriptor at) override;
  void CreateDepthStencilView(gfx::Resource* resource, const gfx::ViewDesc* desc,
                              gfx::CpuDescriptor at) override;
  void CreateSampler(const gfx::SamplerDesc& desc, gfx::CpuDescriptor at) override;
  void CreateConstantBufferView(gfx::GpuAddress address, uint32_t size, gfx::CpuDescriptor at) override;
  void CopyDescriptors(uint32_t count, gfx::CpuDescriptor dest, gfx::CpuDescriptor source,
                       gfx::DescriptorHeapType type) override;
  void CopyDescriptors(gfx::CpuDescriptor dest, uint32_t dest_size, uint32_t source_count,
                       const gfx::CpuDescriptor* sources, const uint32_t* source_sizes,
                       gfx::DescriptorHeapType type) override;

 private:
  // With the debug layer on (this device's, or the SDK's d3d12_debug for a shared device), logs
  // its warnings and errors as they happen (ID3D12InfoQueue1 callback).
  void LogDebugMessages();
  ComPtr<ID3D12InfoQueue1> info_queue1_;
  DWORD message_cookie_ = 0;

  ComPtr<IDXGIFactory6> factory_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12InfoQueue> info_queue_;
  HANDLE fence_event_ = nullptr;
  uint64_t fence_value_ = 0;
  // SubmitAndWait / WaitIdle share list_, allocator_, fence_ and the auto-reset fence_event_ (Vulkan's
  // submit_mutex_ likewise); recursive, as SubmitAndWait ends in WaitIdle.
  std::recursive_mutex submit_mutex_;
  std::string adapter_name_;
  uint32_t vendor_id_ = 0;
  uint64_t timestamp_frequency_ = 0;
  uint32_t descriptor_sizes_[4] = {};  // by gfx::DescriptorHeapType
  gfx::DeviceFeatures features_;
  std::unique_ptr<gfx::CommandSink> submit_sink_;  // SubmitAndWait's, on list_
  void ReadDescriptorSizes();  // and the features
};

// The native device behind a device of this backend (the escape hatch: the vendor SDKs, the
// SDK's presenter hand-off).
inline ID3D12Device* NativeDevice(gfx::Device& device) { return static_cast<Device&>(device).device(); }

}  // namespace renderer::d3d12
