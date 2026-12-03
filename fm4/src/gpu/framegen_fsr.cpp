// AMD FSR frame generation (gpu\framegen_fsr.h).
#include "gpu/framegen_fsr.h"

#if FM4_HAS_FFX_FG

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <string>

#include <wrl/client.h>

#define _WINDOWS 1  // ffx_api_loader.h: GetProcAddress
#include <dx12/ffx_api_dx12.h>
#include <dx12/ffx_api_framegeneration_dx12.h>
#include <ffx_api.h>
#include <ffx_api_loader.h>
#include <ffx_framegeneration.h>

#include <fm4setup/install_layout.h>
#include <rex/logging.h>

#include "exec/framegen.h"

namespace fm4::framegen {

namespace {

using Microsoft::WRL::ComPtr;

// The program folder's bin\ (fm4setup::BinFolder), where FSR's DLLs are. The loader finds frame generation's DLL by
// name, and the DLL search is bin\ by then (app\bin_folder.h); it is loaded by its full path too, before the loader
// asks for it.
std::filesystem::path DllFolder() {
  wchar_t exe[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  return fm4setup::BinFolder(std::filesystem::path(std::wstring(exe, length)).parent_path());
}

constexpr const wchar_t* kLoader = L"amd_fidelityfx_loader_dx12.dll";
constexpr const wchar_t* kFrameGenerationDll = L"amd_fidelityfx_framegeneration_dx12.dll";

void Message(uint32_t type, const wchar_t* message) {
  std::string text;
  for (const wchar_t* c = message; c && *c; ++c) text.push_back(*c < 128 ? char(*c) : '?');
  REXLOG_WARN("[framegen] FSR says ({}): {}", type, text);
}

}  // namespace

struct FsrFrameGen::Impl {
  HMODULE loader = nullptr;
  ffxFunctions ffx = {};
  ComPtr<ID3D12Device> device;
  IDXGISwapChain4* swap_chain = nullptr;  // the proxy (the presenter holds its reference)
  ffxContext context = nullptr;           // frame generation's
  uint32_t width = 0, height = 0, render_width = 0, render_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool hdr10 = false;
  bool context_failed = false;
  // The prepare pass's command lists, one per frame in flight.
  static constexpr uint32_t kLists = 3;
  ComPtr<ID3D12CommandAllocator> allocators[kLists];
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  HANDLE fence_event = nullptr;
  uint64_t fence_values[kLists] = {};
  uint64_t fence_value = 0;
  uint32_t list_index = 0;
  // Frame generation's frame ids: one more for each frame it runs on; a gap resets it.
  uint64_t frame_id = 0;
  bool was_active = false;
  std::atomic<uint32_t> generated{0};
  bool configure_failed_logged = false, prepare_failed_logged = false;

  static ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration* params, void* user) {
    Impl* self = static_cast<Impl*>(user);
    const ffxReturnCode_t result = self->ffx.Dispatch(&self->context, &params->header);
    if (result == FFX_API_RETURN_OK) self->generated.fetch_add(params->numGeneratedFrames);
    return result;
  }

