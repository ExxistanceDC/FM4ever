// FM4ever Setup: reading XDVDFS disc images (port of scripts\data\xiso.py).
#include "fm4setup/xiso.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>

#include "fm4setup/install_layout.h"
#include "fm4setup/sha1.h"
#include "fm4setup/zip.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr uint64_t kSector = 2048;
constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";  // 20 bytes
// Where the game partition starts: a rebuilt XISO, then XGD3 / XGD2 / XGD1 full images (xiso.py).
constexpr uint64_t kPartitions[] = {0, 0x2080000, 0xFD90000, 0x18300000};

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]); }

std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

}  // namespace

bool XisoImage::ReadAt(uint64_t offset, void* data, size_t size) {
  return src_ && src_->ReadAt(offset, data, size);
}

bool XisoImage::Open(const fs::path& image, std::string* error) {
  auto f = std::make_unique<FileSource>();
  if (!f->Open(image)) {
    if (error) *error = "cannot open the image";
    return false;
  }
  return Open(std::move(f), image, error);
}

bool XisoImage::Open(std::unique_ptr<ByteSource> source, const fs::path& name, std::string* error) {
  path_ = name;
  src_ = std::move(source);
  entries_.clear();
  size_ = src_ ? src_->Size() : 0;
  if (!src_) {
    if (error) *error = "cannot open the image";
    return false;
  }
  return ReadTree(error);
}

