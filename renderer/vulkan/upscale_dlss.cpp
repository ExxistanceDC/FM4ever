// DLSS on the Vulkan backend: NVIDIA NGX's
// Vulkan API behind the same UpscaleBackend as the D3D12 DLSS (d3d12\upscale_dlss.cpp, the template),
// with the same requests - the quality mode nearest the render-to-output ratio, DLAA at 1:1 (the
// quality mode at 1:1 for a DLL without DLAA), HDR colour, motion vectors at render size, auto-exposure,
// reverse-Z, the reactive mask as the bias-current-colour mask, the same render preset (exec\dlss_preset.h,
// K on RTX 20 / 30, else none) - and the same startup probe.
//
// The NGX static library (renderer\CMakeLists.txt: Windows' nvsdk_ngx_d.lib, Linux's libnvsdk_ngx.a)
// loads NGX Core from the driver at run time, and NGX the DLSS model: FM4ever ships none -
// the player's own, nvngx_dlss.dll on Windows, libnvidia-ngx-dlss.so.<version> on Linux, in the data
// root's dlss folder (exec::CurrentDlssLocation), which NGX is told about (FeatureCommonInfo's path
// list). NGX needs instance and device extensions enabled when they are made (DLSS programming guide
// 2.3.1): this backend's own device asks for them (device.cpp), the game's shared one through the SDK
// (create_device.h, DlssInstanceExtensions / DlssDeviceExtensions).
//
// The frame's images live in VK_IMAGE_LAYOUT_GENERAL (device.h). NGX takes views of them
// (NVSDK_NGX_Resource_VK): the inputs sampled, the output a storage image (the guide's 3.4); memory
// barriers before and after the evaluation cover whatever NGX does inside it.
#include "exec/dlss_preset.h"
#include "exec/upscale.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV
#include "vulkan/create_device.h"
#include "vulkan/device.h"

#if FM4_HAS_DLSS_VK

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <link.h>
#endif

#include <nvsdk_ngx_helpers_vk.h>

#include <fm4setup/dlss.h>
#ifdef _WIN32
#include <fm4setup/dlss_file.h>
#endif
#include <fm4setup/install_layout.h>
#include <rex/logging.h>

