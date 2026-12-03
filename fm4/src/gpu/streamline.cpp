// NVIDIA Streamline in FM4ever: loading, the device, Reflex and the latency markers
// (gpu\streamline.h). NVIDIA's guides followed:, ProgrammingGuideManualHooking.md,
// ProgrammingGuideReflex.md and ProgrammingGuidePCL.md of Streamline v2.14.1 (Tools\streamline\docs).
#include "gpu/streamline.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <chrono>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include <wrl/client.h>

#include <fm4setup/dlss.h>
#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

#include "app/install_paths.h"
#include "app/path_text.h"

REXCVAR_DEFINE_BOOL(fm4_streamline, true, "FM4",
                    "NVIDIA Streamline on NVIDIA GPUs: LOW LATENCY (Reflex) and DLSS frame "
                    "generation. false: never loaded")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_streamline_log, false, "FM4",
                    "Test aid: Streamline's own verbose log, sl.log in the logs folder")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif
REXCVAR_DECLARE(std::string, fm4_dlss_dir);  // gpu\shadow_capture.cpp
REXCVAR_DECLARE(std::string, log_file);

namespace fm4::streamline {

namespace {

// FM4ever's NGX project (renderer\d3d12\upscale_dlss.cpp kProjectId): Streamline initialises NGX for
// frame generation with it, beside FM4ever's own NGX for DLSS upscaling.
constexpr const char* kProjectId = "6c1f6a5e-3b7d-4f2a-9a61-0f4e1b2c7d93";

struct Core {
  PFun_slInit* init = nullptr;
  PFun_slShutdown* shutdown = nullptr;
  PFun_slSetD3DDevice* set_d3d_device = nullptr;
  PFun_slIsFeatureSupported* is_feature_supported = nullptr;
  PFun_slIsFeatureLoaded* is_feature_loaded = nullptr;
  PFun_slGetFeatureFunction* get_feature_function = nullptr;
  PFun_slGetFeatureVersion* get_feature_version = nullptr;
};

HMODULE g_module = nullptr;
Core g_core;
Api g_api;
PFun_slReflexSetOptions* g_reflex_set_options = nullptr;
PFun_slReflexGetState* g_reflex_get_state = nullptr;
PFun_slReflexSleep* g_reflex_sleep = nullptr;
PFun_slPCLSetMarker* g_pcl_set_marker = nullptr;

std::atomic<bool> g_loaded{false}, g_device_set{false};
std::atomic<bool> g_low_latency{false};
std::atomic<int> g_reflex_mode{-1};  // applied (-1: never)
uint32_t g_reflex_limit_us = 0;      // its frame limit applied (present thread)
FrameGenSupport g_framegen;
std::mutex g_framegen_mutex;  // g_framegen
std::mutex g_mutex;           // Initialize / SetDevice / LoadFrameGeneration / Shutdown
// The calls other threads make (the latency markers, Reflex's sleep) against a restart or the
// shutdown: shared by them (skipped while it is held), held alone by those.
std::shared_mutex g_calls;
// The paths Streamline searches (they must outlive slInit's preferences: it keeps pointers).
std::wstring g_dlss_folder, g_bin_folder, g_logs_folder;
const wchar_t* g_plugin_paths[2] = {};
std::vector<sl::Feature> g_features;

template <typename T>
bool Load(const char* name, T*& out) {
  out = reinterpret_cast<T*>(GetProcAddress(g_module, name));
  return out != nullptr;
}

template <typename T>
bool Feature(sl::Feature feature, const char* name, T*& out) {
  void* function = nullptr;
  if (!g_core.get_feature_function ||
      g_core.get_feature_function(feature, name, function) != sl::Result::eOk) {
    out = nullptr;
    return false;
  }
  out = reinterpret_cast<T*>(function);
  return true;
}

// Streamline's messages into FM4ever's log: warnings and errors as such; its information only
// with the test aid's verbose log (its own file then has it all).
void OnLog(sl::LogType type, const char* message) {
  std::string text = message ? message : "";
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
  switch (type) {
    case sl::LogType::eError:
      REXLOG_ERROR("[streamline] {}", text);
      break;
    case sl::LogType::eWarn:
      REXLOG_WARN("[streamline] {}", text);
      break;
    default:
      REXLOG_DEBUG("[streamline] {}", text);
      break;
  }
}

// An NVIDIA GPU among the adapters (DXGI, no device; manual hooking allows DXGI before slInit).
bool HasNvidiaGpu() {
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
    DXGI_ADAPTER_DESC1 desc;
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
        desc.VendorId == 0x10DE) {
      return true;
    }
    adapter.Reset();
  }
  return false;
}

