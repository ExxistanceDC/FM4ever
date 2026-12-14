// DLSS (NVIDIA DLSS SDK 310.9, NGX) behind UpscaleBackend (the SDK's licence).
// The static NGX library (nvsdk_ngx_d.lib, linked into the exe) loads NGX Core
// from the driver at run time, and NGX the DLSS model, nvngx_dlss.dll: FM4ever
// ships none - the player's own, in the data root's dlss\ folder
// (SetDlssLocation), which NGX is told about (FeatureCommonInfo's path list).
// The exe starts on any GPU, and DLSS is unavailable without a GeForce RTX GPU
// or the DLL. Render size = output size is DLAA (native anti-aliasing); a larger
// output is DLSS upscaling, with the quality mode nearest to the ratio. DLSS 3.1
// and later has no sharpening of its own: Frame::sharpness is not used. The
// render preset: exec\dlss_preset.h (K on RTX 20 / 30, else the DLL's default).
#include "d3d12/upscale_native.h"
#include "exec/dlss_preset.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#if FM4_HAS_DLSS

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nvsdk_ngx_helpers.h>

#include <fm4setup/dlss.h>
#include <fm4setup/dlss_file.h>
#include <rex/logging.h>

namespace renderer::d3d12 {

namespace {

using Microsoft::WRL::ComPtr;

// NGX wants an application identity: a GUID of FM4ever's own (no NVIDIA application id needed).
constexpr const char* kProjectId = "6c1f6a5e-3b7d-4f2a-9a61-0f4e1b2c7d93";

constexpr D3D12_RESOURCE_STATES kShaderRead =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return b;
}

std::string Describe(const char* what, NVSDK_NGX_Result r) {
  char code[16];
  std::snprintf(code, sizeof(code), "%08X", unsigned(r));
  return std::string(what) + " (" + code + ")";
}

std::wstring ExeFolder() {
  // The buffer grows until the whole name fits (an install path longer than MAX_PATH).
  std::wstring folder(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, folder.data(), DWORD(folder.size()));
    if (length < folder.size() || folder.size() >= 32768) {
      folder.resize(std::min<size_t>(length, folder.size()));
      break;
    }
    folder.resize(folder.size() * 2);
  }
  return folder.substr(0, folder.find_last_of(L"\\/") + 1);
}

// The mode asked for at 1:1 (BASE RESOLUTION FULL): DLAA; with a DLL that has no DLAA (DLSS 2.x
// refuses the value: NVSDK_NGX_Result_FAIL_UnsupportedParameter), the quality mode at
// 1:1 when the startup probe found that it creates.
std::atomic<NVSDK_NGX_PerfQuality_Value> g_one_to_one{NVSDK_NGX_PerfQuality_Value_DLAA};

// The quality mode NGX is told about for this render-to-output ratio (it picks the model's
// settings; any ratio within DLSS's range runs): NVIDIA's ratios are 1.5, 1.72, 2 and 3.
NVSDK_NGX_PerfQuality_Value QualityFor(double ratio) {
  if (ratio <= 1.01) return g_one_to_one.load();
  if (ratio <= 1.62) return NVSDK_NGX_PerfQuality_Value_MaxQuality;
  if (ratio <= 1.86) return NVSDK_NGX_PerfQuality_Value_Balanced;
  if (ratio <= 2.5) return NVSDK_NGX_PerfQuality_Value_MaxPerf;
  return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}

std::string Utf8(const std::filesystem::path& p) { return fm4setup::PathToUtf8(p); }

static_assert(NVSDK_NGX_DLSS_Hint_Render_Preset_K == 11, "exec\\dlss_preset.h numbers the presets A = 1");

