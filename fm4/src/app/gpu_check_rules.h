// The start-up graphics check's rules (app\gpu_check.h): what FM4ever's renderer needs from Direct3D 12 and Vulkan,
// which graphics API a start uses when the chosen one can't run, and the player's messages. No platform calls here:
// app\gpu_check.cpp asks the driver, fm4_gpu_check_test checks these rules.
//
// What the renderer needs:
// - Direct3D 12: a device at feature level 11_0 on the adapter the SDK picks (its d3d12_provider.cpp) and shader
//   model 6.0 in the driver: the renderer's own compute and present shaders are DXIL cs_6_0 / vs_6_0 / ps_6_0
//   (renderer\CMakeLists.txt), so without it the first pipeline fails. Resource binding tier 1 is enough (unused table
//   entries are null views); typed UAV stores are asked per format and have fallbacks; both are logged only.
// - Vulkan: a 1.3 device with dynamic rendering, synchronization2 and timeline semaphores,
//   VK_EXT_robustness2's null descriptors (renderer\vulkan\device.cpp CreateLogicalDevice
//   / InitializeShared), and what the converted shaders declare: the Vulkan memory model,
//   buffer device addresses, shader draw parameters, demote to helper invocation.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::gpu_check {

enum class Api { kNone, kD3d12, kVulkan };

// GRAPHICS API as set (the SDK plugin's gpu_backend): "any" (the default: Direct3D 12 where it is built in), "d3d12"
// or "vulkan" (PC GRAPHICS > GRAPHICS API writes these two).
enum class Choice { kAny, kD3d12, kVulkan };

inline Choice ParseChoice(std::string_view value) {
  if (value == "d3d12") return Choice::kD3d12;
  if (value == "vulkan") return Choice::kVulkan;
  return Choice::kAny;
}

inline const char* ApiName(Api api) {
  return api == Api::kD3d12 ? "Direct3D 12" : api == Api::kVulkan ? "Vulkan" : "none";
}
// As PC GRAPHICS > GRAPHICS API shows it.
inline const char* ApiMenuName(Api api) {
  return api == Api::kD3d12 ? "DIRECT3D 12" : api == Api::kVulkan ? "VULKAN" : "";
}
// The name the SDK plugin's factory takes (GpuCreateInfo::backend).
inline const char* ApiPluginName(Api api) {
  return api == Api::kD3d12 ? "d3d12" : api == Api::kVulkan ? "vulkan" : "any";
}

// ---- Direct3D 12 ------------------------------------------------------------------------------------------------

constexpr uint32_t kShaderModel60 = 0x60;  // D3D_SHADER_MODEL_6_0

struct D3d12Caps {
  bool runtime = false;          // d3d12.dll and D3D12CreateDevice are there (Windows 10 or later)
  bool device = false;           // an adapter made a feature level 11_0 device
  uint32_t feature_level = 0;    // D3D_FEATURE_LEVEL_*: 0xb000 = 11_0 ... 0xc200 = 12_2
  uint32_t shader_model = 0;     // D3D_SHADER_MODEL_*: 0x51 = 5.1, 0x60 = 6.0 ...
  uint32_t binding_tier = 0;     // D3D12_RESOURCE_BINDING_TIER_*, 1-3
};

// Why Direct3D 12 can't run FM4ever's renderer; empty when it can.
inline std::string D3d12Problem(const D3d12Caps& c) {
  if (!c.runtime) return "no Direct3D 12 on this system (d3d12.dll)";
  if (!c.device) return "no graphics adapter makes a Direct3D 12 device at feature level 11_0";
  if (c.shader_model < kShaderModel60) return "the driver has no shader model 6.0";
  return {};
}

// "12_2" from D3D_FEATURE_LEVEL_12_2 (0xc200).
inline std::string FeatureLevelText(uint32_t level) {
  if (!level) return "unknown";
  char text[16];
  std::snprintf(text, sizeof(text), "%u_%u", (level >> 12) & 0xF, (level >> 8) & 0xF);
  return text;
}

// "6.0" from D3D_SHADER_MODEL_6_0 (0x60).
inline std::string ShaderModelText(uint32_t model) {
  if (!model) return "unknown";
  char text[16];
  std::snprintf(text, sizeof(text), "%u.%u", (model >> 4) & 0xF, model & 0xF);
  return text;
}

// ---- Vulkan -----------------------------------------------------------------------------------------------------