bool XisoImage::ReadTree(std::string* error) {
  uint8_t vd[kSector];
  bool found = false;
  uint32_t root_sector = 0, root_size = 0;
  for (uint64_t base : kPartitions) {
    const uint64_t off = base + 32 * kSector;  // the volume descriptor
    if (off + kSector > size_ || !ReadAt(off, vd, sizeof(vd))) continue;
    if (std::memcmp(vd, kMagic, 20) == 0 && std::memcmp(vd + 0x7EC, kMagic, 20) == 0) {
      partition_ = base;
      root_sector = Le32(vd + 20);
      root_size = Le32(vd + 24);
      found = true;
      break;
    }
  }
  if (!found) {
    if (error) *error = "not an Xbox disc image (no XDVDFS volume at any known place)";
    return false;
  }
  // Directory tables: each a binary tree of dword-aligned entries (u16 left, u16 right, u32 sector,
  // u32 size, u8 attributes (0x10 = folder), u8 name length, name).
  struct Pending {
    uint32_t sector, size;
    std::string path;
  };
  std::vector<Pending> pending;
  if (root_size) pending.push_back({root_sector, root_size, ""});
  std::set<uint32_t> tables_seen;
  // A zipped image: the sectors gone past that look like a folder table (or its 0xFF padding) are
  // kept, so a table found later that lies behind is read from them instead of starting the image
  // over (FM4's Disc 1: 5 restarts to 1.5 GB each without this).
  std::map<uint32_t, std::vector<uint8_t>> kept;
  size_t kept_bytes = 0;
  const uint64_t sectors = (size_ - partition_) / kSector;
  auto looks_like_table = [&](const uint8_t* s) {
    if (std::all_of(s, s + kSector, [](uint8_t b) { return b == 0xFF; })) return true;
    const uint32_t sector = Le32(s + 4), size = Le32(s + 8);
    const uint8_t attr = s[12], nlen = s[13];
    if (!nlen || 14 + nlen > kSector || sector > sectors || uint64_t(size) > size_ || (attr & 0x40)) return false;
    for (int i = 0; i < nlen; ++i) {
      const uint8_t ch = s[14 + i];
      if (ch < 0x20 || ch > 0x7E || ch == '/' || ch == '\\') return false;
    }
    return true;
  };
  struct StopObserving {
    ByteSource* src;
    ~StopObserving() {
      if (src) src->Observe(nullptr);
    }
  } stop{nullptr};
  if (src_->Sequential()) {
    stop.src = src_.get();
    src_->Observe([&](uint64_t offset, const uint8_t* data, size_t size) {
      if (offset + size <= partition_) return;
      uint64_t first = offset > partition_ ? (offset - partition_ + kSector - 1) / kSector : 0;
      for (uint64_t s = first;; ++s) {
        const uint64_t at_abs = partition_ + s * kSector;
        if (at_abs + kSector > offset + size) break;
        const uint8_t* p = data + (at_abs - offset);
        if (kept_bytes < (64u << 20) && !kept.count(uint32_t(s)) && looks_like_table(p)) {
          kept[uint32_t(s)].assign(p, p + kSector);
          kept_bytes += kSector;
        }
      }
    });
  }
  // A table's bytes: from the kept sectors when all of them are there, else read.
  uint64_t at = partition_ + 33 * kSector;  // where the reads have got to
  auto read_table = [&](uint32_t sector, uint64_t span, uint8_t* out) {
    bool all = true;
    for (uint64_t k = 0; all && k < span / kSector; ++k) all = kept.count(uint32_t(sector + k)) > 0;
    if (all && span) {
      for (uint64_t k = 0; k < span / kSector; ++k) std::memcpy(out + k * kSector, kept[uint32_t(sector + k)].data(), kSector);
      return true;
    }
    at = partition_ + uint64_t(sector) * kSector + span;
    return ReadAt(partition_ + uint64_t(sector) * kSector, out, size_t(span));
  };
  while (!pending.empty()) {
    // In ascending order from where the reads are (a zipped image is read forward; a table behind
    // means starting over, so the nearest one ahead goes first).
    std::sort(pending.begin(), pending.end(), [](const Pending& a, const Pending& b) { return a.sector < b.sector; });
    auto next = std::find_if(pending.begin(), pending.end(),
                             [&](const Pending& p) { return partition_ + p.sector * kSector >= at; });
    if (next == pending.end()) next = pending.begin();
    const Pending t = *next;
    pending.erase(next);
    if (!tables_seen.insert(t.sector).second) continue;
    const uint64_t span = (uint64_t(t.size) + kSector - 1) / kSector * kSector;
    // A folder's table is a few sectors on a real disc: a size of megabytes is a damaged image, not
    // an allocation to make.
    constexpr uint32_t kMaxTable = 16u << 20;
    if (t.size > kMaxTable) {
      if (error) *error = "folder '" + t.path + "' has a table too large to be real";
      return false;
    }
    if (partition_ + t.sector * kSector + span > size_) {
      if (error) *error = "folder '" + t.path + "' extends past the image end";
      return false;
    }
    std::vector<uint8_t> data(span);
    if (!read_table(t.sector, span, data.data())) {
      if (error) *error = "read error";
      return false;
    }
    data.resize(t.size);
    std::vector<size_t> stack = {0};
    std::set<size_t> seen;
    while (!stack.empty()) {
      const size_t off = stack.back();
      stack.pop_back();
      if (!seen.insert(off).second) continue;
      if (off + 14 > data.size()) {
        if (error) *error = "a bad folder entry in '" + t.path + "'";
        return false;
      }
      const uint8_t* e = data.data() + off;
      const uint16_t left = Le16(e), right = Le16(e + 2);
      if (left == 0xFFFF && right == 0xFFFF) continue;  // padding: an empty folder
      const size_t nlen = e[13];
      if (!nlen || off + 14 + nlen > data.size() || (off % kSector) + 14 + nlen > kSector) {
        if (error) *error = "a bad folder entry in '" + t.path + "'";
        return false;
      }
      const std::string name(reinterpret_cast<const char*>(e + 14), nlen);
      if (name.find_first_of("/\\:") != std::string::npos || name == "." || name == "..") {
        if (error) *error = "an unsafe file name in the image";
        return false;
      }
      XisoEntry entry;
      entry.path = t.path.empty() ? name : t.path + "/" + name;
      entry.sector = Le32(e + 4);
      entry.size = Le32(e + 8);
      entry.dir = e[12] & 0x10;
      if (entry.dir) {
        if (entry.size) pending.push_back({entry.sector, entry.size, entry.path});
      } else if (entry.size && partition_ + uint64_t(entry.sector) * kSector + entry.size > size_) {
        if (error) *error = entry.path + ": past the image end";
        return false;
      }
      entries_.push_back(std::move(entry));
      if (left) stack.push_back(size_t(left) * 4);
      if (right) stack.push_back(size_t(right) * 4);
    }
  }
  std::sort(entries_.begin(), entries_.end(),
            [](const XisoEntry& a, const XisoEntry& b) { return a.sector < b.sector; });
  return true;
}