// The render preset for features on this device with this DLL (exec\dlss_preset.h): the card's
// class from its adapter's PCI ids.
exec::dlss_preset::Choice PresetChoice(ID3D12Device* device, const std::string& dll_version) {
  exec::dlss_preset::Inputs in;
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter1> adapter;
  DXGI_ADAPTER_DESC1 desc = {};
  if (device && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
      SUCCEEDED(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) &&
      SUCCEEDED(adapter->GetDesc1(&desc))) {
    in.have_ids = true;
    in.vendor_id = desc.VendorId;
    in.device_id = desc.DeviceId;
  }
  in.dll_version = dll_version;
  in.debug_class = FM4_TEST_ENV("FM4_DEBUG_DLSS_GPU_CLASS");
  in.debug_preset = FM4_TEST_ENV("FM4_DEBUG_DLSS_PRESET");
  in.debug_class_name = FM4_TEST_NOTE("FM4_DEBUG_DLSS_GPU_CLASS");
  in.debug_preset_name = FM4_TEST_NOTE("FM4_DEBUG_DLSS_PRESET");
  return exec::dlss_preset::Choose(in);
}

// Where the DLL is looked for (SetDlssLocation; under g_ngx_mutex) and the file found there.
struct NgxLocation {
  bool set = false;
  std::filesystem::path folder, ngx_logs;
  bool exe_fallback = true;
};
struct DlssFile {
  std::filesystem::path path;  // empty: none found
  std::string version;         // its file version ("310.9.1")
};

std::mutex g_ngx_mutex;
NgxLocation g_location;
DlssFile g_file;           // the last ResolveDlssFile's (DlssAvailability)
bool g_file_known = false;
std::string g_loaded_version;  // the copy NGX loaded at the startup probe, when found
// The startup probe's verdict (DlssAvailability): a DLL it refused never gets a backend, so a
// config asking for DLSS runs FSR instead (SceneUpscale::EnsureBackend).
bool g_probe_failed = false;
std::string g_probe_why;
// A probe on another thread not finished yet (DlssProbePending): CreateDlssBackend waits.
bool g_probe_pending = false;
std::condition_variable g_probe_done;

NgxLocation Location() {
  std::lock_guard lock(g_ngx_mutex);
  NgxLocation l = g_location;
  if (!l.set) {
    const std::filesystem::path exe(ExeFolder());
    l.folder = fm4setup::DlssFolder(exe);
    l.ngx_logs = exe / "logs";
  }
  return l;
}

// The DLL: the folder's first, else (exe_fallback) the exe folder's (what builds earlier
// copied there, and development trees). With both, NGX decides which it loads (its own search
// order: the startup probe logs the one it took); a warning says so.
DlssFile ResolveDlssFile(bool log) {
  const NgxLocation l = Location();
  const std::filesystem::path in_folder = l.folder / fm4setup::kDlssFileName;
  const std::filesystem::path beside = std::filesystem::path(ExeFolder()) / fm4setup::kDlssFileName;
  std::error_code ec;
  const bool have_folder = std::filesystem::is_regular_file(in_folder, ec);
  const bool have_beside = std::filesystem::is_regular_file(beside, ec) &&
                           !std::filesystem::equivalent(in_folder, beside, ec);
  if (log && !have_folder && have_beside && !l.exe_fallback) {
    REXLOG_WARN("[upscale] no nvngx_dlss.dll in {} (fm4_dlss_dir); the one beside the exe ({}) is not "
                "used for it, though NGX may still load it itself",
                Utf8(l.folder), Utf8(beside));
  }
  DlssFile f;
  if (have_folder || (have_beside && l.exe_fallback)) {
    f.path = have_folder ? in_folder : beside;
    fm4setup::DlssFileInfo info;
    fm4setup::ReadDlssFileInfo(f.path, &info);
    f.version = info.version;
    if (log) {
      REXLOG_INFO("[upscale] DLSS file: {} (file version {}, {}; NVIDIA's signature is checked by "
                  "NGX when it loads it)",
                  Utf8(f.path), f.version.empty() ? "unreadable" : f.version,
                  info.file_description.empty() ? "no description" : info.file_description);
      if (have_folder && have_beside) {
        // NGX searches the path list before the application's folder, and falls back to the latter
        // when it refuses the former's file (seen with DLLs 2.4.0 to 310.9.16 and a
        // non-NVIDIA DLL in the folder).
        REXLOG_WARN("[upscale] another nvngx_dlss.dll is beside the exe ({}, file version {}), left "
                    "by an older build: NGX takes the one in {} first and this one only when it "
                    "refuses that (the probe below names the copy it loaded); it can be deleted",
                    Utf8(beside), fm4setup::DlssFileVersion(beside), Utf8(l.folder));
      } else if (!have_folder) {
        REXLOG_WARN("[upscale] nvngx_dlss.dll found beside the exe only (an older build's copy, or a "
                    "development tree): FM4ever looks in {} first (FM4ever Setup's DLSS line puts it "
                    "there)",
                    Utf8(l.folder));
      }
    }
  }
  std::lock_guard lock(g_ngx_mutex);
  g_file = f;
  g_file_known = true;
  return f;
}

