// FSR (AMD FidelityFX SDK 2.3, ffx-api) behind UpscaleBackend. The loader
// (amd_fidelityfx_loader_dx12.dll) is loaded at run time from bin\ beside the exe, with
// the upscaler (amd_fidelityfx_upscaler_dx12.dll) next to it: the exe starts without
// them, and FSR is then unavailable. The SDK offers the upscalers a GPU can run
// (FsrVersions): FSR 4.1 on AMD Radeon RX 9000 and RX 7000 GPUs (machine learning; SDK
// 2.3's 4.1.1), FSR 3.1.5 and 2.3.4 on every GPU (NVIDIA, Intel, older AMD). The player
// picks one (PC GRAPHICS > UPSCALING), the newest by default. All take the same inputs.
#include "d3d12/upscale_native.h"

#if FM4_HAS_FFX

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#define _WINDOWS 1  // ffx_api_loader.h: GetProcAddress
#include <dx12/ffx_api_dx12.h>
#include <ffx_api.h>
#include <ffx_api_loader.h>
#include <ffx_upscale.h>

#include <fm4setup/install_layout.h>
#include <rex/logging.h>

namespace renderer::d3d12 {

namespace {

// The loader from bin\ beside the exe (fm4setup::BinFolder; not the DLL search path's other
// folders); null when it is not there. The loader loads the upscaler by name: loaded first by its
// full path, the upscaler is the one it gets, whatever the process's DLL search. Both stay loaded.
HMODULE LoadLoader() {
  // The buffer grows until the whole name fits (an install path longer than MAX_PATH).
  std::wstring exe(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, exe.data(), DWORD(exe.size()));
    if (length < exe.size() || exe.size() >= 32768) {
      exe.resize(std::min<size_t>(length, exe.size()));
      break;
    }
    exe.resize(exe.size() * 2);
  }
  const std::filesystem::path bin = fm4setup::BinFolder(std::filesystem::path(exe).parent_path());
  LoadLibraryW((bin / L"amd_fidelityfx_upscaler_dx12.dll").c_str());
  HMODULE loader = LoadLibraryW((bin / L"amd_fidelityfx_loader_dx12.dll").c_str());
  static std::atomic<bool> logged{false};
  if (loader && !logged.exchange(true)) REXLOG_INFO("[upscale] FSR's loader from {}", fm4setup::PathToUtf8(bin));
  return loader;
}

// "3.1.5" -> {3, 1, 5}.
std::vector<int> VersionNumbers(const std::string& name) {
  std::vector<int> numbers;
  int n = -1;
  for (char c : name) {
    if (c >= '0' && c <= '9') {
      n = (n < 0 ? 0 : n * 10) + (c - '0');
    } else if (n >= 0) {
      numbers.push_back(n);
      n = -1;
    }
  }
  if (n >= 0) numbers.push_back(n);
  return numbers;
}

class FsrBackend : public UpscaleBackend {
 public:
  FsrBackend(ID3D12Device* device, HMODULE module, uint64_t version)
      : device_(device), module_(module), version_(version) {
    ffxLoadFunctions(&ffx_, module);
  }
  ~FsrBackend() override {
    Destroy(context_);
    for (Context& c : retired_) Destroy(c);
    // The DLL stays loaded: contexts the GPU may still run are gone, the code is cheap to keep.
  }
  bool Loaded() const { return ffx_.CreateContext && ffx_.DestroyContext && ffx_.Dispatch && ffx_.Query; }
  const char* name() const override { return name_.c_str(); }

