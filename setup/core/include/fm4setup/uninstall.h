// FM4ever Setup: the uninstaller. An install never touches the registry
// or Windows' Apps list, so removing it is removing its folders: the
// game folder, and for a normal install %LOCALAPPDATA%\FM4ever.
//
// What goes: in the game folder only FM4ever's own entries by name (game\, update\, logs\, its exes,
// DLLs and settings files; for a portable install also user\ and cache\); anything else there is left
// and named. %LOCALAPPDATA%\FM4ever is all FM4ever's. The saves (each profile's <user>\<XUID>\ folder,
// screenshots\) are kept by default: a normal install leaves them where they are; a portable one,
// whose folder goes, copies them out first (Documents\FM4ever saves\<date>). A development setup
// (fm4.toml sets the folders) is refused: its folders are the project's.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "fm4setup/layout.h"

namespace fm4setup {

struct UninstallPart {
  std::string what;  // "Game (Disc 1)", "Installed packs", "Profile testy", ...
  std::filesystem::path path;
  uint64_t bytes = 0;
  uint64_t files = 0;
};

struct UninstallPlan {
  std::string refused;                        // why it can't run here, or empty
  bool portable = false;
  std::filesystem::path exe_dir, data_root;   // data_root: %LOCALAPPDATA%\FM4ever (normal) or exe_dir
  // The packs folder when the player moved it out of the user folder, else empty: FM4ever's own entries
  // in it go (packs_move.h PacksEntries and setup's staging), then the folder itself when nothing else is in it.
  std::filesystem::path packs_folder;
  std::vector<UninstallPart> remove;          // goes
  std::vector<UninstallPart> saves;           // kept, copied out first, or removed
  std::vector<std::filesystem::path> others;  // in the game folder but not FM4ever's: left
  uint64_t remove_bytes = 0, saves_bytes = 0;
};

UninstallPlan PlanUninstall(const Layout& layout);

enum class SavesChoice { kKeep, kCopyOut, kRemove };

struct UninstallProgress {
  uint64_t done = 0, total = 0;  // bytes
  std::string phase;             // "copying your saves", "removing"
  std::filesystem::path current;
};

struct UninstallResult {
  bool ok = false;                // false: stopped before removing anything (error says why)
  std::string error;
  std::string detail;             // the technical cause of `error`
  std::vector<std::pair<std::filesystem::path, std::string>> left;  // could not be removed: why
  std::vector<std::filesystem::path> deferred;      // this program's own files: after it exits
  std::vector<std::filesystem::path> empty_folders; // removed after it exits when empty
  std::filesystem::path saves_copied_to;
  uint64_t freed = 0;
};

// Removes the plan's parts (and the saves with kRemove), after copying the saves to copy_to with
// kCopyOut (a failed copy removes nothing). Files of the running program (exe_path, DLLs it has
// loaded) go to `deferred` instead of failing.
UninstallResult RunUninstall(const UninstallPlan& plan, SavesChoice saves, const std::filesystem::path& copy_to,
                             const std::filesystem::path& exe_path,
                             const std::function<void(const UninstallProgress&)>& progress);

// After this program exits: deletes the deferred files, then the folders if they are empty (Windows:
// a hidden cmd.exe started from System32 that waits a moment). False if it couldn't be started.
bool HandOffDelete(const std::vector<std::filesystem::path>& files, const std::vector<std::filesystem::path>& folders);

// Documents\FM4ever saves\<yyyy-mm-dd hh-mm>: where a portable install's saves are copied.
std::filesystem::path DefaultSavesCopyFolder();

// Where one part of the saves goes inside the copy: its path below the folder it lives in. A portable install keeps
// its folder's layout (user\..., backups\, screenshots\); a normal one the data folder's (%LOCALAPPDATA%\FM4ever:
// user\..., backups\, screenshots\), with what lies beside the program (screenshots\ of older builds, benchmarks\)
// under "Program folder\". Empty when the part is in neither folder (then nothing is copied or removed).
std::filesystem::path SavesCopyPath(const UninstallPlan& plan, const std::filesystem::path& part);

// Bytes and files under a path (a file: itself).
std::pair<uint64_t, uint64_t> TreeSize(const std::filesystem::path& path);

// Whether path lies inside folder (compared as written, made plain; not the folder itself).
bool PathInside(const std::filesystem::path& path, const std::filesystem::path& folder);

}  // namespace fm4setup
