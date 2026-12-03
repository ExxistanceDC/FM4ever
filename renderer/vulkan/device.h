// The Vulkan backend of the gfx layer (3 and 10): vulkan::Device
// implements gfx::Device, vulkan::Sink gfx::CommandSink. The
// layer is shaped like Direct3D 12; how its parts map here:
//
// - Objects: every handle the layer hands out is an Object, counted by this backend (gfx\ref.h).
//   Destroyed when the last reference goes, as a D3D12 object is: the executor keeps what the GPU
//   uses until the submission's fence has passed.
// - Memory: buffers and images through the Vulkan Memory Allocator (the SDK vendors it, MIT). A
//   buffer's GPU address is a number this backend gives out (buffers are found by it again, for
//   root constant buffer views and index buffers). Upload buffers are in video memory the CPU
//   can write where the device has it (resizable BAR). Images only copied to and sampled are
//   made shader-writable too: copies from buffers into them are a compute shader of this
//   backend's (NVIDIA's vkCmdCopyBufferToImage is far slower than D3D12's copies).
// - Images stay in VK_IMAGE_LAYOUT_GENERAL from creation on (one transition there): a D3D12
//   resource state then only says which stages and accesses a barrier waits for and makes
//   visible (one table, StateSync), and every barrier is a memory barrier. (NVIDIA's driver
//   reports VK_KHR_unified_image_layouts: GENERAL costs nothing there.) The exception:
//   multisampled colour render targets (Resource::tracked_layout) take the
//   layout of their use - attachment, shader read, copy - because RADV keeps FMASK compression
//   off in GENERAL (radv_layout_fmask_compression); FM4_DEBUG_VULKAN_RT_LAYOUTS=0 keeps them in
//   GENERAL as well.
// - Descriptors: a heap is an array of Descriptor records; a CPU or GPU descriptor is a record's
//   address, so the executor's arithmetic (start + index * size) and copies work as they are. A
//   draw or dispatch builds one descriptor set from the records its root tables point at, the
//   root constant buffer views and the root constants (copied to upload memory; both dynamic
//   uniform buffers), laid out per pipeline from what its shaders declare (shaders.h); a set of
//   the same contents is made once per command buffer.
// - Render target views are begun as dynamic rendering (Vulkan 1.3) at the first draw that
//   needs them; anything that cannot happen inside it ends it.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "gfx/command_list.h"
#include "gfx/device.h"
#include "vulkan/create_device.h"
#include "vulkan/shaders.h"
#include "vulkan/driver_cache.h"
#include "vulkan/spirv_cache.h"
#include "vulkan/vk.h"

struct VmaAllocator_T;
struct VmaAllocation_T;

