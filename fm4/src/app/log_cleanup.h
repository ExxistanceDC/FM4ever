// DIAGNOSTICS > DELETE LOGS AND REPORTS: deletes the files FM4ever writes in its logs
// folder, chosen by their exact name patterns (never a wildcard on the folder), and empties the log
// in use (the SDK's rex::ClearLogFile: it is closed and deleted, the next line starts a new one).
// Screenshots, saves, backups and benchmark results live elsewhere and stay.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace fm4::log_cleanup {

struct Result {
  uint32_t files = 0;   // files and folders deleted
  uint64_t bytes = 0;   // their size
  uint32_t failed = 0;  // ones that could not be deleted (in use by another program)
};

// True for a name FM4ever gives a file (`folder` false) or a folder in the logs folder:
// fm4_<n>.log and its rotated copies fm4_<n>.<k>.log (the log of an install); in the development
// build also fm4-player.log / fm4-run.log (and rotated), fm4-crash-<date>-<time>.txt / .dmp,
// frame-<n>.fpk, frame-<n>.spot.json, shadow-<n>-ours.bmp / -xenos.bmp, gpu-device-frame<n>.txt
// and the seq-<n> folders.
bool IsOurs(std::string_view name, bool folder);

// Deletes those in `logs_dir` (not below it, except a seq-<n> folder's own files), then the log in
// use, wherever it is. Any thread.
Result DeleteLogsAndReports(const std::filesystem::path& logs_dir);

}  // namespace fm4::log_cleanup
