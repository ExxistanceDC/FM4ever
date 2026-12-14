// DLSS's render preset on weaker cards: the
// rule both DLSS backends (d3d12\upscale_dlss.cpp, vulkan\upscale_dlss.cpp) follow when they make a DLSS
// feature. Header-only and free of NGX, so fm4_dlss_preset_test checks it without a GPU.
//
// - RTX 20 / 30 (Turing, Ampere: no FP8 in their tensor cores): preset K in every quality mode. Since DLSS 4.5
//   (310.5.0) the DLL's own default is M at Performance and L at Ultra Performance, which NVIDIA's DLSS
//   Programming Guide (section 3.12) calls "peak performant on RTX 40 series GPUs and above"; on a 2080 Ti its
//   table has M at 1.9x the cost of K (3.41 against 1.80 ms, Performance at 1440p output).
// - Only with a DLL that has K: 310.2.1 and later. The DLL is
//   the player's own: an older one gets no request and keeps its own model.
// - RTX 40 / 50 and anything not recognised: no request, the DLL's default.
// - The dev build's test aids: FM4_DEBUG_DLSS_PRESET (a letter) asks for that preset whatever the card and
//   DLL; FM4_DEBUG_DLSS_GPU_CLASS (turing / ampere / ada / unknown) stands in for the card's class.
//
// The driver's own override (NVIDIA app > DLSS Override - Model Presets,
// Profile Inspector) is applied by the driver over the application's settings,
// so a preset asked for here does not stop the choice (acceptance 3).
//
// The card's class comes from its PCI device id: neither NGX nor the drivers' graphics APIs name the
// architecture (NGX's MinHWArchitecture is a feature's minimum, not the GPU's), and NVAPI is not linked.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include <fm4setup/dlss.h>