namespace renderer::vulkan {

namespace {

// NGX's application identity: the D3D12 backend's GUID (d3d12\upscale_dlss.cpp), FM4ever's own.
constexpr const char* kProjectId = "6c1f6a5e-3b7d-4f2a-9a61-0f4e1b2c7d93";

std::string Describe(const char* what, NVSDK_NGX_Result r) {
  char code[16];
  std::snprintf(code, sizeof(code), "%08X", unsigned(r));
  return std::string(what) + " (" + code + ")";
}

std::string Utf8(const std::filesystem::path& p) { return fm4setup::PathToUtf8(p); }

std::filesystem::path TempFolder() {
#ifdef _WIN32
  wchar_t temp[MAX_PATH + 1] = {};
  const DWORD n = GetTempPathW(MAX_PATH + 1, temp);
  return n ? std::filesystem::path(std::wstring(temp, n)) : std::filesystem::path();
#else
  const char* t = std::getenv("TMPDIR");
  return std::filesystem::path(t && *t ? t : "/tmp");
#endif
}

#ifdef _WIN32
std::filesystem::path ExeFolder() {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (length < path.size() || path.size() >= 32768) {
      path.resize(std::min<size_t>(length, path.size()));
      break;
    }
    path.resize(path.size() * 2);
  }
  return std::filesystem::path(path).parent_path();
}
#endif

// The player's DLSS model and its version ("310.9.1"): Windows nvngx_dlss.dll in the folder, else (the
// location allowing it) beside the exe, its version from the version resource; Linux the
// libnvidia-ngx-dlss.so.<version> in the folder, its version from the name.
struct DlssFile {
  std::filesystem::path path;  // empty: none
  std::string version;
};

DlssFile FindDlssFile(const exec::DlssLocation& l) {
  DlssFile f;
  std::error_code ec;
#ifdef _WIN32
  const std::filesystem::path in_folder = l.folder / fm4setup::kDlssFileName;
  const std::filesystem::path beside = ExeFolder() / fm4setup::kDlssFileName;
  if (std::filesystem::is_regular_file(in_folder, ec)) {
    f.path = in_folder;
  } else if (l.exe_fallback && std::filesystem::is_regular_file(beside, ec)) {
    f.path = beside;
  }
  if (!f.path.empty()) f.version = fm4setup::DlssFileVersion(f.path);
#else
  f.path = fm4setup::DlssLinuxLibrary(l.folder, &f.version);
#endif
  return f;
}

// The DLSS model NGX loaded into this process (its own search: the path list first, then the
// application's folder) and its version; empty when none is.
#ifdef _WIN32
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
#else
std::filesystem::path LoadedDlss(std::string* version) {
  std::string found;
  dl_iterate_phdr(
      [](struct dl_phdr_info* info, size_t, void* data) -> int {
        const char* name = info->dlpi_name;
        if (!name || !*name) return 0;
        const std::string_view file = std::filesystem::path(name).filename().native();
        if (fm4setup::DlssLinuxVersion(file).empty()) return 0;
        *static_cast<std::string*>(data) = name;
        return 1;
      },
      &found);
  if (found.empty()) return {};
  const std::filesystem::path p(found);
  if (version) *version = fm4setup::DlssLinuxVersion(p.filename().native());
  return p;
}
#endif

// NGX's session: initialised once per device, shared by the backends alive at the same time (a backend
// replaced at run time is destroyed after its successor was made, as on D3D12). The path list and the
// strings NGX keeps pointers into stay alive as long as NGX does.
std::mutex g_ngx_mutex;
int g_ngx_users = 0;
VkDevice g_ngx_device = VK_NULL_HANDLE;
std::wstring g_search_folder, g_logs_folder;
const wchar_t* g_search_paths[1] = {};
NVSDK_NGX_FeatureCommonInfo g_common = {};

// The model NGX's log names while a feature is made (exec/dlss_preset.h ModelFromNgxMessage): its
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

// Fills the path list and the logs folder from the location (g_ngx_mutex held).
void SetSearch(const exec::DlssLocation& l) {
  std::error_code ec;
  std::filesystem::path logs = l.ngx_logs;
  if (logs.empty() || !std::filesystem::is_directory(logs, ec)) logs = TempFolder();
  g_logs_folder = logs.wstring();
  g_search_folder = l.folder.wstring();
  g_search_paths[0] = g_search_folder.c_str();
  g_common = {};
  g_common.PathListInfo.Path = g_search_paths;
  g_common.PathListInfo.Length = 1;
  g_common.LoggingInfo.LoggingCallback = NgxLogMessage;
  g_common.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_VERBOSE;
  // Only to the callback: NGX's own log files (GPU,
  // driver and path details) stay unwritten, as before.
  g_common.LoggingInfo.DisableOtherLoggingSinks = true;
}

// The mode asked for at 1:1: DLAA, or (a DLL without DLAA, DLSS 2.x) its quality mode at 1:1 when the
// startup probe found that it creates (d3d12\upscale_dlss.cpp).
std::atomic<NVSDK_NGX_PerfQuality_Value> g_one_to_one{NVSDK_NGX_PerfQuality_Value_DLAA};

NVSDK_NGX_PerfQuality_Value QualityFor(double ratio) {
  if (ratio <= 1.01) return g_one_to_one.load();
  if (ratio <= 1.62) return NVSDK_NGX_PerfQuality_Value_MaxQuality;
  if (ratio <= 1.86) return NVSDK_NGX_PerfQuality_Value_Balanced;
  if (ratio <= 2.5) return NVSDK_NGX_PerfQuality_Value_MaxPerf;
  return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}

// The startup probe's verdict (Availability): a DLL it refused never gets a backend.
bool g_probe_failed = false;
std::string g_probe_why, g_loaded_version;

// NGX's extension lists for DLSS (instance: `instance` null). Asked only with a DLSS file in the
// folder; VK_EXT_buffer_device_address is left out (the devices here enable Vulkan 1.2's
// bufferDeviceAddress, which may not be enabled with it; NGX uses the core one).
std::vector<std::string> QueryExtensions(VkInstance instance, VkPhysicalDevice physical_device, const char* who) {
  const exec::DlssLocation l = exec::CurrentDlssLocation();
  const DlssFile file = FindDlssFile(l);
  if (file.path.empty()) return {};
  const bool device = instance != VK_NULL_HANDLE;
  std::lock_guard lock(g_ngx_mutex);
  if (g_ngx_users == 0) SetSearch(l);
  NVSDK_NGX_FeatureDiscoveryInfo info = {};
  info.SDKVersion = NVSDK_NGX_Version_API;
  info.FeatureID = NVSDK_NGX_Feature_SuperSampling;
  info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
  info.Identifier.v.ProjectDesc.ProjectId = kProjectId;
  info.Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_ENGINE_TYPE_CUSTOM;
  info.Identifier.v.ProjectDesc.EngineVersion = "FM4ever";
  info.ApplicationDataPath = g_logs_folder.c_str();
  info.FeatureInfo = &g_common;
  uint32_t count = 0;
  VkExtensionProperties* properties = nullptr;
  const NVSDK_NGX_Result r =
      device ? NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, physical_device, &info, &count,
                                                                       &properties)
             : NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &count, &properties);
  if (NVSDK_NGX_FAILED(r)) {
    REXLOG_INFO("[upscale] DLSS on Vulkan: NGX named no {} extensions for {} ({:08X}; not an NVIDIA driver?)",
                device ? "device" : "instance", who, uint32_t(r));
    return {};
  }
  std::vector<std::string> names;
  std::string list;
  for (uint32_t i = 0; properties && i < count; ++i) {
    const std::string name = properties[i].extensionName;
    if (name.empty() || name == "VK_EXT_buffer_device_address") continue;
    if (std::find(names.begin(), names.end(), name) != names.end()) continue;
    names.push_back(name);
    list += (list.empty() ? "" : ", ") + name;
  }
  REXLOG_INFO("[upscale] DLSS on Vulkan: NGX's {} extensions for {}: {}", device ? "device" : "instance", who,
              list.empty() ? "none" : list);
  return names;
}

