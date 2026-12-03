// FSR 3.1 on the Vulkan backend:
// AMD FidelityFX SDK 1.1's FSR 3.1 upscaler and its Vulkan backend, compiled in from source
// (renderer\CMakeLists.txt, fm4_ffx_vk; MIT) - no DLL, so on Windows and Linux alike. Behind the
// same UpscaleBackend as the D3D12 FSR (d3d12\upscale_fsr.cpp, the SDK 2.3 DLLs), with the same
// inputs and settings: HDR colour, the scene's motion vectors at render size without jitter,
// auto-exposure, reverse-Z, RCAS sharpening, the reactive mask.
//
// The SDK records into the sink's command buffer (NativeCommands) and makes its own pipelines,
// descriptor sets and internal images; the frame's images are this backend's, which live in
// VK_IMAGE_LAYOUT_GENERAL: they are given as UNORDERED_ACCESS (GENERAL to the SDK), which it moves
// to the layouts its passes read in and back again at the end of each dispatch.
#include "exec/upscale.h"
#include "vulkan/device.h"

#if FM4_HAS_FFX_VK

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/gpu/fsr3upscaler/ffx_fsr3upscaler_resources.h>  // the reactive mask's flags
#include <FidelityFX/host/ffx_fsr3upscaler.h>

#include <rex/logging.h>

