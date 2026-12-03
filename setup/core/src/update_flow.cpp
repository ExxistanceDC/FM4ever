// FM4ever Setup: the update as one flow (see update_flow.h).
#include "fm4setup/update_flow.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>

#include "fm4setup/install_layout.h"
#include "fm4setup/process.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr const char* kSetupExe = "FM4ever-Setup.exe";
constexpr const char* kGameExe = "FM4ever.exe";

void Log(const UpdateHooks& h, const std::string& line) {
  if (h.log) h.log(line);
}

bool ReadText(const fs::path& p, std::string& out) {
  std::ifstream f(LongPath(p), std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !f.bad();
}

UpdateProblem ProblemOfTransfer(DownloadStatus s) {
  switch (s) {
    case DownloadStatus::kCancelled: return UpdateProblem::kCancelled;
    case DownloadStatus::kOffline: return UpdateProblem::kOffline;
    case DownloadStatus::kCertificate: return UpdateProblem::kCertificate;
    case DownloadStatus::kHostRefused:
    case DownloadStatus::kTooManyRedirects: return UpdateProblem::kHostRefused;
    case DownloadStatus::kDisk: return UpdateProblem::kDisk;
    // A reply that doesn't match the signed size is no use, however it came.
    case DownloadStatus::kTooLarge: return UpdateProblem::kNotARelease;
    default: return UpdateProblem::kNetwork;
  }
}

const char* UpdateOutcomeName(UpdateOutcome o) {
  switch (o) {
    case UpdateOutcome::kNoUpdate: return "no update";
    case UpdateOutcome::kNothingChanged: return "nothing changed";
    case UpdateOutcome::kRolledBack: return "rolled back";
    case UpdateOutcome::kCouldNotGoBack: return "could not go back";
    case UpdateOutcome::kNeedsFinish: return "needs finishing";
    case UpdateOutcome::kNeedsGameCode: return "needs the game code";
    case UpdateOutcome::kDone: return "done";
    case UpdateOutcome::kDamaged: return "journal damaged";
  }
  return "?";
}

UpdateSummary SummaryOf(const fs::path& dir, const UpdateJournal& j) {
  UpdateSummary s;
  s.from = j.from;
  s.to = j.to;
  for (const UpdateAction& a : j.actions) {
    if (a.path == "release.json" || a.path == "release.json.sig" || a.path == "bin/gamecode.stamp" || a.path == "gamecode.stamp") continue;
    if (a.kind == UpdateAction::Kind::kRemove) ++s.removed;
    else ++s.replaced;
    s.settings_kept = s.settings_kept || a.keep_old;
  }
  std::string text;
  ReleaseList list;
  if (ReadText(dir / "release.json", text) && ParseReleaseList(text, list, nullptr)) {
    s.total = list.files.size();
    s.notes = list.notes;
  }
  return s;
}

}  // namespace

const char* UpdateProblemName(UpdateProblem p) {
  switch (p) {
    case UpdateProblem::kNone: return "none";
    case UpdateProblem::kGameRunning: return "game-running";
    case UpdateProblem::kOtherSetup: return "other-setup";
    case UpdateProblem::kCantUpdateHere: return "cant-update-here";
    case UpdateProblem::kLockBusy: return "lock-busy";
    case UpdateProblem::kEarlierUpdate: return "earlier-update";
    case UpdateProblem::kCancelled: return "cancelled";
    case UpdateProblem::kOffline: return "offline";
    case UpdateProblem::kNetwork: return "network";
    case UpdateProblem::kCertificate: return "certificate";
    case UpdateProblem::kHostRefused: return "host-refused";
    case UpdateProblem::kNotARelease: return "not-a-release";
    case UpdateProblem::kNotNewer: return "not-newer";
    case UpdateProblem::kSetupTooOld: return "setup-too-old";
    case UpdateProblem::kNoSpace: return "no-space";
    case UpdateProblem::kDisk: return "disk";
    case UpdateProblem::kRolledBack: return "rolled-back";
    case UpdateProblem::kCouldNotGoBack: return "could-not-go-back";
  }
  return "?";
}

#if !(defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST)
DownloadTransport* AppUpdateTransport() { return nullptr; }
#endif

UpdateProblem UpdateChecks(const UpdateInput& in, std::string* why) {
  const fs::path& dir = in.layout.exe_dir;
  if (ProcessRunningFrom(dir / kGameExe)) {
    if (why) *why = "FM4ever is running from this folder";
    return UpdateProblem::kGameRunning;
  }
  // The lock only keeps updaters apart; another setup at rest could start converting cars at any moment.
  if (ProcessRunningFrom(dir / kSetupExe, true)) {
    if (why) *why = "another FM4ever Setup is running from this folder";
    return UpdateProblem::kOtherSetup;
  }
  const std::string problem = UpdatePreflight(in.layout);
  if (!problem.empty()) {
    if (why) *why = problem;
    return UpdateProblem::kCantUpdateHere;
  }
  return UpdateProblem::kNone;
}