  // The native frame (upscale_native.h).
  using Frame = NativeFrame;
  bool Evaluate(gfx::CommandSink& sink, const UpscaleBackend::Frame& frame) override {
    ID3D12GraphicsCommandList* list = NativeList(sink);
    const Frame f(frame);
    ++evaluations_;
    // Contexts replaced a while ago: the GPU is long done with them.
    while (!retired_.empty() && evaluations_ - retired_.front().retired_at > 600) {
      Destroy(retired_.front());
      retired_.erase(retired_.begin());
    }
    Context* c = ContextFor(f);
    if (!c) return false;
    if (f.reactive && f.opaque) {
      // The S test (FM4_DEBUG_REACTIVE=auto): FSR's own reactive mask, from the scene
      // before its transparent effects and after them. The SDK's sample values: scale 1, threshold
      // 0.2, binary 0.9, tonemapped, maximum of the components.
      ffxDispatchDescUpscaleGenerateReactiveMask g = {};
      g.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE_GENERATEREACTIVEMASK;
      g.commandList = list;
      g.colorOpaqueOnly = ffxApiGetResourceDX12(f.opaque, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
      g.colorPreUpscale = ffxApiGetResourceDX12(f.color, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
      if (f.color_format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        g.colorOpaqueOnly.description.format = FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
        g.colorPreUpscale.description.format = FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
      }
      g.outReactive = ffxApiGetResourceDX12(f.reactive, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS,
                                            FFX_API_RESOURCE_USAGE_UAV);
      g.renderSize = {f.width, f.height};
      g.scale = 1.0f;
      g.cutoffThreshold = 0.2f;
      g.binaryValue = 0.9f;
      g.flags = FFX_UPSCALE_AUTOREACTIVEFLAGS_APPLY_TONEMAP | FFX_UPSCALE_AUTOREACTIVEFLAGS_APPLY_THRESHOLD |
                FFX_UPSCALE_AUTOREACTIVEFLAGS_USE_COMPONENTS_MAX;
      if (ffx_.Dispatch(&c->context, &g.header) != FFX_API_RETURN_OK && !generate_failed_logged_) {
        generate_failed_logged_ = true;
        REXLOG_WARN("[upscale] FSR's reactive mask generation failed");
      }
      D3D12_RESOURCE_BARRIER uav = {};
      uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
      uav.UAV.pResource = f.reactive;
      list->ResourceBarrier(1, &uav);
    }
    ffxDispatchDescUpscale d = {};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = list;
    // The renderer's are in NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE, the output a UAV; the colour
    // render target is typeless (its view format given).
    d.color = ffxApiGetResourceDX12(f.color, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    if (f.color_format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      d.color.description.format = FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    }
    d.depth = ffxApiGetResourceDX12(f.depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    d.motionVectors = ffxApiGetResourceDX12(f.motion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    d.exposure = ffxApiGetResourceDX12(nullptr);
    // Transparent effects without motion of their own: the history counts less there.
    d.reactive = f.reactive ? ffxApiGetResourceDX12(f.reactive, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS)
                            : ffxApiGetResourceDX12(nullptr);
    d.transparencyAndComposition = ffxApiGetResourceDX12(nullptr);
    d.output = ffxApiGetResourceDX12(f.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS,
                                     FFX_API_RESOURCE_USAGE_UAV);
    if (f.color_format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      d.output.description.format = FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    }
    // The projection was offset by (+2 jx / w, -2 jy / h): pass (jx, jy). Motion vectors in pixels.
    d.jitterOffset = {f.jitter_x, f.jitter_y};
    d.motionVectorScale = {1.0f, 1.0f};
    d.renderSize = {f.width, f.height};
    d.upscaleSize = {f.output_width, f.output_height};
    // FSR's RCAS pass: every version has one (3.1 and 2.3, and 4.1's own RCAS pass,
    // FFX_FSR4_RCAS_PASS in the upscaler DLL), each taking 0-1. Off at 0: RCAS at sharpness 0 still
    // sharpens a little (2 stops below its maximum).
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
    const ffxReturnCode_t result = ffx_.Dispatch(&c->context, &d.header);
    if (result != FFX_API_RETURN_OK) {
      if (!dispatch_failed_logged_) {
        dispatch_failed_logged_ = true;
        REXLOG_WARN("[upscale] FSR dispatch failed ({})", uint32_t(result));
      }
      return false;
    }
    return true;
  }

 private:
  struct Context {
    ffxContext context = nullptr;
    uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
    bool inverted = false;
    bool fresh = true;  // no history yet
    uint64_t retired_at = 0;
  };

  static void Message(uint32_t type, const wchar_t* message) {
    std::string text;
    for (const wchar_t* c = message; c && *c; ++c) text.push_back(*c < 128 ? char(*c) : '?');
    REXLOG_WARN("[upscale] FSR says ({}): {}", type, text);
  }

  Context* ContextFor(const Frame& f) {
    Context& c = context_;
    if (c.context && c.width == f.width && c.height == f.height &&
        c.output_width == f.output_width && c.output_height == f.output_height &&
        c.inverted == f.depth_inverted) {
      return &c;
    }
    if (c.context) {
      c.retired_at = evaluations_;
      retired_.push_back(c);
      c = {};
    }
    if (create_failed_) return nullptr;
    ffxCreateContextDescUpscale desc = {};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE |
                 (f.depth_inverted ? FFX_UPSCALE_ENABLE_DEPTH_INVERTED : 0u);
    desc.maxRenderSize = {f.width, f.height};
    desc.maxUpscaleSize = {f.output_width, f.output_height};
    desc.fpMessage = &Message;
    ffxCreateContextDescUpscaleVersion version = {};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    version.version = FFX_UPSCALER_VERSION;
    ffxCreateBackendDX12Desc backend = {};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = device_;
    desc.header.pNext = &version.header;
    version.header.pNext = &backend.header;
    // The version picked (else the SDK takes the newest the GPU supports).
    ffxOverrideVersion pick = {};
    pick.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    pick.versionId = version_;
    if (version_) backend.header.pNext = &pick.header;
    const ffxReturnCode_t result = ffx_.CreateContext(&c.context, &desc.header, nullptr);
    if (result != FFX_API_RETURN_OK) {
      create_failed_ = true;
      c.context = nullptr;
      REXLOG_WARN("[upscale] FSR context not created ({}): FSR off", uint32_t(result));
      return nullptr;
    }
    c.width = f.width;
    c.height = f.height;
    c.output_width = f.output_width;
    c.output_height = f.output_height;
    c.inverted = f.depth_inverted;
    c.fresh = true;
    // Which upscaler the SDK chose, once.
    ffxQueryGetProviderVersion provider = {};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (ffx_.Query(&c.context, &provider.header) == FFX_API_RETURN_OK && provider.versionName) {
      name_ = std::string("FSR ") + provider.versionName;
    }
    REXLOG_INFO("[upscale] {}: context {}x{} -> {}x{}{}", name_, f.width, f.height,
                f.output_width, f.output_height, f.depth_inverted ? ", reverse-Z" : "");
    return &c;
  }

  void Destroy(Context& c) {
    if (c.context) ffx_.DestroyContext(&c.context, nullptr);
    c.context = nullptr;
  }

  ID3D12Device* device_;
  HMODULE module_;
  uint64_t version_;  // the override's id; 0 none
  ffxFunctions ffx_ = {};
  Context context_;
  std::vector<Context> retired_;
  uint64_t evaluations_ = 0;
  std::string name_ = "FSR";
  bool create_failed_ = false, dispatch_failed_logged_ = false, generate_failed_logged_ = false;
};

}  // namespace

}  // namespace renderer::d3d12

// The upscaler front end's entry points (exec\upscale.h), on this backend.
namespace renderer::exec {
using namespace d3d12;

std::vector<FsrVersion> FsrVersions(gfx::Device& gfx_device) {
  if (gfx_device.api() != gfx::Api::kD3D12) return VulkanFsrVersions(gfx_device);  // FSR 3.1 on Vulkan
  ID3D12Device* device = NativeDevice(gfx_device);
  HMODULE module = LoadLoader();
  if (!module) return {};
  ffxFunctions ffx = {};
  ffxLoadFunctions(&ffx, module);
  if (!ffx.Query) return {};
  // The count first (a capacity of 0), then the ids and names.
  uint64_t count = 0;
  ffxQueryDescGetVersions query = {};
  query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
  query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
  query.device = device;
  query.outputCount = &count;
  if (ffx.Query(nullptr, &query.header) != FFX_API_RETURN_OK || !count) return {};
  std::vector<uint64_t> ids(count);
  std::vector<const char*> names(count);
  query.versionIds = ids.data();
  query.versionNames = names.data();
  if (ffx.Query(nullptr, &query.header) != FFX_API_RETURN_OK) return {};
  std::vector<FsrVersion> versions;
  for (uint64_t i = 0; i < count && i < ids.size(); ++i) {
    versions.push_back({ids[i], names[i] ? names[i] : "?"});
  }
  // Newest first, as the SDK lists them (made sure of: the menu's first is "the newest").
  std::stable_sort(versions.begin(), versions.end(), [](const FsrVersion& a, const FsrVersion& b) {
    return VersionNumbers(a.name) > VersionNumbers(b.name);
  });
  return versions;
}

std::unique_ptr<UpscaleBackend> CreateFsrBackend(gfx::Device& gfx_device, uint64_t version,
                                                 std::string* why) {
  if (gfx_device.api() != gfx::Api::kD3D12) return CreateVulkanFsrBackend(gfx_device, version, why);
  ID3D12Device* device = NativeDevice(gfx_device);
  HMODULE module = LoadLoader();
  if (!module) {
    if (why) *why = "amd_fidelityfx_loader_dx12.dll is not in bin\\ beside the exe";
    return nullptr;
  }
  auto backend = std::make_unique<FsrBackend>(device, module, version);
  if (!backend->Loaded()) {
    if (why) *why = "amd_fidelityfx_loader_dx12.dll lacks the ffx-api entry points";
    return nullptr;
  }
  return backend;
}

}  // namespace renderer::exec

#else  // !FM4_HAS_FFX

namespace renderer::exec {

std::vector<FsrVersion> FsrVersions(gfx::Device& device) {
  if (device.api() != gfx::Api::kD3D12) return VulkanFsrVersions(device);
  return {};
}

std::unique_ptr<UpscaleBackend> CreateFsrBackend(gfx::Device& device, uint64_t version,
                                                 std::string* why) {
  if (device.api() != gfx::Api::kD3D12) return CreateVulkanFsrBackend(device, version, why);
  if (why) *why = "built without the FidelityFX SDK (Tools\\fidelityfx)";
  return nullptr;
}

}  // namespace renderer::exec

#endif  // FM4_HAS_FFX
