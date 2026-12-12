// FM4ever Setup: restoring one of the game's automatic save backups.
//
// At each start FM4ever copies the signed-in profile's saves (<content root>\<XUID>\<title>\, without the marketplace
// scratch file) and <content root>\achievements\ to <backups>\auto-<yyyymmdd>-<hhmmss>\, laid out as under the content
// root, and keeps the newest few (fm4\src\app\save_backup.cpp; it deletes only auto-* folders of exactly
// that form). A restore first copies the same trees of the current save to <backups>\before-restore-<yyyymmdd>-
// <hhmmss>\ (a name the game's pruning never matches, so the restore can be undone by restoring that one), then makes
// those trees an exact copy of the chosen backup: its files copied over, files it doesn't have removed (the
// before-restore copy holds them). The marketplace scratch file, which no backup holds, is left alone, and nothing
// outside those trees is touched (other profiles, other titles, the installed content, Setup's own files).
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace fm4setup {

// Where the game keeps a content root's backups: <root>\..\backups for a content root named user (every install's),
// <root>\..\backups\<its name> for any other (the dev tree's data\user-test).
std::filesystem::path SaveBackupsFolder(const std::filesystem::path& user);

struct SaveBackup {
  std::filesystem::path folder;
  std::string name;             // the folder's name
  bool before_restore = false;  // Setup's copy of the save a restore replaced (else one of the game's)
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;  // when it was made, local time (from the name)
  uint64_t bytes = 0;            // its save files (SaveBackupBytes; 0 until counted)
  std::vector<uint64_t> profiles;  // the profiles (XUIDs) it holds saves of
};

// auto-yyyymmdd-hhmmss (the game's) or before-restore-yyyymmdd-hhmmss[-n] (Setup's): false for any other name.
bool ParseSaveBackupName(const std::string& name, SaveBackup* out);

// The backups of a content root, newest first (by the time in their names; at the same time, Setup's copy first).
// Sizes are not counted: SaveBackupBytes.
std::vector<SaveBackup> ListSaveBackups(const std::filesystem::path& user);
uint64_t SaveBackupBytes(const std::filesystem::path& folder);

// When a backup was made, in plain words against `now` (local time): "Today 14:05", "Yesterday 09:12",
// "Tue 8 Dec 21:40", "Sat 18:02" (another year).
std::string SaveBackupTimeText(const SaveBackup& b, std::time_t now);

struct RestoreOutcome {
  bool ok = false;
  // The current save was copied to `undo` first (it stays, also after a failure further on).
  std::filesystem::path undo;
  bool changed = false;  // the content root was left changed (a failure part-way that couldn't be undone)
  uint64_t files = 0;    // files restored
  uint64_t removed = 0;  // files removed that the backup doesn't have
  std::string error;     // the technical cause on a failure
};

// Restores `backup` (a folder ListSaveBackups listed) over the content root `user`, as the header's comment says. The
// caller makes sure the game isn't running. `now`: the time the before-restore copy is named after. A failure part-way
// puts the save as it was back (the files the restore added removed again, the replaced and removed ones copied back
// from the before-restore copy).
RestoreOutcome RestoreSaveBackup(const std::filesystem::path& user, const std::filesystem::path& backup,
                                 std::time_t now);

}  // namespace fm4setup
