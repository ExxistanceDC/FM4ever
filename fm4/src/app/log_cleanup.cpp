// DIAGNOSTICS > DELETE LOGS AND REPORTS; see log_cleanup.h.
#include "app/log_cleanup.h"
#include "app/path_text.h"

#include <algorithm>
#include <system_error>
#include <vector>

#include <rex/logging.h>

namespace fm4::log_cleanup {

namespace fs = std::filesystem;

namespace {

// `pattern` with '#' standing for one or more digits; the rest literally.
bool Match(std::string_view name, std::string_view pattern) {
  if (pattern.empty()) return name.empty();
  if (pattern[0] != '#') {
    return !name.empty() && name[0] == pattern[0] && Match(name.substr(1), pattern.substr(1));
  }
  size_t digits = 0;
  while (digits < name.size() && name[digits] >= '0' && name[digits] <= '9') ++digits;
  for (size_t n = digits; n >= 1; --n) {
    if (Match(name.substr(n), pattern.substr(1))) return true;
  }
  return false;
}

// The log of an install: the SDK's per-start name for the app "fm4" (rex_app's log_dir naming) and
// its rotated copies (log_max_size_mb).
constexpr std::string_view kFilePatterns[] = {
    "fm4_#.log",
    "fm4_#.#.log",
#if FM4EVER_DEV_TOOLS
    // The development tree's logs (fm4\config\runtime.dev.toml).
    "fm4-player.log",
    "fm4-player.#.log",
    "fm4-run.log",
    "fm4-run.#.log",
    // app\crash_handler.cpp.
    "fm4-crash-#-#.txt",
    "fm4-crash-#-#.dmp",
    // F10 (gpu\shadow_capture.cpp, game\panorama.cpp) and the native renderer's frame images.
    "frame-#.fpk",
    "frame-#.spot.json",
    "shadow-#-ours.bmp",
    "shadow-#-xenos.bmp",
    // gpu\survey.cpp.
    "gpu-device-frame#.txt",
#endif
};
#if FM4EVER_DEV_TOOLS
// Shift+F10's frame sequences (gpu\shadow_capture.cpp).
constexpr std::string_view kFolderPatterns[] = {"seq-#"};
#else
constexpr std::string_view kFolderPatterns[] = {""};  // none: matches no folder's name
#endif

uint64_t TreeBytes(const fs::path& folder) {
  uint64_t bytes = 0;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    std::error_code size_ec;
    if (it->is_regular_file(size_ec)) bytes += it->file_size(size_ec);
  }
  return bytes;
}

}  // namespace

bool IsOurs(std::string_view name, bool folder) {
  if (name.empty()) return false;
  if (folder) {
    return std::any_of(std::begin(kFolderPatterns), std::end(kFolderPatterns),
                       [name](std::string_view p) { return !p.empty() && Match(name, p); });
  }
  return std::any_of(std::begin(kFilePatterns), std::end(kFilePatterns),
                     [name](std::string_view p) { return Match(name, p); });
}

Result DeleteLogsAndReports(const fs::path& logs_dir) {
  Result result;
  std::error_code ec;
  // The log in use first: closed and deleted by the SDK (a file still open cannot be deleted).
  const std::vector<fs::path> log_files = rex::LogFilePaths();
  std::vector<fs::path> existed;
  for (const fs::path& path : log_files) {
    if (fs::is_regular_file(path, ec)) {
      result.bytes += fs::file_size(path, ec);
      existed.push_back(path);
    }
  }
  rex::ClearLogFile();
  for (const fs::path& path : existed) {
    if (fs::exists(path, ec)) {
      ++result.failed;
    } else {
      ++result.files;
    }
  }
  auto is_log_file = [&log_files](const fs::path& path) {
    std::error_code eq_ec;
    return std::any_of(log_files.begin(), log_files.end(), [&](const fs::path& p) {
      return fs::equivalent(p, path, eq_ec) || p.lexically_normal() == path.lexically_normal();
    });
  };
  const std::vector<fs::directory_entry> entries = FolderEntries(logs_dir);
  for (const fs::directory_entry& entry : entries) {
    const std::string name = fm4::PathText(entry.path().filename());
    std::error_code entry_ec;
    if (entry.is_directory(entry_ec)) {
      if (!IsOurs(name, true)) continue;
      const uint64_t bytes = TreeBytes(entry.path());
      fs::remove_all(entry.path(), entry_ec);
      if (entry_ec || fs::exists(entry.path(), entry_ec)) {
        ++result.failed;
      } else {
        ++result.files;
        result.bytes += bytes;
      }
    } else if (entry.is_regular_file(entry_ec) && IsOurs(name, false) &&
               !is_log_file(entry.path())) {
      const uint64_t bytes = entry.file_size(entry_ec);
      if (fs::remove(entry.path(), entry_ec)) {
        ++result.files;
        result.bytes += bytes;
      } else {
        ++result.failed;
      }
    }
  }
  return result;
}

}  // namespace fm4::log_cleanup