  bool Lists() {
    if (list) return true;
    if (!device) return false;
    for (auto& allocator : allocators) {
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) {
        return false;
      }
    }
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr,
                                         IID_PPV_ARGS(&list))) ||
        FAILED(list->Close()) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
      list.Reset();
      return false;
    }
    fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return true;
  }

  void DestroyContext() {
    if (!context) return;
    // AMD: generation off on the swap chain first (it waits for the work using the context).
    ffxConfigureDescFrameGeneration off = {};
    off.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    off.swapChain = swap_chain;
    off.frameGenerationEnabled = false;
    ffx.Configure(&context, &off.header);
    ffx.DestroyContext(&context, nullptr);
    context = nullptr;
  }

  // Frame generation's context for this swap chain and render size.
  bool Context(uint32_t render_w, uint32_t render_h) {
    if (context && render_w <= render_width && render_h <= render_height) return true;
    if (context_failed || !width || !height) return false;
    DestroyContext();
    ffxCreateContextDescFrameGeneration desc = {};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    // Depth is NDC z with the near plane at 0 (not inverted); the HDR10 picture is PQ.
    desc.flags = hdr10 ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0u;
    desc.displaySize = {width, height};
    desc.maxRenderSize = {std::max(width, render_w), std::max(height, render_h)};
    desc.backBufferFormat = ffxApiGetSurfaceFormatDX12(format);
    ffxCreateContextDescFrameGenerationVersion version = {};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    version.version = FFX_FRAMEGENERATION_VERSION;
    ffxCreateBackendDX12Desc backend = {};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = device.Get();
    desc.header.pNext = &version.header;
    version.header.pNext = &backend.header;
    const ffxReturnCode_t result = ffx.CreateContext(&context, &desc.header, nullptr);
    if (result != FFX_API_RETURN_OK) {
      context = nullptr;
      context_failed = true;
      REXLOG_WARN("[framegen] FSR frame generation's context not made ({}): off", uint32_t(result));
      return false;
    }
    // The SDK's own errors and warnings into the log.
    ffxConfigureDescGlobalDebug1 debug = {};
    debug.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG1;
    debug.fpMessage = &Message;
    debug.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS;
    ffx.Configure(&context, &debug.header);
    render_width = desc.maxRenderSize.width;
    render_height = desc.maxRenderSize.height;
    ffxQueryGetProviderVersion provider = {};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    const char* name = "?";
    if (ffx.Query(&context, &provider.header) == FFX_API_RETURN_OK && provider.versionName) {
      name = provider.versionName;
    }
    REXLOG_INFO("[framegen] FSR frame generation {}: {}x{}, scenes up to {}x{}{}", name, width, height,
                render_width, render_height, hdr10 ? ", HDR10" : "");
    return true;
  }
};

bool FsrFrameGen::Available(std::string* why) {
  std::error_code ec;
  const std::filesystem::path folder = DllFolder();
  if (!std::filesystem::is_regular_file(folder / kLoader, ec) ||
      !std::filesystem::is_regular_file(folder / kFrameGenerationDll, ec)) {
    if (why) *why = "AMD FSR frame generation's files are missing from FM4ever's folder: run FM4ever Setup again.";
    return false;
  }
  return true;
}

HRESULT FsrFrameGen::CreateSwapChain(IDXGIFactory2* factory, ID3D12CommandQueue* queue, HWND hwnd,
                                     const DXGI_SWAP_CHAIN_DESC1& desc, IDXGISwapChain1** out) {
  if (!impl_) impl_ = new Impl();
  Impl& m = *impl_;
  if (!m.loader) {
    // Frame generation's DLL first, so the loader's load of it by name finds this one (it stays loaded).
    LoadLibraryW((DllFolder() / kFrameGenerationDll).c_str());
    m.loader = LoadLibraryW((DllFolder() / kLoader).c_str());
    if (!m.loader) return E_FAIL;
    REXLOG_INFO("[framegen] FSR's loader from {}", fm4setup::PathToUtf8(DllFolder()));
    ffxLoadFunctions(&m.ffx, m.loader);
    if (!m.ffx.CreateContext || !m.ffx.DestroyContext || !m.ffx.Configure || !m.ffx.Dispatch) {
      // Not a loader to keep: the next call loads it again rather than use a missing function.
      REXLOG_WARN("[framegen] FSR's loader lacks its functions");
      FreeLibrary(m.loader);
      m.loader = nullptr;
      m.ffx = {};
      return E_FAIL;
    }
  }
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&m.device)))) return E_FAIL;
  DXGI_SWAP_CHAIN_DESC1 copy = desc;
  IDXGISwapChain4* swap_chain = nullptr;
  ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 create = {};
  create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
  create.swapchain = &swap_chain;
  create.hwnd = hwnd;
  create.desc = &copy;
  create.fullscreenDesc = nullptr;
  create.dxgiFactory = factory;
  create.gameQueue = queue;
  ffxCreateContextDescFrameGenerationSwapChainVersionDX12 version = {};
  version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
  version.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
  create.header.pNext = &version.header;
  ffxContext context = nullptr;
  const ffxReturnCode_t result = m.ffx.CreateContext(&context, &create.header, nullptr);
  if (result != FFX_API_RETURN_OK || !swap_chain) {
    REXLOG_WARN("[framegen] FSR frame generation's swap chain not made ({})", uint32_t(result));
    return E_FAIL;
  }
  swap_chain_context_ = context;
  m.swap_chain = swap_chain;
  m.context_failed = false;
  m.was_active = false;
  *out = swap_chain;  // the presenter takes this reference
  return S_OK;
}

