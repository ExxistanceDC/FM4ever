// gfx::Device: the GPU device and queue the native executor runs on, independent of the graphics
// API. The layer is shaped like
// Direct3D 12, which the executor was written for; d3d12\device.h implements it, and a Vulkan
// device (stage 3) is the second implementation. What only one API has - creating resources and
// pipelines while those are not carved yet, the vendor upscalers' native objects - stays on the
// API's own class (the escape hatch: d3d12::Device::device()).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "gfx/pipeline.h"
#include "gfx/ref.h"
#include "gfx/types.h"

namespace renderer::gfx {

enum class Api : uint8_t { kD3D12, kVulkan };

// Where a buffer's memory is: the GPU's own (default), CPU-written for the GPU to read (upload), or
// GPU-written for the CPU to read (readback).
enum class HeapType : uint8_t { kDefault, kUpload, kReadback };

struct BufferDesc {
  uint64_t size = 0;
  HeapType heap = HeapType::kDefault;
  bool shader_write = false;  // unordered access (default heap only)
  ResourceState initial = ResourceState::kCommon;
};

class CommandSink;  // gfx\command_list.h

// A 64-bit value the queue signals after a submission's work (D3D12: a fence; Vulkan: a timeline
// semaphore). Any thread may read and wait on it (the write-backs are waited for on the guest's).
class Fence {
 public:
  virtual ~Fence() = default;
  virtual uint64_t completed() const = 0;
  // completed(), or a value read from the device a moment ago (Vulkan: up to 200 us): never ahead
  // of the GPU, at most a little behind. Only for polling that a later poll repeats, where a "not
  // yet" changes nothing but when; a decision to wait or to stall takes
  // completed().
  virtual uint64_t completed_recent() const { return completed(); }
  // Blocks until the fence has reached `value` (returns at once if it has).
  virtual void Wait(uint64_t value) = 0;
};

// Brings a buffer in video memory into the CPU's reach (a resolve write-back's copy kept there,
// that the guest touches). Any thread: the copy goes on a copy queue of the reader's own
// (D3D12: a copy queue; Vulkan: a transfer queue), so it does not wait behind the frames queued on
// the device's queue.
class BufferReader {
 public:
  virtual ~BufferReader() = default;
  // Copies `length` bytes at `offset` of `source` (a buffer the device's queue wrote, done once
  // `ready` passes `ready_value`) into `out`, waiting for both. False if the device failed.
  virtual bool Read(Resource* source, uint64_t offset, uint32_t length, Fence* ready,
                    uint64_t ready_value, uint8_t* out) = 0;
};

// Guest textures' resources, placed in a few large memory blocks instead of an allocation each
// (a committed resource per texture cost ~0.3 ms, a race frame meeting 35-69 new
// textures missed its refresh). A texture's memory goes back to its block when its last reference
// goes. Any thread.
class TexturePool {
 public:
  virtual ~TexturePool() = default;
  // A texture (no render target, depth or shader write usage); *bytes: the memory it takes.
  virtual Ref<Resource> Create(const TextureDesc& desc, ResourceState initial, uint64_t* bytes) = 0;
  struct Stats {
    uint32_t heaps = 0;
    uint64_t heap_bytes = 0, used_bytes = 0;  // in the blocks
    uint64_t placed = 0, committed = 0;       // textures made in a block / with their own memory
  };
  virtual Stats stats() const = 0;
};

// What the device can do that the renderer picks its paths by.
struct DeviceFeatures {
  // Pixel shaders may write the stencil reference (D3D12 PSSpecifiedStencilRefSupported; Vulkan
  // VK_EXT_shader_stencil_export): an EDRAM depth load takes one pass, else 9.
  bool stencil_reference_output = false;
  // Programmable sample positions (D3D12 tier 1; Vulkan VK_EXT_sample_locations): guest 2x MSAA
  // at the Xenos positions.
  bool programmable_sample_positions = false;
  // The 4:2:2 formats (DXGI R8G8_B8G8, G8R8_G8B8) sample as they are (D3D12). Vulkan's _422
  // formats need a Y'CbCr conversion to sample: there such textures load as RGBA8 instead.
  bool packed_422_textures = true;
  // Block-compressed textures whose size is not a multiple of the block (D3D12 options 8,
  // UnalignedBlockTexturesSupported; Vulkan allows them): else such textures load decompressed.
  bool unaligned_block_textures = true;
};

class Device {
 public:
  virtual ~Device() = default;