const char* ResultName(sl::Result r) {
  switch (r) {
    case sl::Result::eOk: return "ok";
    case sl::Result::eErrorIO: return "I/O error";
    case sl::Result::eErrorDriverOutOfDate: return "the driver is too old";
    case sl::Result::eErrorOSOutOfDate: return "Windows is too old";
    case sl::Result::eErrorOSDisabledHWS: return "hardware-accelerated GPU scheduling is off";
    case sl::Result::eErrorDeviceNotCreated: return "no device";
    case sl::Result::eErrorNoSupportedAdapterFound: return "no supported GPU";
    case sl::Result::eErrorAdapterNotSupported: return "this GPU does not support it";
    case sl::Result::eErrorNoPlugins: return "no plugins";
    case sl::Result::eErrorVulkanAPI: return "Vulkan error";
    case sl::Result::eErrorDXGIAPI: return "DXGI error";
    case sl::Result::eErrorD3DAPI: return "Direct3D error";
    case sl::Result::eErrorNRDAPI: return "NRD error";
    case sl::Result::eErrorNVAPI: return "NVAPI error";
    case sl::Result::eErrorReflexAPI: return "Reflex error";
    case sl::Result::eErrorNGXFailed: return "NGX failed";
    case sl::Result::eErrorJSONParsing: return "JSON error";
    case sl::Result::eErrorMissingProxy: return "a proxy is missing";
    case sl::Result::eErrorMissingResourceState: return "a resource state is missing";
    case sl::Result::eErrorInvalidIntegration: return "invalid integration";
    case sl::Result::eErrorMissingInputParameter: return "an input is missing";
    case sl::Result::eErrorNotInitialized: return "not initialised";
    case sl::Result::eErrorComputeFailed: return "compute failed";
    case sl::Result::eErrorInitNotCalled: return "slInit not called";
    case sl::Result::eErrorExceptionHandler: return "exception";
    case sl::Result::eErrorInvalidParameter: return "invalid parameter";
    case sl::Result::eErrorMissingConstants: return "constants missing";
    case sl::Result::eErrorDuplicatedConstants: return "constants given twice";
    case sl::Result::eErrorMissingOrInvalidAPI: return "API missing or invalid";
    case sl::Result::eErrorCommonConstantsMissing: return "common constants missing";
    case sl::Result::eErrorUnsupportedInterface: return "unsupported interface";
    case sl::Result::eErrorFeatureMissing: return "the feature is not there";
    case sl::Result::eErrorFeatureNotSupported: return "the feature is not supported";
    case sl::Result::eErrorFeatureMissingHooks: return "the feature's hooks are missing";
    case sl::Result::eErrorFeatureFailedToLoad: return "the feature failed to load";
    case sl::Result::eErrorFeatureWrongPriority: return "wrong feature priority";
    case sl::Result::eErrorFeatureMissingDependency: return "a feature dependency is missing";
    case sl::Result::eErrorFeatureManagerInvalidState: return "feature manager in an invalid state";
    case sl::Result::eErrorInvalidState: return "invalid state";
    case sl::Result::eWarnOutOfVRAM: return "out of video memory";
    default: return "error";
  }
}

void SetFrameGen(const FrameGenSupport& support) {
  std::lock_guard lock(g_framegen_mutex);
  g_framegen = support;
}

// slInit (g_mutex held): Reflex and the markers, and DLSS frame generation's plugin with
// `frame_generation`.
bool Start(bool frame_generation) {
  FrameGenSupport support = FrameGen();
  g_features = {sl::kFeatureReflex, sl::kFeaturePCL};
  if (frame_generation) g_features.push_back(sl::kFeatureDLSS_G);

  sl::Preferences pref{};
  pref.showConsole = false;
  pref.logLevel = sl::LogLevel::eDefault;
  pref.logMessageCallback = OnLog;
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_streamline_log)) {
    pref.logLevel = sl::LogLevel::eVerbose;
    g_logs_folder = fm4::install_paths::LogsDir(REXCVAR_GET(log_file)).wstring();
    pref.pathToLogsAndData = g_logs_folder.c_str();
  }
