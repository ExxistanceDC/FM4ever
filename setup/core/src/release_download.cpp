// FM4ever Setup: fetching a release for the update core (see release_download.h).
#include "fm4setup/release_download.h"

#include <fstream>
#include <iterator>

#include "fm4setup/gamebuild.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/release_partial.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

bool ReadSmallFile(const fs::path& p, std::string& out) {
  std::ifstream f(LongPath(p), std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !f.bad();
}

}  // namespace

ReleaseDownloadResult DownloadRelease(const UpdateLock& lock, const ReleaseDownloadInput& in, const UpdateControl& c) {
  using Problem = ReleaseDownloadResult::Problem;
  ReleaseDownloadResult r;
  const auto stop = [&](Problem problem, std::string why) {
    r.problem = problem;
    r.error = std::move(why);
    return r;
  };
  // This platform's names (the Linux files sit beside Windows' in one release).
  const ReleaseAssetNames asset_names = ReleaseAssetNamesFor(in.to, in.assets.platform);
  const std::string& zip_name = asset_names.zip;

  // All three addresses before anything is written, and again from the fixed repository: the caller's assets came
  // from a reply.
  const ReleaseAsset* const wanted[] = {&in.assets.list, &in.assets.signature, &in.assets.zip};
  const char* const names[] = {asset_names.list.c_str(), asset_names.signature.c_str(), asset_names.zip.c_str()};
  for (size_t i = 0; i < 3; ++i) {
    const std::string problem = AssetAddressProblem(wanted[i]->url, in.repo, names[i]);
    if (!problem.empty()) {
      r.transfer = DownloadStatus::kHostRefused;
      return stop(Problem::kTransfer, std::string(names[i]) + ": " + problem);
    }
  }

  // An earlier update's journal isn't this run's to clear: RecoverUpdate at the start of setup deals with it.
  if (!lock.held()) return stop(Problem::kCouldNotStart, "the update's lock isn't held");
  UpdateJournal journal;
  bool exists = false;
  ReadUpdateJournal(in.install, journal, &exists, nullptr);
  if (exists) return stop(Problem::kCouldNotStart, "an earlier update isn't finished");

  // From here a failure clears .fm4update\ but for the lock: by the journal's "downloading", or with no journal at all.
  const auto fail = [&](Problem problem, std::string why) {
    RecoverUpdate(lock, in.install, c);
    return stop(problem, std::move(why));
  };
  std::string why;
  if (!BeginUpdate(lock, in.install, in.from, in.to, c, &why)) return fail(Problem::kCouldNotStart, why);

  const fs::path folder = UpdateFolder(in.install);
  const auto fetch = [&](const ReleaseAsset& asset, const fs::path& dest, uint64_t cap, bool exact, bool show) {
    DownloadRequest q;
    q.url = asset.url;
    q.dest = dest;
    q.max_bytes = cap;
    q.exact_size = exact;
    q.cancel = c.cancel;
    if (show) q.progress = c.progress;
    q.transport = in.transport;
    q.fault = c.fault;
    DownloadResult d = HttpsDownload(q);
    r.transfer = d.status;
    r.http_status = d.http_status;
    r.hosts.insert(r.hosts.end(), d.hosts.begin(), d.hosts.end());
    r.error = std::move(d.error);
    return d.status == DownloadStatus::kOk;
  };

  const fs::path list_path = folder / "release.json", sig_path = folder / "release.json.sig";
  if (!fetch(in.assets.list, list_path, kMaxReleaseListBytes, false, false)) return fail(Problem::kTransfer, "release.json: " + r.error);
  if (!fetch(in.assets.signature, sig_path, kMaxReleaseSignatureBytes, false, false)) return fail(Problem::kTransfer, "release.json.sig: " + r.error);
  std::string list_text, sig_text;
  if (!ReadSmallFile(list_path, list_text) || !ReadSmallFile(sig_path, sig_text)) {
    r.transfer = DownloadStatus::kDisk;
    return fail(Problem::kTransfer, "the downloaded list can't be read back");
  }

  ReleaseList list;
  if (!VerifyReleaseList(list_text, sig_text, in.key, list, &why)) return fail(Problem::kListRefused, why);
  if (list.version != in.to) return fail(Problem::kWrongVersion, "the signed list is of version " + list.version + ", not " + in.to);
  // The list inside a zip is signed too, but says nothing of a zip: it can't stand in for the one beside it.
  if (list.zip_sha256.empty() || list.zip_size == 0) return fail(Problem::kListRefused, "the signed list names no zip");
  if (list.zip_size > kMaxReleaseZipBytes) return fail(Problem::kListRefused, "the signed list's zip is too large");
  if (!in.setup_version.empty()) {
    bool ok = false;
    const int cmp = CompareVersions(in.setup_version, list.min_setup_version, &ok);
    if (!ok || cmp < 0) return fail(Problem::kSetupTooOld, "this setup is too old to apply version " + list.version);
  }

  r.space = CheckSpace(in.install, UpdateSpaceNeeded(UpdatePlan{}, list, list.zip_size));
  if (c.fault && c.fault("space", zip_name)) r.space.ok = false;
  if (!r.space.ok) return fail(Problem::kNoSpace, "there isn't enough free space on the drive");

  if (in.partial) {
    PartialFetchInput p;
    p.install = in.install;
    p.list = list;
    p.zip_url = in.assets.zip.url;
    p.installed_version = in.from;
    p.setup_version = in.setup_version;
    p.allow_not_newer = in.allow_not_newer;
    p.key = in.key;
    p.transport = in.transport;
    PartialFetchResult got = FetchChangedEntries(p, c);
    r.hosts.insert(r.hosts.end(), got.hosts.begin(), got.hosts.end());
    r.downloaded = got.bytes;
    r.requests = got.requests;
    using O = PartialFetchResult::Outcome;
    switch (got.outcome) {
      case O::kDone:
        r.partial = true;
        r.release = std::move(got.release);
        r.plan = std::move(got.plan);
        r.error.clear();
        r.transfer = DownloadStatus::kOk;
        r.list = std::move(list);
        return r;
      case O::kCancelled:
        r.transfer = DownloadStatus::kCancelled;
        return fail(Problem::kTransfer, zip_name + ": cancelled");
      case O::kRefused:
        r.not_newer = got.release.not_newer;
        return fail(got.release.setup_too_old ? Problem::kSetupTooOld : Problem::kListRefused, zip_name + ": " + got.why);
      case O::kDisk:
        return fail(Problem::kCouldNotStart, got.why);
      case O::kWholeZip:
        r.partial_why = got.why;
        break;
    }
    // The progress page shows the whole download from here, from nothing.
    if (c.progress) c.progress(0, list.zip_size);
  }

  const fs::path zip_path = folder / PathFromUtf8(zip_name);
  if (!fetch(in.assets.zip, zip_path, list.zip_size, true, true)) return fail(Problem::kTransfer, zip_name + ": " + r.error);
  r.downloaded = list.zip_size;

  r.error.clear();
  r.check.zip = zip_path;
  r.check.outer_list = std::move(list_text);
  r.check.outer_signature = std::move(sig_text);
  r.check.key = in.key;
  r.check.installed_version = in.from;
  r.list = std::move(list);
  return r;
}

