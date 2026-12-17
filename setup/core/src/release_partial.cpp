// FM4ever Setup: an update downloads only the zip's entries whose files changed (see release_partial.h).
#include "fm4setup/release_partial.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>

#include "durable_file.h"
#include "fm4setup/install_layout.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr const char* kZipRoot = "FM4ever/";
constexpr uint64_t kLocalHeader = 30;
constexpr uint64_t kMaxDescriptor = 24;  // a Zip64 data descriptor with its signature

uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Le32(const uint8_t* p) { return uint32_t(Le16(p)) | uint32_t(Le16(p + 2)) << 16; }

bool Cancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

// The end of a zip over the network, for ParseZipDirectory: what was read is kept, and a read that ends where the kept
// bytes begin asks only for the bytes before them (the central directory, then, right before the end record).
class RemoteTail {
 public:
  RemoteTail(HttpsRangeReader& reader, uint64_t size) : reader_(reader), start_(size), size_(size) {}

  bool Read(uint64_t off, void* data, size_t n) {
    if (status_ != DownloadStatus::kOk) return false;
    if (off + n > size_) return false;
    if (off < start_ && off + n >= start_) {
      std::vector<uint8_t> more;
      more.reserve(size_t(start_ - off));
      status_ = reader_.Read(off, start_ - off, [&](const void* p, size_t k) {
        more.insert(more.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + k);
        return true;
      }, &why_);
      if (status_ != DownloadStatus::kOk) return false;
      more.insert(more.end(), kept_.begin(), kept_.end());
      kept_ = std::move(more);
      start_ = off;
    }
    if (off >= start_) {
      if (n) std::memcpy(data, kept_.data() + (off - start_), n);
      return true;
    }
    // Far from the end (a Zip64 end record placed oddly): just those bytes.
    uint8_t* to = static_cast<uint8_t*>(data);
    size_t at = 0;
    status_ = reader_.Read(off, n, [&](const void* p, size_t k) {
      std::memcpy(to + at, p, k);
      at += k;
      return true;
    }, &why_);
    return status_ == DownloadStatus::kOk;
  }

  DownloadStatus status() const { return status_; }
  const std::string& why() const { return why_; }

 private:
  HttpsRangeReader& reader_;
  uint64_t start_, size_;
  std::vector<uint8_t> kept_;
  DownloadStatus status_ = DownloadStatus::kOk;
  std::string why_;
};

bool ReadRemoteDirectory(HttpsRangeReader& reader, uint64_t zip_size, std::vector<ZipEntry>& entries, ZipDirectoryInfo& info,
                         std::map<std::string, ZipSpan>& spans, DownloadStatus& status, std::string& why) {
  RemoteTail tail(reader, zip_size);
  const bool ok = ParseZipDirectory(zip_size, [&](uint64_t off, void* data, size_t n) { return tail.Read(off, data, n); }, entries, &info, &why);
  status = tail.status();
  if (status != DownloadStatus::kOk) {
    why = tail.why();
    return false;
  }
  if (!ok) {
    why = "the zip's directory: " + why;
    return false;
  }
  return ZipEntrySpans(entries, info, spans, &why);
}

// A zip's spans downloaded one after another into a file of their own, and where each landed in it.
struct Placed {
  uint64_t zip = 0, size = 0, file = 0;
};

DownloadStatus FetchInto(HttpsRangeReader& reader, const std::vector<ZipSpan>& ranges, const fs::path& path, std::vector<Placed>& placed,
                         const UpdateControl& c, uint64_t done, uint64_t total, std::string& why) {
  placed.clear();
  DurableFile f;
  const std::string name = PathToUtf8(path.filename());
  if ((c.fault && c.fault("partial-write", name)) || !f.Open(path)) {
    why = "cannot write " + name;
    return DownloadStatus::kDisk;
  }
  uint64_t at = 0;
  for (const ZipSpan& s : ranges) {
    placed.push_back({s.offset, s.size, at});
    const DownloadStatus st = reader.Read(s.offset, s.size, [&](const void* p, size_t n) {
      if ((c.fault && c.fault("partial-write", name)) || !f.Write(p, n)) return false;
      at += n;
      done += n;
      if (c.progress && total) c.progress(done, total);
      return true;
    }, &why);
    if (st != DownloadStatus::kOk) return st;
  }
  if (!f.Finish()) {
    why = "write error on " + name + " (disk full?)";
    return DownloadStatus::kDisk;
  }
  return DownloadStatus::kOk;
}

