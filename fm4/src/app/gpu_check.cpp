// The start-up graphics check; see gpu_check.h. The rules are gpu_check_rules.h's.
#include "app/gpu_check.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#else
#include <dlfcn.h>

#include <SDL3/SDL.h>  // the message box (also before SDL is started; Game Mode on the Steam Deck has no terminal)
#endif
#if FM4_RENDERER_HAS_VULKAN
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/gpu_check_rules.h"
#if defined(_WIN32)
#include "app/system_info.h"
#endif

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_STRING(fm4_gpu_check_simulate, "", "FM4",
                      "Test aid (development build): the start-up graphics check acts as on a graphics card without "
                      "what FM4ever needs. Comma-separated: no_d3d12 (no Direct3D 12 device), no_sm6 (shader model "
                      "5.1), vulkan_old (Vulkan 1.2), vulkan_feature (no VK_EXT_robustness2 null descriptors). No "
                      "message box shows: its text goes into the log, then the game closes or switches API as it "
                      "would");
#endif

namespace fm4::gpu_check {
namespace {

std::string Flag(const char* name) { return rex::cvar::GetFlagByName(name); }

int IntFlag(const char* name, int fallback) {
  const std::string text = Flag(name);
  if (text.empty()) return fallback;
  char* end = nullptr;
  const long value = std::strtol(text.c_str(), &end, 10);
  return end && *end == '\0' ? int(value) : fallback;
}

std::string GbText(double gb) { return gb > 0 ? fmt::format("{:.0f} GB video memory", gb) : "video memory unknown"; }

// One probe's findings, for the log and the message.
struct Found {
  bool ran = false;
  std::string card;    // the graphics card's name ("" when none was found)
  std::string driver;  // its driver's version / name
  double vram_gb = 0;
  std::string details;  // the API's own: feature level, shader model, tier / Vulkan version
};

// ---- Direct3D 12 ------------------------------------------------------------------------------------------------

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;

ComPtr<ID3D12Device> g_probe_device;

std::string Utf8(const wchar_t* text) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) return {};
  std::string out(size_t(size - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}

std::wstring Wide(const std::string& text) {
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (size <= 1) return {};
  std::wstring out(size_t(size - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), size);
  return out;
}

// The adapter the SDK's Direct3D 12 provider takes (d3d12_provider.cpp): d3d12_adapter's index, -2 the first software
// adapter, otherwise the first hardware adapter that makes a feature level 11_0 device; then what its driver offers.
D3d12Caps ProbeD3d12(Found* found) {
  D3d12Caps caps;
  found->ran = true;
  // System32's (d3d12.dll is part of Windows 10 and 11); kept loaded, the SDK loads it next.
  const HMODULE module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  const auto create =
      module ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(reinterpret_cast<void*>(GetProcAddress(module, "D3D12CreateDevice")))
             : nullptr;
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) factory.Reset();
  const int pick = IntFlag("d3d12_adapter", -1);
  ComPtr<IDXGIAdapter1> chosen, adapter;
  std::string first_hardware;
  for (UINT i = 0; factory && factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc))) continue;
    const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    if (!software && first_hardware.empty()) first_hardware = Utf8(desc.Description);
    if (!create || FAILED(create(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) continue;
    if (pick >= 0 ? int(i) == pick : pick == -2 ? software : !software) {
      chosen = adapter;
      break;
    }
  }
  found->card = first_hardware;
  caps.runtime = create != nullptr;
  if (!chosen) return caps;
  DXGI_ADAPTER_DESC1 desc{};
  chosen->GetDesc1(&desc);
  found->card = Utf8(desc.Description);
  const system_info::Adapter described = system_info::AdapterByLuid(desc.AdapterLuid.LowPart, desc.AdapterLuid.HighPart);
  found->driver = described.driver;
  found->vram_gb = described.found ? described.video_memory_gb : double(desc.DedicatedVideoMemory) / double(1ull << 30);
  ComPtr<ID3D12Device> device;
  if (FAILED(create(chosen.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return caps;
  caps.device = true;
  // The highest feature level (12_2 is unknown to older runtimes: asked again without it).
  static const D3D_FEATURE_LEVEL kLevels[] = {D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
                                              D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  for (UINT first = 0; first < 2 && !caps.feature_level; ++first) {
    D3D12_FEATURE_DATA_FEATURE_LEVELS levels{};
    levels.NumFeatureLevels = UINT(std::size(kLevels)) - first;
    levels.pFeatureLevelsRequested = kLevels + first;
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels)))) {
      caps.feature_level = uint32_t(levels.MaxSupportedFeatureLevel);
    }
  }
  // The highest shader model: asked from the newest down, as a runtime refuses a value it doesn't know; it answers
  // with the highest the driver has up to the one asked.
  for (uint32_t model = 0x69; model >= 0x60 && !caps.shader_model; --model) {
    D3D12_FEATURE_DATA_SHADER_MODEL data{D3D_SHADER_MODEL(model)};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &data, sizeof(data)))) {
      caps.shader_model = uint32_t(data.HighestShaderModel);
    }
  }
  if (!caps.shader_model) {
    D3D12_FEATURE_DATA_SHADER_MODEL data{D3D_SHADER_MODEL_5_1};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &data, sizeof(data)))) {
      caps.shader_model = uint32_t(data.HighestShaderModel);
    } else {
      caps.shader_model = 0x51;  // a runtime without the query: shader model 5.1 only
    }
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))) {
    caps.binding_tier = uint32_t(options.ResourceBindingTier);
  }
  // Held until the SDK has made its own (ReleaseProbeDevice): Direct3D 12 has one device per adapter, so the SDK's
  // D3D12CreateDevice then gets this one rather than paying for a second start of the driver (~0.3 s). Not with the
  // debug layer, which must be on before a device exists (d3d12_debug).
  if (Flag("d3d12_debug") != "true") g_probe_device = device;
  return caps;
}
#endif