namespace renderer::vulkan {

namespace {

constexpr const char* kVersionName = "3.1.4";  // FFX_FSR3UPSCALER_VERSION_*, SDK 1.1.4
constexpr uint64_t kVersionId = 0x0301'0004;

FfxSurfaceFormat SurfaceFormat(gfx::Format format) {
  switch (format) {
    case gfx::Format::kR16G16B16A16Float:
      return FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case gfx::Format::kR10G10B10A2Unorm:
      return FFX_SURFACE_FORMAT_R10G10B10A2_UNORM;
    case gfx::Format::kR11G11B10Float:
      return FFX_SURFACE_FORMAT_R11G11B10_FLOAT;
    case gfx::Format::kR8G8B8A8Unorm:
      return FFX_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case gfx::Format::kR16G16Float:
      return FFX_SURFACE_FORMAT_R16G16_FLOAT;
    case gfx::Format::kR32Float:
      return FFX_SURFACE_FORMAT_R32_FLOAT;
    case gfx::Format::kR8Unorm:
      return FFX_SURFACE_FORMAT_R8_UNORM;
    default:
      return FFX_SURFACE_FORMAT_UNKNOWN;
  }
}

// One of the frame's images as the SDK takes it: in GENERAL (UNORDERED_ACCESS to the SDK).
FfxResource ResourceOf(gfx::Resource* resource, gfx::Format format, bool written, const wchar_t* name) {
  if (!resource) return ffxGetResourceVK(nullptr, {}, nullptr, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
  Resource* r = Get(resource);
  FfxResourceDescription d = {};
  d.type = FFX_RESOURCE_TYPE_TEXTURE2D;
  d.format = SurfaceFormat(format != gfx::Format::kUnknown ? format : r->desc.format);
  d.width = r->desc.width;
  d.height = r->desc.height;
  d.depth = 1;
  d.mipCount = 1;
  d.flags = FFX_RESOURCE_FLAGS_NONE;
  d.usage = written ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY;
  return ffxGetResourceVK(reinterpret_cast<void*>(r->image), d, name, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
}

// The device's functions for the SDK: a KHR name the device does not answer (an extension that
// became core, not enabled by that name: vkGetBufferMemoryRequirements2KHR, which the SDK calls
// unchecked) as its core function.
PFN_vkVoidFunction VKAPI_CALL DeviceProcAddr(VkDevice device, const char* name) {
  PFN_vkVoidFunction function = vkGetDeviceProcAddr(device, name);
  const size_t length = name ? std::strlen(name) : 0;
  if (!function && length > 3 && std::strcmp(name + length - 3, "KHR") == 0) {
    const std::string core(name, length - 3);
    function = vkGetDeviceProcAddr(device, core.c_str());
  }
  return function;
}

void Message(FfxMsgType type, const wchar_t* message) {
  std::string text;
  for (const wchar_t* c = message; c && *c; ++c) text.push_back(*c < 128 ? char(*c) : '?');
  REXLOG_WARN("[upscale] FSR says ({}): {}", uint32_t(type), text);
}

class FsrBackend final : public exec::UpscaleBackend {
 public:
  explicit FsrBackend(Device* device) : device_(device) {}
  ~FsrBackend() override {
    Destroy(context_);
    for (Context& c : retired_) Destroy(c);
  }
  const char* name() const override { return "FSR 3.1.4"; }

  bool Evaluate(gfx::CommandSink& sink, const Frame& f) override {
    ++evaluations_;
    // Contexts replaced a while ago: the GPU is long done with them.
    while (!retired_.empty() && evaluations_ - retired_.front().retired_at > 600) {
      Destroy(retired_.front());
      retired_.erase(retired_.begin());
    }
    Context* c = ContextFor(f);
    if (!c) return false;
    VkCommandBuffer commands = NativeCommands(sink);
    if (f.reactive && f.opaque) {
      // The S test (FM4_DEBUG_REACTIVE=auto), as on D3D12: FSR's own reactive mask.
      FfxFsr3UpscalerGenerateReactiveDescription g = {};
      g.commandList = ffxGetCommandListVK(commands);
      g.colorOpaqueOnly = ResourceOf(f.opaque, f.color_format, false, L"FM4 opaque colour");
      g.colorPreUpscale = ResourceOf(f.color, f.color_format, false, L"FM4 colour");
      g.outReactive = ResourceOf(f.reactive, gfx::Format::kR8Unorm, true, L"FM4 reactive");
      g.renderSize = {f.width, f.height};
      g.scale = 1.0f;
      g.cutoffThreshold = 0.2f;
      g.binaryValue = 0.9f;
      g.flags = FFX_FSR3UPSCALER_AUTOREACTIVEFLAGS_APPLY_TONEMAP |
                FFX_FSR3UPSCALER_AUTOREACTIVEFLAGS_APPLY_THRESHOLD |
                FFX_FSR3UPSCALER_AUTOREACTIVEFLAGS_USE_COMPONENTS_MAX;
      if (ffxFsr3UpscalerContextGenerateReactiveMask(c->context.get(), &g) != FFX_OK && !generate_failed_logged_) {
        generate_failed_logged_ = true;
        REXLOG_WARN("[upscale] FSR's reactive mask generation failed");
      }
      VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
      barrier.srcStageMask = barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
      VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      dependency.memoryBarrierCount = 1;
      dependency.pMemoryBarriers = &barrier;
      vkCmdPipelineBarrier2(commands, &dependency);
    }
    FfxFsr3UpscalerDispatchDescription d = {};
    d.commandList = ffxGetCommandListVK(commands);
    d.color = ResourceOf(f.color, f.color_format, false, L"FM4 colour");
    d.depth = ResourceOf(f.depth, f.depth_format, false, L"FM4 depth");
    d.motionVectors = ResourceOf(f.motion, gfx::Format::kR16G16Float, false, L"FM4 motion vectors");
    d.exposure = ResourceOf(nullptr, gfx::Format::kUnknown, false, nullptr);
    // Transparent effects without motion of their own: the history counts less there.
    d.reactive = ResourceOf(f.reactive, gfx::Format::kR8Unorm, false, L"FM4 reactive");
    d.transparencyAndComposition = ResourceOf(nullptr, gfx::Format::kUnknown, false, nullptr);
    d.output = ResourceOf(f.output, f.color_format, true, L"FM4 upscaled");
    d.dilatedDepth = c->backend.fpGetResource(&c->backend, c->shared[0]);
    d.dilatedMotionVectors = c->backend.fpGetResource(&c->backend, c->shared[1]);
    d.reconstructedPrevNearestDepth = c->backend.fpGetResource(&c->backend, c->shared[2]);
    // The projection was offset by (+2 jx / w, -2 jy / h): pass (jx, jy). Motion vectors in pixels.
    d.jitterOffset = {f.jitter_x, f.jitter_y};
    d.motionVectorScale = {1.0f, 1.0f};
    d.renderSize = {f.width, f.height};
    d.upscaleSize = {f.output_width, f.output_height};
    // RCAS, off at 0 as on D3D12.
    d.enableSharpening = f.sharpness > 0.0f;
    d.sharpness = std::clamp(f.sharpness, 0.0f, 1.0f);
    d.frameTimeDelta = f.frame_ms;
    d.preExposure = 1.0f;
    d.reset = f.reset || c->fresh;
    d.cameraNear = f.near_z;
    d.cameraFar = f.far_z;
    d.cameraFovAngleVertical = f.fov_y;
    d.viewSpaceToMetersFactor = 1.0f;  // FM4's world is in metres
    d.flags = 0;
    c->fresh = false;
    const FfxErrorCode result = ffxFsr3UpscalerContextDispatch(c->context.get(), &d);
    if (result != FFX_OK) {
      if (!dispatch_failed_logged_) {
        dispatch_failed_logged_ = true;
        REXLOG_WARN("[upscale] FSR dispatch failed ({:08X})", uint32_t(result));
      }
      return false;
    }
    return true;
  }

 private:
  struct Context {
    bool made = false;
    // 512 KB: on the heap (the recording worker's stack would not hold it).
    std::unique_ptr<FfxFsr3UpscalerContext> context;
    std::unique_ptr<uint8_t[]> scratch;  // the SDK's backend state
    FfxInterface backend = {};            // its interface (over `scratch`)
    // FSR 3.1's "shared" resources, which the application makes (the dilated depth and motion
    // vectors, the reconstructed previous depth): made through the backend as the SDK's own
    // provider does, effect context 0 (the upscaler's).
    FfxResourceInternal shared[3] = {};
    bool shared_made = false;
    uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
    bool inverted = false;
    bool fresh = true;  // no history yet
    uint64_t retired_at = 0;
  };

  Context* ContextFor(const Frame& f) {
    Context& c = context_;
    if (c.made && c.width == f.width && c.height == f.height && c.output_width == f.output_width &&
        c.output_height == f.output_height && c.inverted == f.depth_inverted) {
      return &c;
    }
    if (c.made) {
      c.retired_at = evaluations_;
      retired_.push_back(std::move(c));
      c = Context{};
    }
    if (create_failed_) return nullptr;
    // One context per backend interface (its scratch memory holds the SDK backend's state).
    const size_t size = ffxGetScratchMemorySizeVK(device_->physical_device(), 1);
    c.scratch = std::make_unique<uint8_t[]>(size);
    VkDeviceContext vk = {device_->device(), device_->physical_device(), &DeviceProcAddr};
    FfxFsr3UpscalerContextDescription desc = {};
    if (ffxGetInterfaceVK(&desc.backendInterface, ffxGetDeviceVK(&vk), c.scratch.get(), size, 1) != FFX_OK) {
      create_failed_ = true;
      REXLOG_WARN("[upscale] FSR's Vulkan backend did not start: FSR off");
      return nullptr;
    }
    desc.flags = FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE |
                 (f.depth_inverted ? FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED : 0u);
    desc.maxRenderSize = {f.width, f.height};
    desc.maxUpscaleSize = {f.output_width, f.output_height};
    desc.fpMessage = &Message;
    c.context = std::make_unique<FfxFsr3UpscalerContext>();
    const FfxErrorCode result = ffxFsr3UpscalerContextCreate(c.context.get(), &desc);
    if (result != FFX_OK) {
      create_failed_ = true;
      c = Context{};
      REXLOG_WARN("[upscale] FSR context not created ({:08X}): FSR off", uint32_t(result));
      return nullptr;
    }
    c.made = true;
    c.backend = desc.backendInterface;
    FfxFsr3UpscalerSharedResourceDescriptions shared = {};
    bool shared_ok = ffxFsr3UpscalerGetSharedResourceDescriptions(c.context.get(), &shared) == FFX_OK;
    FfxCreateResourceDescription* descs[3] = {&shared.dilatedDepth, &shared.dilatedMotionVectors,
                                              &shared.reconstructedPrevNearestDepth};
    for (uint32_t i = 0; i < 3 && shared_ok; ++i) {
      shared_ok = c.backend.fpCreateResource(&c.backend, descs[i], 0, &c.shared[i]) == FFX_OK;
    }
    c.shared_made = shared_ok;
    if (!shared_ok) {
      Destroy(c);
      c = Context{};
      create_failed_ = true;
      REXLOG_WARN("[upscale] FSR's shared resources not made: FSR off");
      return nullptr;
    }
    c.width = f.width;
    c.height = f.height;
    c.output_width = f.output_width;
    c.output_height = f.output_height;
    c.inverted = f.depth_inverted;
    c.fresh = true;
    REXLOG_INFO("[upscale] FSR {} (Vulkan): context {}x{} -> {}x{}{}", kVersionName, f.width, f.height,
                f.output_width, f.output_height, f.depth_inverted ? ", reverse-Z" : "");
    return &c;
  }

  void Destroy(Context& c) {
    if (c.made && c.shared_made) {
      for (FfxResourceInternal& r : c.shared) c.backend.fpDestroyResource(&c.backend, r, 0);
    }
    c.shared_made = false;
    if (c.made) ffxFsr3UpscalerContextDestroy(c.context.get());
    c.made = false;
  }

  Device* device_;
  Context context_;
  std::vector<Context> retired_;
  uint64_t evaluations_ = 0;
  bool create_failed_ = false, dispatch_failed_logged_ = false, generate_failed_logged_ = false;
};

// What FSR 3.1's shaders need of the device: the SDK's Vulkan backend asks for Vulkan 1.1 and
// storage images; every device this backend runs on (Vulkan 1.3) has both.
bool Supported(Device* device) { return device && device->physical_device() != VK_NULL_HANDLE; }

}  // namespace

std::vector<exec::FsrVersion> FsrVersions(gfx::Device& gfx_device) {
  if (gfx_device.api() != gfx::Api::kVulkan || !Supported(static_cast<Device*>(&gfx_device))) return {};
  return {{kVersionId, kVersionName}};
}

std::unique_ptr<exec::UpscaleBackend> CreateFsrBackend(gfx::Device& gfx_device, uint64_t version,
                                                       std::string* why) {
  (void)version;  // one version on Vulkan
  if (gfx_device.api() != gfx::Api::kVulkan) {
    if (why) *why = "not a Vulkan device";
    return nullptr;
  }
  return std::make_unique<FsrBackend>(static_cast<Device*>(&gfx_device));
}

void RegisterFsr() { exec::SetVulkanFsr(&FsrVersions, &CreateFsrBackend); }

}  // namespace renderer::vulkan

// The SDK's Vulkan backend names its frame interpolation swap chain's configuration (the SDK's
// FrameInterpolationSwapchain sources, not built here: no frame generation on Vulkan).
FfxErrorCode ffxSetFrameGenerationConfigToSwapchainVK(FfxFrameGenerationConfig const* config) {
  (void)config;
  return FFX_ERROR_INVALID_ARGUMENT;
}

#else  // !FM4_HAS_FFX_VK

namespace renderer::vulkan {
void RegisterFsr() {}  // built without the FidelityFX SDK 1.1 (Tools\fidelityfx-vk): no FSR on Vulkan
}  // namespace renderer::vulkan

#endif  // FM4_HAS_FFX_VK
