// NVIDIA DLSS with the player's own nvngx_dlss.dll:
// FM4ever ships no DLSS runtime. Where the game looks for the file, and the name PC GRAPHICS >
// UPSCALING gives it. Header-only and shared by FM4ever.exe (the renderer, the menu) and FM4ever
// Setup (its DLSS line), so both find the same file and call it the same.
#pragma once

#include <charconv>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "fm4setup/install_layout.h"

namespace fm4setup {

inline constexpr const char* kDlssFileName = "nvngx_dlss.dll";
// Linux: NVIDIA's DLSS library keeps its version in its file name
// (libnvidia-ngx-dlss.so.310.9.1, lib/Linux_x86_64/rel of NVIDIA's DLSS repository); NGX finds it by that
// name in the folder it is told about.
inline constexpr std::string_view kDlssLinuxPrefix = "libnvidia-ngx-dlss.so.";

// The folder the game looks in first: the fm4_dlss_dir setting when set (relative to the exe's
// folder, as the other path settings), else dlss\ in the data root (beside the exe when portable,
// %LOCALAPPDATA%\FM4ever\dlss otherwise; InstallPaths::dlss).
inline std::filesystem::path DlssFolder(const std::filesystem::path& exe_dir,
                                        std::string_view setting = {}) {
  if (!setting.empty()) return ResolveSetting(exe_dir, setting);
  return DefaultInstallPaths(exe_dir).dlss;
}

// A DLL's file version as "major.minor.build" ("310.9.1"), parsed. major < 0: not a version.
struct DlssVersion {
  int major = -1, minor = 0, build = 0;
  bool ok() const { return major >= 0; }
};

inline DlssVersion ParseDlssVersion(std::string_view text) {
  DlssVersion v;
  const char* p = text.data();
  const char* end = p + text.size();
  int parts[3] = {0, 0, 0};
  int n = 0;
  while (p < end && n < 3) {
    const auto [next, ec] = std::from_chars(p, end, parts[n]);
    if (ec != std::errc() || parts[n] < 0) return {};
    ++n;
    p = next;
    if (p < end && *p != '.') return {};
    if (p < end) ++p;
  }
  if (n < 2) return {};
  v.major = parts[0];
  v.minor = parts[1];
  v.build = parts[2];
  return v;
}

// The version in a Linux DLSS library's file name: "310.9.1" of libnvidia-ngx-dlss.so.310.9.1. Empty when the
// name is not one (another library, such as frame generation's libnvidia-ngx-dlssg.so.*, or no
// major.minor.build after the prefix).
inline std::string DlssLinuxVersion(std::string_view name) {
  if (name.size() <= kDlssLinuxPrefix.size() || name.substr(0, kDlssLinuxPrefix.size()) != kDlssLinuxPrefix) return {};
  const std::string_view v = name.substr(kDlssLinuxPrefix.size());
  int dots = 0;
  for (const char c : v) {
    if (c == '.') {
      ++dots;
    } else if (c < '0' || c > '9') {
      return {};
    }
  }
  if (dots != 2 || v.front() == '.' || v.back() == '.' || v.find("..") != std::string_view::npos) return {};
  if (!ParseDlssVersion(v).ok()) return {};
  return std::string(v);
}

// The Linux DLSS library in `folder`: the libnvidia-ngx-dlss.so.<version> there with the highest version
// (FM4ever Setup keeps one). Empty when there is none.
inline std::filesystem::path DlssLinuxLibrary(const std::filesystem::path& folder, std::string* version = nullptr) {
  std::filesystem::path best;
  DlssVersion best_version;
  std::string best_name;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    const std::string v = DlssLinuxVersion(name);
    if (v.empty() || !it->is_regular_file(ec)) continue;
    const DlssVersion parsed = ParseDlssVersion(v);
    const bool newer = !best_version.ok() || parsed.major > best_version.major ||
                       (parsed.major == best_version.major &&
                        (parsed.minor > best_version.minor ||
                         (parsed.minor == best_version.minor && parsed.build > best_version.build)));
    if (newer) {
      best = it->path();
      best_version = parsed;
      best_name = v;
    }
  }
  if (version) *version = best_name;
  return best;
}

// The name NVIDIA markets a Super Resolution DLL under, from its file version (the
// decision): 2.x "2"; 3.0-3.4 "3"; 3.5-3.6 "3.5"; 3.7 "3.7"; 310.0-310.4 "4"; 310.5
// and later "4.5" (presets L / M, NVIDIA's "DLSS 4.5 SDK"). Anything else keeps its
// file version (3.8, 311 and later: no guessed name). "DLSS 5" (neural rendering) is
// another library (nvngx_dlssnr.dll), never this one. Empty for an unreadable version.
inline std::string DlssMarketingName(std::string_view version) {
  const DlssVersion v = ParseDlssVersion(version);
  if (!v.ok()) return std::string(version);
  if (v.major == 2) return "2";
  if (v.major == 3) {
    if (v.minor <= 4) return "3";
    if (v.minor <= 6) return "3.5";
    if (v.minor == 7) return "3.7";
  }
  if (v.major == 310) return v.minor >= 5 ? "4.5" : "4";
  return std::string(version);
}

// UPSCALING's choice and setup's line: "NVIDIA DLSS 4.5"; "NVIDIA DLSS" without a version.
inline std::string DlssLabel(std::string_view version) {
  const std::string name = DlssMarketingName(version);
  return name.empty() ? std::string("NVIDIA DLSS") : "NVIDIA DLSS " + name;
}

}  // namespace fm4setup