const XisoEntry* XisoImage::Find(std::string_view path) const {
  const std::string want = Lower(path);
  for (const XisoEntry& e : entries_) {
    if (Lower(e.path) == want) return &e;
  }
  return nullptr;
}

uint64_t XisoImage::FileBytes() const {
  uint64_t total = 0;
  for (const XisoEntry& e : entries_) {
    if (!e.dir) total += e.size;
  }
  return total;
}

bool XisoImage::ExtractAll(const fs::path& dst, const std::function<void(uint64_t)>& progress,
                           std::string* error, const std::vector<PackFile>* expect, PackFolderCheck* check) {
  std::error_code ec;
  fs::create_directories(dst, ec);
  uint64_t done = 0;
  std::vector<uint8_t> buf(8 << 20);
  auto lower = [](std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  std::map<std::string, const PackFile*> want;  // lower-case path -> the original's file
  if (expect) {
    for (const PackFile& f : *expect) want[lower(f.path)] = &f;
  }
  std::set<std::string> seen;
  // In sector order (sorted in Open): one forward pass over the image.
  for (const XisoEntry& e : entries_) {
    const fs::path out_path = dst / PathFromUtf8(e.path).make_preferred();
    if (!PathStaysInside(out_path, dst)) {
      if (error) *error = e.path + ": a path outside the folder it is extracted to";
      return false;
    }
    if (e.dir) {
      fs::create_directories(out_path, ec);
      continue;
    }
    const PackFile* original = nullptr;
    if (expect) {
      auto it = want.find(lower(e.path));
      if (it == want.end()) {
        if (check) check->extra.push_back(e.path);  // not the disc's: left out
        continue;
      }
      original = it->second;
      seen.insert(it->first);
      if (check) check->bytes += original->size;
      if (e.size != original->size) {
        if (check) check->different.push_back(original->path);
        continue;
      }
    }
    Sha1 sha;
    fs::create_directories(out_path.parent_path(), ec);
    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot write " + PathToUtf8(out_path);
      return false;
    }
    uint64_t left = e.size, at = OffsetOf(e);
    while (left) {
      const size_t n = size_t(std::min<uint64_t>(left, buf.size()));
      if (!ReadAt(at, buf.data(), n)) {
        if (error) *error = "read error in " + e.path;
        return false;
      }
      if (original) sha.Update(buf.data(), n);
      out.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(n));
      if (!out) {
        if (error) *error = "write error on " + PathToUtf8(out_path) + " (disk full?)";
        return false;
      }
      left -= n;
      at += n;
      done += n;
      if (progress) progress(done);
    }
    out.close();  // the last buffered bytes are written here: a full disk shows now
    if (!out) {
      if (error) *error = "write error on " + PathToUtf8(out_path) + " (disk full?)";
      return false;
    }
    if (original && ToHex(sha.Final()) != lower(original->sha1) && check) check->different.push_back(original->path);
  }
  if (expect && check) {
    for (const PackFile& f : *expect) {
      if (!seen.count(lower(f.path))) check->missing.push_back(f.path);
    }
  }
  return true;
}

bool ParseXexInfo(const uint8_t* d, size_t size, XexInfo& out) {
  if (size < 0x18 || std::memcmp(d, "XEX2", 4) != 0) return false;
  const uint32_t count = Be32(d + 0x14);
  for (uint32_t i = 0; i < count && 0x18 + i * 8 + 8 <= size; ++i) {
    const uint8_t* h = d + 0x18 + i * 8;
    if (Be32(h) != 0x00040006) continue;  // XEX_HEADER_EXECUTION_INFO
    const uint32_t off = Be32(h + 4);
    if (off > size || size - off < 0x18) return false;  // never off + 0x18: it wraps at 4 GB
    out.media_id = Be32(d + off);
    out.version = Be32(d + off + 4);
    out.base_version = Be32(d + off + 8);
    out.title_id = Be32(d + off + 12);
    out.disc_number = d[off + 0x12];
    out.disc_count = d[off + 0x13];
    // The security info (its offset at 0x10): the game regions at +0x178 (NTSC-U disc 0xFF).
    const uint32_t sec = Be32(d + 0x10);
    if (sec >= 0x18 && sec <= size && size - sec >= 0x17C) {
      out.regions = Be32(d + sec + 0x178);
      out.has_regions = true;
    }
    return true;
  }
  return false;
}

