// FM4ever Setup: STFS packages, ported from scripts\data\stfs.py (which is checked against
// every package the project holds: `stfs.py verify`).
#include "fm4setup/stfs.h"

#include <algorithm>
#include <cstring>

#include "fm4setup/install_layout.h"
#include "fm4setup/sha1.h"
#include "fm4setup/zip.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr uint64_t kBlock = 0x1000;
constexpr uint64_t kPerLevel[3] = {170, 170 * 170, 170 * 170 * 170};

uint32_t Be32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}
uint64_t Be64(const uint8_t* p) { return uint64_t(Be32(p)) << 32 | Be32(p + 4); }
uint32_t Le24(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16; }
uint32_t Be24(const uint8_t* p) { return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | uint32_t(p[2]); }

std::string Utf8Of(const std::u16string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    uint32_t cp = s[i];
    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size()) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t(s[++i]) - 0xDC00);
    }
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xC0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    }
  }
  return out;
}

}  // namespace

bool ParsePackageInfo(const uint8_t* h, size_t size, PackageInfo& out) {
  if (size < 0x511) return false;
  const std::string magic(reinterpret_cast<const char*>(h), 4);
  if (magic != "CON " && magic != "LIVE" && magic != "PIRS") return false;
  out = PackageInfo{};
  out.magic = magic;
  out.header_size = Be32(h + 0x340);
  out.content_type = Be32(h + 0x344);
  out.media_id = Be32(h + 0x354);
  out.title_id = Be32(h + 0x360);
  out.profile_id = Be64(h + 0x371);
  out.content_id = ToHex(h + 0x32C, 20, true);
  // License table: 16 x (licensee id, bits, flags); ContentManager::InstallContent ORs the bits of
  // the entries whose flags are set into the content header's license mask.
  for (int i = 0; i < 16; ++i) {
    const uint8_t* lic = h + 0x22C + i * 16;
    if (Be32(lic + 12)) out.license_mask |= Be32(lic + 8);
  }
  // Display names: 0x100 bytes (UTF-16BE) per language from 0x411, English first.
  for (size_t i = 0; i < 0x80; ++i) {
    const char16_t c = char16_t(h[0x411 + i * 2] << 8 | h[0x412 + i * 2]);
    if (!c) break;
    out.display_name16 += c;
  }
  out.display_name = Utf8Of(out.display_name16);
  return true;
}

bool ReadPackageInfo(const fs::path& path, PackageInfo& out, uint64_t offset) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  file.seekg(std::streamoff(offset));
  uint8_t header[0x1000];
  file.read(reinterpret_cast<char*>(header), sizeof(header));
  return ParsePackageInfo(header, size_t(file.gcount()), out);
}

bool StfsPackage::Open(const fs::path& path, std::string* error, uint64_t offset) {
  path_ = path;
  base_ = offset;
  file_.open(path, std::ios::binary);
  if (!file_) {
    if (error) *error = "cannot open the file";
    return false;
  }
  file_.seekg(std::streamoff(base_));
  std::vector<uint8_t> h(0xA000);
  file_.read(reinterpret_cast<char*>(h.data()), std::streamsize(h.size()));
  const size_t got = size_t(file_.gcount());
  file_.clear();
  if (!ParsePackageInfo(h.data(), got, info_)) {
    if (error) *error = "not an Xbox 360 package";
    return false;
  }
  metadata_version_ = Be32(h.data() + 0x348);
  const uint8_t* vd = h.data() + 0x379;
  std::memcpy(top_hash_.data(), vd + 8, 20);
  verify_tree_ = false;
  upper_tables_.clear();
  tree_error_.clear();
  vd_flags_ = vd[2];
  ft_block_count_ = uint32_t(vd[3]) | uint32_t(vd[4]) << 8;
  ft_block_ = Le24(vd + 5);
  total_blocks_ = Be32(vd + 0x1C);
  if (Be32(h.data() + 0x3A9) != 0) {
    if (error) *error = "an SVOD package (not supported)";
    return false;
  }
  data_start_ = (uint64_t(info_.header_size) + kBlock - 1) & ~(kBlock - 1);
  // Hash table copies per level: bit 0 of the volume flags = read-only format (one copy). As
  // stfs.py: try the flag's choice, then the other, keep the one whose file table parses.
  const uint32_t preferred = (vd_flags_ & 1) ? 1 : 2;
  refused_.clear();
  for (uint32_t tables : {preferred, 3 - preferred}) {
    tables_ = tables;
    cached_table_ = ~0ull;
    if (ReadFileTable(nullptr)) return true;
  }
  if (error) *error = refused_.empty() ? "could not read its file table" : refused_;
  entries_.clear();
  return false;
}