namespace renderer::exec::dlss_preset {

inline constexpr uint32_t kNvidiaVendor = 0x10DE;

enum class GpuClass { kUnknown, kTuring, kAmpere, kAdaOrNewer };

inline const char* GpuClassName(GpuClass c) {
  switch (c) {
    case GpuClass::kTuring: return "Turing (RTX 20)";
    case GpuClass::kAmpere: return "Ampere (RTX 30)";
    case GpuClass::kAdaOrNewer: return "RTX 40 or newer";
    case GpuClass::kUnknown: break;
  }
  return "not recognised";
}

// An NVIDIA GPU's class from its PCI device id. The ranges are the chips' blocks in NVIDIA's own list of
// device ids, the Linux driver README's appendix "Supported NVIDIA GPU Products" (driver 570.86.16,
// download.nvidia.com/XFree86/Linux-x86_64/570.86.16/README/supportedchips.html, read):
//   0x1E00-0x1FFF Turing TU102 / TU104 / TU106 / TU117 (TITAN RTX, RTX 2060-2080 Ti, Quadro RTX; GTX 16 /
//                 MX on TU117 have no DLSS, so their class does not matter)
//   0x2180-0x21FF Turing TU116 (GTX 16: no DLSS)
//   0x2080-0x20FF Ampere GA100 (A100, A30, A800)
//   0x2200-0x22FF Ampere GA102 (RTX 3080-3090 Ti, RTX A4500-A6000, A10, A40)
//   0x2300-0x23FF Hopper GH100 (H100, H200, GH200): FP8 tensor cores, so with the RTX 40 cards
//   0x2400-0x25FF Ampere GA103 / GA104 / GA106 / GA107 (RTX 2050, RTX 3050-3070 Ti, RTX A400-A5500)
//   0x2600-0x28FF Ada AD102-AD107 (RTX 40, RTX Ada, L4 / L40; the "RTX 3050 A Laptop" 0x2822 / 0x28A3 is an
//                 Ada chip, FP8 included)
//   0x2900-0x2FFF Blackwell (B200 0x2901, RTX 5090 0x2B85, RTX 5080 0x2C02, and the rest of the RTX 50)
// Anything else (older ids, gaps, ids past 0x2FFF) is not recognised: no request, which is also what
// newer cards get.
inline GpuClass ClassifyNvidiaDevice(uint32_t device_id) {
  const auto in = [&](uint32_t lo, uint32_t hi) { return device_id >= lo && device_id <= hi; };
  if (in(0x1E00, 0x1FFF) || in(0x2180, 0x21FF)) return GpuClass::kTuring;
  if (in(0x2080, 0x20FF) || in(0x2200, 0x22FF) || in(0x2400, 0x25FF)) return GpuClass::kAmpere;
  if (in(0x2300, 0x23FF) || in(0x2600, 0x2FFF)) return GpuClass::kAdaOrNewer;
  return GpuClass::kUnknown;
}

// FM4_DEBUG_DLSS_GPU_CLASS's value: "turing", "ampere", "ada" (or "newer"), "unknown"; anything else is not
// a class (the adapter's ids decide).
inline bool ParseGpuClass(std::string_view text, GpuClass* out) {
  std::string t;
  for (const char c : text) t += char(std::tolower(static_cast<unsigned char>(c)));
  if (t == "turing") *out = GpuClass::kTuring;
  else if (t == "ampere") *out = GpuClass::kAmpere;
  else if (t == "ada" || t == "newer") *out = GpuClass::kAdaOrNewer;
  else if (t == "unknown") *out = GpuClass::kUnknown;
  else return false;
  return true;
}

// Whether a DLL's file version ("310.9.1", "310.2.1.0") is major.minor.build or later; unreadable is not.
inline bool VersionAtLeast(std::string_view version, int major, int minor, int build) {
  const fm4setup::DlssVersion v = fm4setup::ParseDlssVersion(version);
  if (!v.ok()) return false;
  if (v.major != major) return v.major > major;
  if (v.minor != minor) return v.minor > minor;
  return v.build >= build;
}

// What the backend knows when it makes its DLSS feature.
struct Inputs {
  bool have_ids = false;  // the adapter's PCI ids were read
  uint32_t vendor_id = 0, device_id = 0;
  std::string_view dll_version;        // the loaded DLL's file version; empty: unknown
  const char* debug_class = nullptr;   // FM4_DEBUG_DLSS_GPU_CLASS (the dev build), else null
  const char* debug_preset = nullptr;  // FM4_DEBUG_DLSS_PRESET (the dev build), else null
  // The test aids' names for the log (FM4_TEST_NOTE: empty in the end-user build, which reads neither).
  const char* debug_class_name = "";
  const char* debug_preset_name = "";
};

struct Choice {
  GpuClass gpu = GpuClass::kUnknown;
  char preset = 0;  // the letter asked for in every quality mode; 0: none, the DLL's default
  std::string log;  // the line for the log, after "[upscale] "
  // NVSDK_NGX_DLSS_Hint_Render_Preset's value for the letter (A = 1 ... K = 11); 0 = Default.
  unsigned value() const { return preset ? unsigned(preset - 'A' + 1) : 0u; }
};

// The preset is first available in 310.2.1.
inline constexpr int kPresetKMajor = 310, kPresetKMinor = 2, kPresetKBuild = 1;

inline Choice Choose(const Inputs& in) {
  Choice c;
  std::string how;
  GpuClass forced = GpuClass::kUnknown;
  if (in.debug_class && *in.debug_class && ParseGpuClass(in.debug_class, &forced)) {
    c.gpu = forced;
    how = std::string("forced by ") + (*in.debug_class_name ? in.debug_class_name : "a test aid");
  } else if (!in.have_ids) {
    how = "the adapter's PCI ids not read";
  } else if (in.vendor_id != kNvidiaVendor) {
    char text[64];
    std::snprintf(text, sizeof(text), "PCI vendor 0x%04X, not NVIDIA", unsigned(in.vendor_id));
    how = text;
  } else {
    c.gpu = ClassifyNvidiaDevice(in.device_id);
    char text[40];
    std::snprintf(text, sizeof(text), "PCI device id 0x%04X", unsigned(in.device_id));
    how = text;
  }
  const std::string dll = in.dll_version.empty() ? std::string("version unknown") : std::string(in.dll_version);
  std::string asked;
  if (in.debug_preset && *in.debug_preset >= 'A') {
    // As earlier: the test aid's letter, whatever the card and the DLL.
    c.preset = *in.debug_preset;
    asked = std::string("preset ") + c.preset + " asked for in every quality mode (" +
            (*in.debug_preset_name ? in.debug_preset_name : "a test aid") + ")";
  } else if (c.gpu != GpuClass::kTuring && c.gpu != GpuClass::kAmpere) {
    asked = c.gpu == GpuClass::kAdaOrNewer ? "none: the DLL's default"
                                           : "none: the DLL's default (card not recognised)";
  } else if (!VersionAtLeast(in.dll_version, kPresetKMajor, kPresetKMinor, kPresetKBuild)) {
    asked = "none: the DLL's default (it has no preset K: older than 310.2.1)";
  } else {
    c.preset = 'K';
    asked = "preset K asked for in every quality mode (the lighter model for RTX 20 / 30)";
  }
  c.log = std::string("DLSS preset: GPU ") + GpuClassName(c.gpu) + " (" + how + "), DLL " + dll + ": " + asked;
  return c;
}

// The model a DLSS feature actually runs. NGX has no query for it: the SDK's parameters set a preset
// (DLSS.Hint.Render.Preset.*) but none reads one back, and a driver override (NVIDIA app > DLSS Override, Profile
// Inspector) is applied inside NGX. NGX's own log names it while it makes the feature (verbose level, NGX's
// LoggingInfo callback; nothing per frame): "Dltss training set is : <name>_weightsdesc" for the transformer
// presets J / K, "DLSS-D Mode NVSDK_NGX_DLSS_Denoise_Mode_DLUnified (1)" for M and L, which the log does not tell
// apart. The names are NGX's internal ones, read from DLL 310.7.128 with each preset asked for (FM4_DEBUG_DLSS_PRESET):
// K garrulous_pillbug_424, J ochre_eagle_519; another DLL may name others (then the name is logged as it is).
struct SeenModel {
  char letter = 0;   // 'J', 'K', 'U' (M or L), 0: not seen / a name not in the table
  std::string text;  // for the log
};

// One NGX log message; true when it named the model of the feature being made.
inline bool ModelFromNgxMessage(std::string_view m, SeenModel* out) {
  constexpr std::string_view kSet = "Dltss training set is :";
  if (const size_t at = m.find(kSet); at != std::string_view::npos) {
    std::string_view name = m.substr(at + kSet.size());
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) name.remove_prefix(1);
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.remove_suffix(1);
    if (const size_t s = name.rfind("_weightsdesc"); s != std::string_view::npos) name = name.substr(0, s);
    out->letter = name == "garrulous_pillbug_424" ? 'K' : name == "ochre_eagle_519" ? 'J' : 0;
    out->text = out->letter ? std::string(1, out->letter) + " (NGX's training set " + std::string(name) + ")"
                            : "a model NGX names " + std::string(name) + " (not in FM4ever's table)";
    return true;
  }
  if (m.find("DLSS-D Mode") != std::string_view::npos && m.find("DLUnified") != std::string_view::npos) {
    out->letter = 'U';
    out->text = "M or L (NGX's unified model; its log does not tell the two apart)";
    return true;
  }
  return false;
}