DlssFile KnownDlssFile() {
  {
    std::lock_guard lock(g_ngx_mutex);
    if (g_file_known) return g_file;
  }
  return ResolveDlssFile(false);
}

// The nvngx_dlss.dll loaded in this process (NGX's choice) and its version; empty when none is.
std::filesystem::path LoadedDlss(std::string* version) {
  HMODULE module = GetModuleHandleW(L"nvngx_dlss.dll");
  if (!module) return {};
  wchar_t path[MAX_PATH * 2] = {};
  const DWORD length = GetModuleFileNameW(module, path, DWORD(std::size(path)));
  if (!length) return {};
  const std::filesystem::path p(std::wstring(path, length));
  if (version) *version = fm4setup::DlssFileVersion(p);
  return p;
}

// NGX is initialised once per process and device, shared by the backends alive at the same time: a
// backend replaced at run time (FSR <-> DLSS) is destroyed once the GPU has run its last
// evaluation, after its successor was made, and must not shut down what the successor
// uses.
int g_ngx_users = 0;
ID3D12Device* g_ngx_device = nullptr;
// FeatureCommonInfo's path list: the DLSS folder, beside NGX's own default (the
// application's folder). NGX keeps pointers into it: alive as long as NGX is.
std::wstring g_search_folder;
const wchar_t* g_search_paths[1] = {};

// The model NGX's log names while a feature is made (exec\dlss_preset.h ModelFromNgxMessage): its
// verbose messages pass through this callback (only at NGX's start and at a feature's creation; nothing per frame),
// and only the one naming the model is kept.
std::mutex g_seen_mutex;
exec::dlss_preset::SeenModel g_seen_model;

void NVSDK_CONV NgxLogMessage(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
  exec::dlss_preset::SeenModel seen;
  if (message && exec::dlss_preset::ModelFromNgxMessage(message, &seen)) {
    std::lock_guard lock(g_seen_mutex);
    g_seen_model = std::move(seen);
  }
}

exec::dlss_preset::SeenModel TakeSeenModel() {
  std::lock_guard lock(g_seen_mutex);
  return std::exchange(g_seen_model, {});
}

NVSDK_NGX_Result NgxAcquire(ID3D12Device* device) {
  const NgxLocation l = Location();
  std::lock_guard lock(g_ngx_mutex);
  if (g_ngx_users == 0) {
    // NGX writes its logs (when the driver has its logging on) into FM4ever's logs folder: in the
    // data root, not beside the exe (which may be read-only in a normal install). Without one (no
    // log in the end-user build: nothing written there), the system's temporary folder.
    std::error_code ec;
    std::filesystem::path logs = l.ngx_logs;
    if (logs.empty() || !std::filesystem::is_directory(logs, ec)) {
      wchar_t temp[MAX_PATH + 1] = {};
      const DWORD n = GetTempPathW(MAX_PATH + 1, temp);
      logs = n ? std::filesystem::path(std::wstring(temp, n)) : std::filesystem::path(ExeFolder());
    }
    g_search_folder = l.folder.wstring();
    g_search_paths[0] = g_search_folder.c_str();
    NVSDK_NGX_FeatureCommonInfo common = {};
    common.PathListInfo.Path = g_search_paths;
    common.PathListInfo.Length = 1;
    common.LoggingInfo.LoggingCallback = NgxLogMessage;
    common.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_VERBOSE;
    // Only to the callback: NGX's own log files (GPU,
    // driver and path details) stay unwritten, as before.
    common.LoggingInfo.DisableOtherLoggingSinks = true;
    const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID(
        kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "FM4ever", logs.c_str(), device, &common,
        NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(r)) return r;
    g_ngx_device = device;
  }
  ++g_ngx_users;
  return NVSDK_NGX_Result_Success;
}