uint64_t StfsPackage::BackingBlock(uint64_t idx) const {
  uint64_t block = idx;
  for (uint64_t base : kPerLevel) {
    block += ((idx + base) / base) * tables_;
    if (idx < base) break;
  }
  return block;
}

uint64_t StfsPackage::TableBlock(uint64_t idx, int level) const {
  if (level == 0) return BackingBlock((idx / 170) * 170) - tables_;
  if (level == 1) {
    const uint64_t first = (idx / kPerLevel[1]) * kPerLevel[1];
    if (first == 0) return 170 + tables_;
    return BackingBlock(first) - 2 * tables_;
  }
  return 170 * (170 + tables_) + tables_;
}

bool StfsPackage::ReadAt(uint64_t offset, void* data, size_t size) {
  file_.clear();
  file_.seekg(std::streamoff(base_ + offset));
  file_.read(static_cast<char*>(data), std::streamsize(size));
  return size_t(file_.gcount()) == size;
}

bool StfsPackage::ReadBlock(uint64_t idx, uint8_t* data) {
  return ReadAt(data_start_ + BackingBlock(idx) * kBlock, data, kBlock);
}

bool StfsPackage::HashOf(uint64_t idx, HashEntry& out) {
  uint32_t copy = 0;
  if (tables_ == 2) {
    // Writeable packages (saves): the active copy is chosen top-down, from the volume flags'
    // root index and then bit 0x40 of each parent entry's status byte.
    const int top = total_blocks_ <= kPerLevel[0] ? 0 : total_blocks_ <= kPerLevel[1] ? 1 : 2;
    copy = (vd_flags_ >> 1) & 1;
    for (int level = top; level > 0; --level) {
      const uint64_t entry = (idx / kPerLevel[level - 1]) % 170;
      uint8_t e[0x18];
      if (!ReadAt(data_start_ + (TableBlock(idx, level) + copy) * kBlock + entry * 0x18, e, sizeof(e))) {
        return false;
      }
      copy = (e[0x14] >> 6) & 1;
    }
  }
  const uint64_t table = TableBlock(idx, 0) + copy;
  if (table != cached_table_) {
    table_cache_.resize(kBlock);
    cached_table_ = ~0ull;
    if (!ReadAt(data_start_ + table * kBlock, table_cache_.data(), kBlock)) return false;
    if (verify_tree_ && !TableHashOk(idx, 0, table_cache_.data())) return false;
    cached_table_ = table;
  }
  const uint8_t* e = table_cache_.data() + (idx % 170) * 0x18;
  std::memcpy(out.sha1.data(), e, 20);
  out.status = e[0x14];
  out.next = Be24(e + 0x15);
  return true;
}

bool StfsPackage::ReadFileTable(std::string* error) {
  entries_.clear();
  uint64_t idx = ft_block_;
  std::vector<uint8_t> blk(kBlock);
  for (uint32_t n = 0; n < ft_block_count_; ++n) {
    if (idx >= total_blocks_ || !ReadBlock(idx, blk.data())) return false;
    for (size_t off = 0; off < kBlock; off += 0x40) {
      const uint8_t* e = blk.data() + off;
      const uint8_t flags = e[0x28];
      const size_t name_len = flags & 0x3F;
      if (!name_len) continue;
      StfsEntry ent;
      for (size_t i = 0; i < name_len; ++i) {
        if (e[i] < 0x20 || e[i] >= 0x7F) return false;
        ent.name += char(e[i]);
      }
      // A name is one part of a path: "..", "C:x" or "a\b" would write outside the folder it is extracted to.
      if (const std::string why = NamePartProblem(ent.name); !why.empty()) {
        refused_ = "a file name in it is not allowed (" + why + ")";
        return false;
      }
      ent.dir = flags & 0x80;
      ent.consecutive = flags & 0x40;
      ent.start = Le24(e + 0x2F);
      ent.parent = uint16_t(e[0x32] << 8 | e[0x33]);
      ent.size = Be32(e + 0x34);
      if (!ent.dir && ent.size && ent.start >= total_blocks_) return false;
      entries_.push_back(std::move(ent));
    }
    if (entries_.empty()) return false;
    HashEntry h;
    if (!HashOf(idx, h)) return false;
    idx = h.next == 0xFFFFFF ? idx + 1 : h.next;  // 0 is a real block (saves use it)
  }
  // Every chain of parents must end: a folder inside itself (directly or further up) is a damaged table.
  // One pass, each entry settled once: 0 not yet, 1 on the chain being walked, 2 ends.
  std::vector<uint8_t> state(entries_.size(), 0);
  std::vector<size_t> chain;
  for (size_t i = 0; i < entries_.size(); ++i) {
    chain.clear();
    size_t at = i;
    while (at < entries_.size() && state[at] == 0) {
      state[at] = 1;
      chain.push_back(at);
      at = entries_[at].parent;  // 0xFFFF (the root) or past the table ends the chain
    }
    if (at < entries_.size() && state[at] == 1) {
      refused_ = "a folder in it is inside itself (a damaged file table)";
      return false;
    }
    for (size_t c : chain) state[c] = 2;
  }
  if (error) error->clear();
  return true;
}

