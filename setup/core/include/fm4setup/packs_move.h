// FM4ever Setup: where the packs live, and moving them. The packs are the content every profile shares
// (the installed FM4 DLC, Disc 2's car packs, the ported cars, tracks and homespaces, FM4ever's own small packages):
// <packs folder>\0000000000000000\, about 8 GB on a full install. By default the packs folder is the user folder,
// beside the saves; the player can keep it next to the game files or in a folder of their own (another drive, the
// Steam Deck's SD card). Setup writes the choice into fm4.user.toml (fm4_content_root, install_layout.h); the game and
// every part of setup read it from there (Layout::paths.content). Saves and settings never move.
//
// A move is safe to stop at any point: the setting names one complete store at every moment.
//  - Another drive: the files are copied beside the destination's final names (<name>.fm4move), each checked by its
//    size, renamed into place, and only then is the setting switched and the old copy removed.
//  - The same drive: each entry is renamed (instant), then the setting switched.
// A journal in the user folder (fm4_packs_move.txt) records the step; RecoverPacksMove, at Setup's start, undoes a
// move that stopped before its copy was complete and finishes one that stopped after.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fm4setup/layout.h"

namespace fm4setup {

// "Next to the game files": <program folder>\Optional Content, written as the relative setting "Optional Content"
// (the same name on Linux: the path is passed whole everywhere, so its space is harmless).
inline constexpr const char* kPacksNextToGame = "Optional Content";
// A picked folder: the optional content goes into a folder of this name in it.
inline constexpr const char* kPacksFolderName = "FM4ever Optional Content";
// The move's journal, in the user folder.
inline constexpr const char* kPacksMoveJournal = "fm4_packs_move.txt";

// What moves with the packs: the content store and the ported cars' paint names made beside it.
std::vector<std::string> PacksEntries();
// Setup's own staging, made beside the store while an install runs (fm4_setup_staging, fm4_convert, fm4_arcade):
// not moved; removed from the old place once a move is done.
std::vector<std::string> PacksStagingEntries();

enum class PacksChoice { kWithSaves, kNextToGame, kOther };

struct PacksTarget {
  PacksChoice choice = PacksChoice::kWithSaves;
  std::string setting;            // fm4_content_root's value ("" with the saves, "packs" next to the game)
  std::filesystem::path folder;   // the packs folder it names
};

// The choice the layout has now.
PacksChoice CurrentPacksChoice(const Layout& layout);
// The packs folder for a choice. kOther: `picked` is the chosen folder; the packs go in its
// "FM4ever packs" folder (the picked folder itself when that is its name, or when it is the packs folder already).
PacksTarget PacksTargetFor(const Layout& layout, PacksChoice choice, const std::filesystem::path& picked = {});

struct PacksMovePlan {
  std::string refused;  // the player's text when it can't run (nothing is changed); empty: it can
  std::string detail;   // the technical cause, for the log and Details
  std::filesystem::path from, to;
  std::string from_setting, to_setting;
  uint64_t bytes = 0, files = 0;  // what moves
  uint64_t free = 0;              // free at the destination's drive
  bool same_drive = false;        // a rename, not a copy
};
// Looks at both folders: sizes, the destination's drive, its free space, anything in the way. Writes nothing (the
// destination is not made).
PacksMovePlan PlanPacksMove(const Layout& layout, const PacksTarget& target);

struct PacksMoveProgress {
  uint64_t done = 0, total = 0;  // bytes
  std::string phase;             // "copying", "checking", "removing the old copy"
};

struct PacksMoveResult {
  bool ok = false;         // the setting names the new folder
  bool cancelled = false;  // stopped by `cancel` before the switch: nothing changed
  std::string error;       // the player's text
  std::string detail;      // the technical cause
  std::string warning;     // ok, but the old copy wasn't all removed (retried at the next start)
};

// Test hooks: stop the move as a crash would (the journal left as it is), or report less free space.
struct PacksMoveTestHooks {
  int stop_at = 0;  // 1 half the files copied, 2 the copy complete (before the switch), 3 after the switch
  uint64_t free_override = 0;  // the destination's free space, when not 0
  bool force_copy = false;     // copy as between two drives, though both folders are on one
};

// Moves the packs as planned and switches fm4.user.toml's setting. `jobs`: files copied at once (0: by the cores,
// at most 8). Never while the game or an install runs (the caller checks).
PacksMoveResult MovePacks(const Layout& layout, const std::filesystem::path& user_toml, const PacksMovePlan& plan,
                          const std::atomic<bool>& cancel,
                          const std::function<void(const PacksMoveProgress&)>& progress, int jobs = 0,
                          const PacksMoveTestHooks* test = nullptr);

// A move that stopped part way (the journal is there): undone when its copy wasn't complete, finished when it was.
// Returns a line for the log ("" when there was none). The caller resolves the layout again afterwards.
std::string RecoverPacksMove(const Layout& layout, const std::filesystem::path& user_toml);

// The setting alone, nothing moved: back to the user folder when the packs' drive is gone for good (Setup then
// installs them again there). False + why when the file couldn't be written.
bool ForgetPacksFolder(const std::filesystem::path& user_toml, std::string* error);

// The kind of drive a folder is on (its nearest existing folder), for the mild warning beside
// the choice (slow drives make loading slower; never a blocker). Windows: GetDriveType (a USB
// stick or a card reader is removable; a USB hard drive or SSD counts as local). Linux: the
// mount that holds it (/proc/self/mounts): NFS, SMB and other network file systems; an SD
// card (mmcblk) or a block device marked removable, or a mount under /run/media or /media.
enum class DriveKind { kLocal, kRemovable, kNetwork };
DriveKind DriveKindOf(const std::filesystem::path& folder);
// The pure part of the Linux rule, for tests: a mount's device and file system type, and the device's sysfs
// "removable" flag (-1 unknown).
DriveKind LinuxDriveKind(const std::string& device, const std::string& fs_type, const std::string& mount_point,
                         int removable_flag);

// Removable drives the packs could go to, for a one-click choice: on Linux the mounted ones under /run/media/<user>/
// (a Steam Deck's SD card), else /media/<user>/; none on Windows (the folder picker shows drives).
std::vector<std::filesystem::path> RemovableDrives();

}  // namespace fm4setup
