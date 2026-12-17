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
  // fm4_content_root as written: empty while the packs are in the user folder. paths.content is it
  // resolved (a relative one against exe_dir); it is not a path setting that makes a development copy (from_config).
  std::string content_setting;
  // A portable install's fm4_content_root, ignored (its optional content stays in its own folder); empty otherwise.
  std::string content_ignored;
};

// The packs folder: paths.content when fm4_content_root names one, else the user folder (also for a layout
// made or changed by hand: tools, tests).
inline const std::filesystem::path& PacksFolder(const Layout& layout) {
  return layout.content_setting.empty() || layout.paths.content.empty() ? layout.paths.user : layout.paths.content;
}

// The packs folder's content store is missing: the packs were moved to a folder whose drive isn't
// connected, or that is gone. Never true while the packs are in the user folder.
bool PacksFolderMissing(const Layout& layout);

// user_override: a content root for tests (--user-data=...), else empty. user_config: the settings file read in place
// of <exe_dir>\fm4.user.toml (tests, --user-config=...), else empty.
Layout ResolveLayout(const std::filesystem::path& exe_dir,
                     const std::filesystem::path& user_override = {},
                     const std::filesystem::path& user_config = {});

// The content store FM4 reads: <packs folder>\0000000000000000\4D530910\ (ContentManager's root for
// Marketplace content, which is shared by every profile: XUID 0). The packs folder is <user> unless moved.
std::filesystem::path ContentStore(const Layout& layout);
std::filesystem::path MarkerFolder(const Layout& layout);  // <user>\fm4_installed

// The folder of the running exe.
std::filesystem::path ExecutableFolder();

}  // namespace fm4setup