#endif
  // Without frame generation bin\ alone: Streamline loads every sl.*.dll it
  // finds and asks it its requirements before it drops the ones not
  // requested, and sl.dlss_g's own (NGX's, through sl.common) cost ~1.7 s at
  // slInit and leave sl.common starting NGX on the device (~2.5 s, measured).
  pref.pathsToPlugins = frame_generation ? g_plugin_paths : g_plugin_paths + 1;
  pref.numPathsToPlugins = frame_generation ? 2 : 1;
  // Manual hooking (only the presenter's swap chain goes through Streamline), no command list state
  // tracking, frame-based tags; no over-the-air updates (FM4ever's build never runs the updater).
  pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking |
               sl::PreferenceFlags::eUseFrameBasedResourceTagging |
               sl::PreferenceFlags::eDisableDebugText;
  pref.featuresToLoad = g_features.data();
  pref.numFeaturesToLoad = uint32_t(g_features.size());
  pref.engine = sl::EngineType::eCustom;
  pref.engineVersion = "FM4ever";
  pref.projectId = kProjectId;
  pref.renderAPI = sl::RenderAPI::eD3D12;
  const sl::Result result = g_core.init(pref, sl::kSDKVersion);
  if (result != sl::Result::eOk) {
    REXLOG_WARN("[streamline] could not start: {} ({})", ResultName(result), int(result));
    return false;
  }
  g_loaded.store(true);
  support.tried = frame_generation;
  support.supported = false;
  SetFrameGen(support);
  return true;
}

// slSetD3DDevice (g_mutex held): the plugins start on the device.
bool SetDeviceLocked(ID3D12Device* device) {
  if (!g_loaded.load() || !device) return false;
  if (g_device_set.load()) return true;
  const sl::Result result = g_core.set_d3d_device(device);
  if (result != sl::Result::eOk) {
    REXLOG_WARN("[streamline] the device was not taken: {} ({})", ResultName(result), int(result));
    return false;
  }
  g_device_set.store(true);
  const LUID luid = device->GetAdapterLuid();
  sl::AdapterInfo adapter{};
  adapter.deviceLUID = reinterpret_cast<uint8_t*>(const_cast<LUID*>(&luid));
  adapter.deviceLUIDSizeInBytes = sizeof(LUID);
  // Reflex and the markers.
  Feature(sl::kFeatureReflex, "slReflexSetOptions", g_reflex_set_options);
  Feature(sl::kFeatureReflex, "slReflexGetState", g_reflex_get_state);
  Feature(sl::kFeatureReflex, "slReflexSleep", g_reflex_sleep);
  Feature(sl::kFeaturePCL, "slPCLSetMarker", g_pcl_set_marker);
  bool low_latency = false;
  if (g_reflex_get_state && g_core.is_feature_supported(sl::kFeatureReflex, adapter) == sl::Result::eOk) {
    sl::ReflexState state{};
    low_latency = g_reflex_get_state(state) == sl::Result::eOk && state.lowLatencyAvailable;
  }
  g_low_latency.store(low_latency && g_reflex_set_options && g_reflex_sleep);
  // DLSS frame generation, when requested at slInit.
  FrameGenSupport support = FrameGen();
  if (support.tried) {
    const sl::Result supported = g_core.is_feature_supported(sl::kFeatureDLSS_G, adapter);
    bool loaded = false;
    g_core.is_feature_loaded(sl::kFeatureDLSS_G, loaded);
    Feature(sl::kFeatureDLSS_G, "slDLSSGSetOptions", g_api.dlssg_set_options);
    Feature(sl::kFeatureDLSS_G, "slDLSSGGetState", g_api.dlssg_get_state);
    support.supported = supported == sl::Result::eOk && loaded && g_api.dlssg_set_options &&
                        g_api.dlssg_get_state;
    if (!support.supported) {
      support.why = supported != sl::Result::eOk ? ResultName(supported)
                                                 : "NVIDIA's frame-generation plugin did not load";
    }
    SetFrameGen(support);
    sl::FeatureVersion version{};
    g_core.get_feature_version(sl::kFeatureDLSS_G, version);
    REXLOG_INFO("[streamline] DLSS frame generation: {} (plugin {}, model {})",
                support.supported ? "supported" : support.why, version.versionSL.toStr(),
                version.versionNGX.toStr());
  }
  REXLOG_INFO("[streamline] on the device; low latency {}", g_low_latency.load() ? "available" : "not available");
  return true;
}

