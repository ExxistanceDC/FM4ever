#include "vulkan/device.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

#include <rex/logging.h>
#include <xxhash.h>

#include "exec/path_text.h"
#include "vulkan/create_device.h"
#include "vulkan/formats.h"
#include "vulkan/wrap_patch.h"

// The buffer-to-image copy shader (shaders\vk_buffer_to_image.hlsl), per texel size and 2D / 3D.
#include "vk_buffer_to_image_1_cs_spv.h"
#include "vk_buffer_to_image_1_3d_cs_spv.h"
#include "vk_buffer_to_image_2_cs_spv.h"
#include "vk_buffer_to_image_2_3d_cs_spv.h"
#include "vk_buffer_to_image_4_cs_spv.h"
#include "vk_buffer_to_image_4_3d_cs_spv.h"
#include "vk_buffer_to_image_8_cs_spv.h"
#include "vk_buffer_to_image_8_3d_cs_spv.h"
#include "vk_buffer_to_image_16_cs_spv.h"
#include "vk_buffer_to_image_16_3d_cs_spv.h"

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

namespace renderer::vulkan {

namespace {

// The layer's objects are this backend's (device.h): counted here.
const gfx::ObjectCounting kCounting = {
    [](void* object) { static_cast<Object*>(object)->refs.fetch_add(1, std::memory_order_relaxed); },
    [](void* object) {
      Object* o = static_cast<Object*>(object);
      if (o->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete o;
    }};

template <typename T>
gfx::Ref<T> Adopt(Object* object) {
  return gfx::Ref<T>::Adopt(reinterpret_cast<T*>(object));
}

uint64_t AlignUp(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

// FM4_VULKAN_STENCIL_EXPORT=0 (a test aid; the game's fm4_vulkan_stencil_export): the 9-pass EDRAM
// depth load even where VK_EXT_shader_stencil_export is.
bool StencilExportAllowed() {
  const char* e = FM4_TEST_ENV("FM4_VULKAN_STENCIL_EXPORT");
  return !(e && e[0] == '0');
}

const char* ResultName(VkResult r) {
  switch (r) {
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    default: return "error";
  }
}

// The aspect, mip and layer ranges every view and barrier of an image covers.
VkImageSubresourceRange WholeImage(const Resource* r) {
  return {r->aspects, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Objects

Resource::~Resource() {
  VkDevice d = device->device();
  for (auto& [key, view] : image_views) vkDestroyImageView(d, view, nullptr);
  device->DestroyBufferViews(buffer_views);
  if (address) device->ReleaseAddress(this);
  if (buffer) vmaDestroyBuffer(device->allocator(), buffer, allocation);
  if (image) vmaDestroyImage(device->allocator(), image, allocation);
}

Pipeline::~Pipeline() {
  VkDevice d = device->device();
  if (pipeline) vkDestroyPipeline(d, pipeline, nullptr);
  if (layout) vkDestroyPipelineLayout(d, layout, nullptr);
  if (set_layout) vkDestroyDescriptorSetLayout(d, set_layout, nullptr);
}

QueryHeap::~QueryHeap() {
  if (pool) vkDestroyQueryPool(device->device(), pool, nullptr);
}

CommandPool::~CommandPool() {
  VkDevice d = device->device();
  device->DestroyBufferViews(buffer_views);
  for (VkDescriptorPool p : descriptor_pools) vkDestroyDescriptorPool(d, p, nullptr);
  if (pool) vkDestroyCommandPool(d, pool, nullptr);
}

Fence::~Fence() { vkDestroySemaphore(device_->device(), semaphore_, nullptr); }

namespace {
// How long a value read from the driver is answered from (FM4_DEBUG_FENCE_QUERY_US,
// a test aid: 0 asks the driver every time). The command thread asked every draw
// while a write-back's copy was pending: on RADV each ask is an ioctl
// (drmSyncobjQuery2), most of the thread's kernel time on the Steam Deck.
int64_t FenceQueryIntervalNs() {
  static const int64_t ns = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_FENCE_QUERY_US");
    return int64_t(v ? std::strtol(v, nullptr, 10) : 200) * 1000;
  }();
  return ns;
}
int64_t SteadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}  // namespace

void Fence::Know(uint64_t value) const {
  // Never backwards (another thread may have stored a newer value meanwhile).
  uint64_t known = known_.load(std::memory_order_relaxed);
  while (known < value &&
         !known_.compare_exchange_weak(known, value, std::memory_order_release, std::memory_order_relaxed)) {
  }
}

uint64_t Fence::completed() const {
  uint64_t value = 0;
  if (const VkResult r = vkGetSemaphoreCounterValue(device_->device(), semaphore_, &value); r != VK_SUCCESS) {
    // (Only a lost device fails this query: reported as Wait reports it.)
    device_->SetLost("reading a fence", r);
    return 0;
  }
  Know(value);
  known_at_ns_.store(SteadyNs(), std::memory_order_relaxed);
  return value;
}

uint64_t Fence::completed_recent() const {
  const int64_t interval = FenceQueryIntervalNs();
  if (interval > 0 &&
      SteadyNs() - known_at_ns_.load(std::memory_order_relaxed) < interval) {
    return known_.load(std::memory_order_acquire);
  }
  return completed();
}

void Fence::Wait(uint64_t value) {
  VkSemaphoreWaitInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  info.semaphoreCount = 1;
  info.pSemaphores = &semaphore_;
  info.pValues = &value;
  // A lost device never signals: give up after a while rather than hang the caller.
  const VkResult r = vkWaitSemaphores(device_->device(), &info, 30ull * 1000 * 1000 * 1000);
  if (r != VK_SUCCESS) {
    device_->SetLost("waiting for a fence", r);
    return;
  }
  Know(value);  // reached: completed_recent() answers at least this from now on
}

// ---------------------------------------------------------------------------------------------
// The device

std::unique_ptr<gfx::Device> CreateDevice(bool validation) {
  auto device = std::make_unique<Device>();
  if (!device->Initialize(validation)) return nullptr;
  return device;
}

std::unique_ptr<gfx::Device> CreateSharedDevice(const SharedDevice& shared) {
  auto device = std::make_unique<Device>();
  if (!device->InitializeShared(shared)) return nullptr;
  return device;
}

PresentImage PresentImageOf(gfx::Device& device, gfx::Resource* texture, gfx::Format format,
                            uint32_t mapping) {
  PresentImage out;
  if (!texture || device.api() != gfx::Api::kVulkan) return out;
  // A view made through a descriptor record of its own (kept with the texture).
  Descriptor record;
  gfx::ViewDesc view;
  view.format = format;
  view.mapping = mapping;
  view.mip_levels = 1;
  device.CreateShaderResourceView(texture, &view, gfx::CpuDescriptor{reinterpret_cast<uintptr_t>(&record)});
  const Resource* r = Get(texture);
  out.image = r->image;
  out.view = reinterpret_cast<uint64_t>(record.view);
  out.layout = VK_IMAGE_LAYOUT_GENERAL;
  out.width = uint32_t(r->desc.width);
  out.height = r->desc.height;
  return out;
}

Device::~Device() {
  if (pipeline_stats_) std::fclose(pipeline_stats_);
  if (device_) vkDeviceWaitIdle(device_);
  driver_cache_.Close();  // what was added written, the caches destroyed
  submit_sink_.reset();
  submit_pool_.Reset();
  submit_fence_.reset();
  if (device_) {
    if (init_open_.pool) vkDestroyCommandPool(device_, init_open_.pool, nullptr);
    for (auto* v : {&init_spare_, &init_submitted_}) {
      for (InitBatch& b : *v) vkDestroyCommandPool(device_, b.pool, nullptr);
    }
    if (init_semaphore_) vkDestroySemaphore(device_, init_semaphore_, nullptr);
    for (auto& row : copy_pipelines_) {
      for (VkPipeline p : row) {
        if (p) vkDestroyPipeline(device_, p, nullptr);
      }
    }
    if (copy_layout_) vkDestroyPipelineLayout(device_, copy_layout_, nullptr);
    if (copy_set_layout_) vkDestroyDescriptorSetLayout(device_, copy_set_layout_, nullptr);
    for (auto& [key, sampler] : samplers_) vkDestroySampler(device_, sampler, nullptr);
    if (default_sampler_) vkDestroySampler(device_, default_sampler_, nullptr);
    if (allocator_) vmaDestroyAllocator(allocator_);
    if (!shared_) vkDestroyDevice(device_, nullptr);
  }
  if (shared_) return;  // the host's device and instance
  if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
  if (instance_) vkDestroyInstance(instance_, nullptr);
}

VkBool32 VKAPI_PTR Device::OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                     VkDebugUtilsMessageTypeFlagsEXT,
                                     const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
  auto* self = static_cast<Device*>(user);
  const bool error = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  std::lock_guard lock(self->messages_mutex_);
  // A validation run can repeat one message every draw: the first 200 are kept.
  if (++self->message_count_ <= 200) {
    self->messages_ += error ? "error " : "warning ";
    self->messages_ += data->pMessageIdName ? data->pMessageIdName : "";
    self->messages_ += ": ";
    self->messages_ += data->pMessage ? data->pMessage : "";
    self->messages_ += '\n';
  }
  return VK_FALSE;
}

static void AddDlssInstanceExtensions(std::vector<const char*>* extensions, std::vector<std::string>* storage);

bool Device::CreateInstance(bool validation) {
  uint32_t version = 0;
  if (vkEnumerateInstanceVersion(&version) != VK_SUCCESS || version < VK_API_VERSION_1_3) {
    REXLOG_WARN("[vulkan] the loader offers Vulkan {}.{}; 1.3 is needed", VK_API_VERSION_MAJOR(version),
                VK_API_VERSION_MINOR(version));
    return false;
  }
  std::vector<const char*> layers, extensions;
  if (validation) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> available(count);
    vkEnumerateInstanceLayerProperties(&count, available.data());
    for (const VkLayerProperties& l : available) {
      if (!std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation")) layers.push_back("VK_LAYER_KHRONOS_validation");
    }
    if (layers.empty()) {
      REXLOG_WARN("[vulkan] the validation layer was asked for but not found (VK_LAYER_PATH)");
    } else {
      extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
  }
  std::vector<std::string> dlss_extensions;
  AddDlssInstanceExtensions(&extensions, &dlss_extensions);
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "FM4ever";
  app.pEngineName = "FM4ever native renderer";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &app;
  info.enabledLayerCount = uint32_t(layers.size());
  info.ppEnabledLayerNames = layers.data();
  info.enabledExtensionCount = uint32_t(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  VkDebugUtilsMessengerCreateInfoEXT messenger = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
  messenger.messageSeverity =
      VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
  messenger.pfnUserCallback = OnMessage;
  messenger.pUserData = this;
  if (!layers.empty()) info.pNext = &messenger;
  if (vkCreateInstance(&info, nullptr, &instance_) != VK_SUCCESS) return false;
  if (!LoadInstance(instance_)) return false;
  if (!layers.empty() && vkCreateDebugUtilsMessengerEXT) {
    vkCreateDebugUtilsMessengerEXT(instance_, &messenger, nullptr, &messenger_);
    REXLOG_INFO("[vulkan] the Khronos validation layer is on");
  }
  return true;
}

// NGX's instance extensions for DLSS that the loader offers and are not in `extensions`
// yet: their names kept in `storage`, pointed at from `extensions`.
static void AddDlssInstanceExtensions(std::vector<const char*>* extensions, std::vector<std::string>* storage) {
  *storage = DlssInstanceExtensionsFor("the offline device");
  if (storage->empty()) return;
  uint32_t count = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
  for (const std::string& name : *storage) {
    const bool offered = std::any_of(available.begin(), available.end(), [&](const VkExtensionProperties& e) {
      return name == e.extensionName;
    });
    const bool there = std::any_of(extensions->begin(), extensions->end(), [&](const char* e) { return name == e; });
    if (offered && !there) extensions->push_back(name.c_str());
  }
}

bool Device::PickPhysicalDevice() {
  uint32_t count = 0;
  vkEnumeratePhysicalDevices(instance_, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(instance_, &count, devices.data());
  int best_score = -1;
  for (VkPhysicalDevice d : devices) {
    VkPhysicalDeviceProperties2 p = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    vkGetPhysicalDeviceProperties2(d, &p);
    if (p.properties.apiVersion < VK_API_VERSION_1_3) continue;
    const int score = p.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2
                      : p.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
    if (score > best_score) {
      best_score = score;
      physical_ = d;
    }
  }
  return physical_ != VK_NULL_HANDLE;
}

bool Device::CreateLogicalDevice() {
  // Extensions: the ones the backend uses when the device has them.
  uint32_t count = 0;
  vkEnumerateDeviceExtensionProperties(physical_, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  vkEnumerateDeviceExtensionProperties(physical_, nullptr, &count, available.data());
  auto has = [&](const char* name) {
    for (const VkExtensionProperties& e : available) {
      if (!std::strcmp(e.extensionName, name)) return true;
    }
    return false;
  };
  std::vector<const char*> extensions;
  const bool robustness2 = has(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
  const bool border = has(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
  const bool conditional = has(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
  const bool stencil_export = has(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);
  if (robustness2) extensions.push_back(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
  if (border) extensions.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
  if (conditional) extensions.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
  if (stencil_export) extensions.push_back(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);
  const bool bias_control = has(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME);
  if (bias_control) extensions.push_back(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME);
  // Guest 2x MSAA at the Xenos sample positions (Edram::SetSamplePositions).
  bool sample_locations = false;
  if (has(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME)) {
    VkPhysicalDeviceSampleLocationsPropertiesEXT locations = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 properties = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &locations;
    vkGetPhysicalDeviceProperties2(physical_, &properties);
    sample_locations = (locations.sampleLocationSampleCounts & VK_SAMPLE_COUNT_2_BIT) &&
                       locations.maxSampleLocationGridSize.width >= 1 &&
                       locations.maxSampleLocationGridSize.height >= 1;
    if (sample_locations) extensions.push_back(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME);
  }
  // FM4_VULKAN_PIPELINE_STATS (test aid): the drivers' statistics of each pipeline.
  const bool executable_properties = FM4_TEST_ENV("FM4_VULKAN_PIPELINE_STATS") &&
                                     has(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
  if (executable_properties) extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
  // The barycentric wrap's per-vertex inputs (wrap_patch.h; the default, FM4_VULKAN_WRAP_PS=0 turns it off).
  const bool barycentric = WrapModeFromEnvironment() == WrapMode::kBarycentric &&
                           has(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
  if (barycentric) extensions.push_back(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
  // NGX's for DLSS, those the device has.
  const std::vector<std::string> dlss_extensions = DlssDeviceExtensionsFor(instance_, physical_, "the offline device");
  for (const std::string& name : dlss_extensions) {
    const bool there = std::any_of(extensions.begin(), extensions.end(), [&](const char* e) { return name == e; });
    if (has(name.c_str()) && !there) extensions.push_back(name.c_str());
  }

  // Features: what is there of what the converted shaders and the executor use.
  VkPhysicalDeviceRobustness2FeaturesEXT robust = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
  VkPhysicalDeviceCustomBorderColorFeaturesEXT border_features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
  VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional_features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
  VkPhysicalDeviceDepthBiasControlFeaturesEXT bias_features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT};
  VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
  VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  features.pNext = &f11;
  f11.pNext = &f12;
  f12.pNext = &f13;
  void** tail = &f13.pNext;
  if (robustness2) *tail = &robust, tail = &robust.pNext;
  if (border) *tail = &border_features, tail = &border_features.pNext;
  if (conditional) *tail = &conditional_features, tail = &conditional_features.pNext;
  if (bias_control) *tail = &bias_features, tail = &bias_features.pNext;
  VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable_features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
  if (executable_properties) *tail = &executable_features, tail = &executable_features.pNext;
  VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric_features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR};
  if (barycentric) *tail = &barycentric_features, tail = &barycentric_features.pNext;
  vkGetPhysicalDeviceFeatures2(physical_, &features);
  if (!f13.dynamicRendering || !f13.synchronization2 || !f12.timelineSemaphore) {
    REXLOG_WARN("[vulkan] the device lacks dynamic rendering, synchronization2 or timeline semaphores");
    return false;
  }
  // Null descriptors stand for D3D12's null views (and unbound table entries).
  if (!robustness2 || !robust.nullDescriptor) {
    REXLOG_WARN("[vulkan] the device lacks VK_EXT_robustness2's null descriptors");
    return false;
  }
  // Vulkan 1.0's features: those the converted shaders and the executor use, where the device has
  // them.
  VkPhysicalDeviceFeatures& f = features.features;
  const VkPhysicalDeviceFeatures have = f;
  f = {};
  f.robustBufferAccess = have.robustBufferAccess;  // D3D: out-of-range buffer reads return 0
  f.geometryShader = have.geometryShader;
  f.depthClamp = have.depthClamp;
  f.depthBiasClamp = have.depthBiasClamp;
  f.fillModeNonSolid = have.fillModeNonSolid;
  f.independentBlend = have.independentBlend;
  f.dualSrcBlend = have.dualSrcBlend;
  f.logicOp = have.logicOp;
  f.samplerAnisotropy = have.samplerAnisotropy;
  f.textureCompressionBC = have.textureCompressionBC;
  f.occlusionQueryPrecise = have.occlusionQueryPrecise;
  f.sampleRateShading = have.sampleRateShading;
  f.imageCubeArray = have.imageCubeArray;
  f.shaderImageGatherExtended = have.shaderImageGatherExtended;
  f.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats;
  f.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
  f.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
  f.shaderStorageImageMultisample = have.shaderStorageImageMultisample;
  f.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;
  f.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics;
  f.shaderClipDistance = have.shaderClipDistance;
  f.shaderCullDistance = have.shaderCullDistance;
  f.shaderInt16 = have.shaderInt16;
  f.shaderSampledImageArrayDynamicIndexing = have.shaderSampledImageArrayDynamicIndexing;
  f.shaderStorageBufferArrayDynamicIndexing = have.shaderStorageBufferArrayDynamicIndexing;
  f.shaderUniformBufferArrayDynamicIndexing = have.shaderUniformBufferArrayDynamicIndexing;
  f.shaderStorageImageArrayDynamicIndexing = have.shaderStorageImageArrayDynamicIndexing;
  f.multiViewport = have.multiViewport;
  // Vulkan 1.1-1.3 features as queried: the device's own, every one it has enabled (they cost
  // nothing that is not used, and the converter's output needs several: shader draw parameters,
  // the Vulkan memory model, buffer device addresses, demote to helper invocation).
  if (robustness2) {
    robust.robustImageAccess2 = VK_FALSE;  // no need; costs on some drivers
  }
  conditional_features.inheritedConditionalRendering = VK_FALSE;
  f11.protectedMemory = VK_FALSE;

  // The first queue family with graphics and compute.
  uint32_t families = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(physical_, &families, nullptr);
  std::vector<VkQueueFamilyProperties> props(families);
  vkGetPhysicalDeviceQueueFamilyProperties(physical_, &families, props.data());
  bool found = false;
  for (uint32_t i = 0; i < families && !found; ++i) {
    if ((props[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
        (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
      queue_family_ = i;
      found = true;
    }
  }
  if (!found) return false;
  // And a queue of the first transfer-only family, for gfx::BufferReader (where there is one;
  // FM4_VULKAN_TRANSFER_QUEUE=0, a test aid: none).
  const char* transfer_env = FM4_TEST_ENV("FM4_VULKAN_TRANSFER_QUEUE");
  for (uint32_t i = 0; i < families && !(transfer_env && transfer_env[0] == '0'); ++i) {
    if ((props[i].queueFlags & VK_QUEUE_TRANSFER_BIT) &&
        !(props[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) {
      transfer_family_ = i;
      break;
    }
  }
  const float priority = 1.0f;
  VkDeviceQueueCreateInfo queues[2] = {{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},
                                       {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
  queues[0].queueFamilyIndex = queue_family_;
  queues[0].queueCount = 1;
  queues[0].pQueuePriorities = &priority;
  queues[1].queueFamilyIndex = transfer_family_;
  queues[1].queueCount = 1;
  queues[1].pQueuePriorities = &priority;
  VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.pNext = &features;
  info.queueCreateInfoCount = transfer_family_ != UINT32_MAX ? 2 : 1;
  info.pQueueCreateInfos = queues;
  info.enabledExtensionCount = uint32_t(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  if (vkCreateDevice(physical_, &info, nullptr, &device_) != VK_SUCCESS) return false;
  if (!LoadDevice(device_)) return false;
  extensions_.assign(extensions.begin(), extensions.end());
  vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
  if (transfer_family_ != UINT32_MAX) vkGetDeviceQueue(device_, transfer_family_, 0, &transfer_queue_);
  host_query_reset_ = f12.hostQueryReset;
  conditional_rendering_ = conditional && conditional_features.conditionalRendering &&
                           vkCmdBeginConditionalRenderingEXT;
  features_.stencil_reference_output = stencil_export && StencilExportAllowed();
  features_.programmable_sample_positions = sample_locations && vkCmdSetSampleLocationsEXT;
  features_.packed_422_textures = false;  // _422 formats sample through a Y'CbCr conversion only
  depth_bias_unorm_ = bias_control && bias_features.depthBiasControl &&
                      bias_features.leastRepresentableValueForceUnormRepresentation;
  depth_bias_exact_ = depth_bias_unorm_ && bias_features.depthBiasExact;
  OpenPipelineStats(executable_properties && executable_features.pipelineExecutableInfo);
  fragment_barycentric_ = barycentric && barycentric_features.fragmentShaderBarycentric;
  return true;
}

bool Device::InitializeShared(const SharedDevice& shared) {
  if (!LoadLoader() || !shared.instance || !shared.device || !shared.queue || !shared.queue_mutex) {
    return false;
  }
  shared_ = true;
  instance_ = static_cast<VkInstance>(shared.instance);
  physical_ = static_cast<VkPhysicalDevice>(shared.physical_device);
  if (!LoadInstance(instance_)) return false;
  if (!shared.all_features) {
    REXLOG_WARN("[vulkan] the shared device was not made with every feature it supports");
    return false;
  }
  ReadProperties();
  auto has = [&](const char* name) {
    return std::find(shared.extensions.begin(), shared.extensions.end(), name) != shared.extensions.end();
  };
  // What the host enabled must cover what this backend requires (CreateLogicalDevice's checks).
  VkPhysicalDeviceRobustness2FeaturesEXT robust = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
  VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional_features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
  VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  features.pNext = &f12;
  f12.pNext = &f13;
  f13.pNext = &robust;
  robust.pNext = &conditional_features;
  vkGetPhysicalDeviceFeatures2(physical_, &features);
  if (!f13.dynamicRendering || !f13.synchronization2 || !f12.timelineSemaphore ||
      !has(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) || !robust.nullDescriptor) {
    REXLOG_WARN("[vulkan] the shared device lacks dynamic rendering, synchronization2, timeline "
                "semaphores or VK_EXT_robustness2's null descriptors");
    return false;
  }
  device_ = static_cast<VkDevice>(shared.device);
  if (!LoadDevice(device_)) return false;
  extensions_ = shared.extensions;
  queue_ = static_cast<VkQueue>(shared.queue);
  queue_family_ = shared.queue_family;
  queue_mutex_ = shared.queue_mutex;
  const char* transfer_env = FM4_TEST_ENV("FM4_VULKAN_TRANSFER_QUEUE");
  if (shared.transfer_queue && shared.transfer_mutex && shared.transfer_family != queue_family_ &&
      !(transfer_env && transfer_env[0] == '0')) {
    transfer_family_ = shared.transfer_family;
    transfer_queue_ = static_cast<VkQueue>(shared.transfer_queue);
    transfer_mutex_ = shared.transfer_mutex;
  }
  host_query_reset_ = f12.hostQueryReset;
  conditional_rendering_ = has(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME) &&
                           conditional_features.conditionalRendering && vkCmdBeginConditionalRenderingEXT;
  bool sample_locations = false;
  if (has(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME)) {
    VkPhysicalDeviceSampleLocationsPropertiesEXT locations = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 properties = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &locations;
    vkGetPhysicalDeviceProperties2(physical_, &properties);
    sample_locations = (locations.sampleLocationSampleCounts & VK_SAMPLE_COUNT_2_BIT) &&
                       locations.maxSampleLocationGridSize.width >= 1 &&
                       locations.maxSampleLocationGridSize.height >= 1;
  }
  features_.stencil_reference_output = has(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME) &&
                                       shared.stencil_export && StencilExportAllowed();
  features_.programmable_sample_positions = sample_locations && vkCmdSetSampleLocationsEXT;
  features_.packed_422_textures = false;  // _422 formats sample through a Y'CbCr conversion only
  ReadDepthBiasControl(has(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME));
  // The host enables VK_KHR_pipeline_executable_properties with its feature only while
  // FM4_VULKAN_PIPELINE_STATS is set (SDK patch 0124).
  OpenPipelineStats(has(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME));
  // And VK_KHR_fragment_shader_barycentric with its feature where the device has it, unless
  // FM4_VULKAN_WRAP_PS asks for another form (SDK patches 0125, 0126).
  fragment_barycentric_ = WrapModeFromEnvironment() == WrapMode::kBarycentric &&
                         has(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
  return FinishInitialize(" (the host's device, shared)");
}

bool Device::Initialize(bool validation) {
  if (!LoadLoader()) return false;
  if (!CreateInstance(validation) || !PickPhysicalDevice()) return false;
  ReadProperties();
  if (!CreateLogicalDevice()) return false;
  return FinishInitialize("");
}

void Device::ReadProperties() {
  VkPhysicalDeviceFloatControlsProperties float_controls = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES};
  VkPhysicalDeviceProperties2 properties = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  properties.pNext = &float_controls;
  vkGetPhysicalDeviceProperties2(physical_, &properties);
  limits_ = properties.properties.limits;
  vendor_id_ = properties.properties.vendorID;
  adapter_name_ = properties.properties.deviceName;
  timestamp_frequency_ =
      limits_.timestampPeriod > 0.0f ? uint64_t(1e9 / double(limits_.timestampPeriod) + 0.5) : 0;
  converter_options_.round_rte_f16 = float_controls.shaderRoundingModeRTEFloat16;
  converter_options_.round_rte_f32 = float_controls.shaderRoundingModeRTEFloat32;
  converter_options_.round_rtz_f16 = float_controls.shaderRoundingModeRTZFloat16;
  converter_options_.round_rtz_f32 = float_controls.shaderRoundingModeRTZFloat32;
  converter_options_.denorm_preserve_f16 = float_controls.shaderDenormPreserveFloat16;
  converter_options_.denorm_preserve_f32 = float_controls.shaderDenormPreserveFloat32;
  converter_options_.denorm_flush_f16 = float_controls.shaderDenormFlushToZeroFloat16;
  converter_options_.denorm_flush_f32 = float_controls.shaderDenormFlushToZeroFloat32;
  converter_options_.zero_inf_nan_f16 = float_controls.shaderSignedZeroInfNanPreserveFloat16;
  converter_options_.zero_inf_nan_f32 = float_controls.shaderSignedZeroInfNanPreserveFloat32;
  api_version_ = properties.properties.apiVersion;
  // 24-bit unorm depth: in its own format where the device draws and samples it (NVIDIA, Intel),
  // else in D32_SFLOAT_S8_UINT (AMD: RADV and AMD's drivers lack D24 depth attachments).
  VkFormatProperties d24 = {};
  vkGetPhysicalDeviceFormatProperties(physical_, VK_FORMAT_D24_UNORM_S8_UINT, &d24);
  const VkFormatFeatureFlags need =
      VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  const char* force = FM4_TEST_ENV("FM4_VULKAN_D24_AS_D32");
  depth24_as_float_ = (d24.optimalTilingFeatures & need) != need || (force && force[0] == '1');
  SetDepth24AsFloat(depth24_as_float_);
}

void Device::ReadDepthBiasControl(bool extension_enabled) {
  depth_bias_unorm_ = depth_bias_exact_ = false;
  if (!extension_enabled) return;
  VkPhysicalDeviceDepthBiasControlFeaturesEXT bias = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT};
  VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  features.pNext = &bias;
  vkGetPhysicalDeviceFeatures2(physical_, &features);  // the host enabled all it has
  depth_bias_unorm_ = bias.depthBiasControl && bias.leastRepresentableValueForceUnormRepresentation;
  depth_bias_exact_ = depth_bias_unorm_ && bias.depthBiasExact;
}

bool Device::FinishInitialize(const char* how) {
  VmaVulkanFunctions functions = {};
  functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
  functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
  VmaAllocatorCreateInfo allocator = {};
  allocator.physicalDevice = physical_;
  allocator.device = device_;
  allocator.instance = instance_;
  allocator.vulkanApiVersion = VK_API_VERSION_1_3;
  allocator.pVulkanFunctions = &functions;
  if (vmaCreateAllocator(&allocator, &allocator_) != VK_SUCCESS) return false;
  // FSR 3.1 for the upscaler's front end (exec\upscale.h), where it is built in.
  RegisterFsr();
  RegisterDlss();

  VkSemaphoreTypeCreateInfo timeline = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo semaphore = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  semaphore.pNext = &timeline;
  if (vkCreateSemaphore(device_, &semaphore, nullptr, &init_semaphore_) != VK_SUCCESS) return false;
  VkSamplerCreateInfo sampler = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  if (vkCreateSampler(device_, &sampler, nullptr, &default_sampler_) != VK_SUCCESS) return false;
  gfx::SetObjectCounting(&kCounting);
  REXLOG_INFO("[vulkan] {} (Vulkan {}.{}.{}), the native renderer's Vulkan backend{}{}", adapter_name_,
              VK_API_VERSION_MAJOR(api_version_), VK_API_VERSION_MINOR(api_version_),
              VK_API_VERSION_PATCH(api_version_), how,
              transfer_queue_ ? ", buffer reads on a transfer queue" : "");
  REXLOG_INFO("[vulkan] 24-bit depth in {}; EDRAM depth loads {}; 2x MSAA sample positions {}",
              depth24_as_float_
                  ? (depth_bias_unorm_ ? "D32_SFLOAT_S8_UINT (no D24 here; depth bias in 24-bit units)"
                                       : "D32_SFLOAT_S8_UINT (no D24 here; depth bias in float units)")
                  : "D24_UNORM_S8_UINT",
              features_.stencil_reference_output ? "in one pass (stencil export)" : "in 9 passes",
              features_.programmable_sample_positions ? "Xenos" : "standard");
  // Which path the car body's cylindrical wrap takes (wrap_patch.h).
  const WrapMode wrap = WrapModeFromEnvironment();
  REXLOG_INFO("[vulkan] the cylindrical wrap in {}",
              wrap == WrapMode::kDerivative
                  ? "the vertex and pixel shaders, derivative form" FM4_TEST_NOTE(" (FM4_VULKAN_WRAP_PS=2)")
              : wrap == WrapMode::kGeometryShader
                  ? "a geometry shader" FM4_TEST_NOTE(" (FM4_VULKAN_WRAP_PS=0)")
              : fragment_barycentric_
                  ? "the vertex and pixel shaders (VK_KHR_fragment_shader_barycentric)"
                  : "a geometry shader (the device has no VK_KHR_fragment_shader_barycentric)");
  return true;
}

void Device::SetLost(const char* where, VkResult result) {
  if (lost_.exchange(true)) return;
  char text[160];
  std::snprintf(text, sizeof(text), "Vulkan device lost: %s while %s (%d)", ResultName(result), where,
                int(result));
  {
    std::lock_guard lock(lost_mutex_);
    lost_report_ = text;
  }
  REXLOG_ERROR("[vulkan] {}", text);
}

std::string Device::RemovalReport() const {
  if (!lost_.load()) return std::string();
  std::lock_guard lock(lost_mutex_);
  return lost_report_;
}

std::string Device::TakeDebugMessages() {
  std::lock_guard lock(messages_mutex_);
  std::string out = std::move(messages_);
  messages_.clear();
  if (message_count_ > 200) out += std::to_string(message_count_ - 200) + " more messages not kept\n";
  message_count_ = 0;
  return out;
}

bool Device::VideoMemory(uint64_t* usage, uint64_t* budget) {
  if (!allocator_) return false;
  VkPhysicalDeviceMemoryProperties memory = {};
  vkGetPhysicalDeviceMemoryProperties(physical_, &memory);
  VmaBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
  vmaGetHeapBudgets(allocator_, budgets);
  // The device-local heaps (on an APU such as the Steam Deck's: the carved-out one; system memory
  // the GPU reads is another heap).
  *usage = *budget = 0;
  for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
    if (!(memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
    *usage += budgets[i].usage;
    *budget += budgets[i].budget;
  }
  return true;
}

std::string Device::TakeStatsLine() {
  const uint64_t count = converted_.exchange(0, std::memory_order_relaxed);
  const uint64_t ns = convert_ns_.exchange(0, std::memory_order_relaxed);
  const uint64_t max_ns = convert_max_ns_.exchange(0, std::memory_order_relaxed);
  converted_total_ += count;
  convert_total_ns_ += ns;
  const uint64_t loaded = cache_loaded_.exchange(0, std::memory_order_relaxed);
  cache_loaded_total_ += loaded;
  char line[768];
  int length = std::snprintf(line, sizeof(line),
                             "vulkan: %llu shaders converted from DXBC since the last report (%.1f ms, longest %.1f ms); "
                             "%llu in all (%.0f ms)",
                             (unsigned long long)count, ns / 1e6, max_ns / 1e6, (unsigned long long)converted_total_,
                             convert_total_ns_ / 1e6);
  if (length > 0 && size_t(length) < sizeof(line)) {
    length += std::snprintf(line + length, sizeof(line) - size_t(length), "; texel buffer views: %llu live, %llu made",
                            (unsigned long long)buffer_views_live_.load(std::memory_order_relaxed),
                            (unsigned long long)buffer_views_made_.load(std::memory_order_relaxed));
  }
  if (RtLayoutsOn() && length > 0 && size_t(length) < sizeof(line)) {
    length += std::snprintf(line + length, sizeof(line) - size_t(length),
                            "; MSAA colour layouts changed %llu times at barriers, %llu at a use, %llu into GENERAL",
                            (unsigned long long)layout_at_barrier_.load(std::memory_order_relaxed),
                            (unsigned long long)layout_at_use_.load(std::memory_order_relaxed),
                            (unsigned long long)layout_to_general_.load(std::memory_order_relaxed));
  }
  if (SpirvCache* cache = spirv_cache_.load(std::memory_order_acquire); cache && length > 0 &&
                                                                       size_t(length) < sizeof(line)) {
    const SpirvCache::Stats s = cache->stats();
    length += std::snprintf(line + length, sizeof(line) - size_t(length),
                            "; %llu taken from the SPIR-V cache since (%llu in all; it holds %llu, %.1f MB)",
                            (unsigned long long)loaded, (unsigned long long)cache_loaded_total_,
                            (unsigned long long)s.records, s.bytes / 1048576.0);
    if (s.bad && length > 0 && size_t(length) < sizeof(line)) {
      length += std::snprintf(line + length, sizeof(line) - size_t(length), ", %llu read back bad",
                              (unsigned long long)s.bad);
    }
    if (cache_verify_ && length > 0 && size_t(length) < sizeof(line)) {
      std::snprintf(line + length, sizeof(line) - size_t(length), "; verified, %llu differ",
                    (unsigned long long)cache_mismatches_.load(std::memory_order_relaxed));
    }
  }
  return line;
}

std::string Device::OpenShaderCache(const std::filesystem::path& directory) {
  if (spirv_cache_.load(std::memory_order_acquire)) return {};  // one per device
  // The driver's pipelines beside it: before any pipeline is made.
  std::string driver_line;
  if (const char* off = FM4_TEST_ENV("FM4_VULKAN_PIPELINE_CACHE"); off && std::strcmp(off, "0") == 0) {
    driver_line = "driver pipeline caches off" FM4_TEST_NOTE(" (FM4_VULKAN_PIPELINE_CACHE=0)");
  } else {
    driver_line = driver_cache_.Open(device_, physical_, directory);
  }
  if (!driver_line.empty()) REXLOG_INFO("[pipelines] {}", driver_line);
  if (const char* off = FM4_TEST_ENV("FM4_VULKAN_SPIRV_CACHE"); off && std::strcmp(off, "0") == 0) {
    return "SPIR-V cache off" FM4_TEST_NOTE(" (FM4_VULKAN_SPIRV_CACHE=0)");
  }
  auto cache = std::make_unique<SpirvCache>();
  const auto start = std::chrono::steady_clock::now();
  const uint64_t stamp = ConverterStamp(converter_options_);
  if (!cache->Open(directory, stamp)) return "SPIR-V cache: " + cache->open_report() + "; shaders are converted at every start";
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  const char* verify = FM4_TEST_ENV("FM4_VULKAN_SPIRV_CACHE_VERIFY");
  cache_verify_ = verify && std::strcmp(verify, "1") == 0;
  std::string line = "SPIR-V cache " + PathText(directory / SpirvCache::kFile) + ": " + cache->open_report();
  char timing[64];
  std::snprintf(timing, sizeof(timing), " (read in %.1f ms)", ms);
  line += timing;
  if (cache_verify_) {
    line += "; every module taken is converted again and compared" FM4_TEST_NOTE(" (FM4_VULKAN_SPIRV_CACHE_VERIFY)");
  }
  spirv_cache_owner_ = std::move(cache);
  spirv_cache_.store(spirv_cache_owner_.get(), std::memory_order_release);
  return line;
}

bool Device::WaitIdle() {
  std::lock_guard lock(*queue_mutex_);
  const VkResult r = vkQueueWaitIdle(queue_);
  if (r != VK_SUCCESS) SetLost("waiting for the queue", r);
  return !lost_.load();
}

// ---------------------------------------------------------------------------------------------
// Buffers

namespace {
// FM4_VULKAN_UPLOAD_VIDEO=0 (testing): upload memory in the host's memory, as before.
bool UploadInVideoMemory() {
  static const bool on = [] {
    const char* e = FM4_TEST_ENV("FM4_VULKAN_UPLOAD_VIDEO");
    return !(e && e[0] == '0');
  }();
  return on;
}
}  // namespace

gfx::Ref<gfx::Resource> Device::CreateBuffer(const gfx::BufferDesc& d) {
  auto* r = new Resource(this);
  r->size = std::max<uint64_t>(d.size, 4);
  r->heap = d.heap;
  VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = r->size;
  info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (d.heap != gfx::HeapType::kReadback) {
    info.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                  VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                  VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                  VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (conditional_rendering_) info.usage |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
  }  // With a transfer queue every buffer is shared with its family (BufferReader copies from any).
  const uint32_t families[2] = {queue_family_, transfer_family_};
  if (transfer_family_ != UINT32_MAX) {
    info.sharingMode = VK_SHARING_MODE_CONCURRENT;
    info.queueFamilyIndexCount = 2;
    info.pQueueFamilyIndices = families;
  }
  VmaAllocationCreateInfo alloc = {};
  alloc.usage = VMA_MEMORY_USAGE_AUTO;
  if (d.heap == gfx::HeapType::kUpload) {
    // Upload memory in video memory the CPU can write where the device has it (resizable BAR;
    // else the host's): the draws read their constants from it, and from the host's memory the
    // scene's draws took 25 % longer on the RTX 5080. It is only written.
    alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.usage = UploadInVideoMemory() ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE : VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  } else if (d.heap == gfx::HeapType::kReadback) {
    alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  }
  VmaAllocationInfo allocated = {};
  if (vmaCreateBuffer(allocator_, &info, &alloc, &r->buffer, &r->allocation, &allocated) != VK_SUCCESS) {
    r->buffer = VK_NULL_HANDLE;
    delete r;
    return nullptr;
  }
  r->mapped = static_cast<uint8_t*>(allocated.pMappedData);
  {
    std::unique_lock lock(addresses_mutex_);
    r->address = next_address_;
    next_address_ += AlignUp(r->size, 1ull << 16);
    addresses_.emplace(r->address, r);
  }
  // A committed D3D12 buffer starts zero; the executor relies on it (the EDRAM buffer).
  if (d.heap == gfx::HeapType::kDefault) {
    std::lock_guard lock(init_mutex_);
    if (VkCommandBuffer cb = InitCommands()) vkCmdFillBuffer(cb, r->buffer, 0, VK_WHOLE_SIZE, 0);
  }
  return Adopt<gfx::Resource>(r);
}

void Device::ReleaseAddress(Resource* buffer) {
  std::unique_lock lock(addresses_mutex_);
  addresses_.erase(buffer->address);
}

Resource* Device::FindBuffer(gfx::GpuAddress address, uint64_t* offset) {
  std::shared_lock lock(addresses_mutex_);
  auto it = addresses_.upper_bound(address);
  if (it == addresses_.begin()) return nullptr;
  --it;
  Resource* r = it->second;
  if (address - it->first >= r->size) return nullptr;
  *offset = address - it->first;
  return r;
}

uint8_t* Device::Map(gfx::Resource* buffer, bool read) {
  Resource* r = Get(buffer);
  if (!r->mapped) return nullptr;
  if (read) vmaInvalidateAllocation(allocator_, r->allocation, 0, VK_WHOLE_SIZE);
  return r->mapped;
}

void Device::Unmap(gfx::Resource* buffer) {
  Resource* r = Get(buffer);
  if (r->heap == gfx::HeapType::kUpload) vmaFlushAllocation(allocator_, r->allocation, 0, VK_WHOLE_SIZE);
}

gfx::GpuAddress Device::GpuAddressOf(gfx::Resource* buffer) { return Get(buffer)->address; }

VkBufferView Device::BufferView(Resource* buffer, gfx::Format format, uint64_t offset, uint64_t range,
                                CommandPool* pool) {
  const uint64_t key = XXH3_64bits_withSeed(&offset, sizeof(offset), (uint64_t(format) << 40) ^ range);
  auto make = [&] {
    VkBufferViewCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    info.buffer = buffer->buffer;
    info.format = Info(format).format;
    info.offset = offset;
    info.range = range;
    VkBufferView view = VK_NULL_HANDLE;
    if (info.format == VK_FORMAT_UNDEFINED || vkCreateBufferView(device_, &info, nullptr, &view) != VK_SUCCESS) {
      REXLOG_WARN("[vulkan] no texel buffer view of format {} ({} bytes at {})", uint32_t(format), range, offset);
      return VkBufferView(VK_NULL_HANDLE);
    }
    buffer_views_live_.fetch_add(1, std::memory_order_relaxed);
    buffer_views_made_.fetch_add(1, std::memory_order_relaxed);
    return view;
  };
  {
    std::lock_guard lock(buffer->views_mutex);
    if (auto it = buffer->buffer_views.find(key); it != buffer->buffer_views.end()) return it->second;
    // Kept with the buffer while it has few: upload memory is written at a new place each time and a
    // scratch buffer at ever other offsets and sizes, so their views would pile up for as long as the
    // buffer lives.
    if (buffer->heap != gfx::HeapType::kUpload && buffer->buffer_views.size() < kBufferViewsKept) {
      const VkBufferView view = make();
      buffer->buffer_views.emplace(key, view);
      return view;
    }
  }
  // Otherwise kept with the command buffer only, and destroyed when its pool begins again (after the
  // GPU has finished it).
  const uint64_t pool_key = XXH3_64bits_withSeed(&buffer, sizeof(buffer), key);
  if (auto it = pool->buffer_views.find(pool_key); it != pool->buffer_views.end()) return it->second;
  const VkBufferView view = make();
  pool->buffer_views.emplace(pool_key, view);
  return view;
}

void Device::DestroyBufferViews(std::unordered_map<uint64_t, VkBufferView>& views) {
  uint64_t destroyed = 0;
  for (auto& [key, view] : views) {
    if (!view) continue;
    vkDestroyBufferView(device_, view, nullptr);
    ++destroyed;
  }
  views.clear();
  buffer_views_live_.fetch_sub(destroyed, std::memory_order_relaxed);
}

gfx::Ref<gfx::QueryHeap> Device::CreateQueryHeap(gfx::QueryType type, uint32_t count) {
  auto* q = new QueryHeap(this);
  q->type = type;
  VkQueryPoolCreateInfo info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  info.queryType = type == gfx::QueryType::kTimestamp ? VK_QUERY_TYPE_TIMESTAMP : VK_QUERY_TYPE_OCCLUSION;
  info.queryCount = std::max(count, 1u);
  if (vkCreateQueryPool(device_, &info, nullptr, &q->pool) != VK_SUCCESS) {
    delete q;
    return nullptr;
  }
  // Reset once here where the host may; else each query is reset at its first use.
  if (host_query_reset_) vkResetQueryPool(device_, q->pool, 0, info.queryCount);
  q->ready.assign(info.queryCount, host_query_reset_ ? 1 : 0);
  return Adopt<gfx::QueryHeap>(q);
}

// ---------------------------------------------------------------------------------------------
// Images

bool CopyShadersOn() {
  // FM4_VULKAN_COPY_SHADER=0 (testing): buffer-to-image copies as vkCmdCopyBufferToImage only.
  static const bool on = [] {
    const char* e = FM4_TEST_ENV("FM4_VULKAN_COPY_SHADER");
    return !(e && e[0] == '0');
  }();
  return on;
}

bool RtLayoutsOn() {
  static const bool on = [] {
    const char* e = FM4_TEST_ENV("FM4_DEBUG_VULKAN_RT_LAYOUTS");
    return !(e && e[0] == '0');
  }();
  return on;
}

VkImageLayout ColorLayoutFor(gfx::ResourceState state) {
  using S = gfx::ResourceState;
  const uint32_t s = uint32_t(state);
  if (s == uint32_t(S::kRenderTarget)) return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  if (s == uint32_t(S::kCopySource) || s == uint32_t(S::kResolveSource)) return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  if (s == uint32_t(S::kCopyDest) || s == uint32_t(S::kResolveDest)) return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  if (s && !(s & ~uint32_t(S::kAllShaderResource))) return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  // Unordered access, the common state and mixed read states.
  return VK_IMAGE_LAYOUT_GENERAL;
}

bool FormatListOn() {
  static const bool on = [] {
    const char* e = FM4_TEST_ENV("FM4_VULKAN_FORMAT_LIST");
    return e && e[0] == '1';
  }();
  return on;
}

// The view formats of a render target (FormatListOn), static so a create info may point at them.
const VkImageFormatListCreateInfo* RenderTargetFormatList(VkFormat format) {
  static const VkFormat kRgba8[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UINT};
  static const VkFormat kRgb10a2[] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_UINT_PACK32};
  static const VkImageFormatListCreateInfo kLists[] = {
      {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 2, kRgba8},
      {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 2, kRgb10a2},
  };
  switch (format) {
    case VK_FORMAT_R8G8B8A8_UNORM: return &kLists[0];
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return &kLists[1];
    default: return nullptr;
  }
}

VkImageCreateInfo Device::ImageInfo(const gfx::TextureDesc& d, VkFormat* format_out,
                                    VkImageAspectFlags* aspects_out, bool* copies_out) const {
  const FormatInfo& fi = Info(d.format);
  VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  VkFormat format = fi.format;
  VkImageAspectFlags aspects = VK_IMAGE_ASPECT_COLOR_BIT;
  const VkFormat depth = DepthImageFormat(d.format);
  if (fi.depth || ((d.usage & gfx::kTextureDepthStencil) && depth != VK_FORMAT_UNDEFINED)) {
    format = depth;
    aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
      aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
  } else if (fi.block_size == 1) {
    // Any view of the size class (D3D12's typeless resources, and the typed views of typed ones
    // the executor makes): every usage need only suit the formats its views take.
    info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
  } else if (fi.typeless) {
    info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  }
  info.imageType = d.dimension == gfx::TextureDimension::k3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {d.width, d.height, info.imageType == VK_IMAGE_TYPE_3D ? uint32_t(d.depth_or_array_size) : 1u};
  info.mipLevels = std::max<uint32_t>(d.mip_levels, 1);
  info.arrayLayers = info.imageType == VK_IMAGE_TYPE_3D ? 1u : std::max<uint32_t>(d.depth_or_array_size, 1);
  info.samples = VkSampleCountFlagBits(std::max<uint32_t>(d.samples, 1));
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  if (d.usage & gfx::kTextureRenderTarget) info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (d.usage & gfx::kTextureDepthStencil) info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  if (d.usage & gfx::kTextureShaderWrite) info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
  // A D3D12 2D texture array of 6 or more square slices takes cube views.
  if (info.imageType == VK_IMAGE_TYPE_2D && info.arrayLayers >= 6 && d.width == d.height && d.samples <= 1) {
    info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  }
  // A multisampled depth buffer drawn with programmed sample positions keeps its values for them.
  if (features_.programmable_sample_positions && d.samples > 1 && aspects != VK_IMAGE_ASPECT_COLOR_BIT) {
    info.flags |= VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT;
  }
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  // Images only copied to and sampled (the guest textures): shader-writable as well, so that
  // copies from buffers into them are the copy shader's (sink.cpp; NVIDIA's vkCmdCopyBufferToImage
  // runs at a ninth of the speed). It writes them through views of the size class in an unsigned
  // integer format (a compressed image: of its blocks).
  bool copies = false;
  const uint32_t texel = fi.block_bytes;
  if (CopyShadersOn() && aspects == VK_IMAGE_ASPECT_COLOR_BIT && info.samples == VK_SAMPLE_COUNT_1_BIT &&
      !(d.usage & (gfx::kTextureRenderTarget | gfx::kTextureDepthStencil)) &&
      (texel == 1 || texel == 2 || texel == 4 || texel == 8 || texel == 16)) {
    VkImageCreateInfo writable = info;
    writable.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    writable.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    if (fi.block_size > 1) writable.flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    if (CopyWritable(writable)) {
      info = writable;
      copies = true;
    }
  }
  // FM4_VULKAN_FORMAT_LIST=1 (a test aid): render targets of the 8- and 10-bit
  // normalized formats name the formats their views take (their own and its unsigned-integer twin,
  // the EDRAM transfers'), so that a driver which compresses only images whose view formats it knows
  // (RADV before GFX11: delta colour compression) may compress them.
  if (FormatListOn() && copies == false && aspects == VK_IMAGE_ASPECT_COLOR_BIT &&
      (d.usage & gfx::kTextureRenderTarget) && (info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) {
    if (const VkImageFormatListCreateInfo* list = RenderTargetFormatList(format)) info.pNext = list;
  }
  if (format_out) *format_out = format;
  if (aspects_out) *aspects_out = aspects;
  if (copies_out) *copies_out = copies;
  return info;
}

bool Device::CopyWritable(const VkImageCreateInfo& info) const {
  const uint32_t fields[4] = {uint32_t(info.format), uint32_t(info.imageType), uint32_t(info.flags),
                              uint32_t(info.usage)};
  const uint64_t key = XXH3_64bits(fields, sizeof(fields));
  std::lock_guard lock(copy_support_mutex_);
  if (auto it = copy_support_.find(key); it != copy_support_.end()) return it->second;
  VkImageFormatProperties properties = {};
  const bool ok = vkGetPhysicalDeviceImageFormatProperties(physical_, info.format, info.imageType, info.tiling,
                                                           info.usage, info.flags, &properties) == VK_SUCCESS;
  copy_support_.emplace(key, ok);
  return ok;
}

gfx::Ref<gfx::Resource> Device::MakeImage(const gfx::TextureDesc& d, bool zero) {
  auto* r = new Resource(this);
  r->is_image = true;
  r->desc = d;
  VkImageCreateInfo info = ImageInfo(d, &r->format, &r->aspects, &r->shader_copies);
  if (r->format == VK_FORMAT_UNDEFINED) {
    REXLOG_WARN("[vulkan] no Vulkan format for DXGI format {}", uint32_t(d.format));
    delete r;
    return nullptr;
  }
  r->usage = info.usage;
  r->type = info.imageType;
  r->layers = info.arrayLayers;
  // Multisampled colour render targets in per-use layouts (device.h): RADV compresses their samples
  // (FMASK) in every layout but GENERAL. Made in GENERAL below; the first use moves them.
  r->tracked_layout = RtLayoutsOn() && r->aspects == VK_IMAGE_ASPECT_COLOR_BIT &&
                      info.samples != VK_SAMPLE_COUNT_1_BIT && (info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
                      !(info.usage & VK_IMAGE_USAGE_STORAGE_BIT);
  VmaAllocationCreateInfo alloc = {};
  alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  if (d.usage & (gfx::kTextureRenderTarget | gfx::kTextureDepthStencil)) {
    alloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
  }
  VmaAllocationInfo allocated = {};
  const VkResult result = vmaCreateImage(allocator_, &info, &alloc, &r->image, &r->allocation, &allocated);
  if (result != VK_SUCCESS) {
    REXLOG_WARN("[vulkan] image {}x{} format {} usage {:X} failed ({})", d.width, d.height,
                uint32_t(d.format), uint32_t(info.usage), int(result));
    r->image = VK_NULL_HANDLE;
    delete r;
    return nullptr;
  }
  r->size = allocated.size;
  // Every image lives in the GENERAL layout (device.h): one transition, here; zero as D3D12's
  // committed resources are, where asked.
  std::lock_guard lock(init_mutex_);
  VkCommandBuffer cb = InitCommands();
  if (!cb) return Adopt<gfx::Resource>(r);  // (the device is lost: nothing more is drawn)
  VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
  barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = r->image;
  barrier.subresourceRange = WholeImage(r);
  VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &barrier;
  vkCmdPipelineBarrier2(cb, &dependency);
  if (zero && Info(d.format).block_size == 1) {
    const VkImageSubresourceRange range = WholeImage(r);
    if (r->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
      const VkClearDepthStencilValue value = {0.0f, 0};
      vkCmdClearDepthStencilImage(cb, r->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    } else {
      const VkClearColorValue value = {};
      vkCmdClearColorImage(cb, r->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    }
  }
  return Adopt<gfx::Resource>(r);
}

gfx::Ref<gfx::Resource> Device::CreateTexture(const gfx::TextureDesc& d, gfx::ResourceState,
                                              const gfx::ClearValue*) {
  return MakeImage(d, true);
}

gfx::TextureDesc Device::TextureDescOf(gfx::Resource* texture) { return Get(texture)->desc; }

uint64_t Device::TextureBytes(const gfx::TextureDesc& d) {
  VkImageCreateInfo info = ImageInfo(d, nullptr, nullptr);
  if (info.format == VK_FORMAT_UNDEFINED) return 0;
  VkDeviceImageMemoryRequirements query = {VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS};
  query.pCreateInfo = &info;
  VkMemoryRequirements2 requirements = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
  vkGetDeviceImageMemoryRequirements(device_, &query, &requirements);
  return requirements.memoryRequirements.size;
}

uint64_t Device::CopyableFootprints(const gfx::TextureDesc& d, uint32_t first, uint32_t count,
                                    uint64_t offset, gfx::SubresourceFootprint* out) {
  // D3D12's placement (GetCopyableFootprints): rows kTextureDataPitch apart, subresources from
  // multiples of kTextureDataPlacement; a 3D subresource's slices one after another.
  const FormatInfo& fi = Info(d.format);
  const uint32_t mips = std::max<uint32_t>(d.mip_levels, 1);
  const uint32_t arrays = d.dimension == gfx::TextureDimension::k3D ? 1u : std::max<uint32_t>(d.depth_or_array_size, 1);
  const uint32_t block = fi.block_size;
  uint64_t end = offset;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t s = first + i;
    const uint32_t mip = s % mips, plane = s / (mips * arrays);
    const uint32_t width = std::max(1u, d.width >> mip), height = std::max(1u, d.height >> mip);
    const uint32_t depth = d.dimension == gfx::TextureDimension::k3D
                               ? std::max(1u, uint32_t(d.depth_or_array_size) >> mip) : 1u;
    const uint32_t blocks_x = (width + block - 1) / block, blocks_y = (height + block - 1) / block;
    const uint64_t row_bytes = uint64_t(blocks_x) * PlaneBlockBytes(d.format, plane);
    const uint32_t row_pitch = uint32_t(AlignUp(row_bytes, gfx::kTextureDataPitch));
    const uint64_t place = AlignUp(end, gfx::kTextureDataPlacement);
    if (out) {
      out[i].offset = place;
      out[i].footprint = {d.format, blocks_x * block, blocks_y * block, depth, row_pitch};
      out[i].rows = blocks_y;
      out[i].row_bytes = row_bytes;
    }
    end = place + uint64_t(row_pitch) * (uint64_t(blocks_y) * depth - 1) + row_bytes;
  }
  return end - offset;
}

bool Device::ShaderWritable(gfx::Format format) {
  const VkFormat f = Info(format).format;
  if (f == VK_FORMAT_UNDEFINED) return false;
  VkFormatProperties properties = {};
  vkGetPhysicalDeviceFormatProperties(physical_, f, &properties);
  return (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
}

namespace {

// Guest textures (gfx::TexturePool): the allocator already places images in large blocks (VMA),
// which is what the D3D12 pool's placed heaps are for.
class TexturePool final : public gfx::TexturePool {
 public:
  explicit TexturePool(std::function<gfx::Ref<gfx::Resource>(const gfx::TextureDesc&)> make)
      : make_(std::move(make)) {}
  gfx::Ref<gfx::Resource> Create(const gfx::TextureDesc& desc, gfx::ResourceState, uint64_t* bytes) override {
    gfx::Ref<gfx::Resource> r = make_(desc);
    if (r) {
      std::lock_guard lock(mutex_);
      ++stats_.placed;
      stats_.used_bytes += Get(r.get())->size;
      if (bytes) *bytes = Get(r.get())->size;
    }
    return r;
  }
  Stats stats() const override {
    std::lock_guard lock(mutex_);
    return stats_;
  }

 private:
  std::function<gfx::Ref<gfx::Resource>(const gfx::TextureDesc&)> make_;
  mutable std::mutex mutex_;
  Stats stats_;
};

}  // namespace

std::unique_ptr<gfx::TexturePool> Device::CreateTexturePool() {
  // Placed D3D12 resources are not cleared: guest textures are loaded whole before use.
  return std::make_unique<TexturePool>([this](const gfx::TextureDesc& d) { return MakeImage(d, false); });
}

// ---------------------------------------------------------------------------------------------
// Views and samplers

VkImageView Device::ImageView(Resource* r, const gfx::ViewDesc* desc, VkImageUsageFlags usage,
                              bool shader_view, VkImageAspectFlags* aspects_out) {
  gfx::ViewDesc v;
  if (desc) {
    v = *desc;
  } else {
    v.format = r->desc.format;
    v.dimension = r->type == VK_IMAGE_TYPE_3D ? gfx::ViewDimension::kTexture3D
                  : r->desc.samples > 1      ? gfx::ViewDimension::kTexture2DMS
                  : r->layers > 1            ? gfx::ViewDimension::kTexture2DArray
                                             : gfx::ViewDimension::kTexture2D;
  }
  const FormatInfo& fi = Info(v.format);
  VkImageViewCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = r->image;
  VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
  if (r->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
    info.format = r->format;  // a depth image's views are all of its own format
    if (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) {
      aspect = r->aspects;
    } else if (fi.plane_aspect) {
      aspect = fi.plane_aspect;
    } else {
      aspect = v.plane == 1 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    }
  } else {
    info.format = fi.format != VK_FORMAT_UNDEFINED ? fi.format : r->format;
  }
  switch (v.dimension) {
    case gfx::ViewDimension::kTexture2DArray: info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY; break;
    case gfx::ViewDimension::kTexture3D: info.viewType = VK_IMAGE_VIEW_TYPE_3D; break;
    case gfx::ViewDimension::kTextureCube: info.viewType = VK_IMAGE_VIEW_TYPE_CUBE; break;
    default: info.viewType = VK_IMAGE_VIEW_TYPE_2D; break;
  }
  const uint32_t mips = std::max<uint32_t>(r->desc.mip_levels, 1);
  info.subresourceRange.aspectMask = aspect;
  info.subresourceRange.baseMipLevel = std::min(v.first_mip, mips - 1);
  if (shader_view && (usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
    info.subresourceRange.levelCount =
        v.mip_levels == 0 || v.mip_levels == UINT32_MAX ? VK_REMAINING_MIP_LEVELS : v.mip_levels;
  } else {
    info.subresourceRange.levelCount = 1;
  }
  switch (info.viewType) {
    case VK_IMAGE_VIEW_TYPE_2D_ARRAY:
      info.subresourceRange.baseArrayLayer = v.first_slice;
      info.subresourceRange.layerCount =
          v.slices == 0 || v.slices == UINT32_MAX ? VK_REMAINING_ARRAY_LAYERS : v.slices;
      break;
    case VK_IMAGE_VIEW_TYPE_CUBE:
      info.subresourceRange.layerCount = 6;
      break;
    case VK_IMAGE_VIEW_TYPE_2D:
      info.subresourceRange.baseArrayLayer = v.dimension == gfx::ViewDimension::kTexture2D ? 0 : v.first_slice;
      info.subresourceRange.layerCount = 1;
      break;
    default:
      info.subresourceRange.layerCount = 1;
      break;
  }
  if (shader_view && (usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
    // D3D12's component mapping: per output component the source (0-3 a channel, 4 zero, 5 one).
    // A stencil plane view reads the stencil in green on D3D12 (X24_G8 / X32_G8X24) and in red
    // on Vulkan.
    const bool stencil = aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
    VkComponentSwizzle* out[4] = {&info.components.r, &info.components.g, &info.components.b, &info.components.a};
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t source = gfx::MappingSource(v.mapping, c);
      VkComponentSwizzle s;
      switch (source) {
        case 0: s = stencil ? VK_COMPONENT_SWIZZLE_ZERO : VK_COMPONENT_SWIZZLE_R; break;
        case 1: s = stencil ? VK_COMPONENT_SWIZZLE_R : VK_COMPONENT_SWIZZLE_G; break;
        case 2: s = stencil ? VK_COMPONENT_SWIZZLE_ZERO : VK_COMPONENT_SWIZZLE_B; break;
        case 3: s = stencil ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_A; break;
        case 4: s = VK_COMPONENT_SWIZZLE_ZERO; break;
        default: s = VK_COMPONENT_SWIZZLE_ONE; break;
      }
      *out[c] = s;
    }
  }
  VkImageViewUsageCreateInfo view_usage = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
  view_usage.usage = usage & r->usage;
  info.pNext = &view_usage;
  if (aspects_out) *aspects_out = aspect;
  struct Key {
    uint32_t format, type, aspect, mip, levels, layer, layers, usage;
    VkComponentMapping components;
  } key = {uint32_t(info.format), uint32_t(info.viewType), aspect, info.subresourceRange.baseMipLevel,
           info.subresourceRange.levelCount, info.subresourceRange.baseArrayLayer,
           info.subresourceRange.layerCount, view_usage.usage, info.components};
  const uint64_t hash = XXH3_64bits(&key, sizeof(key));
  std::lock_guard lock(r->views_mutex);
  if (auto it = r->image_views.find(hash); it != r->image_views.end()) return it->second;
  VkImageView view = VK_NULL_HANDLE;
  if (vkCreateImageView(device_, &info, nullptr, &view) != VK_SUCCESS) {
    REXLOG_WARN("[vulkan] image view of format {} (DXGI {}) failed", int(info.format), uint32_t(v.format));
    view = VK_NULL_HANDLE;
  }
  r->image_views.emplace(hash, view);
  return view;
}

bool Device::HasExtension(const char* name) const {
  return std::find(extensions_.begin(), extensions_.end(), name) != extensions_.end();
}

VkImageView Device::VendorView(gfx::Resource* image, gfx::Format format, bool storage, VkFormat* vk_format) {
  Resource* r = Get(image);
  if (!r || !r->is_image) return VK_NULL_HANDLE;
  gfx::ViewDesc v;
  v.format = format != gfx::Format::kUnknown ? format : r->desc.format;
  v.dimension = gfx::ViewDimension::kTexture2D;
  v.mip_levels = 1;
  const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | (storage ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
  if (vk_format) {
    const FormatInfo& fi = Info(v.format);
    *vk_format = (r->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) || fi.format == VK_FORMAT_UNDEFINED ? r->format : fi.format;
  }
  return ImageView(r, &v, usage, true, nullptr);
}

VkImageView Device::CopyView(Resource* r, uint32_t mip, uint32_t layer, uint32_t texel_bytes) {
  VkFormat format = VK_FORMAT_UNDEFINED;
  switch (texel_bytes) {
    case 1: format = VK_FORMAT_R8_UINT; break;
    case 2: format = VK_FORMAT_R16_UINT; break;
    case 4: format = VK_FORMAT_R32_UINT; break;
    case 8: format = VK_FORMAT_R32G32_UINT; break;
    case 16: format = VK_FORMAT_R32G32B32A32_UINT; break;
    default: return VK_NULL_HANDLE;
  }
  const bool volume = r->type == VK_IMAGE_TYPE_3D;
  // Apart from ImageView's keys (their usage field is never storage alone with this format list).
  const uint32_t key_fields[4] = {0xC0B1u, mip, volume ? 0 : layer, uint32_t(format)};
  const uint64_t hash = XXH3_64bits(key_fields, sizeof(key_fields));
  std::lock_guard lock(r->views_mutex);
  if (auto it = r->image_views.find(hash); it != r->image_views.end()) return it->second;
  VkImageViewCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = r->image;
  info.viewType = volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  info.format = format;
  info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, volume ? 0 : layer, 1};
  VkImageViewUsageCreateInfo usage = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
  usage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
  info.pNext = &usage;
  VkImageView view = VK_NULL_HANDLE;
  if (vkCreateImageView(device_, &info, nullptr, &view) != VK_SUCCESS) view = VK_NULL_HANDLE;
  r->image_views.emplace(hash, view);
  return view;
}

bool Device::BufferToImageShader(uint32_t texel_bytes, bool volume, CopyShader* out) {
  uint32_t index = 0;
  switch (texel_bytes) {
    case 1: index = 0; break;
    case 2: index = 1; break;
    case 4: index = 2; break;
    case 8: index = 3; break;
    case 16: index = 4; break;
    default: return false;
  }
  std::lock_guard lock(copy_mutex_);
  if (copy_failed_[index][volume]) return false;
  if (!copy_set_layout_) {
    const VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 2;
    set.pBindings = bindings;
    const VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) * 9};
    VkPipelineLayoutCreateInfo layout = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &copy_set_layout_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (vkCreateDescriptorSetLayout(device_, &set, nullptr, &copy_set_layout_) != VK_SUCCESS ||
        vkCreatePipelineLayout(device_, &layout, nullptr, &copy_layout_) != VK_SUCCESS) {
      copy_failed_[index][volume] = true;
      return false;
    }
  }
  VkPipeline& pipeline = copy_pipelines_[index][volume];
  if (!pipeline) {
    struct Code {
      const unsigned char* data;
      size_t size;
    };
    static const Code kCode[5][2] = {
        {{vk_buffer_to_image_1_cs_spv, sizeof(vk_buffer_to_image_1_cs_spv)},
         {vk_buffer_to_image_1_3d_cs_spv, sizeof(vk_buffer_to_image_1_3d_cs_spv)}},
        {{vk_buffer_to_image_2_cs_spv, sizeof(vk_buffer_to_image_2_cs_spv)},
         {vk_buffer_to_image_2_3d_cs_spv, sizeof(vk_buffer_to_image_2_3d_cs_spv)}},
        {{vk_buffer_to_image_4_cs_spv, sizeof(vk_buffer_to_image_4_cs_spv)},
         {vk_buffer_to_image_4_3d_cs_spv, sizeof(vk_buffer_to_image_4_3d_cs_spv)}},
        {{vk_buffer_to_image_8_cs_spv, sizeof(vk_buffer_to_image_8_cs_spv)},
         {vk_buffer_to_image_8_3d_cs_spv, sizeof(vk_buffer_to_image_8_3d_cs_spv)}},
        {{vk_buffer_to_image_16_cs_spv, sizeof(vk_buffer_to_image_16_cs_spv)},
         {vk_buffer_to_image_16_3d_cs_spv, sizeof(vk_buffer_to_image_16_3d_cs_spv)}}};
    const Code& code = kCode[index][volume];
    std::vector<uint32_t> words(code.size / 4);
    std::memcpy(words.data(), code.data, words.size() * 4);
    VkShaderModule module = Module(words);
    VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = copy_layout_;
    if (!module || vkCreateComputePipelines(device_, driver_cache_.For(0), 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
      REXLOG_WARN("[vulkan] the buffer-to-image copy shader ({} bytes a texel) failed", texel_bytes);
      pipeline = VK_NULL_HANDLE;
      copy_failed_[index][volume] = true;
    }
    if (module) vkDestroyShaderModule(device_, module, nullptr);
    if (!pipeline) return false;
  }
  out->pipeline = pipeline;
  out->layout = copy_layout_;
  out->set_layout = copy_set_layout_;
  return true;
}

namespace {

VkFilter Filter(uint32_t bits) { return bits & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; }
VkSamplerAddressMode Address(uint32_t d3d12) {
  // D3D12_TEXTURE_ADDRESS_MODE: WRAP 1, MIRROR 2, CLAMP 3, BORDER 4, MIRROR_ONCE 5.
  return d3d12 >= 1 && d3d12 <= 5 ? VkSamplerAddressMode(d3d12 - 1) : VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

// D3D12_FILTER: mip in bits 0-1, mag 2-3, min 4-5, anisotropic 6, reduction 7-8.
void FillSampler(uint32_t filter, uint32_t address_u, uint32_t address_v, uint32_t address_w, float bias,
                 uint32_t anisotropy, uint32_t comparison, float min_lod, float max_lod, float max_bias,
                 VkSamplerCreateInfo* info) {
  info->minFilter = Filter(filter >> 4);
  info->magFilter = Filter(filter >> 2);
  info->mipmapMode = filter & 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info->addressModeU = Address(address_u);
  info->addressModeV = Address(address_v);
  info->addressModeW = Address(address_w);
  info->mipLodBias = std::clamp(bias, -max_bias, max_bias);
  if (filter & 0x40) {
    info->anisotropyEnable = VK_TRUE;
    info->maxAnisotropy = float(std::clamp(anisotropy, 1u, 16u));
    info->minFilter = info->magFilter = VK_FILTER_LINEAR;
    info->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  }
  if (((filter >> 7) & 3) == 1) {
    info->compareEnable = VK_TRUE;
    info->compareOp = comparison >= 1 && comparison <= 8 ? VkCompareOp(comparison - 1) : VK_COMPARE_OP_NEVER;
  }
  info->minLod = min_lod;
  info->maxLod = max_lod >= gfx::kFloat32Max ? VK_LOD_CLAMP_NONE : max_lod;
}

}  // namespace

VkSampler Device::Sampler(const gfx::SamplerDesc& d) {
  const std::string key(reinterpret_cast<const char*>(&d), sizeof(d));
  std::lock_guard lock(samplers_mutex_);
  if (auto it = samplers_.find(key); it != samplers_.end()) return it->second;
  VkSamplerCreateInfo info = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  FillSampler(d.filter, d.address_u, d.address_v, d.address_w, d.mip_lod_bias, d.max_anisotropy,
              d.comparison, d.min_lod, d.max_lod, limits_.maxSamplerLodBias, &info);
  VkSamplerReductionModeCreateInfo reduction = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};
  const uint32_t reduction_bits = (d.filter >> 7) & 3;
  if (reduction_bits >= 2) {
    reduction.reductionMode = reduction_bits == 2 ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX;
    info.pNext = &reduction;
  }
  // The border: one of Vulkan's three when it is one, else a custom colour.
  VkSamplerCustomBorderColorCreateInfoEXT custom = {VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
  const float* b = d.border_color;
  if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0) {
    info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  } else if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1) {
    info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
  } else if (b[0] == 1 && b[1] == 1 && b[2] == 1 && b[3] == 1) {
    info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
  } else {
    info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    std::memcpy(custom.customBorderColor.float32, b, sizeof(float) * 4);
    custom.pNext = info.pNext;
    info.pNext = &custom;
  }
  VkSampler sampler = VK_NULL_HANDLE;
  if (vkCreateSampler(device_, &info, nullptr, &sampler) != VK_SUCCESS) sampler = default_sampler_;
  samplers_.emplace(key, sampler);
  return sampler;
}

VkSampler Device::StaticSampler(const gfx::StaticSampler& s) {
  gfx::SamplerDesc d;
  d.filter = s.filter;
  d.address_u = s.address_u;
  d.address_v = s.address_v;
  d.address_w = s.address_w;
  d.mip_lod_bias = s.mip_lod_bias;
  d.max_anisotropy = s.max_anisotropy;
  d.comparison = s.comparison;
  // D3D12_STATIC_BORDER_COLOR: 0 transparent black, 1 opaque black, 2 opaque white.
  const float alpha = s.border_color == 0 ? 0.0f : 1.0f, rgb = s.border_color == 2 ? 1.0f : 0.0f;
  d.border_color[0] = d.border_color[1] = d.border_color[2] = rgb;
  d.border_color[3] = alpha;
  d.min_lod = s.min_lod;
  d.max_lod = s.max_lod;
  return Sampler(d);
}

// ---------------------------------------------------------------------------------------------
// Descriptors

gfx::Ref<gfx::DescriptorHeap> Device::CreateDescriptorHeap(gfx::DescriptorHeapType type, uint32_t count,
                                                           bool) {
  auto* h = new DescriptorHeap(this);
  h->type = type;
  h->records.resize(std::max(count, 1u));
  return Adopt<gfx::DescriptorHeap>(h);
}

gfx::CpuDescriptor Device::CpuStart(gfx::DescriptorHeap* heap) {
  return {uint64_t(reinterpret_cast<uintptr_t>(Get(heap)->records.data()))};
}

gfx::GpuDescriptor Device::GpuStart(gfx::DescriptorHeap* heap) {
  return {uint64_t(reinterpret_cast<uintptr_t>(Get(heap)->records.data()))};
}

uint32_t Device::DescriptorSize(gfx::DescriptorHeapType) { return sizeof(Descriptor); }

namespace {

uint32_t ElementBytes(const gfx::ViewDesc& v) {
  if (v.raw) return 4;
  if (v.stride) return v.stride;
  return std::max<uint32_t>(Info(v.format).block_bytes, 1);
}

}  // namespace

void Device::CreateShaderResourceView(gfx::Resource* resource, const gfx::ViewDesc* desc, gfx::CpuDescriptor at) {
  Descriptor* d = Get(at);
  *d = {};
  const bool buffer = desc && desc->dimension == gfx::ViewDimension::kBuffer;
  d->kind = buffer ? Descriptor::Kind::kBuffer : Descriptor::Kind::kImage;
  if (!resource) return;  // a null view
  Resource* r = Get(resource);
  d->resource = r;
  if (buffer) {
    const uint32_t element = ElementBytes(*desc);
    d->raw = desc->raw;
    d->format = desc->raw ? gfx::Format::kR32Uint : desc->format;
    d->buffer = r->buffer;
    d->offset = desc->first_element * element;
    d->range = uint64_t(desc->elements) * element;
    return;
  }
  d->format = desc ? desc->format : r->desc.format;
  d->view = ImageView(r, desc, VK_IMAGE_USAGE_SAMPLED_BIT, true, &d->aspects);
  d->tracked_layout = r->tracked_layout;
}

void Device::CreateUnorderedAccessView(gfx::Resource* resource, const gfx::ViewDesc* desc, gfx::CpuDescriptor at) {
  Descriptor* d = Get(at);
  *d = {};
  const bool buffer = (desc && desc->dimension == gfx::ViewDimension::kBuffer) ||
                      (resource && !Get(resource)->is_image);
  d->kind = buffer ? Descriptor::Kind::kBuffer : Descriptor::Kind::kStorageImage;
  if (!resource) return;
  Resource* r = Get(resource);
  d->resource = r;
  if (buffer) {
    gfx::ViewDesc whole;
    if (!desc) {
      whole.dimension = gfx::ViewDimension::kBuffer;
      whole.raw = true;
      whole.elements = uint32_t(r->size / 4);
      desc = &whole;
    }
    const uint32_t element = ElementBytes(*desc);
    d->raw = desc->raw;
    d->format = desc->raw ? gfx::Format::kR32Uint : desc->format;
    d->buffer = r->buffer;
    d->offset = desc->first_element * element;
    d->range = uint64_t(desc->elements) * element;
    return;
  }
  d->format = desc ? desc->format : r->desc.format;
  d->view = ImageView(r, desc, VK_IMAGE_USAGE_STORAGE_BIT, false, &d->aspects);
  d->mip = desc ? desc->first_mip : 0;
}

void Device::CreateRenderTargetView(gfx::Resource* resource, const gfx::ViewDesc* desc, gfx::CpuDescriptor at) {
  Descriptor* d = Get(at);
  *d = {};
  d->kind = Descriptor::Kind::kRtv;
  if (!resource) return;
  Resource* r = Get(resource);
  d->resource = r;
  d->format = desc ? desc->format : r->desc.format;
  d->view = ImageView(r, desc, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, false, &d->aspects);
  d->mip = desc ? desc->first_mip : 0;
  d->first_layer = desc && desc->dimension == gfx::ViewDimension::kTexture2DArray ? desc->first_slice : 0;
  d->width = std::max(1u, r->desc.width >> d->mip);
  d->height = std::max(1u, r->desc.height >> d->mip);
  d->samples = std::max<uint32_t>(r->desc.samples, 1);
  const VkFormat f = Info(d->format).format;
  d->vk_format = f != VK_FORMAT_UNDEFINED ? f : r->format;
}

void Device::CreateDepthStencilView(gfx::Resource* resource, const gfx::ViewDesc* desc, gfx::CpuDescriptor at) {
  Descriptor* d = Get(at);
  *d = {};
  d->kind = Descriptor::Kind::kDsv;
  if (!resource) return;
  Resource* r = Get(resource);
  d->resource = r;
  d->format = desc ? desc->format : r->desc.format;
  d->view = ImageView(r, desc, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, false, &d->aspects);
  d->mip = desc ? desc->first_mip : 0;
  d->width = std::max(1u, r->desc.width >> d->mip);
  d->height = std::max(1u, r->desc.height >> d->mip);
  d->samples = std::max<uint32_t>(r->desc.samples, 1);
  d->vk_format = r->format;
}

void Device::CreateSampler(const gfx::SamplerDesc& desc, gfx::CpuDescriptor at) {
  Descriptor* d = Get(at);
  *d = {};
  d->kind = Descriptor::Kind::kSampler;
  d->sampler = Sampler(desc);
}

void Device::CreateConstantBufferView(gfx::GpuAddress address, uint32_t size, gfx::CpuDescriptor at) {
  Descriptor* d = Get(at);
  *d = {};
  d->kind = Descriptor::Kind::kCbv;
  uint64_t offset = 0;
  if (Resource* r = FindBuffer(address, &offset)) {
    d->resource = r;
    d->buffer = r->buffer;
    d->offset = offset;
    d->range = size;
  }
}

void Device::CopyDescriptors(uint32_t count, gfx::CpuDescriptor dest, gfx::CpuDescriptor source,
                             gfx::DescriptorHeapType) {
  std::memmove(Get(dest), Get(source), sizeof(Descriptor) * count);
}

void Device::CopyDescriptors(gfx::CpuDescriptor dest, uint32_t dest_size, uint32_t source_count,
                             const gfx::CpuDescriptor* sources, const uint32_t* source_sizes,
                             gfx::DescriptorHeapType) {
  Descriptor* out = Get(dest);
  uint32_t done = 0;
  for (uint32_t i = 0; i < source_count && done < dest_size; ++i) {
    const uint32_t n = std::min(source_sizes ? source_sizes[i] : 1u, dest_size - done);
    std::memmove(out + done, Get(sources[i]), sizeof(Descriptor) * n);
    done += n;
  }
}

// ---------------------------------------------------------------------------------------------
// Submissions

VkCommandBuffer Device::InitCommands() {
  if (init_recording_) return init_open_.commands;
  // Batches the GPU is done with come back.
  uint64_t done = 0;
  vkGetSemaphoreCounterValue(device_, init_semaphore_, &done);
  for (size_t i = 0; i < init_submitted_.size();) {
    if (init_submitted_[i].done_at <= done) {
      vkResetCommandPool(device_, init_submitted_[i].pool, 0);
      init_spare_.push_back(init_submitted_[i]);
      init_submitted_.erase(init_submitted_.begin() + ptrdiff_t(i));
    } else {
      ++i;
    }
  }
  if (!init_spare_.empty()) {
    init_open_ = init_spare_.back();
    init_spare_.pop_back();
  } else {
    init_open_ = {};
    VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool.queueFamilyIndex = queue_family_;
    if (const VkResult r = vkCreateCommandPool(device_, &pool, nullptr, &init_open_.pool); r != VK_SUCCESS) {
      init_open_ = {};
      SetLost("making the initialization commands", r);
      return VK_NULL_HANDLE;
    }
    VkCommandBufferAllocateInfo allocate = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = init_open_.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    if (const VkResult r = vkAllocateCommandBuffers(device_, &allocate, &init_open_.commands); r != VK_SUCCESS) {
      vkDestroyCommandPool(device_, init_open_.pool, nullptr);
      init_open_ = {};
      SetLost("making the initialization commands", r);
      return VK_NULL_HANDLE;
    }
  }
  VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (const VkResult r = vkBeginCommandBuffer(init_open_.commands, &begin); r != VK_SUCCESS) {
    // (Kept for reuse; nothing was recorded.)
    init_spare_.push_back(init_open_);
    init_open_ = {};
    SetLost("beginning the initialization commands", r);
    return VK_NULL_HANDLE;
  }
  init_recording_ = true;
  return init_open_.commands;
}

bool Device::Submit(VkCommandBuffer commands, VkSemaphore semaphore, uint64_t value) {
  if (lost_.load()) return false;
  std::lock_guard queue_lock(*queue_mutex_);
  VkCommandBufferSubmitInfo buffers[2] = {};
  VkSemaphoreSubmitInfo signals[2] = {};
  uint32_t buffer_count = 0, signal_count = 0;
  {
    // Resources made since the last submission are initialized before anything uses them (they
    // were made before any command that names them was recorded).
    std::lock_guard init_lock(init_mutex_);
    if (init_recording_) {
      VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
      barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
      VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      dependency.memoryBarrierCount = 1;
      dependency.pMemoryBarriers = &barrier;
      vkCmdPipelineBarrier2(init_open_.commands, &dependency);
      vkEndCommandBuffer(init_open_.commands);
      init_recording_ = false;
      init_open_.done_at = ++init_value_;
      init_submitted_.push_back(init_open_);
      buffers[buffer_count++] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, init_open_.commands};
      signals[signal_count++] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, init_semaphore_,
                                 init_value_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
      init_open_ = {};
    }
  }
  if (commands) buffers[buffer_count++] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, commands};
  if (semaphore) {
    signals[signal_count++] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, semaphore, value,
                               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  }
  if (!buffer_count && !signal_count) return true;
  VkSubmitInfo2 submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  submit.commandBufferInfoCount = buffer_count;
  submit.pCommandBufferInfos = buffers;
  submit.signalSemaphoreInfoCount = signal_count;
  submit.pSignalSemaphoreInfos = signals;
  const VkResult r = vkQueueSubmit2(queue_, 1, &submit, VK_NULL_HANDLE);
  if (r != VK_SUCCESS) {
    SetLost("submitting", r);
    return false;
  }
  return true;
}

bool Device::SubmitTransfer(VkCommandBuffer commands, VkSemaphore wait, uint64_t wait_value, VkSemaphore signal,
                            uint64_t signal_value) {
  if (lost_.load() || !transfer_queue_) return false;
  std::lock_guard lock(*transfer_mutex_);
  const VkCommandBufferSubmitInfo buffer = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, commands};
  const VkSemaphoreSubmitInfo waits = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, wait, wait_value,
                                       VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT};
  const VkSemaphoreSubmitInfo signals = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, signal, signal_value,
                                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  VkSubmitInfo2 submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  submit.waitSemaphoreInfoCount = wait ? 1 : 0;
  submit.pWaitSemaphoreInfos = &waits;
  submit.commandBufferInfoCount = 1;
  submit.pCommandBufferInfos = &buffer;
  submit.signalSemaphoreInfoCount = 1;
  submit.pSignalSemaphoreInfos = &signals;
  const VkResult r = vkQueueSubmit2(transfer_queue_, 1, &submit, VK_NULL_HANDLE);
  if (r != VK_SUCCESS) {
    SetLost("submitting a copy to the transfer queue", r);
    return false;
  }
  return true;
}

std::unique_ptr<gfx::Fence> Device::CreateFence() {
  VkSemaphoreTypeCreateInfo timeline = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  info.pNext = &timeline;
  VkSemaphore semaphore = VK_NULL_HANDLE;
  if (vkCreateSemaphore(device_, &info, nullptr, &semaphore) != VK_SUCCESS) return nullptr;
  return std::make_unique<Fence>(this, semaphore);
}

gfx::Ref<gfx::CommandPool> Device::CreateCommandPool() {
  auto* p = new CommandPool(this);
  VkCommandPoolCreateInfo info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  info.queueFamilyIndex = queue_family_;
  if (vkCreateCommandPool(device_, &info, nullptr, &p->pool) != VK_SUCCESS) {
    delete p;
    return nullptr;
  }
  VkCommandBufferAllocateInfo allocate = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  allocate.commandPool = p->pool;
  allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocate.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(device_, &allocate, &p->commands) != VK_SUCCESS) {
    delete p;
    return nullptr;
  }
  return Adopt<gfx::CommandPool>(p);
}

std::unique_ptr<gfx::CommandSink> Device::CreateCommandSink(gfx::CommandPool*, gfx::Fence* fence) {
  return CreateSink(this, static_cast<Fence*>(fence));
}

bool Device::SubmitAndWait(const std::function<void(gfx::CommandSink&)>& record) {
  std::lock_guard lock(submit_mutex_);
  if (!submit_sink_) {
    submit_fence_ = CreateFence();
    submit_pool_ = CreateCommandPool();
    if (!submit_fence_ || !submit_pool_) return false;
    submit_sink_ = CreateSink(this, static_cast<Fence*>(submit_fence_.get()));
  }
  if (!submit_sink_->Begin(submit_pool_.get())) return false;
  record(*submit_sink_);
  if (!submit_sink_->Submit(++submit_value_)) return false;
  submit_fence_->Wait(submit_value_);
  return !lost_.load();
}

namespace {

// gfx::BufferReader on the device's queue (one queue here; a transfer queue of its own is the
// next step if the write-back reads show in the game, stage 5): waits for the source, copies the
// range into a host buffer of its own and waits for that.
class BufferReader final : public gfx::BufferReader {
 public:
  explicit BufferReader(Device* device) : device_(device) {}
  ~BufferReader() override {
    if (transfer_pool_) vkDestroyCommandPool(device_->device(), transfer_pool_, nullptr);
  }
  bool Read(gfx::Resource* source, uint64_t offset, uint32_t length, gfx::Fence* ready,
            uint64_t ready_value, uint8_t* out) override {
    std::lock_guard lock(mutex_);
    if (device_->transfer_family() != UINT32_MAX) return ReadOnTransferQueue(source, offset, length, ready, ready_value, out);
    if (!fence_) {
      fence_ = device_->CreateFence();
      pool_ = device_->CreateCommandPool();
      if (!fence_ || !pool_) return false;
    }
    if (ready) ready->Wait(ready_value);
    if (!staging_ || Get(staging_.get())->size < length) {
      staging_ = device_->CreateBuffer({std::max<uint64_t>(length, 1u << 20), gfx::HeapType::kReadback});
      if (!staging_) return false;
    }
    CommandPool* p = Get(pool_.get());
    vkResetCommandPool(device_->device(), p->pool, 0);
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(p->commands, &begin);
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(p->commands, &dependency);
    const VkBufferCopy region = {offset, 0, length};
    vkCmdCopyBuffer(p->commands, Get(source)->buffer, Get(staging_.get())->buffer, 1, &region);
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    vkCmdPipelineBarrier2(p->commands, &dependency);
    vkEndCommandBuffer(p->commands);
    if (!device_->Submit(p->commands, static_cast<Fence*>(fence_.get())->semaphore(), ++value_)) return false;
    fence_->Wait(value_);
    if (device_->Removed()) return false;
    std::memcpy(out, device_->Map(staging_.get(), true), length);
    return true;
  }

 private:
  // On the transfer queue, as D3D12's reader uses a copy queue: the copy waits on the GPU for the
  // submission that wrote the source, not behind every frame queued after it on the device's
  // queue.
  bool ReadOnTransferQueue(gfx::Resource* source, uint64_t offset, uint32_t length, gfx::Fence* ready,
                           uint64_t ready_value, uint8_t* out) {
    VkDevice d = device_->device();
    if (!fence_) {
      fence_ = device_->CreateFence();
      if (!fence_) return false;
      VkCommandPoolCreateInfo info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
      info.queueFamilyIndex = device_->transfer_family();
      if (vkCreateCommandPool(d, &info, nullptr, &transfer_pool_) != VK_SUCCESS) return false;
      VkCommandBufferAllocateInfo allocate = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      allocate.commandPool = transfer_pool_;
      allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocate.commandBufferCount = 1;
      if (vkAllocateCommandBuffers(d, &allocate, &transfer_commands_) != VK_SUCCESS) return false;
    }
    if (!staging_ || Get(staging_.get())->size < length) {
      staging_ = device_->CreateBuffer({std::max<uint64_t>(length, 1u << 20), gfx::HeapType::kReadback});
      if (!staging_) return false;
    }
    vkResetCommandPool(d, transfer_pool_, 0);
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(transfer_commands_, &begin);
    const VkBufferCopy region = {offset, 0, length};
    vkCmdCopyBuffer(transfer_commands_, Get(source)->buffer, Get(staging_.get())->buffer, 1, &region);
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(transfer_commands_, &dependency);
    vkEndCommandBuffer(transfer_commands_);
    // The source's writer is the device's fence (a timeline semaphore): waited for on the GPU.
    const VkSemaphore wait = ready ? static_cast<Fence*>(ready)->semaphore() : VK_NULL_HANDLE;
    if (!device_->SubmitTransfer(transfer_commands_, wait, ready_value,
                                 static_cast<Fence*>(fence_.get())->semaphore(), ++value_)) {
      return false;
    }
    fence_->Wait(value_);
    if (device_->Removed()) return false;
    std::memcpy(out, device_->Map(staging_.get(), true), length);
    return true;
  }

  Device* device_;
  std::mutex mutex_;
  std::unique_ptr<gfx::Fence> fence_;
  gfx::Ref<gfx::CommandPool> pool_;
  gfx::Ref<gfx::Resource> staging_;
  uint64_t value_ = 0;
  VkCommandPool transfer_pool_ = VK_NULL_HANDLE;
  VkCommandBuffer transfer_commands_ = VK_NULL_HANDLE;
};

}  // namespace

std::unique_ptr<gfx::BufferReader> Device::CreateBufferReader() { return std::make_unique<BufferReader>(this); }

// ---------------------------------------------------------------------------------------------
// Resource states

void StateSync(gfx::ResourceState state, VkPipelineStageFlags2* stages, VkAccessFlags2* access) {
  using S = gfx::ResourceState;
  const uint32_t s = uint32_t(state);
  constexpr VkPipelineStageFlags2 kShaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                                             VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT |
                                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  VkPipelineStageFlags2 st = 0;
  VkAccessFlags2 ac = 0;
  if (s == 0) {
    // COMMON: anything (D3D12 promotes from and decays to it).
    *stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    *access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    return;
  }
  if (s & uint32_t(S::kVertexAndConstantBuffer)) {
    st |= kShaders | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
    ac |= VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT;
  }
  if (s & uint32_t(S::kIndexBuffer)) {
    st |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
    ac |= VK_ACCESS_2_INDEX_READ_BIT;
  }
  if (s & uint32_t(S::kRenderTarget)) {
    st |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    ac |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  }
  if (s & uint32_t(S::kUnorderedAccess)) {
    st |= kShaders;
    ac |= VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
  }
  if (s & uint32_t(S::kDepthWrite)) {
    st |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    ac |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  }
  if (s & uint32_t(S::kDepthRead)) {
    st |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    ac |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
  }
  if (s & uint32_t(S::kNonPixelShaderResource)) {
    st |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT |
          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    ac |= VK_ACCESS_2_SHADER_READ_BIT;
  }
  if (s & uint32_t(S::kPixelShaderResource)) {
    st |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    ac |= VK_ACCESS_2_SHADER_READ_BIT;
  }
  if (s & uint32_t(S::kPredication)) {
    st |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
    ac |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT;
  }
  // Copies from buffers into images may be the copy shader's (sink.cpp): a compute dispatch.
  const bool copy_shader = CopyShadersOn();
  if (s & (uint32_t(S::kCopyDest) | uint32_t(S::kResolveDest))) {
    st |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ac |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    if (copy_shader) {
      st |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
      ac |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    }
  }
  if (s & (uint32_t(S::kCopySource) | uint32_t(S::kResolveSource))) {
    st |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    ac |= VK_ACCESS_2_TRANSFER_READ_BIT;
    if (copy_shader) {
      st |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
      ac |= VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    }
  }
  *stages = st ? st : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  *access = ac;
}

}  // namespace renderer::vulkan