namespace renderer::vulkan {

class Device;

// What every gfx object is (gfx\types.h's opaque handles point at one).
struct Object {
  explicit Object(Device* d) : device(d) {}
  virtual ~Object() = default;
  std::atomic<uint32_t> refs{1};
  Device* device;
};

// A buffer or an image.
struct Resource final : Object {
  using Object::Object;
  ~Resource() override;
  bool is_image = false;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkImage image = VK_NULL_HANDLE;
  VmaAllocation_T* allocation = nullptr;
  uint64_t size = 0;  // buffers: bytes; images: the allocation's bytes
  gfx::HeapType heap = gfx::HeapType::kDefault;
  uint8_t* mapped = nullptr;
  gfx::GpuAddress address = 0;
  // Images.
  gfx::TextureDesc desc;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkImageAspectFlags aspects = 0;
  VkImageUsageFlags usage = 0;
  VkImageType type = VK_IMAGE_TYPE_2D;
  uint32_t layers = 1;
  // Made shader-writable for the buffer-to-image copy shader (Device::CopyShader).
  bool shader_copies = false;
  // A multisampled colour render target in per-use layouts (the header comment; RtLayoutsOn):
  // `layout` is the one it is in where the commands being recorded have got to. The sink records
  // in submission order, so this is also the layout the GPU finds it in there.
  bool tracked_layout = false;
  VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
  // The views made of it, kept until it goes (a descriptor record copied anywhere stays valid
  // as long as its resource, as in D3D12).
  std::mutex views_mutex;
  std::unordered_map<uint64_t, VkImageView> image_views;
  std::unordered_map<uint64_t, VkBufferView> buffer_views;
};

// A descriptor record (heaps are arrays of them; see the header comment).
struct Descriptor {
  enum class Kind : uint8_t { kNone, kImage, kStorageImage, kBuffer, kCbv, kSampler, kRtv, kDsv };
  Kind kind = Kind::kNone;
  bool raw = false;  // buffers: byte-addressed
  bool tracked_layout = false;  // images: of a Resource::tracked_layout image (read in SHADER_READ_ONLY_OPTIMAL)
  gfx::Format format = gfx::Format::kUnknown;
  Resource* resource = nullptr;
  VkImageView view = VK_NULL_HANDLE;  // images, render target and depth views
  VkSampler sampler = VK_NULL_HANDLE;
  VkBuffer buffer = VK_NULL_HANDLE;   // buffers and constant buffer views
  uint64_t offset = 0, range = 0;     // bytes
  // Render target and depth views: the attachment's size, samples, format, aspects and
  // subresource (clears and the render area).
  uint32_t width = 0, height = 0, samples = 1;
  VkFormat vk_format = VK_FORMAT_UNDEFINED;
  VkImageAspectFlags aspects = 0;
  uint32_t mip = 0, first_layer = 0, layers = 1;
};

struct PipelineLayout final : Object {
  using Object::Object;
  struct Parameter {
    gfx::LayoutParameter desc;
    std::vector<gfx::DescriptorRange> ranges;
  };
  std::vector<Parameter> parameters;
  std::vector<gfx::StaticSampler> static_samplers;
};

// Where a pipeline's descriptor set binding gets its descriptors from.
struct BindingSlot {
  enum class Source : uint8_t { kTable, kRootCbv, kRootConstants, kStaticSampler, kNone };
  uint32_t binding = 0;
  VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
  uint32_t count = 1;
  VkShaderStageFlags stages = 0;
  Source source = Source::kNone;
  uint32_t parameter = 0;  // root parameter (static sampler: its index)
  uint32_t offset = 0;     // tables: the first descriptor's place in the table
  uint32_t constants = 0;  // root constants: 32-bit values
};

struct Pipeline final : Object {
  using Object::Object;
  ~Pipeline() override;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkPipelineBindPoint bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
  std::vector<BindingSlot> slots;
  std::vector<VkSampler> static_samplers;  // owned by the device's sampler cache
  // Graphics: what the render pass instance must match (VkPipelineRenderingCreateInfo).
  uint32_t color_count = 0;
  VkFormat color_formats[8] = {};
  VkFormat depth_format = VK_FORMAT_UNDEFINED;
  bool depth_has_stencil = false;
  uint32_t samples = 1;
  bool strip_cut = false;
  bool sample_locations = false;  // 2x MSAA at programmed positions (Sink: SetSamplePositions)
  uint64_t trace_key = 0;  // its shaders' keys combined (FM4_VULKAN_TRACE, sink.cpp)
};

struct DescriptorHeap final : Object {
  using Object::Object;
  gfx::DescriptorHeapType type = gfx::DescriptorHeapType::kViews;
  std::vector<Descriptor> records;
};

struct QueryHeap final : Object {
  using Object::Object;
  ~QueryHeap() override;
  VkQueryPool pool = VK_NULL_HANDLE;
  gfx::QueryType type = gfx::QueryType::kOcclusion;
  // Per query: reset and not used since, in recording order (the sink resets a range after
  // copying its results, and a query not known to be reset before it is begun).
  std::vector<uint8_t> ready;
};

// What one recorded command buffer needs until the GPU is done with it: the command buffer, the
// descriptor sets its draws took, the upload memory its root constants went to.
struct CommandPool final : Object {
  using Object::Object;
  ~CommandPool() override;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  std::vector<VkDescriptorPool> descriptor_pools;
  size_t descriptor_pool = 0;  // the one being taken from
  std::vector<gfx::Ref<gfx::Resource>> constant_chunks;
  size_t constant_chunk = 0;
  uint64_t constant_offset = 0;
  // Texel buffer views made for this command buffer only (Device::BufferView), by buffer and view.
  std::unordered_map<uint64_t, VkBufferView> buffer_views;
};

class Fence final : public gfx::Fence {
 public:
  Fence(Device* device, VkSemaphore semaphore) : device_(device), semaphore_(semaphore) {}
  ~Fence() override;
  uint64_t completed() const override;
  uint64_t completed_recent() const override;
  void Wait(uint64_t value) override;
  VkSemaphore semaphore() const { return semaphore_; }

 private:
  void Know(uint64_t value) const;

