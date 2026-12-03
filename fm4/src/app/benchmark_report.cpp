// SAVE RESULTS; see benchmark_report.h.
#include "app/benchmark_report.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "app/display_sdl.h"
#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/install_paths.h"
#include "app/system_info.h"
#include "app/user_settings.h"
#include "fm4ever_version.h"
#include "gpu/hdr_display.h"

REXCVAR_DECLARE(std::string, fm4_screenshot_dir);  // gpu\screenshot.cpp

namespace fm4::benchmark_report {
namespace {

#if defined(_WIN32)
// The hardware adapter with the most video memory (the renderer's choice,
// renderer\d3d12\device.cpp): its name, memory and driver.
std::string Gpu() {
  const system_info::Adapter a = system_info::AdapterWithMostMemory();
  if (!a.found) return "unknown";
  std::string text = fmt::format("{}, {:.0f} GB", a.name, a.video_memory_gb);
  if (!a.driver.empty()) text += ", driver " + a.driver;
  return text;
}

// The display the game shows on: its mode, name and HDR. (Whether G-SYNC / FreeSync is on is the
// graphics driver's to know: Windows does not report it.)
std::string Display() {
  const std::wstring device = fm4::settings::GameDisplayName();
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  std::string text = EnumDisplaySettingsW(device.empty() ? nullptr : device.c_str(),
                                          ENUM_CURRENT_SETTINGS, &mode)
                         ? fmt::format("{} x {} at {} Hz", mode.dmPelsWidth, mode.dmPelsHeight,
                                       mode.dmDisplayFrequency)
                         : std::string("unknown");
  const fm4::gpu::HdrDisplay hdr = fm4::gpu::CurrentHdrDisplay();
  if (!hdr.monitor.empty()) text += " (" + hdr.monitor + ")";
  if (hdr.known) {
    text += hdr.hdr_on          ? "; Windows HDR on"
            : hdr.hdr_supported ? "; Windows HDR off (the display can do HDR)"
                                : "; no HDR";
  }
  text += "; variable refresh (G-SYNC / FreeSync): not reported by Windows";
  return text;
}
#else
// The Linux build.
std::string Gpu() { return "unknown"; }

// The display the game shows on: its mode and name (SDL, app\display_sdl.h), and HDR as the Vulkan surface offers
// it (gpu\hdr_display.cpp). Variable refresh: not reported on Linux.
std::string Display() {
  const fm4::display_sdl::Display d = fm4::display_sdl::Current();
  if (!d.desktop.width) return "unknown";
  std::string text = fmt::format("{} x {} at {:.0f} Hz", d.desktop.width, d.desktop.height, d.refresh_hz);
  if (!d.name.empty()) text += " (" + d.name + ")";
  const fm4::gpu::HdrDisplay hdr = fm4::gpu::CurrentHdrDisplay();
  if (hdr.known) text += hdr.hdr_on ? "; HDR on" : "; no HDR";
  return text;
}
#endif

// "FM4ever 0.1.0, development build" (no SDK version, no build id).
std::string Build() { return FM4EVER_BUILD_LINE; }

std::string Ms(double ms) { return ms > 0 ? fmt::format("{:.2f} ms", ms) : std::string("-"); }
std::string Fps(double fps) { return fps > 0 ? fmt::format("{:.1f} fps", fps) : std::string("-"); }

}  // namespace

std::string Text(const benchmark_results::Results& r) {
  std::string t;
  auto row = [&t](std::string_view name, const std::string& value) {
    t += fmt::format("  {:<14}{}\n", name, value);
  };
  t += fmt::format("FM4ever benchmark results, {}\n", r.when.empty() ? std::string("-") : r.when);
  t += r.summary + "\n";

  t += "\nRESULTS\n";
  row("Average", fmt::format("{} ({} a frame)", Fps(r.fps), Ms(r.frame_ms_mean)));
  row("1% low", fmt::format("{} ({})", Fps(r.low1_fps), Ms(r.low1_ms)));
  row("0.1% low", Fps(r.low01_fps));
  row("Worst frame", Ms(r.max_ms));
  row("GPU", fmt::format("{} a frame, busy {:.0f}% of the frame{}", Ms(r.gpu_ms),
                         r.frame_ms_mean > 0 ? 100.0 * r.gpu_ms / r.frame_ms_mean : 0.0,
                         r.gpu_extra.empty() ? "" : " (" + r.gpu_extra + ")"));
  row("Load", fmt::format("the {} is busy {:.0f}% of the {:.1f} ms frame", r.load_by, r.load_pct,
                          r.budget_ms));
  row("Frames", fmt::format("{} in {:.1f} s{}", r.frames, r.seconds,
                            r.complete ? "" : " (the run did not finish)"));

  t += "\nRUN\n";
  row("Replay", fmt::format("{}, a full grid, {} seconds measured", r.replay, r.window_seconds));
  row("Ran with", r.rate_line);
  row("Limit", r.cap_fps > 0    ? fmt::format("at most {} frames a second", r.cap_fps)
               : r.cap_fps == 0 ? std::string("none")
                                : std::string("unknown"));
  if (!r.max_note.empty()) t += "  " + r.max_note + "\n";

  t += "\nDETAILS\n";
  for (const std::string& line : r.details) {
    // (Not the line naming the results file's folder.)
    if (line.rfind("Saved to ", 0) == 0) continue;
    t += "  " + line + "\n";
  }

  t += "\nPC\n";
  row("CPU", system_info::Cpu());
  row("RAM", system_info::Ram());
  row("GPU", Gpu());
  row("Windows", system_info::Os());
  row("Display", Display());

  t += "\nBUILD\n";
  row("FM4ever", Build());

  t += "\nSETTINGS\n";
  size_t widest = 0;
  for (const auto& [name, value] : r.settings) widest = std::max(widest, name.size() + 2);
  for (const auto& [name, value] : r.settings) {
    t += fmt::format("  {:<{}}{}\n", name + ":", widest, value);
  }
  return t;
}

std::string Save(const benchmark_results::Results& r) {
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  const std::string text = Text(r);
  std::filesystem::path dir = fm4::install_paths::PlayerFilesDir(REXCVAR_GET(fm4_screenshot_dir));
  if (dir.empty()) dir = fm4::install_paths::PlayerFilesDir("screenshots");  // (an empty setting: the default folder)
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_s(&local, &now);
  char stamp[32];
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", &local);
  for (int number = 1; number < 100; ++number) {
    const std::string name = number == 1 ? fmt::format("FM4 benchmark {}.txt", stamp)
                                         : fmt::format("FM4 benchmark {} ({}).txt", stamp, number);
    const std::filesystem::path path = dir / name;
    if (std::filesystem::exists(path, ec)) continue;
    std::ofstream out(path);  // (text mode: Windows line ends, for Notepad)
    out << text;
    out.close();
    if (!out) break;
    REXLOG_INFO("[benchmark] results saved to the screenshots folder: {}", name);
    return name;
  }
  REXLOG_WARN("[benchmark] the results could not be saved to the screenshots folder");
  return {};
}

}  // namespace fm4::benchmark_report