// The entry as it lies in the parts file, its local header checked against the directory: the same name, and its data
// inside its span. False when it isn't there or doesn't fit.
bool PlaceEntry(const ZipEntry& e, const ZipSpan& span, const std::vector<Placed>& placed, std::ifstream& file, ZipEntry& out) {
  for (const Placed& p : placed) {
    if (span.offset < p.zip || span.offset + span.size > p.zip + p.size) continue;
    out = e;
    out.local_offset = p.file + (span.offset - p.zip);
    uint8_t h[kLocalHeader];
    file.clear();
    file.seekg(std::streamoff(out.local_offset));
    file.read(reinterpret_cast<char*>(h), sizeof(h));
    if (size_t(file.gcount()) != sizeof(h) || Le32(h) != 0x04034B50) return false;
    const uint64_t name_len = Le16(h + 26), extra_len = Le16(h + 28);
    std::string name(size_t(name_len), '\0');
    file.read(name.data(), std::streamsize(name.size()));
    if (size_t(file.gcount()) != name.size() || name != e.name) return false;
    return kLocalHeader + name_len + extra_len + e.compressed <= span.size;
  }
  return false;
}

bool ReadPlacedText(const fs::path& file, const ZipEntry& e, std::string& out, std::string* error) {
  ZipEntryReader r;
  if (!r.Open(LongPath(file), e, error)) return false;
  out.resize(size_t(e.size));
  if (e.size && !r.ReadAt(0, out.data(), out.size())) {
    if (error) *error = "the zip's entry " + e.name + " is damaged";
    return false;
  }
  return r.Finish(error);
}

void RemoveQuietly(const fs::path& p) {
  std::error_code ec;
  fs::remove(LongPath(p), ec);
}

std::map<std::string, std::string> InstalledHashes(const fs::path& install) {
  std::map<std::string, std::string> out;
  std::ifstream f(LongPath(install / "release.json"), std::ios::binary);
  if (!f) return out;
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  ReleaseList installed;
  if (!ParseReleaseList(text, installed, nullptr)) return out;
  for (const ReleaseFileEntry& e : installed.files) out[e.path] = e.sha256;
  return out;
}

}  // namespace

bool ReadRemoteZipDirectory(HttpsRangeReader& reader, uint64_t zip_size, std::vector<ZipEntry>& entries, ZipDirectoryInfo& info,
                            std::map<std::string, ZipSpan>& spans, DownloadStatus& status, std::string& why) {
  return ReadRemoteDirectory(reader, zip_size, entries, info, spans, status, why);
}

bool ZipEntrySpans(const std::vector<ZipEntry>& entries, const ZipDirectoryInfo& dir, std::map<std::string, ZipSpan>& out, std::string* why) {
  out.clear();
  std::vector<const ZipEntry*> order;
  order.reserve(entries.size());
  for (const ZipEntry& e : entries) order.push_back(&e);
  std::sort(order.begin(), order.end(), [](const ZipEntry* a, const ZipEntry* b) { return a->local_offset < b->local_offset; });
  const auto refuse = [&](std::string text) {
    out.clear();
    if (why) *why = std::move(text);
    return false;
  };
  for (size_t i = 0; i < order.size(); ++i) {
    const ZipEntry& e = *order[i];
    const uint64_t end = i + 1 < order.size() ? order[i + 1]->local_offset : dir.cd_offset;
    if (e.local_offset >= end || end > dir.cd_offset) return refuse("the zip's entries overlap, or lie outside it: " + e.name);
    const uint64_t span = end - e.local_offset;
    const uint64_t least = kLocalHeader + e.name.size() + e.compressed;
    if (e.compressed > dir.cd_offset || span < least || span > least + 0xFFFF + kMaxDescriptor) {
      return refuse("the zip's entry " + e.name + " doesn't fit its place");
    }
    if (!out.emplace(e.name, ZipSpan{e.local_offset, span}).second) return refuse("the zip names " + e.name + " twice");
  }
  return true;
}

