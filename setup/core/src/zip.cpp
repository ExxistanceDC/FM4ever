// FM4ever Setup: reading .zip files (see zip.h).
#include "fm4setup/zip.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "fm4setup/install_layout.h"
#include "miniz.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Le32(const uint8_t* p) { return uint32_t(Le16(p)) | uint32_t(Le16(p + 2)) << 16; }
uint64_t Le64(const uint8_t* p) { return uint64_t(Le32(p)) | uint64_t(Le32(p + 4)) << 32; }

constexpr uint32_t kEocd = 0x06054B50;        // end of central directory
constexpr uint32_t kZip64Locator = 0x07064B50;
constexpr uint32_t kZip64Eocd = 0x06064B50;
constexpr uint32_t kCentral = 0x02014B50;
constexpr uint32_t kLocal = 0x04034B50;
constexpr size_t kInBuffer = 1 << 20;

bool ReadFileAt(std::ifstream& f, uint64_t off, void* data, size_t size) {
  f.clear();
  f.seekg(std::streamoff(off));
  f.read(static_cast<char*>(data), std::streamsize(size));
  return size_t(f.gcount()) == size;
}

}  // namespace

bool FileSource::Open(const fs::path& path) {
  file_.open(path, std::ios::binary);
  std::error_code ec;
  size_ = fs::file_size(path, ec);
  return bool(file_) && !ec;
}

bool FileSource::ReadAt(uint64_t offset, void* data, size_t size) {
  if (offset + size > size_) return false;
  return ReadFileAt(file_, offset, data, size);
}

bool ReadZipDirectory(const fs::path& zip, std::vector<ZipEntry>& out, std::string* error) {
  out.clear();
  std::ifstream f(zip, std::ios::binary);
  std::error_code ec;
  const uint64_t size = fs::file_size(zip, ec);
  if (!f || ec) {
    if (error) *error = "not a zip file";
    return false;
  }
  return ParseZipDirectory(size, [&](uint64_t off, void* data, size_t n) { return ReadFileAt(f, off, data, n); }, out, nullptr, error);
}

bool ParseZipDirectory(uint64_t size, const ZipReadAt& read, std::vector<ZipEntry>& out, ZipDirectoryInfo* info, std::string* error) {
  out.clear();
  if (size < 22) {
    if (error) *error = "not a zip file";
    return false;
  }
  // The end record: 22 bytes plus a comment of up to 64 KB, searched from the end.
  const uint64_t tail = std::min<uint64_t>(size, kZipTailBytes);
  std::vector<uint8_t> t(tail);
  if (!read(size - tail, t.data(), t.size())) {
    if (error) *error = "read error";
    return false;
  }
  size_t eocd = std::string::npos;
  for (size_t i = tail - 22 + 1; i-- > 0;) {
    if (Le32(&t[i]) == kEocd && i + 22 + Le16(&t[i + 20]) <= tail) {
      eocd = i;
      break;
    }
  }
  if (eocd == std::string::npos) {
    if (error) *error = "not a zip file (no end of central directory)";
    return false;
  }
  uint64_t count = Le16(&t[eocd + 10]);
  uint64_t cd_size = Le32(&t[eocd + 12]);
  uint64_t cd_offset = Le32(&t[eocd + 16]);
  // Zip64: a locator right before the end record points at the Zip64 end record.
  if (eocd >= 20 && Le32(&t[eocd - 20]) == kZip64Locator) {
    const uint64_t rec = Le64(&t[eocd - 20 + 8]);
    uint8_t z[56];
    if (rec + sizeof(z) > size || !read(rec, z, sizeof(z)) || Le32(z) != kZip64Eocd) {
      if (error) *error = "a broken Zip64 end record";
      return false;
    }
    count = Le64(z + 32);
    cd_size = Le64(z + 40);
    cd_offset = Le64(z + 48);
  }
  if (cd_offset + cd_size > size || cd_size > (256ull << 20)) {
    if (error) *error = "a broken central directory";
    return false;
  }
  std::vector<uint8_t> cd(static_cast<size_t>(cd_size));
  if (!read(cd_offset, cd.data(), cd.size())) {
    if (error) *error = "read error";
    return false;
  }
  if (info) {
    info->cd_offset = cd_offset;
    info->cd_size = cd_size;
    info->count = count;
  }
  size_t p = 0;
  for (uint64_t n = 0; n < count; ++n) {
    if (p + 46 > cd.size() || Le32(&cd[p]) != kCentral) {
      if (error) *error = "a broken central directory entry";
      return false;
    }
    ZipEntry e;
    e.flags = Le16(&cd[p + 8]);
    e.method = Le16(&cd[p + 10]);
    e.crc32 = Le32(&cd[p + 16]);
    e.compressed = Le32(&cd[p + 20]);
    e.size = Le32(&cd[p + 24]);
    const size_t name_len = Le16(&cd[p + 28]), extra_len = Le16(&cd[p + 30]), comment_len = Le16(&cd[p + 32]);
    e.local_offset = Le32(&cd[p + 42]);
    if (p + 46 + name_len + extra_len + comment_len > cd.size()) {
      if (error) *error = "a broken central directory entry";
      return false;
    }
    e.name.assign(reinterpret_cast<const char*>(&cd[p + 46]), name_len);
    e.backslash = e.name.find('\\') != std::string::npos;
    std::replace(e.name.begin(), e.name.end(), '\\', '/');
    e.made_on = cd[p + 5];
    e.external_attrs = Le32(&cd[p + 38]);
    // Zip64 extra field (id 1): the 64-bit values of the fields that are 0xFFFFFFFF, in this order.
    for (size_t x = p + 46 + name_len, end = x + extra_len; x + 4 <= end;) {
      const uint16_t id = Le16(&cd[x]), len = Le16(&cd[x + 2]);
      if (x + 4 + len > end) break;
      if (id == 1) {
        size_t q = x + 4;
        auto take = [&](uint64_t& v) {
          if (v == 0xFFFFFFFFull && q + 8 <= x + 4 + len) {
            v = Le64(&cd[q]);
            q += 8;
          }
        };
        take(e.size);
        take(e.compressed);
        take(e.local_offset);
      }
      x += 4 + len;
    }
    out.push_back(std::move(e));
    p += 46 + name_len + extra_len + comment_len;
  }
  return true;
}