  Device* device_;
  VkSemaphore semaphore_;
  // The newest value read from the driver or waited for, and when it was read (steady clock, ns):
  // completed_recent() answers from it for a short while instead of asking the driver again (an
  // ioctl on Linux).
  mutable std::atomic<uint64_t> known_{0};
  mutable std::atomic<int64_t> known_at_ns_{0};
};

class Device final : public gfx::Device {
 public:
  ~Device() override;

  // A headless device on the discrete GPU (else the first) with Vulkan 1.3. `validation`: the
  // Khronos validation layer when the loader finds it (VK_LAYER_PATH), its messages collected.
  bool Initialize(bool validation);
  // The host's device and queue instead (create_device.h, SharedDevice): nothing of them is
  // destroyed with this one.
  bool InitializeShared(const SharedDevice& shared);

  VkDevice device() const { return device_; }
  VkPhysicalDevice physical_device() const { return physical_; }
  VkInstance instance() const { return instance_; }
  // Whether the device was made with this extension (its own, or the host's list for a shared one).
  bool HasExtension(const char* name) const;
  // A 2D view of mip 0 of an image in `format` (kUnknown: its own) for a vendor library that takes
  // views (DLSS, upscale_dlss.cpp): sampled, and storage with `storage`, as far as the image has
  // them; made once, kept with the image. `vk_format`: the view's format. Null: not made.
  VkImageView VendorView(gfx::Resource* image, gfx::Format format, bool storage, VkFormat* vk_format);
  VmaAllocator_T* allocator() const { return allocator_; }
  const VkPhysicalDeviceLimits& limits() const { return limits_; }

  gfx::Api api() const override { return gfx::Api::kVulkan; }
  const std::string& adapter_name() const override { return adapter_name_; }
  uint32_t vendor_id() const override { return vendor_id_; }
  uint64_t timestamp_frequency() const override { return timestamp_frequency_; }
  const gfx::DeviceFeatures& features() const override { return features_; }

  bool WaitIdle() override;
  bool Removed() const override { return lost_.load(); }
  std::string RemovalReport() const override;
  std::string TakeDebugMessages() override;
  bool VideoMemory(uint64_t* usage, uint64_t* budget) override;
  std::string TakeStatsLine() override;
  std::string OpenShaderCache(const std::filesystem::path& directory) override;
  void SavePipelineCaches(bool wait) override { driver_cache_.Save(wait); }

  // Depth: guest 24-bit unorm depth (DXGI D24_UNORM_S8_UINT and its views) lives in
  // D32_SFLOAT_S8_UINT images (devices without D24 depth attachments: AMD's; or
  // FM4_VULKAN_D24_AS_D32=1, a test aid). Pipelines drawing into them then take their constant
  // depth bias in 24-bit unorm units where VK_EXT_depth_bias_control allows.
  bool depth24_as_float() const { return depth24_as_float_; }
  // VK_EXT_conditional_rendering found and enabled (predicated draws).
  bool conditional_rendering() const { return conditional_rendering_; }

  gfx::Ref<gfx::Resource> CreateBuffer(const gfx::BufferDesc& desc) override;
  uint8_t* Map(gfx::Resource* buffer, bool read) override;
  void Unmap(gfx::Resource* buffer) override;
  gfx::GpuAddress GpuAddressOf(gfx::Resource* buffer) override;
  gfx::Ref<gfx::QueryHeap> CreateQueryHeap(gfx::QueryType type, uint32_t count) override;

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
  // wrap_in_shaders: FM4_VULKAN_WRAP_PS's patched vertex and pixel shaders in place of the wrap
  // geometry shader (wrap_patch.h); without them if they cannot be made.
  gfx::Ref<gfx::Pipeline> CreateGraphicsPipeline(const gfx::GraphicsPipelineDesc& desc, bool wrap_in_shaders);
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

  std::unique_ptr<gfx::Fence> CreateFence() override;
  gfx::Ref<gfx::CommandPool> CreateCommandPool() override;
  std::unique_ptr<gfx::CommandSink> CreateCommandSink(gfx::CommandPool* pool, gfx::Fence* fence) override;
  bool SubmitAndWait(const std::function<void(gfx::CommandSink&)>& record) override;
  std::unique_ptr<gfx::BufferReader> CreateBufferReader() override;