std::vector<ZipSpan> MergeSpans(std::vector<ZipSpan> spans, uint64_t gap) {
  std::sort(spans.begin(), spans.end(), [](const ZipSpan& a, const ZipSpan& b) { return a.offset < b.offset; });
  std::vector<ZipSpan> out;
  for (const ZipSpan& s : spans) {
    if (!s.size) continue;
    if (!out.empty() && s.offset <= out.back().offset + out.back().size + gap) {
      const uint64_t end = std::max(out.back().offset + out.back().size, s.offset + s.size);
      out.back().size = end - out.back().offset;
    } else {
      out.push_back(s);
    }
  }
  return out;
}

bool PartialWorthIt(uint64_t bytes, uint64_t zip_size) { return zip_size && bytes * 100 <= zip_size * kPartialMaxPercent; }

PartialFetchResult FetchChangedEntries(const PartialFetchInput& in, const UpdateControl& c) {
  using O = PartialFetchResult::Outcome;
  PartialFetchResult r;
  const fs::path folder = UpdateFolder(in.install);
  const std::string stem = "FM4ever-" + in.list.version;
  const fs::path lists_path = folder / PathFromUtf8(stem + ".lists"), parts_path = folder / PathFromUtf8(stem + ".parts");
  RangeReaderOptions o;
  o.url = in.zip_url;
  o.total = in.list.zip_size;
  o.cancel = c.cancel;
  o.transport = in.transport;
  o.fault = c.fault;
  HttpsRangeReader reader(o);
  const auto end = [&](O outcome, std::string why) {
    if (outcome != O::kDone) {
      RemoveQuietly(parts_path);
      r.release = CheckedRelease{};
      r.plan = UpdatePlan{};
    }
    RemoveQuietly(lists_path);
    r.outcome = outcome;
    r.why = std::move(why);
    r.bytes = reader.bytes();
    r.requests = reader.requests();
    r.hosts = reader.hosts();
    return r;
  };
  const auto transfer = [&](DownloadStatus s, const std::string& why) {
    if (s == DownloadStatus::kCancelled || Cancelled(c.cancel)) return end(O::kCancelled, "cancelled");
    return end(O::kWholeZip, std::string(DownloadStatusName(s)) + ": " + why);
  };
  if (in.list.zip_size == 0) return end(O::kWholeZip, "the list names no zip");

  // The directory, and where each entry lies.
  std::vector<ZipEntry> entries;
  ZipDirectoryInfo info;
  std::map<std::string, ZipSpan> spans;
  DownloadStatus s = DownloadStatus::kOk;
  std::string why;
  if (!ReadRemoteDirectory(reader, in.list.zip_size, entries, info, spans, s, why)) {
    return s != DownloadStatus::kOk ? transfer(s, why) : end(O::kWholeZip, why);
  }

  // The list inside the zip: its two entries, then every check CheckReleaseZip makes but the zip's own hash.
  const std::string inner_names[] = {std::string(kZipRoot) + "release.json", std::string(kZipRoot) + "release.json.sig"};
  std::vector<ZipSpan> list_spans;
  for (const std::string& n : inner_names) {
    const auto it = spans.find(n);
    if (it != spans.end()) list_spans.push_back(it->second);
  }
  std::vector<Placed> placed;
  s = FetchInto(reader, MergeSpans(list_spans, kPartialMergeGap), lists_path, placed, c, 0, 0, why);
  if (s != DownloadStatus::kOk) return transfer(s, why);
  ReleaseCheckInput check;
  check.zip = parts_path;
  check.key = in.key;
  check.installed_version = in.installed_version;
  check.setup_version = in.setup_version;
  check.allow_not_newer = in.allow_not_newer;
  {
    std::ifstream lists(LongPath(lists_path), std::ios::binary);
    const auto read_text = [&](const ZipEntry& e, std::string& text, std::string* error) {
      ZipEntry here;
      const auto span = spans.find(e.name);
      if (span == spans.end() || !PlaceEntry(e, span->second, placed, lists, here)) {
        if (error) *error = "the zip's entry " + e.name + " isn't where its directory says";
        return false;
      }
      return ReadPlacedText(lists_path, here, text, error);
    };
    if (!CheckReleaseDirectory(check, &in.list, entries, read_text, r.release, &why)) {
      // Kept for the caller, as CheckReleaseZip's refusals are.
      const bool not_newer = r.release.not_newer, too_old = r.release.setup_too_old;
      PartialFetchResult done = end(O::kRefused, why);
      done.release.not_newer = not_newer;
      done.release.setup_too_old = too_old;
      return done;
    }
  }
  if (Cancelled(c.cancel)) return end(O::kCancelled, "cancelled");

  // What differs from the files installed, as for a whole zip.
  UpdateControl plan_c;
  plan_c.cancel = c.cancel;
  plan_c.fault = c.fault;
  if (!PlanUpdate(in.install, r.release, r.plan, plan_c, &why)) return end(O::kDisk, why);
  if (Cancelled(c.cancel)) return end(O::kCancelled, "cancelled");
  std::vector<std::string> wanted;
  std::vector<ZipSpan> wanted_spans;
  for (const UpdateAction& a : r.plan.actions) {
    if (a.kind == UpdateAction::Kind::kRemove || a.path == "release.json" || a.path == "release.json.sig") continue;
    const std::string name = kZipRoot + a.path;
    const auto it = spans.find(name);
    if (it == spans.end()) return end(O::kRefused, a.path + " isn't in the zip");  // CheckReleaseDirectory already holds the zip to the list
    wanted.push_back(name);
    wanted_spans.push_back(it->second);
  }
  const std::vector<ZipSpan> ranges = MergeSpans(wanted_spans, kPartialMergeGap);
  uint64_t asked = 0;
  for (const ZipSpan& z : ranges) asked += z.size;
  const uint64_t before = reader.bytes();
  if (!PartialWorthIt(before + asked, in.list.zip_size)) {
    return end(O::kWholeZip, "most of the zip changed: " + std::to_string(before + asked) + " of " + std::to_string(in.list.zip_size) + " bytes");
  }

  // The changed entries, nearby ones in one request.
  if (c.progress) c.progress(before, before + asked);
  s = FetchInto(reader, ranges, parts_path, placed, c, before, before + asked, why);
  if (s != DownloadStatus::kOk) return transfer(s, why);
  std::map<std::string, ZipEntry> fetched;
  {
    std::ifstream parts(LongPath(parts_path), std::ios::binary);
    for (const std::string& name : wanted) {
      const std::string rel = name.substr(std::strlen(kZipRoot));
      const auto e = r.release.entries.find(rel);
      ZipEntry here;
      if (e == r.release.entries.end() || !PlaceEntry(e->second, spans.at(name), placed, parts, here)) {
        return end(O::kWholeZip, "the zip's entry " + name + " isn't laid out as its directory says");
      }
      fetched[rel] = here;
    }
  }
  // Only what was fetched can be staged; any other name is refused by StageUpdate as not in the release.
  r.release.entries = std::move(fetched);
  r.release.zip = parts_path;
  return end(O::kDone, {});
}