bool ZipEntryReadable(const ZipEntry& e, std::string* why) {
  if (e.flags & 1) {
    if (why) *why = "the zip has a password: unzip it first";
    return false;
  }
  if (e.method != 0 && e.method != 8) {
    if (why) {
      *why = std::string("the zip is packed in a way setup can't read") +
             (e.method == 9 ? " (Deflate64)" : e.method == 12 ? " (bzip2)" : e.method == 14 ? " (LZMA)" : "") +
             ": unzip it first";
    }
    return false;
  }
  return true;
}

std::string ZipNameProblem(std::string_view name) {
  if (name.empty()) return "an empty name";
  if (name.size() > 1024) return "a name over 1024 characters";
  for (char ch : name) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7F) return "a control character";
    if (c >= 0x80) return "a character outside plain ASCII";
    if (c == '\\') return "a backslash";
    if (c == ':') return "a colon or drive letter";
    if (std::strchr("<>\"|?*", c)) return "a character Windows refuses";
  }
  if (name.front() == '/') return "an absolute path";
  size_t at = 0;
  for (;;) {
    const size_t slash = name.find('/', at);
    const std::string_view part = name.substr(at, slash == std::string_view::npos ? slash : slash - at);
    if (part.empty()) return "an empty part";
    if (part == "." || part == "..") return "a '" + std::string(part) + "' part";
    if (part.size() > 255) return "a part over 255 characters";
    if (part.back() == '.' || part.back() == ' ') return "a part ending in a dot or space";
    std::string base(part.substr(0, part.find('.')));
    for (char& c : base) c = char(std::tolower(static_cast<unsigned char>(c)));
    static const char* const kDevices[] = {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$"};
    for (const char* d : kDevices) {
      if (base == d) return "the Windows device name " + base;
    }
    if (base.size() == 4 && (base.rfind("com", 0) == 0 || base.rfind("lpt", 0) == 0) && base[3] >= '1' && base[3] <= '9') {
      return "the Windows device name " + base;
    }
    for (size_t i = 0; i + 1 < part.size(); ++i) {
      if (part[i] == '~' && part[i + 1] >= '0' && part[i + 1] <= '9') return "an 8.3 short name";
    }
    if (slash == std::string_view::npos) break;
    at = slash + 1;
  }
  return {};
}

std::string NamePartProblem(std::string_view part) {
  if (part.empty()) return "an empty name";
  if (part == "." || part == "..") return "the name '" + std::string(part) + "'";
  for (char ch : part) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7F) return "a control character";
    if (c == '/' || c == '\\') return "a slash";
    if (c == ':') return "a colon or drive letter";
  }
  if (part.back() == '.' || part.back() == ' ') return "a name ending in a dot or space";
  std::string base(part.substr(0, part.find('.')));
  while (!base.empty() && base.back() == ' ') base.pop_back();
  for (char& c : base) c = char(std::tolower(static_cast<unsigned char>(c)));
  static const char* const kDevices[] = {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$"};
  for (const char* d : kDevices) {
    if (base == d) return "the Windows device name " + base;
  }
  if (base.size() == 4 && (base.rfind("com", 0) == 0 || base.rfind("lpt", 0) == 0) && base[3] >= '0' && base[3] <= '9') {
    return "the Windows device name " + base;
  }
  return {};
}