UpdateFileCheck CheckUpdateFile(const UpdateInput& in, const UpdateHooks& h) {
  UpdateFileCheck r;
  r.problem = UpdateChecks(in, &r.error);
  if (r.problem != UpdateProblem::kNone) return r;
  ReleaseCheckInput check;
  check.zip = in.zip;
  check.installed_version = in.installed_version;
  check.setup_version = in.setup_version;
  check.allow_not_newer = in.allow_not_newer;
  CheckedRelease release;
  if (!CheckReleaseZip(check, release, &r.error)) {
    r.list = release.list;
    r.not_newer = release.not_newer;
    r.problem = release.setup_too_old ? UpdateProblem::kSetupTooOld : release.not_newer ? UpdateProblem::kNotNewer : UpdateProblem::kNotARelease;
    return r;
  }
  r.list = release.list;
  r.not_newer = release.not_newer;
  UpdateControl c;
  c.cancel = h.cancel;
  if (h.progress) c.progress = [&](uint64_t done, uint64_t total) { h.progress(UpdateStage::kCheck, done, total); };
  if (!VerifyReleaseZipFiles(release, c, &r.error)) {
    r.problem = h.cancel && h.cancel->load() ? UpdateProblem::kCancelled : UpdateProblem::kNotARelease;
    return r;
  }
  UpdatePlan plan;
  c.progress = nullptr;
  if (!PlanUpdate(in.layout.exe_dir, release, plan, c, &r.error)) {
    r.problem = UpdateProblem::kDisk;
    return r;
  }
  for (const UpdateAction& a : plan.actions) {
    if (a.kind != UpdateAction::Kind::kRemove && a.path != "release.json" && a.path != "release.json.sig") ++r.replaced;
  }
  r.unchanged = plan.unchanged;
  r.settings_kept = plan.settings_kept;
  r.space_needed = UpdateSpaceNeeded(plan, release.list, 0);
  r.space = CheckSpace(in.layout.exe_dir, r.space_needed);
  if (!r.space.ok) r.problem = UpdateProblem::kNoSpace;
  return r;
}