void FsrFrameGen::BeforeSwapChainChange(bool released) {
  if (!impl_) return;
  Impl& m = *impl_;
  m.DestroyContext();
  m.was_active = false;
  if (released && swap_chain_context_) {
    ffxContext context = swap_chain_context_;
    m.ffx.DestroyContext(&context, nullptr);
    swap_chain_context_ = nullptr;
    m.swap_chain = nullptr;
  }
}

void FsrFrameGen::AfterSwapChainChange(uint32_t width, uint32_t height, DXGI_FORMAT format, bool hdr10) {
  if (!impl_) return;
  Impl& m = *impl_;
  m.width = width;
  m.height = height;
  m.format = format;
  m.hdr10 = hdr10;
  m.context_failed = false;
}

bool FsrFrameGen::BeforePresent(Present& p, const renderer::exec::FrameGenInputs* in, double frame_ms) {
  if (!impl_ || !swap_chain_context_) return false;
  Impl& m = *impl_;
  bool active = in && in->depth && in->motion && m.Lists() && m.Context(in->width, in->height);
  if (!m.context) return false;
  // The picture's place in the back buffer (the guest output's rectangle; bars outside it).
  FfxApiRect2D rect = {0, 0, int32_t(p.width), int32_t(p.height)};
  if (p.output_rect[2] > 0 && p.output_rect[3] > 0 && p.output_rect[0] >= 0 && p.output_rect[1] >= 0 &&
      uint32_t(p.output_rect[0] + p.output_rect[2]) <= p.width &&
      uint32_t(p.output_rect[1] + p.output_rect[3]) <= p.height) {
    rect = {p.output_rect[0], p.output_rect[1], p.output_rect[2], p.output_rect[3]};
  }
  const bool reset = !m.was_active || (in && in->reset);
  if (active) ++m.frame_id;
  ffxConfigureDescFrameGeneration config = {};
  config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
  config.swapChain = m.swap_chain;
  config.frameGenerationCallback = &Impl::Generate;
  config.frameGenerationCallbackUserContext = &m;
  config.frameGenerationEnabled = active;
  config.allowAsyncWorkloads = false;  // the game's queue (AMD: less memory; profile before async)
  config.HUDLessColor = active && p.hudless
                            ? ffxApiGetResourceDX12(p.hudless, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ)
                            : ffxApiGetResourceDX12(nullptr);
  config.generationRect = rect;
  config.frameID = m.frame_id;
  if (m.ffx.Configure(&m.context, &config.header) != FFX_API_RETURN_OK) {
    if (!m.configure_failed_logged) {
      m.configure_failed_logged = true;
      REXLOG_WARN("[framegen] FSR frame generation refused its configuration");
    }
    active = false;
  }
  if (active) {
    // The prepare pass on a command list of its own, executed on the present's queue ahead of it.
    const uint32_t slot = m.list_index;
    m.list_index = (m.list_index + 1) % Impl::kLists;
    if (m.fence->GetCompletedValue() < m.fence_values[slot]) {
      m.fence->SetEventOnCompletion(m.fence_values[slot], m.fence_event);
      WaitForSingleObject(m.fence_event, 1000);
    }
    m.allocators[slot]->Reset();
    m.list->Reset(m.allocators[slot].Get(), nullptr);
    ffxDispatchDescFrameGenerationPrepareV2 prepare = {};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.frameID = m.frame_id;
    prepare.flags = 0;
    prepare.commandList = m.list.Get();
    prepare.renderSize = {in->width, in->height};
    prepare.jitterOffset = {in->jitter[0], in->jitter[1]};
    prepare.motionVectorScale = {1.0f, 1.0f};  // pixels, to where the point was the frame before
    prepare.frameTimeDelta = float(frame_ms);
    prepare.reset = reset;
    prepare.cameraNear = in->near_z;
    prepare.cameraFar = in->far_z;
    prepare.cameraFovAngleVertical = in->fov_y;
    prepare.viewSpaceToMetersFactor = 1.0f;  // FM4's world is in metres
    prepare.depth = ffxApiGetResourceDX12(in->depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    prepare.motionVectors = ffxApiGetResourceDX12(in->motion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    for (int i = 0; i < 3; ++i) {
      prepare.cameraPosition[i] = in->position[i];
      prepare.cameraUp[i] = in->up[i];
      prepare.cameraRight[i] = in->right[i];
      prepare.cameraForward[i] = in->forward[i];
    }
    const ffxReturnCode_t result = m.ffx.Dispatch(&m.context, &prepare.header);
    m.list->Close();
    if (result == FFX_API_RETURN_OK) {
      ID3D12CommandList* lists[] = {m.list.Get()};
      p.queue->ExecuteCommandLists(1, lists);
    } else {
      active = false;
      if (!m.prepare_failed_logged) {
        m.prepare_failed_logged = true;
        REXLOG_WARN("[framegen] FSR frame generation's prepare pass failed ({})", uint32_t(result));
      }
    }
    m.fence_values[slot] = ++m.fence_value;
    p.queue->Signal(m.fence.Get(), m.fence_value);
  }
  m.was_active = active;
  // The proxy presents on its own queue and paces the frames: no restart of queued presents.
  p.flags &= ~UINT(DXGI_PRESENT_RESTART);
  return active;
}

uint32_t FsrFrameGen::TakeGenerated() { return impl_ ? impl_->generated.exchange(0) : 0; }

void FsrFrameGen::Shutdown() {
  if (!impl_) return;
  BeforeSwapChainChange(true);
  if (impl_->fence && impl_->fence_value && impl_->fence->GetCompletedValue() < impl_->fence_value) {
    impl_->fence->SetEventOnCompletion(impl_->fence_value, impl_->fence_event);
    WaitForSingleObject(impl_->fence_event, 1000);
  }
  if (impl_->fence_event) CloseHandle(impl_->fence_event);
  delete impl_;
  impl_ = nullptr;
}

}  // namespace fm4::framegen

#else  // !FM4_HAS_FFX_FG: built without the SDK's frame generation headers

namespace fm4::framegen {

bool FsrFrameGen::Available(std::string* why) {
  if (why) *why = "AMD FSR frame generation is not part of this build.";
  return false;
}
HRESULT FsrFrameGen::CreateSwapChain(IDXGIFactory2*, ID3D12CommandQueue*, HWND, const DXGI_SWAP_CHAIN_DESC1&,
                                     IDXGISwapChain1**) {
  return E_NOTIMPL;
}
void FsrFrameGen::BeforeSwapChainChange(bool) {}
void FsrFrameGen::AfterSwapChainChange(uint32_t, uint32_t, DXGI_FORMAT, bool) {}
bool FsrFrameGen::BeforePresent(Present&, const renderer::exec::FrameGenInputs*, double) { return false; }
uint32_t FsrFrameGen::TakeGenerated() { return 0; }
void FsrFrameGen::Shutdown() {}

}  // namespace fm4::framegen

#endif  // FM4_HAS_FFX_FG