  virtual Api api() const = 0;
  // The adapter's name (ASCII) and PCI vendor ID (0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel).
  virtual const std::string& adapter_name() const = 0;
  virtual uint32_t vendor_id() const = 0;
  // GPU timestamp ticks per second on the queue (0: unknown).
  virtual uint64_t timestamp_frequency() const = 0;
  virtual const DeviceFeatures& features() const = 0;

  // Waits for the GPU to finish everything submitted to the queue so far - on a queue shared with
  // the SDK its work too. False on a lost device.
  virtual bool WaitIdle() = 0;
  // Whether the device was lost (a driver reset, a GPU fault or hang).
  virtual bool Removed() const = 0;
  // A lost device: the reason and what the API's diagnostics recorded. Several lines; empty if not
  // lost.
  virtual std::string RemovalReport() const = 0;
  // The validation layer's warnings and errors since the last call, one per line (empty without
  // the layer).
  virtual std::string TakeDebugMessages() = 0;
  // The video memory this process uses and may use, in bytes; false where the backend does not
  // say (D3D12: the caller asks DXGI).
  virtual bool VideoMemory(uint64_t* usage, uint64_t* budget) {
    (void)usage;
    (void)budget;
    return false;
  }
  // What the backend did since the last call, as a line for the renderer's periodic report
  // (Vulkan: the shaders it converted and the time they took); empty: nothing to add.
  virtual std::string TakeStatsLine() { return {}; }
  // The pipeline store's folder, for what the backend derives from the shaders and keeps there
  // (Vulkan: the SPIR-V it converted, vulkan\spirv_cache.h). Call before pipelines are made.
  // Returns a line for the log; empty: the backend keeps nothing (D3D12).
  virtual std::string OpenShaderCache(const std::filesystem::path& directory) {
    (void)directory;
    return {};
  }
  // Writes what the backend keeps in that folder and has added since (Vulkan: the driver's
  // compiled pipelines, vulkan\driver_cache.h; D3D12: nothing, the driver keeps its own). `wait`:
  // done when this returns (at exit); else in the background, never stalling the caller. Any thread.
  virtual void SavePipelineCaches(bool wait) { (void)wait; }

  // Buffers (null: creation failed).
  virtual Ref<Resource> CreateBuffer(const BufferDesc& desc) = 0;
  // A buffer of the upload or readback heap, mapped for the CPU: its first byte (null: failed).
  // `read`: the CPU reads what the GPU wrote (readback buffers); else it only writes.
  virtual uint8_t* Map(Resource* buffer, bool read) = 0;
  virtual void Unmap(Resource* buffer) = 0;
  virtual GpuAddress GpuAddressOf(Resource* buffer) = 0;

  // A heap of `count` queries of a type (occlusion and binary occlusion share one kind of heap).
  virtual Ref<QueryHeap> CreateQueryHeap(QueryType type, uint32_t count) = 0;

  // Textures (null: creation failed). `clear`: the fast clear value of a render target or depth
  // buffer (null: none).
  virtual Ref<Resource> CreateTexture(const TextureDesc& desc, ResourceState initial,
                                      const ClearValue* clear = nullptr) = 0;
  virtual TextureDesc TextureDescOf(Resource* texture) = 0;
  // The video memory a texture of this description takes, in bytes.
  virtual uint64_t TextureBytes(const TextureDesc& desc) = 0;
  // How subresources [first, + count) of a texture lie in a buffer for a copy, from `offset`
  // (rows kTextureDataPitch-aligned, subresources kTextureDataPlacement-aligned); returns the
  // bytes they take in all. `out` may be null.
  virtual uint64_t CopyableFootprints(const TextureDesc& desc, uint32_t first, uint32_t count,
                                      uint64_t offset, SubresourceFootprint* out) = 0;
  // Whether shaders can store to a texture of this format through a typed view (unordered access).
  virtual bool ShaderWritable(Format format) = 0;
  // Guest textures, many and short-lived, from a few large memory blocks: see
  // TexturePool.
  virtual std::unique_ptr<TexturePool> CreateTexturePool() = 0;