// Whether a physical device is NVIDIA's (NGX is not asked about another GPU's).
bool IsNvidia(VkInstance instance, VkPhysicalDevice physical_device) {
  if (!instance || !physical_device || !LoadLoader()) return false;
  const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties"));
  if (!properties) return false;
  VkPhysicalDeviceProperties p = {};
  properties(physical_device, &p);
  return p.vendorID == 0x10DE;
}

static_assert(NVSDK_NGX_DLSS_Hint_Render_Preset_K == 11, "exec/dlss_preset.h numbers the presets A = 1");

// The render preset for features on this device with this DLSS library (exec\dlss_preset.h): the
// card's class from its physical device's PCI ids.
exec::dlss_preset::Choice PresetChoice(Device* device, const std::string& dll_version) {
  exec::dlss_preset::Inputs in;
  if (device && device->physical_device() != VK_NULL_HANDLE) {
    VkPhysicalDeviceProperties p = {};
    vkGetPhysicalDeviceProperties(device->physical_device(), &p);
    in.have_ids = true;
    in.vendor_id = p.vendorID;
    in.device_id = p.deviceID;
  }
  in.dll_version = dll_version;
  in.debug_class = FM4_TEST_ENV("FM4_DEBUG_DLSS_GPU_CLASS");
  in.debug_preset = FM4_TEST_ENV("FM4_DEBUG_DLSS_PRESET");
  in.debug_class_name = FM4_TEST_NOTE("FM4_DEBUG_DLSS_GPU_CLASS");
  in.debug_preset_name = FM4_TEST_NOTE("FM4_DEBUG_DLSS_PRESET");
  return exec::dlss_preset::Choose(in);
}

NVSDK_NGX_Result NgxAcquire(Device* device) {
  const exec::DlssLocation l = exec::CurrentDlssLocation();
  std::lock_guard lock(g_ngx_mutex);
  if (g_ngx_users == 0) {
    SetSearch(l);
    const NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "FM4ever", g_logs_folder.c_str(), device->instance(),
        device->physical_device(), device->device(), vkGetInstanceProcAddr, vkGetDeviceProcAddr, &g_common,
        NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(r)) return r;
    g_ngx_device = device->device();
  }
  ++g_ngx_users;
  return NVSDK_NGX_Result_Success;
}