// slShutdown (g_mutex and g_calls held alone): every pointer into the plugins let go.
void StopLocked() {
  if (!g_loaded.exchange(false)) return;
  g_device_set.store(false);
  g_low_latency.store(false);
  g_reflex_set_options = nullptr;
  g_reflex_get_state = nullptr;
  g_reflex_sleep = nullptr;
  g_pcl_set_marker = nullptr;
  g_api.dlssg_set_options = nullptr;
  g_api.dlssg_get_state = nullptr;
  g_reflex_mode.store(-1);
  g_reflex_limit_us = 0;
  const sl::Result result = g_core.shutdown();
  REXLOG_INFO("[streamline] shut down ({})", ResultName(result));
}

}  // namespace

void Initialize(bool frame_generation) {
  std::lock_guard lock(g_mutex);
  if (g_module || !REXCVAR_GET(fm4_streamline)) return;
  const std::filesystem::path exe = rex::filesystem::GetExecutableFolder();
  // FM4ever's own Streamline DLLs are in bin\ beside the exe (fm4setup::BinFolder).
  const std::filesystem::path bin = fm4setup::BinFolder(exe);
  const std::filesystem::path interposer = bin / "sl.interposer.dll";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(interposer, ec)) {
    REXLOG_INFO("[streamline] not in this build (no {})", fm4::PathText(interposer));
    return;
  }
  if (!HasNvidiaGpu()) {
    REXLOG_INFO("[streamline] no NVIDIA GPU: low latency and DLSS frame generation are not offered");
    return;
  }
  // FM4ever's own build, by its full path (the folder's other copies never load: the plugins come
  // from the paths below).
  g_module = LoadLibraryExW(interposer.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!g_module) {
    REXLOG_WARN("[streamline] {} could not be loaded (error {})", fm4::PathText(interposer), GetLastError());
    return;
  }
  if (!Load("slInit", g_core.init) || !Load("slShutdown", g_core.shutdown) ||
      !Load("slSetD3DDevice", g_core.set_d3d_device) ||
      !Load("slIsFeatureSupported", g_core.is_feature_supported) ||
      !Load("slIsFeatureLoaded", g_core.is_feature_loaded) ||
      !Load("slGetFeatureFunction", g_core.get_feature_function) ||
      !Load("slGetFeatureVersion", g_core.get_feature_version) ||
      !Load("slSetFeatureLoaded", g_api.set_feature_loaded) ||
      !Load("slUpgradeInterface", g_api.upgrade_interface) ||
      !Load("slGetNewFrameToken", g_api.get_new_frame_token) ||
      !Load("slSetConstants", g_api.set_constants) ||
      !Load("slSetTagForFrame", g_api.set_tag_for_frame) ||
      !Load("slFreeResources", g_api.free_resources)) {
    REXLOG_WARN("[streamline] {} lacks Streamline's functions", fm4::PathText(interposer));
    FreeLibrary(g_module);
    g_module = nullptr;
    g_core = {};
    g_api = {};
    return;
  }
  // Where the plugins are: the player's NVIDIA files (the frame-generation plugin, sl.dlss_g.dll,
  // and its model) in the DLSS folder, FM4ever's own in bin\. NGX looks for the model in the first
  // and keeps its data there.
  g_dlss_folder = fm4setup::DlssFolder(exe, REXCVAR_GET(fm4_dlss_dir)).wstring();
  g_bin_folder = bin.wstring();
  g_plugin_paths[0] = g_dlss_folder.c_str();
  g_plugin_paths[1] = g_bin_folder.c_str();
  FrameGenSupport support;
  support.plugin = std::filesystem::is_regular_file(
      std::filesystem::path(g_dlss_folder) / "sl.dlss_g.dll", ec);
  if (!support.plugin) support.why = "NVIDIA's frame-generation files are not set up";
  SetFrameGen(support);
  // Frame generation's plugin only when it runs from the start: else at the first swap chain made
  // for it (LoadFrameGeneration).
  const bool with_framegen = support.plugin && frame_generation;
  if (!Start(with_framegen)) return;
  REXLOG_INFO("[streamline] started: plugins from {}{}; DLSS frame generation's plugin {}",
              with_framegen ? fm4::PathText(std::filesystem::path(g_dlss_folder)) + " and " : std::string(),
              fm4::PathText(bin),
              !support.plugin  ? "not set up"
              : with_framegen ? "found, loaded"
                              : "found, loaded when frame generation is turned on");
}

bool Loaded() { return g_loaded.load(); }
bool DeviceSet() { return g_device_set.load(); }