UpdateRunResult RunUpdate(UpdateLock& lock, const UpdateInput& in, const UpdateHooks& h) {
  UpdateRunResult r;
  const fs::path& dir = in.layout.exe_dir;
  const auto say = [&](UpdateStage stage, uint64_t done, uint64_t total) {
    if (h.progress) h.progress(stage, done, total);
  };
  const auto stop = [&](UpdateProblem problem) {
    r.problem = problem;
    Log(h, std::string("update: stopped: ") + UpdateProblemName(problem) + (r.error.empty() ? "" : ": " + r.error));
    lock.Release();
    return r;
  };
  const auto cancelled = [&] { return h.cancel && h.cancel->load(); };
  say(UpdateStage::kChecks, 0, 0);
  const UpdateProblem checked = UpdateChecks(in, &r.error);
  if (checked != UpdateProblem::kNone) return stop(checked);
  if (!lock.Acquire(dir, 0, &r.error)) return stop(lock.busy() ? UpdateProblem::kLockBusy : UpdateProblem::kCantUpdateHere);
  // Once the lock is held a setup starting now waits for it, so this settles the one that started just before.
  if (ProcessRunningFrom(dir / kSetupExe, true)) {
    r.error = "another FM4ever Setup is running from this folder";
    return stop(UpdateProblem::kOtherSetup);
  }
  UpdateJournal earlier;
  bool exists = false;
  ReadUpdateJournal(dir, earlier, &exists, nullptr);
  if (exists) {
    r.error = "an earlier update isn't finished";
    return stop(UpdateProblem::kEarlierUpdate);
  }

  UpdateControl c;
  c.cancel = h.cancel;
  ReleaseCheckInput check;
  CheckedRelease release;
  UpdatePlan plan;
  bool partial = false;
  if (in.zip.empty()) {
    Log(h, "update: downloading " + in.assets.version);
    ReleaseDownloadInput d;
    d.install = dir;
    d.from = in.installed_version;
    d.to = in.assets.version;
    d.assets = in.assets;
    d.setup_version = in.setup_version;
    d.partial = true;
    d.allow_not_newer = in.allow_not_newer;
    d.transport = AppUpdateTransport();
    c.progress = [&](uint64_t done, uint64_t total) {
      say(UpdateStage::kDownload, done, total);
      r.downloaded = done;
    };
    // The size isn't known until the changed files are: nothing is shown until then.
    say(UpdateStage::kDownload, 0, 0);
    ReleaseDownloadResult got = DownloadRelease(lock, d, c);
    c.progress = nullptr;
    r.error = got.error;
    if (!got.partial_why.empty()) Log(h, "update: the whole zip, as only the changed files couldn't be downloaded: " + got.partial_why);
    if (!got.ok()) {
      r.not_newer = got.not_newer;
      using P = ReleaseDownloadResult::Problem;
      switch (got.problem) {
        case P::kTransfer: return stop(ProblemOfTransfer(got.transfer));
        case P::kSetupTooOld: return stop(UpdateProblem::kSetupTooOld);
        case P::kNoSpace:
          r.space = got.space;
          r.space_needed = got.space.needed;
          return stop(UpdateProblem::kNoSpace);
        case P::kCouldNotStart: return stop(UpdateProblem::kDisk);
        default: return stop(got.not_newer ? UpdateProblem::kNotNewer : UpdateProblem::kNotARelease);
      }
    }
    r.list = got.list;
    r.downloaded = got.downloaded;
    partial = got.partial;
    if (partial) {
      Log(h, "update: downloaded only what changed: " + std::to_string(got.downloaded) + " of " + std::to_string(got.list.zip_size) + " bytes, " +
                 std::to_string(got.requests) + " requests");
      release = std::move(got.release);
      plan = std::move(got.plan);
    }
    check = std::move(got.check);
  } else {
    Log(h, "update: from a file: " + PathToUtf8(in.zip));
    check.zip = in.zip;
    check.installed_version = in.installed_version;
  }
  check.setup_version = in.setup_version;
  check.allow_not_newer = in.allow_not_newer;

  // From here a refusal has RecoverUpdate clear the download; StageUpdate clears up after itself.
  const auto refused = [&](UpdateProblem problem) {
    RecoverUpdate(lock, dir, c);
    return stop(problem);
  };
  say(UpdateStage::kCheck, 0, 0);
  // A partial download was checked and planned as it came down (release_partial.h); a whole zip is checked here.
  if (!partial) {
    if (!CheckReleaseZip(check, release, &r.error)) {
      r.not_newer = release.not_newer;
      return refused(release.setup_too_old ? UpdateProblem::kSetupTooOld : release.not_newer ? UpdateProblem::kNotNewer : UpdateProblem::kNotARelease);
    }
  }
  r.list = release.list;
  r.not_newer = release.not_newer;
  if (cancelled()) return refused(UpdateProblem::kCancelled);
  if (!partial && !PlanUpdate(dir, release, plan, c, &r.error)) return refused(UpdateProblem::kDisk);
  Log(h, "update: from " + in.installed_version + " to " + release.list.version + ": " + std::to_string(plan.actions.size()) + " actions, " +
             std::to_string(plan.unchanged) + " files unchanged, " + std::to_string(plan.stage_bytes) + " bytes to unpack");
  // The zip's bytes are on the disk by now (a download), or stay where they are (a file).
  r.space_needed = UpdateSpaceNeeded(plan, release.list, 0);
  r.space = CheckSpace(dir, r.space_needed);
  if (!r.space.ok) {
    r.error = "there isn't enough free space on the drive";
    return refused(UpdateProblem::kNoSpace);
  }

  c.progress = [&](uint64_t done, uint64_t total) { say(UpdateStage::kStage, done, total); };
  say(UpdateStage::kStage, 0, plan.stage_bytes);
  if (!StageUpdate(lock, dir, release, in.installed_version, plan, c, &r.error)) {
    // A file the list doesn't vouch for is a bad release; anything else is this PC's disk.
    const bool bad = r.error.find("list says") != std::string::npos || r.error.find("damaged") != std::string::npos ||
                     r.error.find("isn't in the release") != std::string::npos;
    return stop(cancelled() ? UpdateProblem::kCancelled : bad ? UpdateProblem::kNotARelease : UpdateProblem::kDisk);
  }
  if (cancelled()) return refused(UpdateProblem::kCancelled);
  // A long download is time enough for someone to start the game from a shortcut.
  if (ProcessRunningFrom(dir / kGameExe)) {
    r.error = "FM4ever is running from this folder";
    return refused(UpdateProblem::kGameRunning);
  }

  // The point of no cancel: a few seconds, and on any failure everything goes back.
  c.cancel = nullptr;
  c.progress = [&](uint64_t done, uint64_t total) { say(UpdateStage::kReplace, done, total); };
  say(UpdateStage::kReplace, 0, plan.actions.size());
  const UpdateResult swapped = SwapUpdate(lock, dir, c);
  r.error = swapped.error;
  r.blocked = swapped.blocked;
  switch (swapped.outcome) {
    case UpdateOutcome::kNeedsFinish:
      Log(h, "update: the new files are in place");
      lock.Release();
      return r;
    case UpdateOutcome::kRolledBack: return stop(UpdateProblem::kRolledBack);
    case UpdateOutcome::kCouldNotGoBack: return stop(UpdateProblem::kCouldNotGoBack);
    default: return stop(UpdateProblem::kNotARelease);  // a staged file changed after it was checked: nothing moved
  }
}