void NgxRelease() {
  std::lock_guard lock(g_ngx_mutex);
  if (--g_ngx_users == 0) {
    NVSDK_NGX_D3D12_Shutdown1(g_ngx_device);
    g_ngx_device = nullptr;
  }
}

class DlssBackend : public UpscaleBackend {
 public:
  explicit DlssBackend(ID3D12Device* device) : device_(device) {}
  // The native frame (upscale_native.h).
  using Frame = NativeFrame;
  ~DlssBackend() override {
    Release(feature_);
    for (auto& retired : retired_features_) Release(retired.first);
    if (caps_) NVSDK_NGX_D3D12_DestroyParameters(caps_);
    if (initialized_) NgxRelease();
  }

  // NGX up and DLSS available on this GPU; else `why`.
  bool Initialize(std::string* why) {
    NVSDK_NGX_Result r = NgxAcquire(device_);
    if (NVSDK_NGX_FAILED(r)) {
      *why = Describe("NGX not initialised (not an NVIDIA GPU or driver?)", r);
      return false;
    }
    initialized_ = true;
    r = NVSDK_NGX_D3D12_GetCapabilityParameters(&caps_);
    if (NVSDK_NGX_FAILED(r) || !caps_) {
      *why = Describe("no NGX capability parameters", r);
      return false;
    }
    int available = 0, needs_driver = 0;
    unsigned int major = 0, minor = 0;
    NVSDK_NGX_Parameter_GetI(caps_, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    NVSDK_NGX_Parameter_GetI(caps_, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver,
                             &needs_driver);
    if (!available) {
      if (needs_driver) {
        NVSDK_NGX_Parameter_GetUI(caps_, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor,
                                  &major);
        NVSDK_NGX_Parameter_GetUI(caps_, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor,
                                  &minor);
        *why = "DLSS needs NVIDIA driver " + std::to_string(major) + "." + std::to_string(minor) +
               " or newer";
      } else {
        *why = "NGX reports DLSS unavailable (a GeForce RTX GPU, and an NVIDIA-signed "
               "nvngx_dlss.dll NGX can load)";
      }
      return false;
    }
    return true;
  }

  // The startup probe: a feature of each kind the game creates - upscaling 2x and DLAA
  // (1:1) - made and released on a queue of its own, so a DLL that cannot (too old for the NGX SDK's
  // requests, a foreign file NGX refused) is not offered. Also names the DLL NGX loaded.
  bool Probe(std::string* why, std::filesystem::path* loaded, std::string* loaded_version) {
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    const D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT};
    if (FAILED(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
        FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
        FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                          IID_PPV_ARGS(&list))) ||
        FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
      *why = "no command list for the DLSS probe";
      return false;
    }
    struct Test {
      const char* what;
      uint32_t width, height;
    } tests[] = {{"upscaling 640x360 -> 1280x720", 640, 360}, {"DLAA 1280x720", 1280, 720}};
    Feature made[2];
    bool ok = true;
    g_one_to_one = NVSDK_NGX_PerfQuality_Value_DLAA;
    for (size_t i = 0; i < 2 && ok; ++i) {
      Frame f;
      f.width = tests[i].width;
      f.height = tests[i].height;
      f.output_width = 1280;
      f.output_height = 720;
      f.depth_inverted = true;  // FM4's scene is reverse-Z
      if (CreateFeature(list.Get(), f, &made[i], why)) continue;
      if (i == 1) {
        // No DLAA in this DLL (DLSS 2.x): its quality mode at 1:1 instead, if it takes that.
        const std::string dlaa_why = *why;
        g_one_to_one = NVSDK_NGX_PerfQuality_Value_MaxQuality;
        if (CreateFeature(list.Get(), f, &made[i], why)) {
          REXLOG_INFO("[upscale] DLSS probe: no DLAA in this DLL ({}); BASE RESOLUTION FULL uses its "
                      "quality mode at 1:1",
                      dlaa_why);
          continue;
        }
        g_one_to_one = NVSDK_NGX_PerfQuality_Value_DLAA;
        *why = dlaa_why + "; quality mode at 1:1: " + *why;
      }
      *why = std::string(tests[i].what) + ": " + *why;
      ok = false;
    }
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), 1);
    if (fence->GetCompletedValue() < 1) {
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event) {
        fence->SetEventOnCompletion(1, event);
        WaitForSingleObject(event, 10000);
        CloseHandle(event);
      }
    }
    *loaded = LoadedDlss(loaded_version);
    for (Feature& f : made) Release(f);
    return ok;
  }

  bool Failed() const override { return failed_.load(std::memory_order_relaxed); }

  const char* name() const override { return name_.c_str(); }

  bool Evaluate(gfx::CommandSink& sink, const UpscaleBackend::Frame& frame) override {
    ID3D12GraphicsCommandList* list = NativeList(sink);
    const Frame f(frame);
    ++evaluations_;
    // Features replaced a while ago (FeatureFor): the GPU is long done with them.
    while (!retired_features_.empty() && evaluations_ - retired_features_.front().second > 600) {
      Release(retired_features_.front().first);
      retired_features_.erase(retired_features_.begin());
    }
    Feature* feature = FeatureFor(list, f);
    if (!feature || !EnsureColorCopy(f)) return false;
    // DLSS reads typed resources in NON_PIXEL_SHADER_RESOURCE: the colour copied to a typed
    // texture (the render target is typeless), the others moved to that state and back.
    D3D12_RESOURCE_BARRIER before[4] = {
        Transition(f.color, kShaderRead, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Transition(color_copy_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_COPY_DEST),
        Transition(f.depth, kShaderRead, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        Transition(f.motion, kShaderRead, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
    list->ResourceBarrier(4, before);
    D3D12_TEXTURE_COPY_LOCATION dest = {color_copy_.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION source = {f.color, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_BOX box = {0, 0, 0, f.width, f.height, 1};
    list->CopyTextureRegion(&dest, 0, 0, 0, &source, &box);
    D3D12_RESOURCE_BARRIER copied[2] = {
        Transition(f.color, D3D12_RESOURCE_STATE_COPY_SOURCE, kShaderRead),
        Transition(color_copy_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
    list->ResourceBarrier(2, copied);

    // Transparent effects without motion of their own: DLSS biases towards this image's
    // colour there. (kAuto's mask is FSR's to generate: none here.)
    ID3D12Resource* const bias = f.opaque ? nullptr : f.reactive;
    if (bias) {
      const D3D12_RESOURCE_BARRIER to_read =
          Transition(bias, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      list->ResourceBarrier(1, &to_read);
    }
    NVSDK_NGX_D3D12_DLSS_Eval_Params e = {};
    e.pInBiasCurrentColorMask = bias;
    e.Feature.pInColor = color_copy_.Get();
    e.Feature.pInOutput = f.output;
    e.pInDepth = f.depth;
    e.pInMotionVectors = f.motion;
    // The projection was offset by (+2 jx / w, -2 jy / h): pass (jx, jy). Motion vectors in pixels.
    e.InJitterOffsetX = f.jitter_x;
    e.InJitterOffsetY = f.jitter_y;
    e.InRenderSubrectDimensions = {f.width, f.height};
    e.InReset = (f.reset || feature->fresh) ? 1 : 0;
    e.InMVScaleX = 1.0f;
    e.InMVScaleY = 1.0f;
    e.InPreExposure = 1.0f;
    e.InExposureScale = 1.0f;
    e.InFrameTimeDeltaInMsec = f.frame_ms;
    feature->fresh = false;
    const NVSDK_NGX_Result r = NGX_D3D12_EVALUATE_DLSS_EXT(list, feature->handle, feature->params, &e);
    D3D12_RESOURCE_BARRIER after[2] = {
        Transition(f.depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderRead),
        Transition(f.motion, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderRead)};
    list->ResourceBarrier(2, after);
    if (bias) {
      const D3D12_RESOURCE_BARRIER back =
          Transition(bias, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      list->ResourceBarrier(1, &back);
    }
    if (NVSDK_NGX_FAILED(r)) {
      if (!evaluate_failed_logged_) {
        evaluate_failed_logged_ = true;
        REXLOG_WARN("[upscale] DLSS evaluation failed ({:08X})", uint32_t(r));
      }
      failed_ = true;
      return false;
    }
    return true;
  }

  void set_version(const std::string& version) {
    if (!version.empty()) name_ = "DLSS " + version;
  }

  // The render preset every feature asks for in every quality mode (PresetChoice); 0: none.
  void set_preset(unsigned value) { preset_ = value; }

 private:
  struct Feature {
    NVSDK_NGX_Handle* handle = nullptr;
    NVSDK_NGX_Parameter* params = nullptr;
    uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
    bool inverted = false;
    bool fresh = true;
  };

  // The DLSS feature at this size, created on the list (NGX records into it).
  Feature* FeatureFor(ID3D12GraphicsCommandList* list, const Frame& f) {
    Feature& feature = feature_;
    if (feature.handle && feature.width == f.width && feature.height == f.height &&
        feature.output_width == f.output_width && feature.output_height == f.output_height &&
        feature.inverted == f.depth_inverted) {
      return &feature;
    }
    // A size change: the old feature released once the GPU is long done with it. ReleaseFeature
    // deletes NGX's resources at once (the debug layer's error #921 on an 'nv.ngx.dlss.resource'
    // still in a list to run), and the last evaluation may not have run yet.
    if (feature.handle) {
      retired_features_.push_back({feature, evaluations_});
      feature = {};
    }
    Release(feature);
    if (create_failed_) return nullptr;
    std::string why;
    if (!CreateFeature(list, f, &feature, &why)) {
      create_failed_ = true;
      failed_ = true;
      REXLOG_WARN("[upscale] {}: DLSS off", why);
      return nullptr;
    }
    const bool dlaa = g_one_to_one.load() == NVSDK_NGX_PerfQuality_Value_DLAA;
    REXLOG_INFO("[upscale] {}{}: feature {}x{} -> {}x{}{}", name_,
                f.output_width == f.width ? (dlaa ? " (DLAA)" : " (1:1, quality mode)") : "", f.width,
                f.height, f.output_width,
                f.output_height, f.depth_inverted ? ", reverse-Z" : "");
    return &feature;
  }

  // A DLSS feature for these sizes recorded into `list` (the game's requests: the preset of
  // set_preset, none unless exec\dlss_preset.h asks for one).
  bool CreateFeature(ID3D12GraphicsCommandList* list, const Frame& f, Feature* feature, std::string* why) {
    *feature = {};
    if (NVSDK_NGX_FAILED(NVSDK_NGX_D3D12_AllocateParameters(&feature->params))) {
      *why = "no NGX parameters";
      return false;
    }
    NVSDK_NGX_Parameter_SetUI(feature->params, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    if (preset_) {
      for (const char* mode : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
                               NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
                               NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
                               NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
                               NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance}) {
        NVSDK_NGX_Parameter_SetUI(feature->params, mode, preset_);
      }
    }
    NVSDK_NGX_DLSS_Create_Params create = {};
    create.Feature.InWidth = f.width;
    create.Feature.InHeight = f.height;
    create.Feature.InTargetWidth = f.output_width;
    create.Feature.InTargetHeight = f.output_height;
    // Per axis on average: the render and output shapes can differ (BASE RESOLUTION at unequal
    // scales).
    const double ratio = std::sqrt(double(f.output_width) * double(f.output_height) /
                                   (double(f.width) * double(f.height)));
    create.Feature.InPerfQualityValue = QualityFor(ratio);
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
                                  NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                  NVSDK_NGX_DLSS_Feature_Flags_AutoExposure |
                                  (f.depth_inverted ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
    TakeSeenModel();
    const NVSDK_NGX_Result r =
        NGX_D3D12_CREATE_DLSS_EXT(list, 1, 1, &feature->handle, feature->params, &create);
    if (NVSDK_NGX_FAILED(r) || !feature->handle) {
      *why = Describe("DLSS feature not created", r);
      Release(*feature);
      return false;
    }
    REXLOG_INFO("[upscale] {}", exec::dlss_preset::ModelLine(TakeSeenModel(), preset_ ? char('A' + preset_ - 1) : 0,
                                                             unsigned(create.Feature.InPerfQualityValue)));
    feature->width = f.width;
    feature->height = f.height;
    feature->output_width = f.output_width;
    feature->output_height = f.output_height;
    feature->inverted = f.depth_inverted;
    feature->fresh = true;
    return true;
  }

  void Release(Feature& f) {
    if (f.handle) NVSDK_NGX_D3D12_ReleaseFeature(f.handle);
    if (f.params) NVSDK_NGX_D3D12_DestroyParameters(f.params);
    f = {};
  }

  // A typed copy of the colour (the colour's format at the render size, NON_PIXEL_SHADER_RESOURCE
  // when idle).
  bool EnsureColorCopy(const Frame& f) {
    if (color_copy_ && copy_width_ == f.width && copy_height_ == f.height) return true;
    if (color_copy_) retired_.push_back(std::move(color_copy_));
    if (retired_.size() > 4) retired_.erase(retired_.begin());
    const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = f.width;
    desc.Height = f.height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = f.color_format;
    desc.SampleDesc.Count = 1;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                nullptr, IID_PPV_ARGS(&color_copy_)))) {
      return false;
    }
    copy_width_ = f.width;
    copy_height_ = f.height;
    return true;
  }

  ID3D12Device* device_;
  bool initialized_ = false;
  NVSDK_NGX_Parameter* caps_ = nullptr;
  Feature feature_;
  // Features replaced at a size change, with the evaluation count then.
  std::vector<std::pair<Feature, uint64_t>> retired_features_;
  uint64_t evaluations_ = 0;
  ComPtr<ID3D12Resource> color_copy_;
  std::vector<ComPtr<ID3D12Resource>> retired_;
  uint32_t copy_width_ = 0, copy_height_ = 0;
  std::string name_ = "DLSS";
  unsigned preset_ = 0;  // NVSDK_NGX_DLSS_Hint_Render_Preset; 0: the DLL's default
  bool create_failed_ = false, evaluate_failed_logged_ = false;
  std::atomic<bool> failed_{false};  // set on the recording worker, read on the GPU thread
};

}  // namespace

}  // namespace renderer::d3d12

// The upscaler front end's entry points (exec\upscale.h), on this backend.
namespace renderer::exec {
using namespace d3d12;

void SetDlssLocation(const std::filesystem::path& folder, const std::filesystem::path& ngx_logs,
                     bool exe_fallback) {
  std::lock_guard lock(g_ngx_mutex);
  g_location.set = true;
  g_location.folder = folder;
  g_location.ngx_logs = ngx_logs;
  g_location.exe_fallback = exe_fallback;
  g_file_known = false;
}

void DlssProbePending() {
  std::lock_guard lock(g_ngx_mutex);
  g_probe_pending = true;
}

namespace {

DlssInfo DlssProbe(gfx::Device& gfx_device);

}  // namespace

DlssLocation CurrentDlssLocation() {
  const NgxLocation l = Location();
  return {l.folder, l.ngx_logs, l.exe_fallback};
}

DlssInfo DlssAvailability(gfx::Device& gfx_device) {
  // A Vulkan device (GRAPHICS API Vulkan): the Vulkan backend's DLSS.
  DlssInfo info = gfx_device.api() == gfx::Api::kVulkan ? VulkanDlssAvailability(gfx_device) : DlssProbe(gfx_device);
  {
    std::lock_guard lock(g_ngx_mutex);
    g_probe_pending = false;
  }
  g_probe_done.notify_all();
  return info;
}

namespace {

DlssInfo DlssProbe(gfx::Device& gfx_device) {
  DlssInfo info;
  if (gfx_device.api() != gfx::Api::kD3D12) {
    info.why = "needs Direct3D 12";  // (Vulkan: DlssAvailability hands it to the Vulkan backend)
    return info;
  }
  ID3D12Device* device = NativeDevice(gfx_device);
  const DlssFile file = ResolveDlssFile(true);
  if (file.path.empty()) {
    info.why = "no nvngx_dlss.dll in " + Utf8(Location().folder) +
               " (FM4ever ships none: the player's own, through FM4ever Setup's DLSS line)";
    return info;
  }
  info.version = file.version;
  // A throwaway NGX session: the capability query needs the device; the backend makes its own. Its
  // features ask for the preset the game's will (the file found's version: NGX has not loaded it yet).
  DlssBackend probe(device);
  probe.set_preset(PresetChoice(device, file.version).value());
  if (!probe.Initialize(&info.why)) return info;
  std::filesystem::path loaded;
  std::string loaded_version;
  const bool created = probe.Probe(&info.why, &loaded, &loaded_version);
  if (!loaded.empty()) {
    REXLOG_INFO("[upscale] NGX loaded {} (file version {})", Utf8(loaded), loaded_version);
    std::error_code ec;
    if (!std::filesystem::equivalent(loaded, file.path, ec)) {
      REXLOG_WARN("[upscale] that is not the file found ({}): UPSCALING is named after the one "
                  "loaded", Utf8(file.path));
    }
    if (!loaded_version.empty()) info.version = loaded_version;
  }
  if (!created) info.why = "this DLL could not create a DLSS feature: " + info.why;
  {
    std::lock_guard lock(g_ngx_mutex);
    g_loaded_version = loaded.empty() ? std::string() : loaded_version;
    g_probe_failed = !created;
    g_probe_why = created ? std::string() : info.why;
  }
  if (!created) return info;
  REXLOG_INFO("[upscale] DLSS probe: an upscaling and a 1:1 feature created");
  info.available = true;
  return info;
}

}  // namespace

std::unique_ptr<UpscaleBackend> CreateDlssBackend(gfx::Device& gfx_device, std::string* why) {
  {
    // The probe's verdict first, when it still runs on its own thread.
    std::unique_lock lock(g_ngx_mutex);
    g_probe_done.wait(lock, [] { return !g_probe_pending; });
  }
  if (gfx_device.api() == gfx::Api::kVulkan) return CreateVulkanDlssBackend(gfx_device, why);
  if (gfx_device.api() != gfx::Api::kD3D12) {
    if (why) *why = "needs Direct3D 12 or Vulkan";
    return nullptr;
  }
  ID3D12Device* device = NativeDevice(gfx_device);
  const DlssFile file = KnownDlssFile();
  if (file.path.empty()) {
    if (why) *why = "no nvngx_dlss.dll in " + Utf8(Location().folder);
    return nullptr;
  }
  {
    std::lock_guard lock(g_ngx_mutex);
    if (g_probe_failed) {
      if (why) *why = g_probe_why;
      return nullptr;
    }
  }
  auto backend = std::make_unique<DlssBackend>(device);
  std::string reason;
  if (!backend->Initialize(&reason)) {
    if (why) *why = reason;
    return nullptr;
  }
  std::string version = file.version;
  {
    std::lock_guard lock(g_ngx_mutex);
    if (!g_loaded_version.empty()) version = g_loaded_version;
  }
  backend->set_version(version);
  const exec::dlss_preset::Choice preset = PresetChoice(device, version);
  REXLOG_INFO("[upscale] {}", preset.log);
  backend->set_preset(preset.value());
  return backend;
}

}  // namespace renderer::exec

#else  // !FM4_HAS_DLSS

namespace renderer::exec {

void SetDlssLocation(const std::filesystem::path&, const std::filesystem::path&, bool) {}

DlssLocation CurrentDlssLocation() { return {}; }

DlssInfo DlssAvailability(gfx::Device& device) {
  (void)device;
  DlssInfo info;
  info.why = "built without the DLSS SDK (Tools\\dlss)";
  return info;
}

void DlssProbePending() {}

std::unique_ptr<UpscaleBackend> CreateDlssBackend(gfx::Device& device, std::string* why) {
  (void)device;
  if (why) *why = "built without the DLSS SDK (Tools\\dlss)";
  return nullptr;
}

}  // namespace renderer::exec

#endif  // FM4_HAS_DLSS