  // For the sink, the pool and the reader.
  // The buffer holding GPU address `address`, and the offset there (null: none).
  Resource* FindBuffer(gfx::GpuAddress address, uint64_t* offset);
  // A typed view of a buffer (texel buffer descriptors) for a command buffer recorded from `pool`:
  // made once per format and range and kept with the buffer, up to kBufferViewsKept of a buffer;
  // views of upload memory and those past the limit are kept with the pool until it begins again.
  static constexpr size_t kBufferViewsKept = 64;
  VkBufferView BufferView(Resource* buffer, gfx::Format format, uint64_t offset, uint64_t range,
                          CommandPool* pool);
  // Destroys the views and empties the map.
  void DestroyBufferViews(std::unordered_map<uint64_t, VkBufferView>& views);
  // Submits `commands` (null: only the pending initializations) and signals `semaphore` at
  // `value` (null: none); the queue is taken under its lock. False on a lost device.
  bool Submit(VkCommandBuffer commands, VkSemaphore semaphore, uint64_t value);
  // The transfer queue (gfx::BufferReader's copies; buffers are shared with its family): its
  // family (UINT32_MAX: none), and a submission there that waits for `wait` at `wait_value`
  // (null: nothing) and signals `signal` at `signal_value`.
  uint32_t transfer_family() const { return transfer_family_; }
  bool SubmitTransfer(VkCommandBuffer commands, VkSemaphore wait, uint64_t wait_value, VkSemaphore signal,
                      uint64_t signal_value);
  // A sampler no descriptor names (sampler bindings must not be null).
  VkSampler default_sampler() const { return default_sampler_; }
  // A device lost: from now on Removed().
  void SetLost(const char* where, VkResult result);
  void CountDescriptorPool() { descriptor_pools_.fetch_add(1, std::memory_order_relaxed); }
  // Tracked-layout images (Resource::tracked_layout): transitions made at the executor's barriers,
  // those made at a use the executor did not transition for, and those into GENERAL (each an
  // FMASK expansion on RADV), for the stats line.
  void CountLayoutTransition(bool at_use, bool to_general) {
    (at_use ? layout_at_use_ : layout_at_barrier_).fetch_add(1, std::memory_order_relaxed);
    if (to_general) layout_to_general_.fetch_add(1, std::memory_order_relaxed);
  }
  // The buffer-to-image copy shader for a texel (block) size of 1, 2, 4, 8 or 16 bytes, into a 2D
  // layer or a 3D mip (shaders\vk_buffer_to_image.hlsl: binding 0 the buffer, 1 the image, push
  // constants its region). False: none (the copy is vkCmdCopyBufferToImage then).
  struct CopyShader {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  };
  bool BufferToImageShader(uint32_t texel_bytes, bool volume, CopyShader* out);
  // A storage view of one mip (and layer) of a shader_copies image in the unsigned integer format
  // of `texel_bytes` (made once, kept with the image).
  VkImageView CopyView(Resource* image, uint32_t mip, uint32_t layer, uint32_t texel_bytes);

 private:
  friend struct Resource;
  bool CreateInstance(bool validation);
  bool PickPhysicalDevice();
  bool CreateLogicalDevice();
  void ReadProperties();  // limits, name, timestamps, float controls, the depth format
  // The device's depth bias control (VK_EXT_depth_bias_control enabled; its features queried).
  void ReadDepthBiasControl(bool extension_enabled);
  bool FinishInitialize(const char* how);  // the allocator and the device's own objects
  // Image creation shared by textures and the texture pool. `zero`: cleared to zero first, as
  // D3D12's committed resources are.
  gfx::Ref<gfx::Resource> MakeImage(const gfx::TextureDesc& desc, bool zero);
  VkImageCreateInfo ImageInfo(const gfx::TextureDesc& desc, VkFormat* format,
                              VkImageAspectFlags* aspects, bool* shader_copies = nullptr) const;
  // An image view of a resource for a view description (made once, kept with the resource).
  VkImageView ImageView(Resource* image, const gfx::ViewDesc* desc, VkImageUsageFlags usage,
                        bool shader_view, VkImageAspectFlags* aspects_out);
  VkSampler Sampler(const gfx::SamplerDesc& desc);
  VkSampler StaticSampler(const gfx::StaticSampler& desc);
  // The pending initializations' command buffer, open (device mutex held).
  VkCommandBuffer InitCommands();
  void ReleaseAddress(Resource* buffer);
  // SPIR-V of a stage: FM4ever's own (code.spirv) or DXBC converted; `previous` the stage before.
  std::shared_ptr<const ConvertedShader> ShaderFor(gfx::ShaderCode code, const ConvertedShader* previous,
                                                   uint64_t previous_key, uint64_t* key);
  // The descriptor set layout of a pipeline's stages and their patched modules.
  bool BuildBindings(PipelineLayout* layout, const std::vector<const ConvertedShader*>& stages,
                     Pipeline* pipeline, std::vector<std::vector<uint32_t>>* patched);
  VkShaderModule Module(const std::vector<uint32_t>& spirv);

