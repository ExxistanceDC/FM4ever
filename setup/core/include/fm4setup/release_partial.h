// FM4ever Setup (decision 7 and section 9): an update downloads only the
// zip's entries whose files changed, by byte ranges, instead of the whole zip (about 215 MB). DownloadRelease calls this
// when its input asks for it, after the signed list; anything that keeps it from being used safely falls back to the
// whole zip, already built.
//
//   the end of the zip     its central directory, by ranges (HttpsRangeReader: a 206 for each, the signed size, one ETag)
//   the list inside        its two entries; CheckReleaseDirectory: the signature, the list beside it, every name and size
//   PlanUpdate             what differs from the files installed (their hashes, as for a whole zip)
//   the changed entries    their bytes, nearby ones in one request, into .fm4update\FM4ever-<version>.parts
//
// The trust is the whole zip's (section 3): the signature over the list beside the zip makes its per-file hashes
// trustworthy, and StageUpdate checks every file it writes against them, as it does from a whole zip. The whole zip's own
// hash can't be checked here, so nothing is taken from the download that a signed hash doesn't cover: the files come out
// of the parts file only through the signed list's names and StageUpdate's hash check, and the list inside the zip is
// used only after its own signature and its agreement with the list beside it. The zip's directory isn't trusted for
// anything but where to look: a lie in it costs a refusal, never a file.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "fm4setup/https_download.h"
#include "fm4setup/release_update.h"
#include "fm4setup/zip.h"

namespace fm4setup {

// Entries closer than this in the zip are asked for in one request: a request costs a round trip, about what 256 KB
// takes to arrive on a common connection.
inline constexpr uint64_t kPartialMergeGap = 256 * 1024;
// Above this share of the zip, the whole zip is downloaded instead: one request, and its own hash checked too.
inline constexpr uint64_t kPartialMaxPercent = 90;

struct ZipSpan {
  uint64_t offset = 0, size = 0;
  bool operator==(const ZipSpan&) const = default;
};

// Where each entry's bytes lie: from its local header to the next entry's (the last one's to the central directory), so
// a data descriptor is included. By the entry's name as stored. False + why for a layout this doesn't read by parts:
// entries overlapping or out of the zip, or a span too small or too large for the sizes the directory gives.
bool ZipEntrySpans(const std::vector<ZipEntry>& entries, const ZipDirectoryInfo& dir, std::map<std::string, ZipSpan>& out, std::string* why);

// A zip's central directory over the network, by ranges (the end of the zip, then the directory), and each entry's span.
// status: the transfer's (kOk when it was the zip that was refused; why says either way). Also used by the
// frame generation download (two entries of NVIDIA's Streamline zip).
bool ReadRemoteZipDirectory(HttpsRangeReader& reader, uint64_t zip_size, std::vector<ZipEntry>& entries, ZipDirectoryInfo& info,
                            std::map<std::string, ZipSpan>& spans, DownloadStatus& status, std::string& why);

// Spans as requests: in order, joined when fewer than gap bytes apart (the bytes between are asked for too).
std::vector<ZipSpan> MergeSpans(std::vector<ZipSpan> spans, uint64_t gap);

// Whether bytes of a zip of zip_size are worth asking for by parts (kPartialMaxPercent).
bool PartialWorthIt(uint64_t bytes, uint64_t zip_size);

struct PartialFetchInput {
  std::filesystem::path install;  // the program folder the lock is on
  ReleaseList list;               // the list beside the zip, its signature verified
  std::string zip_url;            // held to AssetAddressProblem already
  std::string installed_version, setup_version;
  bool allow_not_newer = false;
  Ed25519PublicKey key = BuiltInReleaseKey();  // tests only, as ReleaseCheckInput::key
  DownloadTransport* transport = nullptr;
};

struct PartialFetchResult {
  enum class Outcome {
    kDone,       // release and plan are ready for StageUpdate
    kWholeZip,   // can't be used here (the server, a file that changed, the zip's layout, most of it changed): why says;
                 // nothing of it is left
    kRefused,    // the list inside the zip, or the versions, refuse it (why; not_newer, setup_too_old), as CheckReleaseZip would
    kDisk,       // the plan couldn't read an installed file
    kCancelled,
  } outcome = Outcome::kWholeZip;
  std::string why;               // for the log
  CheckedRelease release;        // kDone: zip is the parts file, entries only the changed files', at their place in it
  UpdatePlan plan;               // kDone
  uint64_t bytes = 0;            // downloaded, whatever the outcome
  int requests = 0;              // ranges asked for
  std::vector<std::string> hosts;  // each host asked, in order
};

// control: cancel, progress (the bytes downloaded; the total once the changed files are known) and fault (the range
// reader's points, "partial-write"). The caller holds the lock and has the journal at "downloading", so RecoverUpdate
// clears what a crash leaves.
PartialFetchResult FetchChangedEntries(const PartialFetchInput& in, const UpdateControl& control);

// For the confirm box, before anything is decided: the zip's directory by ranges (a few hundred KB), and the bytes the
// files that differ from the installed list (release.json beside the program) take in it, the way FetchChangedEntries
// asks for them. The whole zip's size when that can't be told or isn't worth it (partial false, why says).
struct PartialEstimate {
  uint64_t bytes = 0;
  bool partial = false;
  std::string why;
};
PartialEstimate EstimatePartialDownload(const std::filesystem::path& install, const ReleaseList& list, const std::string& zip_url,
                                        DownloadTransport* transport, const std::atomic<bool>* cancel);

}  // namespace fm4setup