bool PathStaysInside(const fs::path& path, const fs::path& folder) {
  if (path.empty() || folder.empty()) return false;
  const fs::path p = path.lexically_normal(), f = folder.lexically_normal();
  auto pi = p.begin();
  for (auto fi = f.begin(); fi != f.end(); ++fi) {
    if (fi->empty()) continue;  // a trailing separator
    if (pi == p.end() || *pi != *fi) return false;
    ++pi;
  }
  // at least one part beyond the folder, none of them a step back up
  bool below = false;
  for (; pi != p.end(); ++pi) {
    if (pi->empty() || *pi == ".") continue;  // a trailing separator ("a/.." made plain is "a/")
    if (*pi == "..") return false;
    below = true;
  }
  return below;
}

std::string ZipEntryProblem(const ZipEntry& e) {
  if (e.backslash) return "a backslash";
  if (e.dir()) return "a folder entry";
  const std::string name = ZipNameProblem(e.name);
  if (!name.empty()) return name;
  if (e.made_on == 3 && ((e.external_attrs >> 16) & 0xF000) == 0xA000) return "a symbolic link";
  if (e.external_attrs & 0x400) return "a reparse point";
  std::string why;
  if (!ZipEntryReadable(e, &why)) return why;
  return {};
}

struct ZipEntryReader::Inflate {
  mz_stream s{};
  bool live = false;
  ~Inflate() {
    if (live) mz_inflateEnd(&s);
  }
};

ZipEntryReader::ZipEntryReader() = default;
ZipEntryReader::~ZipEntryReader() = default;

bool ZipEntryReader::Open(const fs::path& zip, const ZipEntry& entry, std::string* error) {
  zip_ = zip;
  entry_ = entry;
  if (!ZipEntryReadable(entry, error)) return false;
  file_.open(zip, std::ios::binary);
  uint8_t h[30];
  if (!file_ || !ReadFileAt(file_, entry.local_offset, h, sizeof(h)) || Le32(h) != kLocal) {
    if (error) *error = "the zip's entry " + entry.name + " can't be read (no local header)";
    return false;
  }
  data_offset_ = entry.local_offset + 30 + Le16(h + 26) + Le16(h + 28);
  in_.resize(kInBuffer);
  return Restart(error);
}