constexpr uint32_t VulkanVersion(uint32_t major, uint32_t minor) { return (major << 22) | (minor << 12); }
constexpr uint32_t kVulkan13 = VulkanVersion(1, 3);

struct VulkanCaps {
  bool loader = false;            // a Vulkan loader and instance
  bool device = false;            // a physical device
  uint32_t api = 0;               // the device's apiVersion (VK_MAKE_API_VERSION, variant 0)
  bool dynamic_rendering = false;
  bool synchronization2 = false;
  bool timeline_semaphore = false;
  bool buffer_device_address = false;
  bool vulkan_memory_model = false;
  bool shader_draw_parameters = false;
  bool demote_to_helper = false;   // shaderDemoteToHelperInvocation
  bool null_descriptor = false;    // VK_EXT_robustness2's nullDescriptor
};

inline std::string VulkanVersionText(uint32_t v) {
  char text[24];
  std::snprintf(text, sizeof(text), "%u.%u.%u", (v >> 22) & 0x7F, (v >> 12) & 0x3FF, v & 0xFFF);
  return text;
}

// What the device lacks of what FM4ever's renderer needs: empty when it has it all.
inline std::vector<std::string> VulkanMissing(const VulkanCaps& c) {
  if (!c.loader) return {"a Vulkan driver"};
  if (!c.device) return {"a Vulkan graphics device"};
  if (c.api < kVulkan13) return {"Vulkan 1.3 (the driver has " + VulkanVersionText(c.api) + ")"};
  std::vector<std::string> missing;
  if (!c.dynamic_rendering) missing.push_back("dynamic rendering");
  if (!c.synchronization2) missing.push_back("synchronization2");
  if (!c.timeline_semaphore) missing.push_back("timeline semaphores");
  if (!c.buffer_device_address) missing.push_back("buffer device address");
  if (!c.vulkan_memory_model) missing.push_back("the Vulkan memory model");
  if (!c.shader_draw_parameters) missing.push_back("shader draw parameters");
  if (!c.demote_to_helper) missing.push_back("demote to helper invocation");
  if (!c.null_descriptor) missing.push_back("VK_EXT_robustness2 null descriptors");
  return missing;
}

inline std::string Joined(const std::vector<std::string>& parts) {
  std::string text;
  for (const std::string& p : parts) text += (text.empty() ? "" : ", ") + p;
  return text;
}

// ---- The decision -----------------------------------------------------------------------------------------------

// The API a start tries first: the one chosen, or with "any" (or a choice this build lacks) the first built in,
// Direct3D 12 before Vulkan, as the SDK plugin picks.
inline Api Preferred(Choice choice, bool d3d12_built, bool vulkan_built) {
  if (choice == Choice::kD3d12 && d3d12_built) return Api::kD3d12;
  if (choice == Choice::kVulkan && vulkan_built) return Api::kVulkan;
  return d3d12_built ? Api::kD3d12 : vulkan_built ? Api::kVulkan : Api::kNone;
}

inline Api Other(Api api) { return api == Api::kD3d12 ? Api::kVulkan : api == Api::kVulkan ? Api::kD3d12 : Api::kNone; }

struct Inputs {
  Choice choice = Choice::kAny;
  bool d3d12_built = false;
  bool vulkan_built = false;
  // The checks' verdicts; an API not checked (not built, or not needed) counts as failing.
  bool d3d12_ok = false;
  bool vulkan_ok = false;
  // FM4ever's own renderer draws (fm4_renderer_present): its needs are enforced. Off (the SDK's emulated GPU, a
  // development setting), the start goes ahead as it always did.
  bool enforce = true;
};

enum class Outcome {
  kRun,             // the preferred API can run (or nothing is enforced): the plugin picks as it always did
  kSwitchQuietly,   // GRAPHICS API "any" and its API can't run, the other can: that one, with a log line
  kSwitchAndTell,   // the API the player chose can't run, the other can: that one, and a message saying so
  kRefuse,          // neither can: the message, then the game closes
};

struct Decision {
  Outcome outcome = Outcome::kRun;
  Api use = Api::kNone;     // the API this start uses (kRefuse: none)
  Api failed = Api::kNone;  // the API that can't run (kSwitch*, kRefuse: the preferred one)
};