std::string D3d12Line(const D3d12Caps& caps, const Found& found) {
  std::string text = found.card.empty() ? std::string("no graphics card found") : found.card;
  if (caps.device) {
    if (!found.driver.empty()) text += ", driver " + found.driver;
    text += ", " + GbText(found.vram_gb);
    text += fmt::format("; feature level {}, shader model {}, resource binding tier {}",
                        FeatureLevelText(caps.feature_level), ShaderModelText(caps.shader_model),
                        caps.binding_tier ? std::to_string(caps.binding_tier) : std::string("unknown"));
  }
  const std::string problem = D3d12Problem(caps);
  return text + (problem.empty() ? std::string(": passes") : ": fails, " + problem);
}

// ---- Vulkan -----------------------------------------------------------------------------------------------------

#if FM4_RENDERER_HAS_VULKAN
PFN_vkGetInstanceProcAddr LoadVulkan() {
#if defined(_WIN32)
  const HMODULE module = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  return module ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                      reinterpret_cast<void*>(GetProcAddress(module, "vkGetInstanceProcAddr")))
                : nullptr;
#else
  void* module = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!module) module = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  return module ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(module, "vkGetInstanceProcAddr")) : nullptr;
#endif
}

struct VulkanFunctions {
  PFN_vkDestroyInstance destroy = nullptr;
  PFN_vkEnumeratePhysicalDevices devices = nullptr;
  PFN_vkGetPhysicalDeviceProperties properties = nullptr;
  PFN_vkGetPhysicalDeviceProperties2 properties2 = nullptr;
  PFN_vkGetPhysicalDeviceFeatures2 features2 = nullptr;
  PFN_vkEnumerateDeviceExtensionProperties extensions = nullptr;
  PFN_vkGetPhysicalDeviceMemoryProperties memory = nullptr;
};

struct VulkanDevice {
  VulkanCaps caps;
  Found found;
  int type_score = 0;  // discrete 2, integrated 1, other 0 (the renderer's own preference)
};