ReleaseDownloadResult PreviewReleaseList(const UpdateLock& lock, const ReleaseDownloadInput& in, const UpdateControl& c) {
  using Problem = ReleaseDownloadResult::Problem;
  ReleaseDownloadResult r;
  const auto stop = [&](Problem problem, std::string why) {
    r.problem = problem;
    r.error = std::move(why);
    return r;
  };
  const ReleaseAssetNames asset_names = ReleaseAssetNamesFor(in.to, in.assets.platform);
  const ReleaseAsset* const wanted[] = {&in.assets.list, &in.assets.signature};
  const char* const names[] = {asset_names.list.c_str(), asset_names.signature.c_str()};
  for (size_t i = 0; i < 2; ++i) {
    const std::string problem = AssetAddressProblem(wanted[i]->url, in.repo, names[i]);
    if (!problem.empty()) {
      r.transfer = DownloadStatus::kHostRefused;
      return stop(Problem::kTransfer, std::string(names[i]) + ": " + problem);
    }
  }
  if (!lock.held()) return stop(Problem::kCouldNotStart, "the update's lock isn't held");
  const fs::path folder = UpdateFolder(in.install) / "preview";
  std::error_code ec;
  fs::create_directories(LongPath(folder), ec);
  if (ec) return stop(Problem::kCouldNotStart, "the update's working folder can't be written");
  const auto fetch = [&](const ReleaseAsset& asset, const fs::path& dest, uint64_t cap) {
    DownloadRequest q;
    q.url = asset.url;
    q.dest = dest;
    q.max_bytes = cap;
    q.cancel = c.cancel;
    q.transport = in.transport;
    DownloadResult d = HttpsDownload(q);
    r.transfer = d.status;
    r.http_status = d.http_status;
    r.hosts.insert(r.hosts.end(), d.hosts.begin(), d.hosts.end());
    r.error = std::move(d.error);
    return d.status == DownloadStatus::kOk;
  };
  const fs::path list_path = folder / "release.json", sig_path = folder / "release.json.sig";
  std::string list_text, sig_text, why;
  ReleaseList list;
  Problem problem = Problem::kNone;
  std::string error;
  if (!fetch(in.assets.list, list_path, kMaxReleaseListBytes) || !fetch(in.assets.signature, sig_path, kMaxReleaseSignatureBytes)) {
    problem = Problem::kTransfer;
    error = r.error;
  } else if (!ReadSmallFile(list_path, list_text) || !ReadSmallFile(sig_path, sig_text)) {
    problem = Problem::kTransfer;
    r.transfer = DownloadStatus::kDisk;
    error = "the downloaded list can't be read back";
  } else if (!VerifyReleaseList(list_text, sig_text, in.key, list, &why)) {
    problem = Problem::kListRefused;
    error = why;
  } else if (list.version != in.to) {
    problem = Problem::kWrongVersion;
    error = "the signed list is of version " + list.version + ", not " + in.to;
  } else if (list.zip_sha256.empty() || list.zip_size == 0) {
    problem = Problem::kListRefused;
    error = "the signed list names no zip";
  } else if (!in.setup_version.empty()) {
    bool ok = false;
    const int cmp = CompareVersions(in.setup_version, list.min_setup_version, &ok);
    if (!ok || cmp < 0) {
      problem = Problem::kSetupTooOld;
      error = "this setup is too old to apply version " + list.version;
    }
  }
  fs::remove_all(LongPath(folder), ec);
  if (problem != Problem::kNone) return stop(problem, error);
  r.error.clear();
  r.download_size = list.zip_size;
  if (in.partial && !(c.cancel && c.cancel->load()) && AssetAddressProblem(in.assets.zip.url, in.repo, asset_names.zip).empty()) {
    // Reads only the zip's directory, into memory: nothing is written.
    const PartialEstimate est = EstimatePartialDownload(in.install, list, in.assets.zip.url, in.transport, c.cancel);
    r.download_size = est.bytes;
    r.partial = est.partial;
    r.partial_why = est.why;
  }
  r.list = std::move(list);
  return r;
}

}  // namespace fm4setup
