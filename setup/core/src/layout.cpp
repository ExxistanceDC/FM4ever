// FM4ever Setup: resolving the install layout.
#include "fm4setup/layout.h"

#define TOML_EXCEPTIONS 0  // parse_file returns a parse_result (this file only uses toml++)
#include <toml++/toml.hpp>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

fs::path ExecutableFolder() {
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
  buf.resize(n);
  return fs::path(buf).parent_path();
#else
  std::error_code ec;
  return fs::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

namespace {

// The path settings of one config file (flat keys, as fm4.toml writes them).
void ApplyConfig(const fs::path& file, Layout& layout) {
  std::error_code ec;
  if (!fs::exists(file, ec)) return;
  toml::parse_result result = toml::parse_file(PathToUtf8(file));
  if (!result) return;
  const toml::table& t = result.table();
  auto set = [&](const char* key, fs::path& field) {
    if (auto v = t[key].value<std::string>(); v && !v->empty()) {
      field = ResolveSetting(layout.exe_dir, *v);
      layout.from_config = true;
    }
  };
  set("game_data_root", layout.paths.game);
  set("update_data_root", layout.paths.update);
  set("user_data_root", layout.paths.user);
  set("cache_root", layout.paths.cache);
  if (auto v = t["fm4_disc2_packages"].value<std::string>(); v && !v->empty()) {
    layout.disc2_packages = ResolveSetting(layout.exe_dir, *v);
  }
  if (auto v = t["fm4_dlc_packages"].value<std::string>(); v && !v->empty()) {
    layout.dlc_packages = ResolveSetting(layout.exe_dir, *v);
  }
  // Where the game looks for the player's DLSS file (fm4setup/dlss.h): the DLSS line
  // imports into the same folder.
  if (auto v = t["fm4_dlss_dir"].value<std::string>(); v && !v->empty()) {
    layout.paths.dlss = ResolveSetting(layout.exe_dir, *v);
  }
  if (auto v = t["fm4_require_game_stamp"].value<bool>()) layout.require_game_stamp = *v;
  // The packs folder: the last file that names it wins, an empty value too (back to the user folder).
  if (auto v = t[kContentRootKey].value<std::string>()) layout.content_setting = *v;
}

}  // namespace

Layout ResolveLayout(const fs::path& exe_dir, const fs::path& user_override, const fs::path& user_config) {
  Layout layout;
  layout.exe_dir = exe_dir;
  layout.paths = DefaultInstallPaths(exe_dir);
  ApplyConfig(exe_dir / "fm4.toml", layout);
  ApplyConfig(user_config.empty() ? exe_dir / "fm4.user.toml" : user_config, layout);
  if (!user_override.empty()) {
    layout.paths.user = user_override;
    layout.user_override = true;
  }
  // A portable install keeps everything in its own folder: a packs folder named for it is ignored, by the game
  // too (fm4\src\app\install_paths.h ContentRoot).
  if (layout.paths.portable && !layout.content_setting.empty()) {
    layout.content_ignored = layout.content_setting;
    layout.content_setting.clear();
  }
  layout.paths.content =
      layout.content_setting.empty() ? layout.paths.user : ResolveSetting(exe_dir, layout.content_setting);
  return layout;
}

bool PacksFolderMissing(const Layout& layout) {
  if (layout.content_setting.empty()) return false;
  std::error_code ec;
  return !fs::is_directory(LongPath(PacksFolder(layout)) / "0000000000000000", ec);
}

// Extended-length (\\?\) forms: an installed pack holds paths up to 178 characters below the user
// folder, past MAX_PATH for a deep install. For showing, DisplayPath().
fs::path ContentStore(const Layout& layout) {
  return LongPath(PacksFolder(layout)) / "0000000000000000" / "4D530910";
}

fs::path MarkerFolder(const Layout& layout) { return LongPath(layout.paths.user) / "fm4_installed"; }

}  // namespace fm4setup