inline Decision Decide(const Inputs& in) {
  const Api preferred = Preferred(in.choice, in.d3d12_built, in.vulkan_built);
  auto ok = [&in](Api api) {
    return (api == Api::kD3d12 && in.d3d12_built && in.d3d12_ok) || (api == Api::kVulkan && in.vulkan_built && in.vulkan_ok);
  };
  if (preferred == Api::kNone) return {Outcome::kRefuse, Api::kNone, Api::kNone};
  if (!in.enforce || ok(preferred)) return {Outcome::kRun, preferred, Api::kNone};
  const Api other = Other(preferred);
  if (ok(other)) {
    // A choice this build has, made in PC GRAPHICS; "any" (or a choice of an API not built in) is no choice.
    const bool chosen = (in.choice == Choice::kD3d12 && preferred == Api::kD3d12) ||
                        (in.choice == Choice::kVulkan && preferred == Api::kVulkan);
    return {chosen ? Outcome::kSwitchAndTell : Outcome::kSwitchQuietly, other, preferred};
  }
  return {Outcome::kRefuse, Api::kNone, preferred};
}

// ---- The player's messages (GAME MESSAGES) -----------------------------------------

// Neither API can run: the game closes. `windows`: the Windows build's text (DirectX 12), else the Linux build's
// (Vulkan). `card`: the graphics card found, or empty.
inline std::string RefusalText(bool windows, std::string_view card) {
  std::string text = card.empty() ? std::string("FM4ever can't run on this graphics card or driver.")
                                   : "FM4ever can't run on this graphics card or driver: " + std::string(card) + ".";
  text += windows ? "\n\nIt needs DirectX 12 with Shader Model 6.0 (a GeForce GTX 750 Ti or GTX 900, Radeon RX 400, "
                    "Intel HD Graphics 500 series or newer) on Windows 10 or 11. Updating the graphics driver may help."
                  : "\n\nIt needs Vulkan 1.3 (a GeForce GTX 750 Ti or GTX 900, Radeon RX 400, Intel HD Graphics 500 "
                    "series or newer). Updating the graphics driver may help.";
  return text;
}

// The API the player chose can't run, `used` can: the game starts with that one.
inline std::string SwitchText(Api failed, Api used, std::string_view card) {
  std::string text = std::string("FM4ever can't use ") + ApiMenuName(failed) + " on this graphics card or driver";
  text += card.empty() ? std::string(".") : ": " + std::string(card) + ".";
  text += std::string("\n\nIt starts with ") + ApiMenuName(used) + " instead. Choose " + ApiMenuName(used) +
          " in PC GRAPHICS > GRAPHICS API to stop this message.";
  return text;
}

// ---- The development build's simulated failures (fm4_gpu_check_simulate) ----------------------------------------

struct Simulation {
  bool no_d3d12 = false;        // no adapter makes a Direct3D 12 device
  bool no_sm6 = false;          // the driver's shader model is 5.1
  bool vulkan_old = false;      // the device is Vulkan 1.2
  bool vulkan_feature = false;  // the device lacks VK_EXT_robustness2's null descriptors
  std::vector<std::string> unknown;  // words not understood
  bool Any() const { return no_d3d12 || no_sm6 || vulkan_old || vulkan_feature; }
};

// "no_sm6,vulkan_old": words split on commas, spaces or semicolons.
inline Simulation ParseSimulation(std::string_view text) {
  Simulation s;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find_first_of(", ;", at);
    if (end == std::string_view::npos) end = text.size();
    const std::string_view word = text.substr(at, end - at);
    if (word == "no_d3d12") {
      s.no_d3d12 = true;
    } else if (word == "no_sm6") {
      s.no_sm6 = true;
    } else if (word == "vulkan_old") {
      s.vulkan_old = true;
    } else if (word == "vulkan_feature") {
      s.vulkan_feature = true;
    } else if (!word.empty()) {
      s.unknown.emplace_back(word);
    }
    at = end + 1;
  }
  return s;
}

inline void Simulate(const Simulation& s, D3d12Caps* d3d12, VulkanCaps* vulkan) {
  if (d3d12 && s.no_d3d12) {
    d3d12->device = false;
    d3d12->feature_level = 0;
    d3d12->shader_model = 0;
    d3d12->binding_tier = 0;
  }
  if (d3d12 && s.no_sm6 && d3d12->device) d3d12->shader_model = 0x51;
  if (vulkan && s.vulkan_old && vulkan->device) vulkan->api = VulkanVersion(1, 2);
  if (vulkan && s.vulkan_feature) vulkan->null_descriptor = false;
}

}  // namespace fm4::gpu_check