int StfsPackage::TopLevel() const {
  return total_blocks_ <= kPerLevel[0] ? 0 : total_blocks_ <= kPerLevel[1] ? 1 : 2;
}

// A hash table of `level` covering block idx: its SHA-1 against its entry in the table above (itself checked, kept),
// or at the top against the volume descriptor's top hash (stfs.py's layout; the scratch prototype checked every table
// of every package the project has, three levels among them).
bool StfsPackage::TableHashOk(uint64_t idx, int level, const uint8_t* table) {
  const Sha1Digest got = Sha1::Of(table, kBlock);
  const int top = TopLevel();
  if (level >= top) {
    if (got == top_hash_) return true;
    tree_error_ = "its top hash table doesn't match its header";
    return false;
  }
  const uint64_t parent = TableBlock(idx, level + 1);
  auto it = std::find_if(upper_tables_.begin(), upper_tables_.end(), [&](const auto& t) { return t.first == parent; });
  if (it == upper_tables_.end()) {
    std::vector<uint8_t> p(kBlock);
    if (!ReadAt(data_start_ + parent * kBlock, p.data(), kBlock)) {
      tree_error_ = "a hash table can't be read";
      return false;
    }
    if (!TableHashOk(idx, level + 1, p.data())) return false;
    upper_tables_.emplace_back(parent, std::move(p));
    it = upper_tables_.end() - 1;
  }
  const uint64_t entry = (idx / kPerLevel[level]) % 170;
  if (std::memcmp(it->second.data() + entry * 0x18, got.data(), 20) == 0) return true;
  tree_error_ = "a hash table of block " + std::to_string(idx) + " fails its check";
  return false;
}

bool StfsPackage::HeaderMatchesContentId(std::string* why) {
  const uint32_t want = metadata_version_ >= 2 ? 0xAD0E : 0x971A;
  if (info_.header_size != want) {
    if (why) *why = "its header size isn't its metadata version's";
    return false;
  }
  std::vector<uint8_t> h(size_t(data_start_ - 0x344));
  if (!ReadAt(0x344, h.data(), h.size())) {
    if (why) *why = "its header can't be read";
    return false;
  }
  if (ToHex(Sha1::Of(h.data(), h.size()), true) != info_.content_id) {
    if (why) *why = "its header doesn't match its content id";
    return false;
  }
  return true;
}

bool StfsPackage::CheckHashTree(std::string* why) {
  if (tables_ != 1) {
    if (why) *why = "not a read-only package";
    return false;
  }
  verify_tree_ = true;
  cached_table_ = ~0ull;
  upper_tables_.clear();
  tree_error_.clear();
  uint64_t idx = ft_block_;
  std::vector<uint8_t> blk(kBlock);
  for (uint32_t n = 0; n < ft_block_count_; ++n) {
    HashEntry h;
    if (idx >= total_blocks_ || !ReadBlock(idx, blk.data()) || !HashOf(idx, h) || Sha1::Of(blk.data(), kBlock) != h.sha1) {
      if (why) *why = tree_error_.empty() ? "its file table fails its hash check" : tree_error_;
      return false;
    }
    idx = h.next == 0xFFFFFF ? idx + 1 : h.next;
  }
  return true;
}

std::string StfsPackage::PathOf(size_t index) const {
  std::vector<const std::string*> parts;
  size_t i = index;
  for (int guard = 0; i != 0xFFFF && i < entries_.size() && guard < 64; ++guard) {
    parts.push_back(&entries_[i].name);
    i = entries_[i].parent;
  }
  std::string out;
  for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
    if (!out.empty()) out += '/';
    out += **it;
  }
  return out;
}

uint64_t StfsPackage::FileBytes() const {
  uint64_t total = 0;
  for (const StfsEntry& e : entries_) {
    if (!e.dir) total += e.size;
  }
  return total;
}