UpdateSettleResult SettleUpdate(UpdateLock& lock, const fs::path& dir, int wait_ms, const UpdateHooks& h) {
  UpdateSettleResult r;
  std::error_code ec;
  const fs::path folder = UpdateFolder(dir);
  if (!fs::exists(LongPath(folder), ec)) return r;
  if (!lock.Acquire(dir, wait_ms, &r.error)) {
    r.busy = lock.busy();
    if (r.busy) {
      Log(h, "update: another setup holds the lock");
      return r;
    }
    // The folder can't be written. With no journal there is nothing to put right; with one, setup can't do it from here.
    UpdateJournal j;
    bool exists = false;
    ReadUpdateJournal(dir, j, &exists, nullptr);
    if (exists) {
      r.outcome = UpdateOutcome::kCouldNotGoBack;
      r.summary.from = j.from;
      r.summary.to = j.to;
      Log(h, "update: there is a journal, and the lock can't be made: " + r.error);
    } else {
      r.error.clear();
    }
    return r;
  }
  UpdateControl c;
  UpdateJournal j;
  bool exists = false;
  if (ReadUpdateJournal(dir, j, &exists, nullptr)) r.summary = SummaryOf(dir, j);
  UpdateResult recovered = RecoverUpdate(lock, dir, c);
  r.outcome = recovered.outcome;
  r.error = recovered.error;
  r.blocked = recovered.blocked;
  Log(h, "update: on start: journal " + std::string(exists ? "found" : "none") + ", recovery says " + UpdateOutcomeName(r.outcome) + (r.error.empty() ? "" : ": " + r.error));
  if (r.outcome == UpdateOutcome::kDamaged) {
    std::string why;
    if (ClearDamagedUpdateIfComplete(lock, dir, c, &why)) {
      Log(h, "update: the journal was damaged, and the install is complete by its list: journal cleared");
      r.outcome = UpdateOutcome::kNoUpdate;
      r.error.clear();
    } else {
      Log(h, "update: the journal is damaged, and the install isn't complete by its list: " + why);
    }
  }
  if (r.outcome == UpdateOutcome::kNeedsFinish) {
    if (ReadUpdateJournal(dir, j, &exists, nullptr)) r.summary = SummaryOf(dir, j);
    const UpdateResult finished = FinishUpdate(lock, dir, c);
    r.outcome = finished.outcome;
    r.error = finished.error;
    r.blocked = finished.blocked;
    if (r.outcome == UpdateOutcome::kNeedsFinish) r.outcome = UpdateOutcome::kCouldNotGoBack;  // its journal can't be written
  }
  if (r.outcome != UpdateOutcome::kNeedsGameCode) lock.Release();
  return r;
}

uint64_t UpdateSpaceEstimate(const fs::path& dir, const ReleaseList& list, uint64_t zip_bytes) {
  std::string text;
  ReleaseList installed;
  std::map<std::string, std::string> have;
  if (ReadText(dir / "release.json", text) && ParseReleaseList(text, installed, nullptr)) {
    for (const ReleaseFileEntry& f : installed.files) have[f.path] = f.sha256;
  }
  UpdatePlan plan;
  for (const ReleaseFileEntry& f : list.files) {
    const auto it = have.find(f.path);
    if (it == have.end() || it->second != f.sha256) plan.stage_bytes += f.size;
  }
  return UpdateSpaceNeeded(plan, list, zip_bytes);
}

std::vector<std::string> FinishUpdateCommand(const fs::path& exe_dir, uint64_t downloaded, bool headless, const std::string& user_config) {
  std::vector<std::string> args = {PathToUtf8(exe_dir / kSetupExeName), "--finish-update"};
  if (downloaded) args.push_back("--update-downloaded=" + std::to_string(downloaded));
  if (headless) args.push_back("--headless");
  // A portable install is told by its marker beside the exe; a test's own settings file goes along.
  if (!user_config.empty()) args.push_back("--user-config=" + user_config);
  return args;
}

}  // namespace fm4setup
