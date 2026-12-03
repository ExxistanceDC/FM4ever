// Automatic save backups: at each launch, before the game reads the profile, the
// signed-in profile's saves (<content root>\<XUID>\<title>\ without the 15 MB marketplace scratch
// file) and <content root>\achievements\ are copied to <backups>\auto-<yyyymmdd-hhmmss>\, laid out
// as under the content root, so restoring is copying the folder's contents back over it. <backups>
// is the content root's sibling backups\ folder (data\user -> data\backups); another content root
// gets its own subfolder (data\user-test -> data\backups\user-test), so test runs never prune the
// player's backups. Only the newest fm4_save_backups auto-* folders are kept; nothing else in the
// folder is touched. A launch whose saves are the same as the newest backup's (a hash of every file,
// backup-hash.txt in the backup) makes none, so starts without play never push a good backup out.
#pragma once

#include <cstdint>
#include <filesystem>

namespace fm4::save_backup {

// Fm4App::OnPostSetup, before the module launches. Never fails the launch: errors are logged.
void Run(const std::filesystem::path& content_root, uint64_t xuid, uint32_t title_id);

}  // namespace fm4::save_backup