bool ParseXexPatchInfo(const uint8_t* d, size_t size, XexPatchInfo& out) {
  if (size < 0x18 || std::memcmp(d, "XEX2", 4) != 0) return false;
  const uint32_t count = Be32(d + 0x14);
  bool found = false;
  for (uint32_t i = 0; i < count && 0x18 + i * 8 + 8 <= size; ++i) {
    const uint8_t* h = d + 0x18 + i * 8;
    if (Be32(h) != 0x000005FF) continue;  // XEX_HEADER_DELTA_PATCH_DESCRIPTOR: size, target version, source version
    const uint32_t off = Be32(h + 4);
    if (off > size || size - off < 12) return false;
    out.target_version = Be32(d + off + 4);
    out.source_version = Be32(d + off + 8);
    found = true;
    break;
  }
  if (!found) return false;
  const uint32_t sec = Be32(d + 0x10);
  if (sec >= 0x18 && sec <= size && size - sec >= 0x17C) {
    out.regions = Be32(d + sec + 0x178);
    out.has_regions = true;
  }
  return true;
}

bool ReadXexPatchInfo(const fs::path& xexp, XexPatchInfo& out) {
  std::ifstream f(xexp, std::ios::binary);
  std::vector<uint8_t> d(0x10000);
  f.read(reinterpret_cast<char*>(d.data()), std::streamsize(d.size()));
  return ParseXexPatchInfo(d.data(), size_t(f.gcount()), out);
}

std::string XexRegionText(uint32_t r) {
  if (r == 0xFFFFFFFFu) return "all regions";
  static const struct {
    uint32_t mask;
    const char* name;
  } kRegions[] = {{0xFF, "North America"}, {0x100, "Japan"},     {0x200, "China"},
                  {0xFC00, "Asia"},        {0x10000, "Australia / New Zealand"},
                  {0xFE0000, "Europe"},    {0xFF000000u, "other regions"}};
  std::string s;
  for (const auto& g : kRegions) {
    if (r & g.mask) s += (s.empty() ? "" : ", ") + std::string(g.name);
  }
  return s.empty() ? "no region" : s;
}

std::string XexVersionText(uint32_t v) {
  return std::to_string(v >> 28) + "." + std::to_string((v >> 24) & 0xF) + "." + std::to_string((v >> 8) & 0xFFFF) + "." +
         std::to_string(v & 0xFF);
}

bool ParseXbeTitle(const uint8_t* d, size_t size, uint32_t* title) {
  auto le32 = [&](size_t at) {
    return uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24;
  };
  if (size < 0x178 || std::memcmp(d, "XBEH", 4) != 0) return false;
  const uint32_t base = le32(0x104), cert = le32(0x118);  // base address, the certificate's address
  if (cert < base || size_t(cert - base) + 12 > size) return false;
  *title = le32(size_t(cert - base) + 8);
  return true;
}

bool ReadXexInfo(const fs::path& xex, XexInfo& out) {
  std::ifstream f(xex, std::ios::binary);
  std::vector<uint8_t> d(0x10000);
  f.read(reinterpret_cast<char*>(d.data()), std::streamsize(d.size()));
  return ParseXexInfo(d.data(), size_t(f.gcount()), out);
}

std::string HashFile(const fs::path& file, const std::function<void(uint64_t)>& progress,
                     const std::atomic<bool>* cancel) {
  std::ifstream f(file, std::ios::binary);
  if (!f) return {};
  Sha1 sha;
  std::vector<char> buf(8 << 20);
  uint64_t done = 0;
  while (f) {
    if (cancel && *cancel) return {};
    f.read(buf.data(), std::streamsize(buf.size()));
    const std::streamsize n = f.gcount();
    if (n <= 0) break;
    sha.Update(buf.data(), size_t(n));
    done += uint64_t(n);
    if (progress) progress(done);
  }
  return ToHex(sha.Final());
}

}  // namespace fm4setup