bool ZipEntryReader::Restart(std::string* error) {
  pos_ = 0;
  in_done_ = 0;
  in_at_ = in_len_ = 0;
  crc_ = 0;
  sha_.Reset();
  hash_whole_ = hash_;
  ended_ = false;
  if (entry_.method == 8) {
    z_ = std::make_unique<Inflate>();
    if (mz_inflateInit2(&z_->s, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
      if (error) *error = "cannot start inflating";
      return false;
    }
    z_->live = true;
  }
  return true;
}

bool ZipEntryReader::ReadNext(uint8_t* data, size_t size) {
  if (pos_ + size > entry_.size) return false;
  if (entry_.method == 0) {
    if (!ReadFileAt(file_, data_offset_ + pos_, data, size)) return false;
  } else {
    z_->s.next_out = data;
    z_->s.avail_out = unsigned(size);
    while (z_->s.avail_out) {
      if (in_at_ == in_len_ && in_done_ < entry_.compressed) {
        const size_t n = size_t(std::min<uint64_t>(in_.size(), entry_.compressed - in_done_));
        if (!ReadFileAt(file_, data_offset_ + in_done_, in_.data(), n)) return false;
        in_done_ += n;
        in_at_ = 0;
        in_len_ = n;
      }
      z_->s.next_in = in_.data() + in_at_;
      z_->s.avail_in = unsigned(in_len_ - in_at_);
      const unsigned before = z_->s.avail_in;
      const int r = mz_inflate(&z_->s, MZ_NO_FLUSH);
      in_at_ += before - z_->s.avail_in;
      if (r == MZ_STREAM_END) {
        ended_ = true;
        if (z_->s.avail_out) return false;  // ended short
        break;
      }
      if (r != MZ_OK && r != MZ_BUF_ERROR) return false;
      if (r == MZ_BUF_ERROR && in_at_ == in_len_ && in_done_ >= entry_.compressed) return false;  // truncated
    }
  }
  crc_ = uint32_t(mz_crc32(crc_, data, size));
  if (hash_) sha_.Update(data, size);
  if (observer_) observer_(pos_, data, size);
  pos_ += size;
  read_total_ += size;
  if (progress_ && read_total_ - last_progress_ >= (16u << 20)) {
    last_progress_ = read_total_;
    progress_(read_total_);
  }
  return true;
}

bool ZipEntryReader::ReadAt(uint64_t offset, void* data, size_t size) {
  if (offset + size > entry_.size) return false;
  if (entry_.method == 0 && !hash_ && offset != pos_) {
    // Stored: random access (the CRC then only holds for a straight read, which Finish does not
    // claim: it reads from where it is).
    if (!ReadFileAt(file_, data_offset_ + offset, data, size)) return false;
    pos_ = offset + size;
    crc_ = 0;
    random_ = true;
    return true;
  }
  if (offset < pos_) {
    ++rewinds_;
    if (!Restart(nullptr)) return false;
  }
  if (skip_.empty()) skip_.resize(4 << 20);
  while (pos_ < offset) {
    const size_t n = size_t(std::min<uint64_t>(skip_.size(), offset - pos_));
    if (!ReadNext(skip_.data(), n)) return false;
  }
  return ReadNext(static_cast<uint8_t*>(data), size);
}

bool ZipEntryReader::Finish(std::string* error) {
  // A CRC needs one straight read; so does a hash turned on part-way.
  if ((random_ || (hash_ && !hash_whole_)) && !Restart(error)) return false;
  random_ = false;
  if (skip_.empty()) skip_.resize(4 << 20);
  while (pos_ < entry_.size) {
    const size_t n = size_t(std::min<uint64_t>(skip_.size(), entry_.size - pos_));
    if (!ReadNext(skip_.data(), n)) {
      if (error) *error = "the zip's entry " + entry_.name + " is damaged (read or inflate error)";
      return false;
    }
  }
  if (crc_ != entry_.crc32) {
    if (error) {
      char buf[96];
      std::snprintf(buf, sizeof(buf), " is damaged: CRC-32 %08x, the zip says %08x", crc_, entry_.crc32);
      *error = "the zip's entry " + entry_.name + buf;
    }
    return false;
  }
  return true;
}

std::string ZipEntryReader::Sha1Hex() { return ToHex(sha_.Final()); }

bool UnzipEntryTo(const fs::path& zip, const ZipEntry& entry, const fs::path& out, std::string* sha1_hex,
                  const std::function<void(uint64_t)>& progress, std::string* error) {
  ZipEntryReader r;
  if (!r.Open(zip, entry, error)) return false;
  r.HashAll(true);
  std::error_code ec;
  fs::create_directories(out.parent_path(), ec);
  std::ofstream f(out, std::ios::binary | std::ios::trunc);
  if (!f) {
    if (error) *error = "cannot write " + PathToUtf8(out);
    return false;
  }
  std::vector<uint8_t> buf(4 << 20);
  for (uint64_t at = 0; at < entry.size;) {
    const size_t n = size_t(std::min<uint64_t>(buf.size(), entry.size - at));
    if (!r.ReadAt(at, buf.data(), n)) {
      f.close();
      fs::remove(out, ec);
      if (error) *error = "the zip's entry " + entry.name + " is damaged (read or inflate error)";
      return false;
    }
    f.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(n));
    if (!f) {
      f.close();
      fs::remove(out, ec);
      if (error) *error = "write error on " + PathToUtf8(out) + " (disk full?)";
      return false;
    }
    at += n;
    if (progress) progress(at);
  }
  f.close();
  if (!r.Finish(error)) {
    fs::remove(out, ec);
    return false;
  }
  if (sha1_hex) *sha1_hex = r.Sha1Hex();
  return true;
}

std::unique_ptr<ByteSource> OpenSource(const fs::path& path, const std::string& member, std::string* error) {
  if (member.empty()) {
    auto f = std::make_unique<FileSource>();
    if (!f->Open(path)) {
      if (error) *error = "cannot open " + PathToUtf8(path);
      return nullptr;
    }
    return f;
  }
  std::vector<ZipEntry> entries;
  if (!ReadZipDirectory(path, entries, error)) return nullptr;
  for (const ZipEntry& e : entries) {
    if (e.name != member) continue;
    auto r = std::make_unique<ZipEntryReader>();
    if (!r->Open(path, e, error)) return nullptr;
    return r;
  }
  if (error) *error = member + " is not in " + PathToUtf8(path);
  return nullptr;
}

}  // namespace fm4setup