  VkInstance instance_ = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  uint32_t queue_family_ = 0;
  VmaAllocator_T* allocator_ = nullptr;
  VkPhysicalDeviceLimits limits_ = {};
  ConverterOptions converter_options_;
  bool conditional_rendering_ = false;
  bool shared_ = false;
  bool host_query_reset_ = false;  // vkResetQueryPool (Vulkan 1.2's hostQueryReset)
  bool depth24_as_float_ = false;
  bool depth_bias_unorm_ = false;  // VK_EXT_depth_bias_control: FORCE_UNORM representation
  bool depth_bias_exact_ = false;
  bool fragment_barycentric_ = false;  // VK_KHR_fragment_shader_barycentric enabled (FM4_VULKAN_WRAP_PS=1)
  // DXBC conversions (dxbc-spirv) since the last TakeStatsLine, and in all.
  std::atomic<uint64_t> converted_{0}, convert_ns_{0}, convert_max_ns_{0};
  uint64_t converted_total_ = 0, convert_total_ns_ = 0;
  // The converted SPIR-V on disk (OpenShaderCache; null: none), the modules taken from it since
  // the last TakeStatsLine and in all, and FM4_VULKAN_SPIRV_CACHE_VERIFY=1's mismatches (a test
  // aid: every module taken is converted again and compared).
  std::unique_ptr<SpirvCache> spirv_cache_owner_;
  // The driver's compiled pipelines on disk (driver_cache.h), opened with the SPIR-V cache.
  DriverCache driver_cache_;
  std::atomic<SpirvCache*> spirv_cache_{nullptr};
  std::atomic<uint64_t> cache_loaded_{0}, cache_mismatches_{0};
  uint64_t cache_loaded_total_ = 0;
  bool cache_verify_ = false;
  // FM4_VULKAN_PIPELINE_STATS=<file> (test aid): every graphics pipeline's
  // driver statistics (VK_KHR_pipeline_executable_properties: on RADV, ACO's instruction, register
  // and latency counts per stage) appended to <file>, named by GraphicsPipelineDesc::debug_ids.
  // Null when off or when the device lacks the extension.
  void OpenPipelineStats(bool supported);
  void WritePipelineStats(VkPipeline pipeline, const uint64_t ids[4]);
  std::FILE* pipeline_stats_ = nullptr;
  std::mutex pipeline_stats_mutex_;
  uint32_t api_version_ = 0;
  std::vector<std::string> extensions_;  // the device's enabled extensions (HasExtension)
  std::string adapter_name_;
  uint32_t vendor_id_ = 0;
  uint64_t timestamp_frequency_ = 0;
  gfx::DeviceFeatures features_;
  std::atomic<bool> lost_{false};
  mutable std::mutex lost_mutex_;  // lost_report_: written by the thread that saw the loss, read by any
  std::string lost_report_;

  // The queue, and the pending initializations' submission (a shared device: the host's lock).
  std::recursive_mutex queue_own_mutex_;
  std::recursive_mutex* queue_mutex_ = &queue_own_mutex_;
  uint32_t transfer_family_ = UINT32_MAX;
  VkQueue transfer_queue_ = VK_NULL_HANDLE;
  std::recursive_mutex transfer_own_mutex_;
  std::recursive_mutex* transfer_mutex_ = &transfer_own_mutex_;
  struct InitBatch {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    uint64_t done_at = 0;  // init_semaphore_ value
  };
  std::mutex init_mutex_;
  InitBatch init_open_;
  bool init_recording_ = false;
  std::vector<InitBatch> init_spare_, init_submitted_;
  VkSemaphore init_semaphore_ = VK_NULL_HANDLE;
  uint64_t init_value_ = 0;

  std::shared_mutex addresses_mutex_;
  std::map<gfx::GpuAddress, Resource*> addresses_;  // by start
  gfx::GpuAddress next_address_ = 1ull << 32;

  std::mutex samplers_mutex_;
  std::unordered_map<std::string, VkSampler> samplers_;
  VkSampler default_sampler_ = VK_NULL_HANDLE;

  std::mutex shaders_mutex_;
  std::unordered_map<uint64_t, std::shared_ptr<const ConvertedShader>> shaders_;