VulkanDevice ReadDevice(const VulkanFunctions& f, VkPhysicalDevice physical, uint32_t instance_version) {
  VulkanDevice d;
  d.caps.loader = true;
  d.caps.device = true;
  d.found.ran = true;
  VkPhysicalDeviceProperties p{};
  f.properties(physical, &p);
  d.caps.api = p.apiVersion & 0x1FFFFFFFu;  // without the variant
  d.found.card = p.deviceName;
  d.type_score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 2
                 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1
                                                                          : 0;
  uint32_t count = 0;
  f.extensions(physical, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  if (count) f.extensions(physical, nullptr, &count, available.data());
  const bool robustness2 = std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
    return !std::strcmp(e.extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
  });
  const bool features = d.caps.api >= kVulkan13 && instance_version >= VK_API_VERSION_1_1 && f.features2;
  if (features) {
    VkPhysicalDeviceRobustness2FeaturesEXT robust = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 all = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    all.pNext = &f11;
    f11.pNext = &f12;
    f12.pNext = &f13;
    if (robustness2) f13.pNext = &robust;
    f.features2(physical, &all);
    d.caps.dynamic_rendering = f13.dynamicRendering;
    d.caps.synchronization2 = f13.synchronization2;
    d.caps.demote_to_helper = f13.shaderDemoteToHelperInvocation;
    d.caps.timeline_semaphore = f12.timelineSemaphore;
    d.caps.buffer_device_address = f12.bufferDeviceAddress;
    d.caps.vulkan_memory_model = f12.vulkanMemoryModel;
    d.caps.shader_draw_parameters = f11.shaderDrawParameters;
    d.caps.null_descriptor = robustness2 && robust.nullDescriptor;
  }
  // The driver's own name and version (Vulkan 1.2's driver properties), else its packed version.
  if (d.caps.api >= VulkanVersion(1, 2) && instance_version >= VK_API_VERSION_1_1 && f.properties2) {
    VkPhysicalDeviceDriverProperties driver = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties2.pNext = &driver;
    f.properties2(physical, &properties2);
    d.found.driver = fmt::format("{} {}", driver.driverName, driver.driverInfo);
    while (!d.found.driver.empty() && d.found.driver.back() == ' ') d.found.driver.pop_back();
  }
  if (d.found.driver.empty()) {
    const uint32_t v = p.driverVersion;
    d.found.driver = p.vendorID == 0x10DE ? fmt::format("NVIDIA {}.{:02}", (v >> 22) & 0x3FF, (v >> 14) & 0xFF)
                                          : VulkanVersionText(v);
  }
  VkPhysicalDeviceMemoryProperties memory{};
  f.memory(physical, &memory);
  VkDeviceSize heap = 0;
  for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
    if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) heap = std::max(heap, memory.memoryHeaps[i].size);
  }
  d.found.vram_gb = double(heap) / double(1ull << 30);
  d.found.details = "Vulkan " + VulkanVersionText(d.caps.api);
  return d;
}

// The device the renderer would run on: vulkan_device's index when set, else the best that passes (discrete before
// integrated), else the best of those that don't (for the log and the message).
VulkanCaps ProbeVulkan(Found* found) {
  found->ran = true;
  VulkanCaps none;
  const PFN_vkGetInstanceProcAddr gipa = LoadVulkan();
  if (!gipa) return none;
  const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
  const auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(nullptr, "vkEnumerateInstanceVersion"));
  if (!create) return none;
  uint32_t instance_version = VK_API_VERSION_1_0;
  if (version && version(&instance_version) != VK_SUCCESS) instance_version = VK_API_VERSION_1_0;
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "FM4ever";
  app.pEngineName = "FM4ever graphics check";
  // A Vulkan 1.0 loader refuses any other version.
  app.apiVersion = instance_version >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_0;
  VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  if (create(&info, nullptr, &instance) != VK_SUCCESS || !instance) return none;
  none.loader = true;
  VulkanFunctions f;
  f.destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
  f.devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
  f.properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
  f.properties2 =
      reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
  f.features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(instance, "vkGetPhysicalDeviceFeatures2"));
  f.extensions =
      reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa(instance, "vkEnumerateDeviceExtensionProperties"));
  f.memory =
      reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
  std::vector<VulkanDevice> read;
  if (f.devices && f.properties && f.extensions && f.memory) {
    uint32_t count = 0;
    f.devices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> physical(count);
    if (count && f.devices(instance, &count, physical.data()) >= VK_SUCCESS) {
      physical.resize(count);
      for (VkPhysicalDevice p : physical) read.push_back(ReadDevice(f, p, instance_version));
    }
  }
  if (f.destroy) f.destroy(instance, nullptr);
  const int forced = IntFlag("vulkan_device", -1);
  const VulkanDevice* best = nullptr;
  if (forced >= 0 && size_t(forced) < read.size()) {
    best = &read[size_t(forced)];
  } else {
    auto better = [](const VulkanDevice& a, const VulkanDevice* b) {
      if (!b) return true;
      const bool a_ok = VulkanMissing(a.caps).empty(), b_ok = VulkanMissing(b->caps).empty();
      return a_ok != b_ok ? a_ok : a.type_score > b->type_score;
    };
    for (const VulkanDevice& d : read) {
      if (better(d, best)) best = &d;
    }
  }
  if (!best) return none;
  *found = best->found;
  return best->caps;
}
#endif