// The DLL's own default for a quality mode (NVSDK_NGX_PerfQuality_Value: 0 MaxPerf, 1 Balanced, 2 MaxQuality,
// 3 UltraPerformance, 4 UltraQuality, 5 DLAA), as the SDK's preset comments give it for DLSS 4.5: M at
// Performance, L at Ultra Performance, K otherwise.
inline char DefaultPresetFor(unsigned perf_quality) {
  return perf_quality == 0 ? 'M' : perf_quality == 3 ? 'L' : 'K';
}

// The log line after a feature is made: what ran, what was asked, and whether the two disagree (a driver override).
inline std::string ModelLine(const SeenModel& seen, char asked, unsigned perf_quality) {
  const char expected = asked ? asked : DefaultPresetFor(perf_quality);
  std::string line = "DLSS model in use: " + (seen.text.empty() ? std::string("not named by NGX's log") : seen.text) +
                     "; asked: " + (asked ? std::string("preset ") + asked : std::string("none (the DLL's default, ") +
                                                                               expected + " for this mode)");
  const bool unified = expected == 'M' || expected == 'L';
  const bool agrees = !seen.letter || (unified ? seen.letter == 'U' : seen.letter == expected);
  if (!agrees) line += " - not what was asked: a driver override (NVIDIA app DLSS Override or Profile Inspector)?";
  return line;
}

}  // namespace renderer::exec::dlss_preset