  // Whether an image can be made shader-writable for the copy shader, by its create info.
  bool CopyWritable(const VkImageCreateInfo& info) const;
  mutable std::mutex copy_support_mutex_;
  mutable std::unordered_map<uint64_t, bool> copy_support_;
  std::mutex copy_mutex_;
  VkDescriptorSetLayout copy_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout copy_layout_ = VK_NULL_HANDLE;
  VkPipeline copy_pipelines_[5][2] = {};
  bool copy_failed_[5][2] = {};

  std::mutex messages_mutex_;
  std::string messages_;
  uint64_t message_count_ = 0;
  static VkBool32 VKAPI_PTR OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                      VkDebugUtilsMessageTypeFlagsEXT types,
                                      const VkDebugUtilsMessengerCallbackDataEXT* data, void* user);

  std::atomic<uint32_t> descriptor_pools_{0};
  // Texel buffer views made and not yet destroyed, and made in all (the stats line).
  std::atomic<uint64_t> buffer_views_live_{0}, buffer_views_made_{0};
  std::atomic<uint64_t> layout_at_barrier_{0}, layout_at_use_{0}, layout_to_general_{0};
  std::unique_ptr<gfx::CommandSink> submit_sink_;
  gfx::Ref<gfx::CommandPool> submit_pool_;
  std::unique_ptr<gfx::Fence> submit_fence_;
  uint64_t submit_value_ = 0;
  std::mutex submit_mutex_;
};

// The objects behind the handles.
inline Resource* Get(gfx::Resource* r) { return reinterpret_cast<Resource*>(r); }
inline Pipeline* Get(gfx::Pipeline* p) { return reinterpret_cast<Pipeline*>(p); }
inline PipelineLayout* Get(gfx::PipelineLayout* l) { return reinterpret_cast<PipelineLayout*>(l); }
inline DescriptorHeap* Get(gfx::DescriptorHeap* h) { return reinterpret_cast<DescriptorHeap*>(h); }
inline QueryHeap* Get(gfx::QueryHeap* h) { return reinterpret_cast<QueryHeap*>(h); }
inline CommandPool* Get(gfx::CommandPool* p) { return reinterpret_cast<CommandPool*>(p); }
inline Descriptor* Get(gfx::CpuDescriptor d) { return reinterpret_cast<Descriptor*>(d.ptr); }
inline Descriptor* Get(gfx::GpuDescriptor d) { return reinterpret_cast<Descriptor*>(d.ptr); }

// Whether buffer-to-image copies may go through the copy shader (FM4_VULKAN_COPY_SHADER=0: never).
bool CopyShadersOn();
// Whether multisampled colour render targets take per-use layouts (FM4_DEBUG_VULKAN_RT_LAYOUTS=0:
// never; they stay in GENERAL as every other image).
bool RtLayoutsOn();
// The layout a tracked-layout colour image (Resource::tracked_layout) is in for a D3D12 state.
VkImageLayout ColorLayoutFor(gfx::ResourceState state);

// Which pipeline stages and accesses a D3D12 resource state stands for (barriers).
void StateSync(gfx::ResourceState state, VkPipelineStageFlags2* stages, VkAccessFlags2* access);

// The 31 command calls on a VkCommandBuffer (sink.cpp).
std::unique_ptr<gfx::CommandSink> CreateSink(Device* device, Fence* fence);
// A sink's command buffer for a vendor library's own commands (FSR, upscale_fsr.cpp): rendering is
// ended, and the sink binds its own pipeline, descriptors and dynamic state again afterwards.
VkCommandBuffer NativeCommands(gfx::CommandSink& sink);
// FSR 3.1 on this backend (upscale_fsr.cpp): registered with the upscaler's front end
// (exec::SetVulkanFsr) by every device as it starts; nothing without the FidelityFX SDK 1.1.
void RegisterFsr();
// DLSS on this backend (upscale_dlss.cpp): registered the same way (exec::SetVulkanDlss);
// nothing without the DLSS SDK's Vulkan files.
void RegisterDlss();
// NGX's instance and device extensions for DLSS, for a device of this backend's own making (the
// offline tools; create_device.h has the host's): empty without a DLSS file to use or an NVIDIA
// driver that answers.
std::vector<std::string> DlssInstanceExtensionsFor(const char* who);
std::vector<std::string> DlssDeviceExtensionsFor(VkInstance instance, VkPhysicalDevice physical_device, const char* who);

}  // namespace renderer::vulkan
