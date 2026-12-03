// FM4ever Setup (sections 2 and 3): fetching a release for the update
// core (release_update.h). The caller holds the UpdateLock and has run UpdatePreflight; afterwards it calls
// CheckReleaseZip with the result's check, and goes on with PlanUpdate.
//
//   BeginUpdate         the journal says "downloading"
//   release.json, .sig  into .fm4update\, capped
//   VerifyReleaseList   against the key, before the zip is touched; its version must be the one asked for
//   CheckSpace          the zip plus the game-code build (the full check needs the zip's own plan, so it comes later)
//   (partial)           only the changed files' entries, by ranges (release_partial.h): the result is checked and planned,
//                       ready for StageUpdate; anything that keeps that from being used safely goes on to the whole zip
//   the zip             into .fm4update\, capped at exactly the signed size
//
// On any failure or cancel, nothing is left in .fm4update\ but the lock, and the install is as it was. After a crash,
// RecoverUpdate clears the same things on the next start.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "fm4setup/https_download.h"
#include "fm4setup/install.h"
#include "fm4setup/release_update.h"
#include "fm4setup/update_check.h"

namespace fm4setup {

inline constexpr uint64_t kMaxReleaseSignatureBytes = 4096;
// A zip of kMaxReleaseTotalBytes stored, plus its directory and the lists.
inline constexpr uint64_t kMaxReleaseZipBytes = kMaxReleaseTotalBytes + (64ull << 20);

struct ReleaseDownloadInput {
  std::filesystem::path install;  // the program folder the lock is on
  std::string from, to;           // the installed version, the version asked for
  ReleaseAssets assets;           // FindReleaseAssets' (UpdateCheckResult::assets)
  std::string setup_version;      // this setup's: a list it is too old for stops here, before the zip. Empty: not checked.
  // Download only the entries of the files that changed, when that can be done safely. DownloadRelease
  // then also makes CheckReleaseZip's checks (setup_version and allow_not_newer as ReleaseCheckInput's) and the plan;
  // PreviewReleaseList estimates the download for the confirm box.
  bool partial = false;
  bool allow_not_newer = false;
  // Tests and the dev tool only, as ReleaseCheckInput::key.
  Ed25519PublicKey key = BuiltInReleaseKey();
  std::string repo = std::string(BuiltInReleasesRepo());
  DownloadTransport* transport = nullptr;
};

struct ReleaseDownloadResult {
  enum class Problem {
    kNone,
    kCouldNotStart,  // the lock isn't held, an earlier update isn't finished, the journal can't be written
    kTransfer,       // a download failed or was cancelled, or an address was refused: transfer says how
    kListRefused,    // the list failed its signature or isn't usable: the zip was never asked for
    kWrongVersion,   // a good list, of another version: the zip was never asked for
    kSetupTooOld,    // a good list this setup can't apply: the zip was never asked for
    kNoSpace,        // not enough free space for the zip and the game code: the zip was never asked for
  } problem = Problem::kNone;
  DownloadStatus transfer = DownloadStatus::kOk;
  int http_status = 0;
  std::string error;  // for the log
  std::vector<std::string> hosts;  // each host asked, in order
  SpaceCheck space;                // kNoSpace: how much, on which drive

  // No problem: the signed list beside the zip (the notes for "What's new", version, game_code), and CheckReleaseZip's
  // input, its hash check still to come. The caller adds setup_version and allow_not_newer.
  ReleaseList list;
  ReleaseCheckInput check;
  bool ok() const { return problem == Problem::kNone; }

  // Partial: only the changed entries came down, already checked (CheckReleaseDirectory) and planned:
  // release and plan go to StageUpdate as they are, with no CheckReleaseZip. Otherwise partial_why says why the whole
  // zip came down instead (empty when partial wasn't asked for).
  bool partial = false;
  CheckedRelease release;
  UpdatePlan plan;
  std::string partial_why;
  uint64_t downloaded = 0;  // the bytes of the zip that came down, by ranges or whole
  int requests = 0;         // partial: the ranges asked for
  bool not_newer = false;   // kListRefused by the list inside the zip: not newer (allow_not_newer wasn't set)

  // PreviewReleaseList with partial: what the confirm box says the download is (the whole zip's size when it can't
  // be told).
  uint64_t download_size = 0;
};

// control: cancel, progress (the zip's bytes; the two lists are too small to show) and fault (points "download-*",
// "space"). If CheckReleaseZip or anything after it refuses, RecoverUpdate clears the download.
ReleaseDownloadResult DownloadRelease(const UpdateLock& lock, const ReleaseDownloadInput& in, const UpdateControl& control);

// Only the list and its signature, for the confirm box's "What's new": into .fm4update\preview\ with no journal, and
// gone again on return. The zip is never asked for. The result's list is set, or problem says why not.
ReleaseDownloadResult PreviewReleaseList(const UpdateLock& lock, const ReleaseDownloadInput& in, const UpdateControl& control);

}  // namespace fm4setup
