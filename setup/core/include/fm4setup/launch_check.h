// The game's own check for a new version: one request to the project's latest release on GitHub as the game starts,
// only for players who said yes in Setup, and never again in that run. The first rule is that it can't get in the
// game's way: a check that can't finish must look to the game like no check at all.
//
//   - StartLaunchCheck returns at once. Everything happens on threads of the check's own that nothing ever joins or
//     waits for; what they use they own together, so a stuck one can be left behind, also when the process ends.
//   - Result() is one atomic read: a finished answer or null. No lock is shared with the caller.
//   - The whole check has one time limit (total_ms), whatever step it is in. At the limit the answer is "timed out",
//     even if the request itself is stuck in the system (a name lookup that never returns).
//   - No connection, no request: the system is asked first (online.h), with a short limit of its own.
//   - Only the repository built in is asked. A redirect is followed on the same host only. The reply is capped in size,
//     and only its version number is used. Nothing is downloaded.
//   - Nothing is thrown out of a thread; what can't be had (a thread, the network library) means no check.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "fm4setup/https_download.h"
#include "fm4setup/online.h"

namespace fm4setup {

enum class LaunchCheckEnd {
  kNotWanted,     // no yes in Setup: nothing asked, nothing to tell
  kOffline,       // the system says there is no internet: no request made
  kNotAvailable,  // no network library here
  kNoAnswer,      // the request failed, or its reply isn't a release
  kTimedOut,      // the limit passed first
  kAnswered,      // the newest version is known, and recorded (update_record.h)
};
const char* LaunchCheckEndName(LaunchCheckEnd end);  // for the log

struct LaunchCheckResult {
  LaunchCheckEnd end = LaunchCheckEnd::kNotWanted;
  std::string tell;    // the version to tell the player about, if any: this check's, or an earlier one's still untold
  std::string latest;  // kAnswered: the newest release's version
  std::string note;    // for the log
  int requests = 0;    // how many were sent
  int ms = 0;          // how long it all took
};

struct LaunchCheckOptions {
  std::filesystem::path user;   // the user folder: Setup's notes and the record (update_record.h)
  std::string current_version;  // the game's
  std::string api_url;          // empty: LatestReleaseApi()
  int total_ms = 10000;
  int online_ms = 1000;
  size_t max_body = 1u << 20;
  // Null: SystemOnline, the system's HTTPS, the system clock. Tests give their own.
  std::function<OnlineState(std::string* how)> online;
  std::function<std::unique_ptr<DownloadTransport>(std::string* why)> transport;
  std::function<int64_t()> now;
};

class LaunchCheckRun {
 public:
  virtual ~LaunchCheckRun() = default;
  // The finished check, or null while it runs. Valid as long as this object. Any thread, never waits.
  virtual const LaunchCheckResult* Result() const = 0;
};

// Starts the check. Null when it can't be started. Never throws.
std::shared_ptr<const LaunchCheckRun> StartLaunchCheck(LaunchCheckOptions options) noexcept;

// https://api.<host>/repos/<owner>/<repository>/releases/latest of the repository built in (update_check.h).
std::string LatestReleaseApi();

}  // namespace fm4setup