PartialEstimate EstimatePartialDownload(const fs::path& install, const ReleaseList& list, const std::string& zip_url, DownloadTransport* transport,
                                        const std::atomic<bool>* cancel) {
  PartialEstimate est;
  est.bytes = list.zip_size;
  RangeReaderOptions o;
  o.url = zip_url;
  o.total = list.zip_size;
  o.cancel = cancel;
  o.transport = transport;
  HttpsRangeReader reader(o);
  std::vector<ZipEntry> entries;
  ZipDirectoryInfo info;
  std::map<std::string, ZipSpan> spans;
  DownloadStatus s = DownloadStatus::kOk;
  if (list.zip_size == 0 || !ReadRemoteDirectory(reader, list.zip_size, entries, info, spans, s, est.why)) return est;
  const std::map<std::string, std::string> have = InstalledHashes(install);
  std::vector<ZipSpan> wanted;
  for (const char* n : {"release.json", "release.json.sig"}) {
    const auto it = spans.find(std::string(kZipRoot) + n);
    if (it != spans.end()) wanted.push_back(it->second);
  }
  for (const ReleaseFileEntry& f : list.files) {
    const auto h = have.find(f.path);
    if (h != have.end() && h->second == f.sha256) continue;
    const auto it = spans.find(kZipRoot + f.path);
    if (it == spans.end()) {
      est.why = f.path + " isn't in the zip's directory";
      return est;
    }
    wanted.push_back(it->second);
  }
  uint64_t bytes = reader.bytes();
  for (const ZipSpan& z : MergeSpans(wanted, kPartialMergeGap)) bytes += z.size;
  if (!PartialWorthIt(bytes, list.zip_size)) {
    est.why = "most of the zip changed";
    return est;
  }
  est.bytes = bytes;
  est.partial = true;
  return est;
}

}  // namespace fm4setup
