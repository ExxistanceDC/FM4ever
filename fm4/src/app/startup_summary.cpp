// The log's start-up summary; see startup_summary.h.
#include "app/startup_summary.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <rex/ui/d3d12/d3d12_provider.h>
#else
#include <sys/stat.h>

#include "app/display_sdl.h"
#include "app/win32_shim.h"
#endif
#if FM4_RENDERER_HAS_VULKAN
#include <rex/ui/vulkan/provider.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#include "app/gpu_check.h"
#include "app/system_info.h"
#include "app/user_settings.h"
#include "fm4ever_version.h"
#include "gpu/hdr_display.h"
#include "gpu/shadow_capture.h"
#include "app/path_text.h"
#include "app/dev_tools.h"

FM4_DEV_CVAR_BOOL(fm4_debug_settings_rows, false, "FM4",
                  "Test aid: the start-up summary also lists PC DISPLAY's and PC GRAPHICS' rows whole - "
                  "label, shown or hidden, the current choice, every choice and the description - as the "
                  "pages read them now (pictures of the pages without opening them)");

namespace fm4::startup_summary {
namespace {

namespace fs = std::filesystem;
using fm4::settings::Page;

// fm4_debug_settings_rows: one line a row, fields apart by " | ", choices by " ; ".
void LogRows(Page page, const char* name) {
  const std::vector<fm4::settings::Setting> rows = fm4::settings::Snapshot(page);
  std::vector<int> current;
  for (const fm4::settings::Setting& s : rows) current.push_back(s.current);
  const std::vector<bool> hidden = fm4::settings::HiddenRows(page, current);
  for (size_t k = 0; k < rows.size(); ++k) {
    const fm4::settings::Setting& s = rows[k];
    std::string choices;
    for (const std::string& c : s.choices) choices += (choices.empty() ? "" : " ; ") + c;
    REXLOG_INFO("[settings rows] {} | {} | {} | {} | {} | {}", name, s.label,
                k < hidden.size() && hidden[k] ? "hidden" : "shown", s.current, choices, s.description);
  }
}

Context g_context;
std::string g_renderer, g_gpu;  // as the renderer started (Start)
std::mutex g_mutex;
std::string g_last_display;  // the Display line last logged (under g_mutex)

bool LogTakesInfo() {
  const auto* logger = rex::GetLoggerRaw(rex::log::core());
  return logger && logger->should_log(spdlog::level::info);
}

std::string Flag(std::string_view name) { return rex::cvar::GetFlagByName(name); }

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// When the exe was written (its build, unless copied with a new date), local time: " ".
std::string ExeTime() {
#if defined(_WIN32)
  std::vector<wchar_t> path(32768);
  const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
  WIN32_FILE_ATTRIBUTE_DATA data{};
  FILETIME local_time{};
  SYSTEMTIME t{};
  if (!length || !GetFileAttributesExW(path.data(), GetFileExInfoStandard, &data) ||
      !FileTimeToLocalFileTime(&data.ftLastWriteTime, &local_time) || !FileTimeToSystemTime(&local_time, &t)) {
    return {};
  }
  return fmt::format("{:04}-{:02}-{:02} {:02}:{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
#else
  struct stat info{};
  if (stat("/proc/self/exe", &info) != 0) return {};
  const std::time_t when = info.st_mtime;
  std::tm local{};
  if (localtime_s(&local, &when) != 0) return {};
  char text[32];
  std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
  return text;
#endif
}

std::string BuildLine() {
  const std::string when = ExeTime();
  return fmt::format("{} (build {}{})", FM4EVER_BUILD_LINE, FM4EVER_BUILD_ID,
                     when.empty() ? std::string() : ", exe of " + when);
}

#if FM4_RENDERER_HAS_VULKAN
// The Vulkan device's name, video memory (its largest device-local heap) and driver.
std::string VulkanGpu(const rex::ui::vulkan::VulkanDevice& device) {
  const rex::ui::vulkan::VulkanDevice::Properties& p = device.properties();
  const auto& functions = device.vulkan_instance()->functions();
  std::string text = p.deviceName;
  VkDeviceSize heap = 0;
  if (functions.vkGetPhysicalDeviceMemoryProperties) {
    VkPhysicalDeviceMemoryProperties memory{};
    functions.vkGetPhysicalDeviceMemoryProperties(device.physical_device(), &memory);
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
      if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
        heap = std::max(heap, memory.memoryHeaps[i].size);
      }
    }
  }
  if (heap) text += fmt::format(", {:.0f} GB video memory", double(heap) / double(1ull << 30));
  // The driver's own name and version (VK_KHR_driver_properties, which the device enabled when it
  // reports a driver ID), else its packed version number.
  std::string driver;
  if (p.driverID != VkDriverId(0) && functions.vkGetPhysicalDeviceProperties2) {
    VkPhysicalDeviceDriverProperties properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = &properties;
    functions.vkGetPhysicalDeviceProperties2(device.physical_device(), &properties2);
    driver = fmt::format("{} {}", properties.driverName, properties.driverInfo);
    while (!driver.empty() && driver.back() == ' ') driver.pop_back();
  }
  if (driver.empty()) {
    const uint32_t v = p.driverVersion;
    driver = p.vendorID == 0x10DE
                 ? fmt::format("NVIDIA {}.{:02}", (v >> 22) & 0x3FF, (v >> 14) & 0xFF)
                 : fmt::format("{}.{}.{}", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
  }
  text += fmt::format(", driver {} (Vulkan {}.{}.{})", driver, VK_API_VERSION_MAJOR(p.apiVersion),
                      VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
  return text;
}
#endif

// The graphics API running, the renderer drawing (FM4ever's own, or the SDK's emulated GPU when it
// did not start) and against the GRAPHICS API chosen; and the graphics card the device is on.
void Renderer(rex::system::IGraphicsSystem* graphics, std::string* renderer, std::string* gpu) {
  rex::ui::GraphicsProvider* provider = graphics ? graphics->provider() : nullptr;
  std::string api;
#if defined(_WIN32)
  if (auto* d3d12 = dynamic_cast<rex::ui::d3d12::D3D12Provider*>(provider); d3d12 && d3d12->GetDevice()) {
    api = "Direct3D 12";
    const LUID luid = d3d12->GetDevice()->GetAdapterLuid();
    const system_info::Adapter a = system_info::AdapterByLuid(luid.LowPart, luid.HighPart);
    if (a.found) {
      *gpu = fmt::format("{}, {:.0f} GB video memory", a.name, a.video_memory_gb);
      if (!a.driver.empty()) *gpu += ", driver " + a.driver;
    }
  }
#endif
#if FM4_RENDERER_HAS_VULKAN
  if (auto* vulkan = dynamic_cast<rex::ui::vulkan::VulkanProvider*>(provider);
      api.empty() && vulkan && vulkan->vulkan_device()) {
    api = "Vulkan";
    *gpu = VulkanGpu(*vulkan->vulkan_device());
  }
#endif
  if (gpu->empty()) *gpu = "unknown";
  if (api.empty()) {
    *renderer = "none: the graphics device did not start";
    return;
  }
  *renderer = api;
  if (fm4::gpu::NativeRendererPresenting()) {
    *renderer += ", FM4ever's renderer";
  } else if (Flag("fm4_renderer_present") == "true") {
    *renderer += ", fallen back to the emulated GPU: FM4ever's renderer did not start (the errors above say why)";
  } else {
    *renderer += ", the emulated GPU (fm4_renderer_present off)";
  }
#if defined(_WIN32) && FM4_RENDERER_HAS_VULKAN
  // PC GRAPHICS > GRAPHICS API (gpu_backend; "any" is Direct3D 12).
  const std::string chosen = Flag("gpu_backend") == "vulkan" ? "Vulkan" : "Direct3D 12";
  if (chosen == api) {
    *renderer += fmt::format(" (GRAPHICS API {})", api == "Vulkan" ? "VULKAN" : "DIRECT3D 12");
  } else if (fm4::gpu_check::SwitchedTo() == api) {
    // The start-up graphics check switched (app\gpu_check.h): the setting is left as it is.
    *renderer += fmt::format(
        " - GRAPHICS API is {}, which can't run on this graphics card or driver (Graphics check below)", chosen);
  } else {
    *renderer += fmt::format(" - GRAPHICS API is {}, which did not start", chosen);
  }
#endif
}

std::string WindowMode() {
  if (Flag("fullscreen") == "true") {
    return Flag("fullscreen_exclusive") == "true" ? "exclusive fullscreen" : "borderless fullscreen";
  }
  uint32_t w = 0, h = 0;
  if (g_context.window) {
    w = g_context.window->GetActualPhysicalWidth();
    h = g_context.window->GetActualPhysicalHeight();
  }
  return w && h ? fmt::format("windowed, {} x {}", w, h) : std::string("windowed");
}

// The display the game's window is on: its name, mode, HDR; and the window's mode.
std::string DisplayLine() {
#if defined(_WIN32)
  const std::wstring device = fm4::settings::GameDisplayName();
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  std::string text;
  const fm4::gpu::HdrDisplay hdr = fm4::gpu::CurrentHdrDisplay();
  if (hdr.known && hdr.device == device && !hdr.monitor.empty()) text = hdr.monitor + ", ";
  text += EnumDisplaySettingsW(device.empty() ? nullptr : device.c_str(), ENUM_CURRENT_SETTINGS, &mode)
              ? fmt::format("{} x {} at {} Hz", mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency)
              : std::string("mode unknown");
  if (hdr.known && hdr.device == device) {
    text += hdr.hdr_on          ? ", Windows HDR on"
            : hdr.hdr_supported ? ", Windows HDR off (the display can do HDR)"
                                : ", no HDR";
  }
#else
  const fm4::display_sdl::Display d = fm4::display_sdl::Current();
  std::string text = d.name.empty() ? std::string() : d.name + ", ";
  text += d.desktop.width ? fmt::format("{} x {} at {:.0f} Hz", d.desktop.width, d.desktop.height, d.refresh_hz)
                          : std::string("mode unknown");
#endif
  return text + "; " + WindowMode();
}

// A page's rows as the menu shows them: "NAME = VALUE; ..." (rows the page hides now left out, and
// RUN BENCHMARK, which sets nothing). `changed_only`: only those away from their default.
std::string SettingsLine(Page page, bool changed_only) {
  const std::vector<fm4::settings::Setting> rows = fm4::settings::Snapshot(page);
  std::vector<int> choices;
  for (const fm4::settings::Setting& s : rows) choices.push_back(s.current);
  const std::vector<bool> hidden = fm4::settings::HiddenRows(page, choices);
  std::string text;
  for (size_t k = 0; k < rows.size(); ++k) {
    const fm4::settings::Setting& s = rows[k];
    if ((k < hidden.size() && hidden[k]) || (page == Page::kGraphics && k == fm4::settings::BenchmarkRow())) {
      continue;
    }
    if (changed_only && s.current == s.default_choice) continue;
    std::string value =
        s.current >= 0 && size_t(s.current) < s.choices.size() ? s.choices[size_t(s.current)] : std::string("?");
    // UPSCALING's choice names DLSS by its marketing name and FSR by its release: the exact version
    // after it.
    if (page == Page::kGraphics && s.label == "UPSCALING" && s.current > 0) {
      if (const std::string version = fm4::settings::UpscalerVersion();
          !version.empty() && value.find(version) == std::string::npos) {
        value += " (" + version + ")";
      }
    }
    text += fmt::format("{}{} = {}", text.empty() ? "" : "; ", s.label, value);
  }
  return text;
}

// The install: portable or normal (or folders the settings name), made by FM4ever Setup or not.
std::string InstallLine() {
  const fm4setup::InstallPaths layout = fm4setup::DefaultInstallPaths(rex::filesystem::GetExecutableFolder());
  std::string text = !Flag("game_data_root").empty() ? "game folders set in fm4.toml"
                     : layout.portable                ? "portable"
                                                      : "normal";
  if (Flag("fm4_require_profile") == "true") text += ", made by FM4ever Setup";
  return text;
}

// The game files' title update, and the content store's packages by kind (their folder names:
// 4d530910000000xx Disc 2's, 4d53091048xxxxxx ported cars, 4d53091054xxxxxx ported tracks,
// 4d530910480fxxxx FM4ever's own; the rest DLC and other packs).
std::string ContentLine() {
  std::error_code ec;
  const bool update = fs::exists(g_context.update_data_root / "default.xexp", ec) ||
                      fs::exists(g_context.game_data_root / "default.xexp", ec);
  int disc2 = 0, cars = 0, tracks = 0, other = 0;
  for (const fs::directory_entry& entry : fm4::FolderEntries(g_context.content_packages)) {
    if (!entry.is_directory(ec)) continue;
    const std::string name = Lower(fm4::PathText(entry.path().filename()));
    if (name.rfind("4d530910000000", 0) == 0) {
      ++disc2;
    } else if (name.rfind("4d530910480f", 0) == 0) {
      continue;
    } else if (name.rfind("4d53091048", 0) == 0) {
      ++cars;
    } else if (name.rfind("4d53091054", 0) == 0) {
      ++tracks;
    } else {
      ++other;
    }
  }
  return fmt::format("title update {}; Disc 2 packages {} of 4; DLC and other packs {}; ported cars {}, tracks {}",
                     update ? "found" : "MISSING", disc2, other, cars, tracks);
}

// Overlays and hooks loaded into the game (their files' names only, never their folders).
std::string OverlaysLine() {
  struct Known {
    const char* part;  // in the file's name, lower case
    const char* name;
  };
  static constexpr Known kKnown[] = {
      {"rtsshooks", "RivaTuner Statistics Server"},
      {"rtssvklayer", "RivaTuner Statistics Server"},
      {"graphics-hook", "OBS"},
      {"obs_vkcapture", "OBS (obs-vkcapture)"},
      {"gameoverlayrenderer", "Steam overlay"},
      {"discordhook", "Discord overlay"},
      {"nvspcap", "NVIDIA overlay"},
      {"eosoverlayrenderer", "Epic Games overlay"},
      {"reshade", "ReShade"},
      {"specialk", "Special K"},
      {"bdcam", "Bandicam"},
      {"fraps", "Fraps"},
      {"sunshine", "Sunshine / Apollo"},
      {"mangohud", "MangoHud"},
      {"vkbasalt", "vkBasalt"},
      {"gamescope_wsi", "gamescope"},
      {"lsfg", "Lossless Scaling (lsfg-vk)"},
  };
  std::vector<std::string> found;
  auto add = [&found](const std::string& name) {
    if (std::find(found.begin(), found.end(), name) == found.end()) found.push_back(name);
  };
  auto check = [&](const std::string& file) {
    const std::string lower = Lower(file);
    for (const Known& k : kKnown) {
      if (lower.find(k.part) != std::string::npos) add(k.name);
    }
  };
#if defined(_WIN32)
  // A graphics or input DLL loaded from outside Windows' own folder replaces Windows' (ReShade and
  // other injectors are often installed that way).
  static constexpr const char* kSystemDlls[] = {"dxgi.dll",    "d3d12.dll",   "d3d11.dll",    "dinput8.dll",
                                                "version.dll", "winmm.dll",   "vulkan-1.dll", "xinput1_3.dll",
                                                "xinput1_4.dll"};
  wchar_t system_dir[MAX_PATH] = {};
  const UINT system_length = GetSystemDirectoryW(system_dir, MAX_PATH);
  const std::wstring system =
      system_length && system_length < MAX_PATH ? std::wstring(system_dir, system_length) : std::wstring();
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
  if (snapshot != INVALID_HANDLE_VALUE) {
    MODULEENTRY32W module{};
    module.dwSize = sizeof(module);
    for (BOOL more = Module32FirstW(snapshot, &module); more; more = Module32NextW(snapshot, &module)) {
      const fs::path path(module.szExePath);
      std::string file;  // (ASCII: a name with other letters is no overlay's)
      for (const wchar_t c : path.filename().wstring()) file += c < 128 ? char(c) : '?';
      file = Lower(file);
      check(file);
      if (std::find(std::begin(kSystemDlls), std::end(kSystemDlls), file) != std::end(kSystemDlls) &&
          !system.empty() && _wcsicmp(path.parent_path().c_str(), system.c_str()) != 0) {
        add(file + " not Windows' own");
      }
    }
    CloseHandle(snapshot);
  }
#else
  std::ifstream maps("/proc/self/maps");
  for (std::string line; std::getline(maps, line);) {
    const size_t slash = line.rfind('/');
    if (slash != std::string::npos && line.find(".so", slash) != std::string::npos) check(line.substr(slash + 1));
  }
#endif
  std::string text;
  for (const std::string& name : found) text += (text.empty() ? "" : ", ") + name;
  return text.empty() ? "none found" : text;
}

void LogDisplay(const std::string& line, bool changed) {
  {
    std::lock_guard lock(g_mutex);
    g_last_display = line;
  }
  REXLOG_INFO("[fm4ever] Display{}: {}", changed ? " (changed)" : "", line);
}

void LogSummary() {
  if (!LogTakesInfo()) return;
  REXLOG_INFO("[fm4ever] {}", BuildLine());
  REXLOG_INFO("[fm4ever] System: {}", system_info::Os());
  REXLOG_INFO("[fm4ever] CPU: {}; RAM {}", system_info::Cpu(), system_info::Ram());
  REXLOG_INFO("[fm4ever] Renderer: {}", g_renderer);
  REXLOG_INFO("[fm4ever] GPU: {}", g_gpu);
  // The start-up graphics check's findings (app\gpu_check.h): adapter, driver, feature level, shader model, binding
  // tier, video memory; Vulkan's version and what it lacks.
  for (const std::string& line : fm4::gpu_check::SummaryLines()) REXLOG_INFO("[fm4ever] {}", line);
  LogDisplay(DisplayLine(), false);
  REXLOG_INFO("[fm4ever] PC DISPLAY: {}", SettingsLine(Page::kDisplay, false));
  // The scene in the Xbox 360's bands: no row, a hand-written config line only.
  REXLOG_INFO("[fm4ever] PC GRAPHICS: {}{}", SettingsLine(Page::kGraphics, false),
              Flag("fm4_xbox360_scene_bands") == "true" ? "; SCENE = XBOX 360 BANDS (fm4_xbox360_scene_bands)" : "");
  if (REXCVAR_GET(fm4_debug_settings_rows)) {
    LogRows(Page::kDisplay, "PC DISPLAY");
    LogRows(Page::kGraphics, "PC GRAPHICS");
  }
  REXLOG_INFO("[fm4ever] HUD: {}", SettingsLine(Page::kHud, false));  // COCKPIT FOV, POWER UNITS
  const std::string enhancements = SettingsLine(Page::kEnhancements, true);
  REXLOG_INFO("[fm4ever] ENHANCEMENTS: {}", enhancements.empty() ? "all at their defaults" : enhancements);
  const std::string gameplay = SettingsLine(Page::kGameplay, true);
  REXLOG_INFO("[fm4ever] GAMEPLAY: {}", gameplay.empty() ? "all at their defaults" : gameplay);
  REXLOG_INFO("[fm4ever] KEYBOARD + MOUSE: {}", SettingsLine(Page::kControls, false));
  REXLOG_INFO("[fm4ever] Install: {}", InstallLine());
  REXLOG_INFO("[fm4ever] Game files: {}", ContentLine());
  REXLOG_INFO("[fm4ever] Overlays: {}", OverlaysLine());
}

}  // namespace

void Start(const Context& context) {
  g_context = context;
  Renderer(context.graphics, &g_renderer, &g_gpu);
  LogSummary();
  // DIAGNOSTIC LOG turned up to FULL during play: the summary then, so the log has it (after the SDK's
  // own callback re-levels the loggers, which was registered first; on the UI thread, later).
  static std::atomic<bool> logging{LogTakesInfo()};
  rex::cvar::RegisterChangeCallback("log_level", [](std::string_view, std::string_view) {
    if (!g_context.app_context) return;
    g_context.app_context->CallInUIThreadDeferred([] {
      const bool now = LogTakesInfo();
      if (now && !logging.exchange(now)) LogSummary();
      logging = now;
    });
  });
  // The Display line again when it changes, while the log takes it.
  std::thread([] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      if (!LogTakesInfo()) continue;
#if !defined(_WIN32)
      fm4::display_sdl::RequestRefresh();  // (read on the UI thread; this sees the last read)
#endif
      const std::string line = DisplayLine();
      bool changed;
      {
        std::lock_guard lock(g_mutex);
        changed = !g_last_display.empty() && line != g_last_display;
      }
      if (changed) LogDisplay(line, true);
    }
  }).detach();
}

}  // namespace fm4::startup_summary