void NgxRelease() {
  std::lock_guard lock(g_ngx_mutex);
  if (--g_ngx_users == 0) {
    NVSDK_NGX_VULKAN_Shutdown1(g_ngx_device);
    g_ngx_device = VK_NULL_HANDLE;
  }
}

// A barrier over every earlier command's writes, for everything after: around NGX's evaluation, whose
// insides (dispatches, copies) are its own.
void FullBarrier(VkCommandBuffer commands) {
  VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  barrier.srcStageMask = barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.memoryBarrierCount = 1;
  dependency.pMemoryBarriers = &barrier;
  vkCmdPipelineBarrier2(commands, &dependency);
}

class DlssBackend final : public exec::UpscaleBackend {
 public:
  explicit DlssBackend(Device* device) : device_(device) {}
  ~DlssBackend() override {
    Release(feature_);
    for (auto& retired : retired_features_) Release(retired.first);
    if (caps_) NVSDK_NGX_VULKAN_DestroyParameters(caps_);
    if (initialized_) NgxRelease();
  }

  // NGX up and DLSS available on this GPU; else `why`.
  bool Initialize(std::string* why) {
    NVSDK_NGX_Result r = NgxAcquire(device_);
    if (NVSDK_NGX_FAILED(r)) {
      *why = Describe("NGX not initialised on Vulkan (not an NVIDIA GPU or driver?)", r);
      return false;
    }
    initialized_ = true;
    r = NVSDK_NGX_VULKAN_GetCapabilityParameters(&caps_);
    if (NVSDK_NGX_FAILED(r) || !caps_) {
      *why = Describe("no NGX capability parameters", r);
      return false;
    }
    int available = 0, needs_driver = 0;
    unsigned int major = 0, minor = 0;
    NVSDK_NGX_Parameter_GetI(caps_, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    NVSDK_NGX_Parameter_GetI(caps_, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
    if (!available) {
      if (needs_driver) {
        NVSDK_NGX_Parameter_GetUI(caps_, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &major);
        NVSDK_NGX_Parameter_GetUI(caps_, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &minor);
        *why = "DLSS needs NVIDIA driver " + std::to_string(major) + "." + std::to_string(minor) + " or newer";
      } else {
        *why = "NGX reports DLSS unavailable on Vulkan (a GeForce RTX GPU, and an NVIDIA-signed DLSS library "
               "NGX can load)";
      }
      return false;
    }
    return true;
  }

  // The startup probe: an upscaling feature and a 1:1 one made and released, on a submission of their
  // own, so a DLSS library that cannot is not offered. Also names the library NGX loaded.
  bool Probe(std::string* why, std::filesystem::path* loaded, std::string* loaded_version) {
    struct Test {
      const char* what;
      uint32_t width, height;
    } tests[] = {{"upscaling 640x360 -> 1280x720", 640, 360}, {"DLAA 1280x720", 1280, 720}};
    Feature made[2];
    bool ok = true;
    g_one_to_one = NVSDK_NGX_PerfQuality_Value_DLAA;
    const bool submitted = device_->SubmitAndWait([&](gfx::CommandSink& sink) {
      VkCommandBuffer commands = NativeCommands(sink);
      for (size_t i = 0; i < 2 && ok; ++i) {
        Frame f;
        f.width = tests[i].width;
        f.height = tests[i].height;
        f.output_width = 1280;
        f.output_height = 720;
        f.depth_inverted = true;  // FM4's scene is reverse-Z
        if (CreateFeature(commands, f, &made[i], why)) continue;
        if (i == 1) {
          // No DLAA in this library (DLSS 2.x): its quality mode at 1:1, if it takes that.
          const std::string dlaa_why = *why;
          g_one_to_one = NVSDK_NGX_PerfQuality_Value_MaxQuality;
          if (CreateFeature(commands, f, &made[i], why)) {
            REXLOG_INFO("[upscale] DLSS probe: no DLAA in this library ({}); BASE RESOLUTION FULL uses its "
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
    });
    if (!submitted && ok) {
      *why = "the DLSS probe's submission failed";
      ok = false;
    }
    *loaded = LoadedDlss(loaded_version);
    for (Feature& f : made) Release(f);
    return ok;
  }

  bool Failed() const override { return failed_.load(std::memory_order_relaxed); }
  const char* name() const override { return name_.c_str(); }

  void set_version(const std::string& version) {
    if (!version.empty()) name_ = "DLSS " + version;
  }

  // The render preset every feature asks for in every quality mode (PresetChoice); 0: none.
  void set_preset(unsigned value) { preset_ = value; }

  bool Evaluate(gfx::CommandSink& sink, const Frame& f) override {
    VkCommandBuffer commands = NativeCommands(sink);
    ++evaluations_;
    // Features replaced a while ago (FeatureFor): the GPU is long done with them.
    while (!retired_features_.empty() && evaluations_ - retired_features_.front().second > 600) {
      Release(retired_features_.front().first);
      retired_features_.erase(retired_features_.begin());
    }
    Feature* feature = FeatureFor(commands, f);
    if (!feature) return false;
    NVSDK_NGX_Resource_VK color, depth, motion, output, bias;
    // Transparent effects without motion of their own: DLSS biases towards this image's
    // colour there. (kAuto's mask is FSR's to generate: none here.)
    gfx::Resource* const bias_mask = f.opaque ? nullptr : f.reactive;
    if (!View(f.color, f.color_format, false, &color) || !View(f.depth, f.depth_format, false, &depth) ||
        !View(f.motion, gfx::Format::kR16G16Float, false, &motion) ||
        !View(f.output, f.color_format, true, &output) ||
        (bias_mask && !View(bias_mask, gfx::Format::kR8Unorm, false, &bias))) {
      if (!view_failed_logged_) {
        view_failed_logged_ = true;
        REXLOG_WARN("[upscale] DLSS on Vulkan: an image view for NGX was not made");
      }
      failed_ = true;
      return false;
    }
    FullBarrier(commands);
    NVSDK_NGX_VK_DLSS_Eval_Params e = {};
    e.Feature.pInColor = &color;
    e.Feature.pInOutput = &output;
    e.pInDepth = &depth;
    e.pInMotionVectors = &motion;
    e.pInBiasCurrentColorMask = bias_mask ? &bias : nullptr;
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
    const NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSS_EXT(commands, feature->handle, feature->params, &e);
    FullBarrier(commands);
    if (NVSDK_NGX_FAILED(r)) {
      if (!evaluate_failed_logged_) {
        evaluate_failed_logged_ = true;
        REXLOG_WARN("[upscale] DLSS evaluation on Vulkan failed ({:08X})", uint32_t(r));
      }
      failed_ = true;
      return false;
    }
    return true;
  }

 private:
  struct Feature {
    NVSDK_NGX_Handle* handle = nullptr;
    NVSDK_NGX_Parameter* params = nullptr;
    uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
    bool inverted = false;
    bool fresh = true;
  };

  // An image as NGX takes it: a view of mip 0 (sampled; storage too for the output).
  bool View(gfx::Resource* image, gfx::Format format, bool write, NVSDK_NGX_Resource_VK* out) {
    if (!image) return false;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    const VkImageView view = device_->VendorView(image, format, write, &vk_format);
    if (!view) return false;
    const Resource* r = Get(image);
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    *out = NVSDK_NGX_Create_ImageView_Resource_VK(view, r->image, range, vk_format, uint32_t(r->desc.width),
                                                  uint32_t(r->desc.height), write);
    return true;
  }

  // The DLSS feature at this size, created into the command buffer (NGX records into it).
  Feature* FeatureFor(VkCommandBuffer commands, const Frame& f) {
    Feature& feature = feature_;
    if (feature.handle && feature.width == f.width && feature.height == f.height &&
        feature.output_width == f.output_width && feature.output_height == f.output_height &&
        feature.inverted == f.depth_inverted) {
      return &feature;
    }
    // A size change: the old feature released once the GPU is long done with it (NGX deletes its
    // resources at once, and the last evaluation may not have run yet; on D3D12).
    if (feature.handle) {
      retired_features_.push_back({feature, evaluations_});
      feature = {};
    }
    Release(feature);
    if (create_failed_) return nullptr;
    std::string why;
    if (!CreateFeature(commands, f, &feature, &why)) {
      create_failed_ = true;
      failed_ = true;
      REXLOG_WARN("[upscale] {}: DLSS off", why);
      return nullptr;
    }
    const bool dlaa = g_one_to_one.load() == NVSDK_NGX_PerfQuality_Value_DLAA;
    REXLOG_INFO("[upscale] {} (Vulkan){}: feature {}x{} -> {}x{}{}", name_,
                f.output_width == f.width ? (dlaa ? " (DLAA)" : " (1:1, quality mode)") : "", f.width, f.height,
                f.output_width, f.output_height, f.depth_inverted ? ", reverse-Z" : "");
    return &feature;
  }

  // A DLSS feature for these sizes recorded into `commands` (the preset of set_preset, none unless
  // exec\dlss_preset.h asks for one).
  bool CreateFeature(VkCommandBuffer commands, const Frame& f, Feature* feature, std::string* why) {
    *feature = {};
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_AllocateParameters(&feature->params))) {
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
    const double ratio =
        std::sqrt(double(f.output_width) * double(f.output_height) / (double(f.width) * double(f.height)));
    create.Feature.InPerfQualityValue = QualityFor(ratio);
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                  NVSDK_NGX_DLSS_Feature_Flags_AutoExposure |
                                  (f.depth_inverted ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
    TakeSeenModel();
    const NVSDK_NGX_Result r = NGX_VULKAN_CREATE_DLSS_EXT1(device_->device(), commands, 1, 1, &feature->handle,
                                                           feature->params, &create);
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
    if (f.handle) NVSDK_NGX_VULKAN_ReleaseFeature(f.handle);
    if (f.params) NVSDK_NGX_VULKAN_DestroyParameters(f.params);
    f = {};
  }

  Device* device_;
  bool initialized_ = false;
  NVSDK_NGX_Parameter* caps_ = nullptr;
  Feature feature_;
  std::vector<std::pair<Feature, uint64_t>> retired_features_;
  uint64_t evaluations_ = 0;
  std::string name_ = "DLSS";
  unsigned preset_ = 0;  // NVSDK_NGX_DLSS_Hint_Render_Preset; 0: the DLL's default
  bool create_failed_ = false, evaluate_failed_logged_ = false, view_failed_logged_ = false;
  std::atomic<bool> failed_{false};  // set on the recording worker, read on the GPU thread
};

// The device was made with NGX's extensions (those it offers): else NGX cannot run on it.
bool HasNgxExtensions(Device* device, std::string* why) {
  const std::vector<std::string> wanted = DlssDeviceExtensionsFor(device->instance(), device->physical_device(),
                                                                  "the renderer's device");
  uint32_t count = 0;
  vkEnumerateDeviceExtensionProperties(device->physical_device(), nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> offered(count);
  vkEnumerateDeviceExtensionProperties(device->physical_device(), nullptr, &count, offered.data());
  std::string missing;
  for (const std::string& name : wanted) {
    const bool there = std::any_of(offered.begin(), offered.end(),
                                   [&](const VkExtensionProperties& e) { return name == e.extensionName; });
    if (there && !device->HasExtension(name.c_str())) missing += (missing.empty() ? "" : ", ") + name;
  }
  if (missing.empty()) return true;
  *why = "the Vulkan device was made without NGX's extensions (" + missing + ")";
  return false;
}

exec::DlssInfo Availability(gfx::Device& gfx_device) {
  exec::DlssInfo info;
  if (gfx_device.api() != gfx::Api::kVulkan) {
    info.why = "not a Vulkan device";
    return info;
  }
  Device* device = static_cast<Device*>(&gfx_device);
  const exec::DlssLocation location = exec::CurrentDlssLocation();
  const DlssFile file = FindDlssFile(location);
  if (file.path.empty()) {
    info.why = "no DLSS library in " + Utf8(location.folder) +
               " (FM4ever ships none: the player's own, through FM4ever Setup's DLSS line)";
    return info;
  }
  REXLOG_INFO("[upscale] DLSS file: {} (version {}; NVIDIA's signature is checked by NGX when it loads it)",
              Utf8(file.path), file.version.empty() ? "unreadable" : file.version);
  info.version = file.version;
  if (!HasNgxExtensions(device, &info.why)) return info;
  // A throwaway NGX session: the capability query needs the device; the backend makes its own. Its features
  // ask for the preset the game's will (the file found's version: NGX has not loaded it yet).
  DlssBackend probe(device);
  probe.set_preset(PresetChoice(device, file.version).value());
  if (!probe.Initialize(&info.why)) return info;
  std::filesystem::path loaded;
  std::string loaded_version;
  const bool created = probe.Probe(&info.why, &loaded, &loaded_version);
  if (!loaded.empty()) {
    REXLOG_INFO("[upscale] NGX loaded {} (version {})", Utf8(loaded), loaded_version);
    std::error_code ec;
    if (!std::filesystem::equivalent(loaded, file.path, ec)) {
      REXLOG_WARN("[upscale] that is not the file found ({}): UPSCALING is named after the one loaded",
                  Utf8(file.path));
    }
    if (!loaded_version.empty()) info.version = loaded_version;
  }
  if (!created) info.why = "this DLSS library could not create a DLSS feature: " + info.why;
  {
    std::lock_guard lock(g_ngx_mutex);
    g_loaded_version = loaded.empty() ? std::string() : loaded_version;
    g_probe_failed = !created;
    g_probe_why = created ? std::string() : info.why;
  }
  if (!created) return info;
  REXLOG_INFO("[upscale] DLSS probe (Vulkan): an upscaling and a 1:1 feature created");
  info.available = true;
  return info;
}

std::unique_ptr<exec::UpscaleBackend> Create(gfx::Device& gfx_device, std::string* why) {
  if (gfx_device.api() != gfx::Api::kVulkan) {
    if (why) *why = "not a Vulkan device";
    return nullptr;
  }
  Device* device = static_cast<Device*>(&gfx_device);
  const exec::DlssLocation location = exec::CurrentDlssLocation();
  const DlssFile file = FindDlssFile(location);
  if (file.path.empty()) {
    if (why) *why = "no DLSS library in " + Utf8(location.folder);
    return nullptr;
  }
  std::string version = file.version;
  {
    std::lock_guard lock(g_ngx_mutex);
    if (g_probe_failed) {
      if (why) *why = g_probe_why;
      return nullptr;
    }
    if (!g_loaded_version.empty()) version = g_loaded_version;
  }
  std::string reason;
  if (!HasNgxExtensions(device, &reason)) {
    if (why) *why = reason;
    return nullptr;
  }
  auto backend = std::make_unique<DlssBackend>(device);
  if (!backend->Initialize(&reason)) {
    if (why) *why = reason;
    return nullptr;
  }
  backend->set_version(version);
  const exec::dlss_preset::Choice preset = PresetChoice(device, version);
  REXLOG_INFO("[upscale] {}", preset.log);
  backend->set_preset(preset.value());
  return backend;
}

}  // namespace

void RegisterDlss() { exec::SetVulkanDlss(&Availability, &Create); }

std::vector<std::string> DlssInstanceExtensionsFor(const char* who) {
  return QueryExtensions(VK_NULL_HANDLE, VK_NULL_HANDLE, who);
}

std::vector<std::string> DlssDeviceExtensionsFor(VkInstance instance, VkPhysicalDevice physical_device,
                                                 const char* who) {
  if (!IsNvidia(instance, physical_device)) return {};
  return QueryExtensions(instance, physical_device, who);
}

std::vector<std::string> DlssInstanceExtensions() { return DlssInstanceExtensionsFor("the game's device"); }

std::vector<std::string> DlssDeviceExtensions(void* instance, void* physical_device) {
  return DlssDeviceExtensionsFor(static_cast<VkInstance>(instance), static_cast<VkPhysicalDevice>(physical_device),
                                 "the game's device");
}

}  // namespace renderer::vulkan

#else  // !FM4_HAS_DLSS_VK

namespace renderer::vulkan {

void RegisterDlss() {}  // built without the DLSS SDK's Vulkan files (Tools\dlss): no DLSS on Vulkan
std::vector<std::string> DlssInstanceExtensionsFor(const char*) { return {}; }
std::vector<std::string> DlssDeviceExtensionsFor(VkInstance, VkPhysicalDevice, const char*) { return {}; }
std::vector<std::string> DlssInstanceExtensions() { return {}; }
std::vector<std::string> DlssDeviceExtensions(void*, void*) { return {}; }

}  // namespace renderer::vulkan

#endif  // FM4_HAS_DLSS_VK