// Calls sink(data, bytes_used, block_ok) for each block of the file, in order: the consecutive
// blocks of a file are read in runs up to the next hash table; a chained file follows its hash
// entries' "next" fields.
template <typename Sink>
bool StfsPackage::ForEachBlock(const StfsEntry& e, Sink&& sink, std::string* error) {
  const uint64_t count = (uint64_t(e.size) + kBlock - 1) / kBlock;
  uint64_t remaining = e.size;
  uint64_t idx = e.start;
  std::vector<uint8_t> run;
  bool single = false;  // after a short run read: block by block to the end
  for (uint64_t i = 0; i < count;) {
    uint64_t n = 1;
    if (e.consecutive && !single) {
      // Data blocks are contiguous on disk within a group of 170 (each group follows its table).
      n = std::min<uint64_t>(count - i, 170 - (idx % 170));
    }
    run.resize(n * kBlock);
    if (!ReadAt(data_start_ + BackingBlock(idx) * kBlock, run.data(), run.size())) {
      // The last block of a package may be short on disk; read it alone, zero-padded.
      if (n == 1) {
        std::fill(run.begin(), run.end(), uint8_t(0));
        file_.clear();
        file_.seekg(std::streamoff(base_ + data_start_ + BackingBlock(idx) * kBlock));
        file_.read(reinterpret_cast<char*>(run.data()), std::streamsize(kBlock));
        if (file_.gcount() <= 0) {
          if (error) *error = "read error at block " + std::to_string(idx);
          return false;
        }
      } else {
        single = true;
        continue;
      }
    }
    for (uint64_t k = 0; k < n; ++k) {
      HashEntry h;
      if (!HashOf(idx, h)) {
        if (error) {
          *error = tree_error_.empty() ? "cannot read the hash of block " + std::to_string(idx)
                                       : tree_error_ + " (the file is damaged: copy it again from the console)";
        }
        return false;
      }
      const uint8_t* data = run.data() + k * kBlock;
      const bool ok = Sha1::Of(data, kBlock) == h.sha1;
      const size_t used = size_t(std::min<uint64_t>(remaining, kBlock));
      if (!sink(data, used, ok, idx)) return false;
      remaining -= used;
      ++i;
      if (i == count) break;
      idx = e.consecutive ? idx + 1 : h.next;
    }
  }
  return true;
}

bool StfsPackage::Extract(const fs::path& dst, const Progress& progress, std::string* error) {
  std::error_code ec;
  fs::create_directories(dst, ec);
  if (ec) {
    if (error) *error = "cannot create " + PathToUtf8(dst) + ": " + ec.message();
    return false;
  }
  uint64_t done = 0;
  for (size_t i = 0; i < entries_.size(); ++i) {
    const StfsEntry& e = entries_[i];
    const std::string rel = PathOf(i);
    const fs::path out_path = dst / PathFromUtf8(rel).make_preferred();
    // The names were checked as the file table was read; this is the last word before anything is written.
    if (!PathStaysInside(out_path, dst)) {
      if (error) *error = rel + ": a path outside the folder it is extracted to";
      return false;
    }
    if (e.dir) {
      fs::create_directories(out_path, ec);
      continue;
    }
    fs::create_directories(out_path.parent_path(), ec);
    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot write " + PathToUtf8(out_path);
      return false;
    }
    std::string bad;
    const bool ok = ForEachBlock(
        e,
        [&](const uint8_t* data, size_t used, bool block_ok, uint64_t idx) {
          if (!block_ok) {
            bad = rel + ": block " + std::to_string(idx) + " fails its SHA-1 check";
            return false;
          }
          out.write(reinterpret_cast<const char*>(data), std::streamsize(used));
          done += used;
          if (progress) progress(done);
          return bool(out);
        },
        error);
    if (!bad.empty()) {
      if (error) *error = bad + " (the file is damaged: copy it again from the console)";
      return false;
    }
    if (!ok) return false;
    out.close();  // the last buffered bytes are written here: a full disk shows now
    if (!out) {
      if (error) *error = "write error on " + PathToUtf8(out_path) + " (disk full?)";
      return false;
    }
  }
  return true;
}

bool StfsPackage::Verify(const Progress& progress, uint64_t* bad_blocks, std::string* error) {
  uint64_t done = 0, bad = 0;
  for (const StfsEntry& e : entries_) {
    if (e.dir) continue;
    const bool ok = ForEachBlock(
        e,
        [&](const uint8_t*, size_t used, bool block_ok, uint64_t) {
          if (!block_ok) ++bad;
          done += used;
          if (progress) progress(done);
          return true;
        },
        error);
    if (!ok) return false;
  }
  if (bad_blocks) *bad_blocks = bad;
  return true;
}

}  // namespace fm4setup
