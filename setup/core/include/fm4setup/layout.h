// FM4ever Setup: the install the app works on, from the exe's folder, portable.txt and the
// game's own config files (fm4.toml, then fm4.user.toml, as FM4ever.exe loads them).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "fm4setup/install_layout.h"

namespace fm4setup {

struct Layout {
  std::filesystem::path exe_dir;
  InstallPaths paths;
  // Folders the game itself installs packages from at start (dev tree settings); scanned too.
  std::filesystem::path disc2_packages;
  std::filesystem::path dlc_packages;
  bool from_config = false;  // a path setting in fm4.toml / fm4.user.toml overrides a default
  bool user_override = false;
  // fm4_require_game_stamp in those files: the game won't start without gamecode.stamp, whatever else they set.
  bool require_game_stamp = false;
};

// user_override: a content root for tests (--user-data=...), else empty.
Layout ResolveLayout(const std::filesystem::path& exe_dir,
                     const std::filesystem::path& user_override = {});

// The content store FM4 reads: <user>\0000000000000000\4D530910\ (ContentManager's root for
// Marketplace content, which is shared by every profile: XUID 0).
std::filesystem::path ContentStore(const Layout& layout);
std::filesystem::path MarkerFolder(const Layout& layout);  // <user>\fm4_installed

// The folder of the running exe.
std::filesystem::path ExecutableFolder();

}  // namespace fm4setup