bool SetDevice(ID3D12Device* device) {
  std::lock_guard lock(g_mutex);
  return SetDeviceLocked(device);
}

bool LoadFrameGeneration(ID3D12Device* device) {
  std::lock_guard lock(g_mutex);
  const FrameGenSupport before = FrameGen();
  if (before.tried) return before.supported;
  if (!before.plugin || !g_module || !device) return false;
  const auto start = std::chrono::steady_clock::now();
  {
    std::unique_lock calls(g_calls);
    StopLocked();
    // Streamline restarts after slShutdown (its plugin manager's unloaded state). NGX is left as it
    // is: without frame generation's plugin sl.common never started it.
    if (!Start(true) || !SetDeviceLocked(device)) {
      // Back to Reflex and the markers alone; frame generation not offered again this session.
      StopLocked();
      if (Start(false)) SetDeviceLocked(device);
      FrameGenSupport failed = before;
      failed.tried = true;
      failed.supported = false;
      failed.why = "Streamline could not start NVIDIA's frame-generation plugin";
      SetFrameGen(failed);
    }
  }
  const FrameGenSupport after = FrameGen();
  REXLOG_INFO("[streamline] restarted with DLSS frame generation's plugin in {:.2f} s: {}",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
              after.supported ? "it can run" : after.why);
  return after.supported;
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  std::unique_lock calls(g_calls);
  StopLocked();
}

bool LowLatencyAvailable() { return g_low_latency.load(); }

void ApplyReflexMode(int mode, uint32_t frame_limit_us) {
  std::shared_lock calls(g_calls, std::try_to_lock);
  if (!calls.owns_lock() || !g_device_set.load() || !g_reflex_set_options) return;
  mode = g_low_latency.load() ? std::clamp(mode, 0, 2) : 0;
  if (!mode) frame_limit_us = 0;
  if (g_reflex_mode.load() == mode && g_reflex_limit_us == frame_limit_us) return;
  sl::ReflexOptions options{};
  options.mode = mode == 2   ? sl::ReflexMode::eLowLatencyWithBoost
                 : mode == 1 ? sl::ReflexMode::eLowLatency
                             : sl::ReflexMode::eOff;
  options.frameLimitUs = frame_limit_us;
  const sl::Result result = g_reflex_set_options(options);
  g_reflex_mode.store(mode);
  g_reflex_limit_us = frame_limit_us;
  REXLOG_INFO("[streamline] Reflex {}{}{}", mode == 2 ? "on + boost" : mode == 1 ? "on" : "off",
              frame_limit_us ? fmt::format(", frames presented at most {:.1f} a second", 1e6 / frame_limit_us)
                             : "",
              result == sl::Result::eOk ? "" : fmt::format(" (failed: {})", ResultName(result)));
}

int ReflexMode() { return std::max(0, g_reflex_mode.load()); }

sl::FrameToken* Token(uint64_t frame) {
  if (!g_device_set.load() || !g_api.get_new_frame_token) return nullptr;
  sl::FrameToken* token = nullptr;
  const uint32_t index = uint32_t(frame);
  return g_api.get_new_frame_token(token, &index) == sl::Result::eOk ? token : nullptr;
}

namespace {

// A marker with g_calls shared.
void MarkerLocked(sl::PCLMarker marker, uint64_t frame) {
  if (!g_pcl_set_marker || !frame) return;
  if (sl::FrameToken* token = Token(frame)) g_pcl_set_marker(marker, *token);
}

}  // namespace

void Marker(sl::PCLMarker marker, uint64_t frame) {
  std::shared_lock calls(g_calls, std::try_to_lock);
  if (calls.owns_lock()) MarkerLocked(marker, frame);
}

void SimulationStart(uint64_t frame) {
  std::shared_lock calls(g_calls, std::try_to_lock);
  if (!calls.owns_lock() || !g_device_set.load() || !frame) return;
  if (g_reflex_sleep && g_reflex_mode.load() > 0) {
    if (sl::FrameToken* token = Token(frame)) g_reflex_sleep(*token);
  }
  MarkerLocked(sl::PCLMarker::eSimulationStart, frame);
}

void SimulationEnd(uint64_t frame) { Marker(sl::PCLMarker::eSimulationEnd, frame); }

FrameGenSupport FrameGen() {
  std::lock_guard lock(g_framegen_mutex);
  return g_framegen;
}const Api& api() { return g_api; }

}  // namespace fm4::streamline