std::string VulkanLine(const VulkanCaps& caps, const Found& found) {
  std::string text = found.card.empty() ? std::string("no graphics device found") : found.card;
  if (caps.device) {
    if (!found.driver.empty()) text += ", driver " + found.driver;
    text += ", " + GbText(found.vram_gb) + "; Vulkan " + VulkanVersionText(caps.api);
  }
  const std::vector<std::string> missing = VulkanMissing(caps);
  return text + (missing.empty() ? std::string(": passes") : ": fails, lacks " + Joined(missing));
}

// ---- The message --------------------------------------------------------------------------------------------------

std::string OneLine(std::string text) {
  for (size_t at; (at = text.find("\n\n")) != std::string::npos;) text.replace(at, 2, " ");
  std::replace(text.begin(), text.end(), '\n', ' ');
  return text;
}

// The player's message box (the development build's simulated failures: the log only, nothing that waits for a
// click).
void Show(const std::string& text, bool error, bool simulated) {
  if (simulated) {
    REXLOG_WARN("[gpucheck] simulated: the message box is left out. It would say: {}", OneLine(text));
    return;
  }
#if defined(_WIN32)
  const std::wstring wide = Wide(text);
  MessageBoxW(nullptr, wide.c_str(), L"FM4ever",
              MB_OK | (error ? MB_ICONERROR : MB_ICONWARNING) | MB_TOPMOST | MB_SETFOREGROUND);
#else
  std::fprintf(stderr, "%s\n", text.c_str());
  std::fflush(stderr);
  SDL_ShowSimpleMessageBox(error ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_WARNING, "FM4ever", text.c_str(), nullptr);
#endif
}

bool g_ran = false;
std::string g_answer = "any";
std::vector<std::string> g_lines;
std::string g_switched_to;

}  // namespace

