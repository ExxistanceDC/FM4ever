// FM4ever Setup (sections 2 and 4): the update as one flow, on top of
// release_update.h and release_download.h. The buttons and the headless --update-from both drive these functions, so
// there is one order of steps and no copy of it. No UI, no SDL; what to tell the player is the app's, by UpdateProblem.
//
//   UpdateChecks       the game isn't running, no other setup runs from this folder, UpdatePreflight
//   CheckUpdateFile    (a zip from a file, before the player answers) the list inside it, every file's hash, the plan
//   RunUpdate          the checks, the lock, the download or the zip, the check, the plan, the space, staging, the swap
//   SettleUpdate       on a start of setup: the lock, RecoverUpdate, FinishUpdate
//
// How the lock is held: only for recovery and for an update, never for setup's whole life. A start with no .fm4update\
// folder has nothing to recover and takes no lock, so it writes nothing to the install folder at all (a read-only
// folder, a development copy). A second setup started during an update finds the folder and the lock held, and waits.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fm4setup/https_download.h"
#include "fm4setup/install.h"
#include "fm4setup/layout.h"
#include "fm4setup/release_download.h"
#include "fm4setup/release_update.h"
#include "fm4setup/update_check.h"

namespace fm4setup {

// What the app downloads with: null means the system's (WinHTTP). Only a test build (the CMake option
// FM4EVER_SETUP_UPDATE_TEST, compile time, never in a release) answers from a folder instead.
DownloadTransport* AppUpdateTransport();
#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
// The test build's marker, which the release scripts refuse, and the made-up /releases/latest reply
// from its folder. Only core/src/update_test_transport.cpp defines these.
const char* UpdateTestMarker();
bool UpdateTestLatestReply(std::string& json);
#endif

enum class UpdateProblem {
  kNone,
  kGameRunning,     // FM4ever is running from this folder
  kOtherSetup,      // another FM4ever Setup is running from this folder
  kCantUpdateHere,  // UpdatePreflight: a development copy, or a folder that can't be written
  kLockBusy,        // another setup holds the update's lock
  kEarlierUpdate,   // a journal is still there: SettleUpdate first
  kCancelled,       // the player said stop; nothing was changed
  kOffline,         // the download couldn't reach the host
  kNetwork,         // the connection broke off, stalled, or the file came short
  kCertificate,     // the secure connection was refused
  kHostRefused,     // an address or redirect outside the rules: GitHub may have changed its hosts
  kNotARelease,     // the signature, the list or a file doesn't check out
  kNotNewer,        // a good release, not newer: asks the player, then allow_not_newer
  kSetupTooOld,     // a good release this setup can't apply: the release page has it
  kNoSpace,         // not enough free space (space, space_needed)
  kDisk,            // a file couldn't be written
  kRolledBack,      // the swap failed, and everything went back
  kCouldNotGoBack,  // the swap failed, and a file wouldn't go back (blocked lists them)
};
const char* UpdateProblemName(UpdateProblem problem);  // one word, for the log and tests

struct UpdateInput {
  Layout layout;
  std::string installed_version;  // this install's: FM4ever's one version, as this setup's
  std::string setup_version;      // this setup's: a release's min_setup_version must not be above it
  std::filesystem::path zip;      // a zip from a file; empty: download assets
  ReleaseAssets assets;
  bool allow_not_newer = false;  // the player said yes to an older or the same version
};

// The steps as the progress page counts them.
enum class UpdateStage { kChecks, kDownload, kCheck, kStage, kReplace };

struct UpdateHooks {
  const std::atomic<bool>* cancel = nullptr;
  std::function<void(UpdateStage, uint64_t done, uint64_t total)> progress;
  std::function<void(const std::string&)> log;  // a line for the log; technical
};

struct UpdateRunResult {
  UpdateProblem problem = UpdateProblem::kNone;  // kNone: the new files are in place, the new setup finishes it
  std::string error;                             // for the log and the details line
  std::vector<std::string> blocked;              // kCouldNotGoBack
  SpaceCheck space;                              // kNoSpace
  uint64_t space_needed = 0;
  ReleaseList list;  // once known
  bool not_newer = false;
  uint64_t downloaded = 0;  // the zip's bytes, when it was downloaded
};

struct UpdateFileCheck {
  UpdateProblem problem = UpdateProblem::kNone;
  std::string error;
  ReleaseList list;  // kNone, kNotNewer, kSetupTooOld
  bool not_newer = false;
  size_t replaced = 0, unchanged = 0;
  bool settings_kept = false;
  uint64_t space_needed = 0;  // what the update takes beyond the zip, which isn't copied
  SpaceCheck space;
};

// In the order the design wants, the first that fails. why: for the log.
UpdateProblem UpdateChecks(const UpdateInput& in, std::string* why);

// A zip from a file, before the player answers: reads only. Stage kCheck's progress is the hash of every file.
UpdateFileCheck CheckUpdateFile(const UpdateInput& in, const UpdateHooks& hooks);

// The whole way to the swap, on a thread of its own: it blocks, and hooks.cancel stops it up to the swap. The lock is
// released on return, whatever the result, so the new setup can take it. The caller starts the new setup.
UpdateRunResult RunUpdate(UpdateLock& lock, const UpdateInput& in, const UpdateHooks& hooks);

// How the update went, for the done page. Read from the journal and the list beside FM4ever.exe.
struct UpdateSummary {
  std::string from, to;
  size_t replaced = 0, total = 0, removed = 0;
  bool settings_kept = false;
  std::vector<std::string> notes;
};

struct UpdateSettleResult {
  UpdateOutcome outcome = UpdateOutcome::kNoUpdate;
  bool busy = false;  // another setup holds the lock: nothing was looked at
  std::string error;
  std::vector<std::string> blocked;
  UpdateSummary summary;  // what the journal said, when there is one
};

// What a start of setup does first. kNeedsGameCode comes back with the lock still held, for the game-code build and
// CompleteUpdate; on anything else it is released. wait_ms: how long to wait for the lock (the old setup closing).
UpdateSettleResult SettleUpdate(UpdateLock& lock, const std::filesystem::path& exe_dir, int wait_ms, const UpdateHooks& hooks);

// Disk the update will take, by the signed list against the list of what is installed (or the whole list, with none).
// Before the download, for the confirm box. CheckSpace adds the 1 GB kept free.
uint64_t UpdateSpaceEstimate(const std::filesystem::path& exe_dir, const ReleaseList& list, uint64_t zip_bytes);

// The new setup's command line once the swap is done: args[0] is the folder's FM4ever-Setup(.exe), then
// --finish-update, --update-downloaded=<bytes> when it was downloaded, --headless, and a test's --user-config.
std::vector<std::string> FinishUpdateCommand(const std::filesystem::path& exe_dir, uint64_t downloaded, bool headless,
                                             const std::string& user_config);

// How the new setup starts. Windows: it is started, and this one exits
// (its lock released first). Linux: it runs in this process's place once the window is closed (an exec:
// the same process for Steam and Game Mode; the lock is close-on-exec), and is started beside only if that fails.
#ifdef _WIN32
inline constexpr bool kUpdateRestartsInPlace = false;
#else
inline constexpr bool kUpdateRestartsInPlace = true;
#endif

}  // namespace fm4setup