  // Pipelines (gfx\pipeline.h; null: creation failed). Any thread.
  virtual Ref<PipelineLayout> CreatePipelineLayout(const PipelineLayoutDesc& desc) = 0;
  virtual Ref<Pipeline> CreateGraphicsPipeline(const GraphicsPipelineDesc& desc) = 0;
  virtual Ref<Pipeline> CreateComputePipeline(PipelineLayout* layout, ShaderCode cs) = 0;

  // Descriptor heaps (gfx\types.h) and the views and samplers in them. A heap's descriptors are
  // `DescriptorSize(type)` apart from its start (GPU start: shader-visible heaps only).
  virtual Ref<DescriptorHeap> CreateDescriptorHeap(DescriptorHeapType type, uint32_t count,
                                                   bool shader_visible) = 0;
  virtual CpuDescriptor CpuStart(DescriptorHeap* heap) = 0;
  virtual GpuDescriptor GpuStart(DescriptorHeap* heap) = 0;
  virtual uint32_t DescriptorSize(DescriptorHeapType type) = 0;
  // `resource` null: a null view (reads zero, writes are dropped) of the description's kind.
  // desc null: the view of the whole resource in its own format.
  virtual void CreateShaderResourceView(Resource* resource, const ViewDesc* desc, CpuDescriptor at) = 0;
  virtual void CreateUnorderedAccessView(Resource* resource, const ViewDesc* desc, CpuDescriptor at) = 0;
  virtual void CreateRenderTargetView(Resource* resource, const ViewDesc* desc, CpuDescriptor at) = 0;
  virtual void CreateDepthStencilView(Resource* resource, const ViewDesc* desc, CpuDescriptor at) = 0;
  virtual void CreateSampler(const SamplerDesc& desc, CpuDescriptor at) = 0;
  // A constant buffer view of `size` bytes (a multiple of kConstantBufferAlignment) at `address`.
  virtual void CreateConstantBufferView(GpuAddress address, uint32_t size, CpuDescriptor at) = 0;
  // Copies `count` descriptors from one place to another (from a CPU-only heap into a
  // shader-visible one, typically).
  virtual void CopyDescriptors(uint32_t count, CpuDescriptor dest, CpuDescriptor source,
                               DescriptorHeapType type) = 0;
  // Copies descriptors from `source_count` places, `source_sizes[i]` from `sources[i]` (null: one
  // each), into one range of `dest_size` at `dest` (in order).
  virtual void CopyDescriptors(CpuDescriptor dest, uint32_t dest_size, uint32_t source_count,
                               const CpuDescriptor* sources, const uint32_t* source_sizes,
                               DescriptorHeapType type) = 0;

  // Submissions (null: failed). A command pool holds what one recorded list needs until the GPU
  // is done with it; a sink records into the device's queue (its native list made on `pool`) and
  // signals `fence` at each submission (gfx\command_list.h).
  virtual std::unique_ptr<Fence> CreateFence() = 0;
  virtual Ref<CommandPool> CreateCommandPool() = 0;
  virtual std::unique_ptr<CommandSink> CreateCommandSink(CommandPool* pool, Fence* fence) = 0;
  // Records work with `record`, submits it to the queue and waits for the GPU to finish it (a slow
  // path: one-off uploads). False on a failure or a lost device.
  virtual bool SubmitAndWait(const std::function<void(CommandSink&)>& record) = 0;
  // Its queue is made on first use (null: none).
  virtual std::unique_ptr<BufferReader> CreateBufferReader() = 0;
};

}  // namespace renderer::gfx