std::string Run() {
  if (g_ran) return g_answer;
  g_ran = true;
  const auto start = std::chrono::steady_clock::now();

  Simulation simulation;
#if FM4EVER_DEV_TOOLS
  simulation = ParseSimulation(REXCVAR_GET(fm4_gpu_check_simulate));
  for (const std::string& word : simulation.unknown) {
    REXLOG_WARN("[gpucheck] fm4_gpu_check_simulate: '{}' is not one of no_d3d12, no_sm6, vulkan_old, vulkan_feature",
                word);
  }
  if (simulation.Any()) REXLOG_WARN("[gpucheck] simulated failures: {}", REXCVAR_GET(fm4_gpu_check_simulate));
#endif

  Inputs in;
#if defined(_WIN32)
  in.d3d12_built = true;
#endif
#if FM4_RENDERER_HAS_VULKAN
  in.vulkan_built = true;
#endif
  // gpu_backend: the GPU plugin's own setting, there once its DLL is loaded ("" before: "any").
  in.choice = ParseChoice(Flag("gpu_backend"));
  in.enforce = Flag("fm4_renderer_present") == "true";
  const Api preferred = Preferred(in.choice, in.d3d12_built, in.vulkan_built);

  D3d12Caps d3d12;
  VulkanCaps vulkan;
  Found d3d12_found, vulkan_found;
  auto probe = [&](Api api) {
    if (api == Api::kD3d12) {
#if defined(_WIN32)
      d3d12 = ProbeD3d12(&d3d12_found);
      Simulate(simulation, &d3d12, nullptr);
      in.d3d12_ok = D3d12Problem(d3d12).empty();
#endif
    } else if (api == Api::kVulkan) {
#if FM4_RENDERER_HAS_VULKAN
      vulkan = ProbeVulkan(&vulkan_found);
      Simulate(simulation, nullptr, &vulkan);
      in.vulkan_ok = VulkanMissing(vulkan).empty();
#endif
    }
  };
  probe(preferred);
  const bool preferred_ok = preferred == Api::kD3d12 ? in.d3d12_ok : in.vulkan_ok;
  const Api other = Other(preferred);
  const bool other_built = other == Api::kD3d12 ? in.d3d12_built : other == Api::kVulkan && in.vulkan_built;
  if (!preferred_ok && other_built) probe(other);
  const Decision decision = Decide(in);
  if (decision.use != Api::kD3d12) ReleaseProbeDevice();

  if (in.d3d12_built) {
    g_lines.push_back("Direct3D 12 check: " + (d3d12_found.ran ? D3d12Line(d3d12, d3d12_found)
                                                               : std::string("not needed (Vulkan passes)")));
  }
  if (in.vulkan_built) {
    g_lines.push_back("Vulkan check: " + (vulkan_found.ran ? VulkanLine(vulkan, vulkan_found)
                                                           : std::string("not needed (Direct3D 12 passes)")));
  }
  std::string verdict;
  switch (decision.outcome) {
    case Outcome::kRun:
      verdict = preferred_ok ? fmt::format("{} passes", ApiName(decision.use))
                             : fmt::format("{} fails, started anyway: FM4ever's renderer is off (fm4_renderer_present)",
                                           ApiName(decision.use));
      break;
    case Outcome::kSwitchQuietly:
      verdict = fmt::format("{} can't run FM4ever's renderer here: this start uses {} (GRAPHICS API left as it is)",
                            ApiName(decision.failed), ApiName(decision.use));
      break;
    case Outcome::kSwitchAndTell:
      verdict = fmt::format("GRAPHICS API {} can't run here: this start uses {}, and a message says so (GRAPHICS API "
                            "left as it is)",
                            ApiMenuName(decision.failed), ApiName(decision.use));
      break;
    case Outcome::kRefuse:
      verdict = "no graphics API here can run FM4ever's renderer: the message, then the game closes";
      break;
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  g_lines.push_back(fmt::format("Graphics check: {} ({:.0f} ms)", verdict, ms));
  for (const std::string& line : g_lines) {
    if (decision.outcome == Outcome::kRefuse) {
      REXLOG_ERROR("[gpucheck] {}", line);  // also in an ERRORS ONLY log
    } else {
      REXLOG_INFO("[gpucheck] {}", line);
    }
  }

  // The card the message names: the one the failing API found, else the other's.
  auto card_of = [&](Api api) {
    const std::string& first = api == Api::kVulkan ? vulkan_found.card : d3d12_found.card;
    const std::string& second = api == Api::kVulkan ? d3d12_found.card : vulkan_found.card;
    return first.empty() ? second : first;
  };
  switch (decision.outcome) {
    case Outcome::kRun:
      // As the plugin would pick (an explicit name also covers a choice of an API this build lacks).
      g_answer = ApiPluginName(decision.use);
      break;
    case Outcome::kSwitchQuietly:
      g_answer = ApiPluginName(decision.use);
      g_switched_to = ApiName(decision.use);
      break;
    case Outcome::kSwitchAndTell:
      g_answer = ApiPluginName(decision.use);
      g_switched_to = ApiName(decision.use);
      Show(SwitchText(decision.failed, decision.use, card_of(decision.failed)), false, simulation.Any());
      break;
    case Outcome::kRefuse: {
#if defined(_WIN32)
      const std::string text = RefusalText(true, card_of(Api::kD3d12));
#else
      const std::string text = RefusalText(false, card_of(Api::kVulkan));
#endif
      REXLOG_ERROR("[gpucheck] the player's message: {}", OneLine(text));
      rex::FlushLogging();
      Show(text, true, simulation.Any());
      REXLOG_ERROR("[gpucheck] closing: this graphics card or driver can't run FM4ever");
      rex::FlushLogging();
      std::exit(1);
    }
  }
  return g_answer;
}

void ReleaseProbeDevice() {
#if defined(_WIN32)
  g_probe_device.Reset();
#endif
}

std::vector<std::string> SummaryLines() { return g_lines; }

std::string SwitchedTo() { return g_switched_to; }

}  // namespace fm4::gpu_check
