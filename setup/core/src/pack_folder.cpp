// FM4ever Setup: content packs as unpacked folders (see pack_folder.h).
#include "fm4setup/pack_folder.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <system_error>
#include <map>

#include "fm4setup/install_layout.h"
#include "fm4setup/sha1.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// lower-case '/'-separated relative path -> the file, for every file under dir. Case-insensitive
// lookups on every platform (a copy made on Linux keeps the package's case; Windows doesn't care).
std::map<std::string, fs::path> FilesUnder(const fs::path& dir) {
  std::map<std::string, fs::path> out;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (!it->is_regular_file(e2)) continue;
    std::string rel = PathToUtf8(fs::relative(it->path(), dir, e2));
    std::replace(rel.begin(), rel.end(), '\\', '/');
    out[Lower(rel)] = it->path();
  }
  return out;
}

std::u16string Utf16Of(const std::string& s) {
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = c;
    size_t n = 1;
    if (c >= 0xF0 && i + 3 < s.size()) {
      cp = (c & 0x07u) << 18 | (s[i + 1] & 0x3Fu) << 12 | (s[i + 2] & 0x3Fu) << 6 | (s[i + 3] & 0x3Fu);
      n = 4;
    } else if (c >= 0xE0 && i + 2 < s.size()) {
      cp = (c & 0x0Fu) << 12 | (s[i + 1] & 0x3Fu) << 6 | (s[i + 2] & 0x3Fu);
      n = 3;
    } else if (c >= 0xC0 && i + 1 < s.size()) {
      cp = (c & 0x1Fu) << 6 | (s[i + 1] & 0x3Fu);
      n = 2;
    }
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out += char16_t(0xD800 + (cp >> 10));
      out += char16_t(0xDC00 + (cp & 0x3FF));
    } else {
      out += char16_t(cp);
    }
    i += n;
  }
  return out;
}

// The file name a Xenia content header names (XCONTENT_AGGREGATE_DATA: 0x108, 42 bytes), when the
// header is an FM4 one.
std::string XeniaHeaderName(const fs::path& dir) {
  const fs::path header = dir.parent_path().parent_path() / "Headers" / dir.parent_path().filename() /
                          PathFromUtf8(PathToUtf8(dir.filename()) + ".header");
  std::ifstream f(header, std::ios::binary);
  uint8_t h[0x148];
  if (!f || !f.read(reinterpret_cast<char*>(h), sizeof(h))) return {};
  const uint32_t title = uint32_t(h[0x140]) << 24 | uint32_t(h[0x141]) << 16 | uint32_t(h[0x142]) << 8 | h[0x143];
  if (title != kTitleFm4) return {};
  std::string name(reinterpret_cast<const char*>(h + 0x108), 42);
  name.resize(std::min(name.find('\0'), name.size()));
  return name;
}

}  // namespace

const InventorySource* MatchPackFolder(const Inventory& inv, const fs::path& dir) {
  const std::string name = Lower(PathToUtf8(dir.filename()));
  auto by_name = [&](const std::string& n) -> const InventorySource* {
    if (n.empty()) return nullptr;
    for (const InventorySource& s : inv.sources) {
      if (s.kind == "disc" || s.kind == "title_update") continue;
      if ((!s.file_name.empty() && Lower(s.file_name) == n) || (!s.content_id.empty() && Lower(s.content_id) == n)) {
        return &s;
      }
    }
    return nullptr;
  };
  if (const InventorySource* s = by_name(name)) return s;
  if (const InventorySource* s = by_name(Lower(XeniaHeaderName(dir)))) return s;
  // A renamed FM4 pack: its Media\<offer>.puboffer (every FM4 pack has one).
  std::error_code ec;
  for (fs::directory_iterator it(dir / "Media", ec), end; !ec && it != end; it.increment(ec)) {
    const std::string f = Lower(PathToUtf8(it->path().filename()));
    if (f.size() <= 9 || f.compare(f.size() - 9, 9, ".puboffer") != 0) continue;
    const std::string num = f.substr(0, f.size() - 9);
    if (num.empty() || !std::all_of(num.begin(), num.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
      continue;
    }
    // (from_chars: a number too long for an int is no offer, where stoi threw and ended the scan.)
    int offer = 0;
    if (std::from_chars(num.data(), num.data() + num.size(), offer).ec != std::errc()) continue;
    for (const InventorySource& s : inv.sources) {
      if (s.game == "fm4" && !s.files.empty() && s.offer == offer) return &s;
    }
  }
  return nullptr;
}

std::string PackFolderCheck::Summary() const {
  std::string s;
  auto add = [&](size_t n, const char* what) {
    if (!n) return;
    s += (s.empty() ? "" : ", ") + std::to_string(n) + (n == 1 ? " file " : " files ") + what;
  };
  add(missing.size(), "missing");
  add(different.size(), "damaged or another version");
  return s;
}

namespace {
// A file's path as the player's system writes it.
std::string Shown(std::string p) {
#ifdef _WIN32
  std::replace(p.begin(), p.end(), '/', '\\');
#endif
  return p;
}
}  // namespace

std::string PackFolderCheck::Describe(const std::string& original) const {
  std::string s;
  if (different.size() == 1) {
    s = Shown(different[0]) + " differs from " + original;
  } else if (!different.empty()) {
    s = std::to_string(different.size()) + " files differ from " + original + ", e.g. " + Shown(different[0]);
  }
  if (!missing.empty()) {
    if (!s.empty()) s += "; ";
    s += missing.size() == 1 ? Shown(missing[0]) + " is missing"
                             : std::to_string(missing.size()) + " files are missing, e.g. " + Shown(missing[0]);
  }
  return s;
}

std::string PackFolderCheck::Details() const {
  std::string s;
  for (const std::string& f : missing) s += "missing: " + Shown(f) + "\n";
  for (const std::string& f : different) s += "different: " + Shown(f) + "\n";
  for (const std::string& f : extra) s += "not part of it (left out): " + Shown(f) + "\n";
  return s;
}

PackFolderCheck QuickCheckPackFolder(const InventorySource& src, const fs::path& dir) {
  PackFolderCheck c;
  std::map<std::string, fs::path> have = FilesUnder(dir);
  for (const PackFile& f : src.files) {
    c.bytes += f.size;
    auto it = have.find(Lower(f.path));
    if (it == have.end()) {
      c.missing.push_back(f.path);
      continue;
    }
    std::error_code ec;
    if (fs::file_size(it->second, ec) != f.size) c.different.push_back(f.path);
    have.erase(it);
  }
  for (const auto& [rel, path] : have) {
    std::error_code rel_ec;
    const fs::path shown = fs::relative(path, dir, rel_ec);
    c.extra.push_back(PathToUtf8(rel_ec ? path.filename() : shown));
  }
  return c;
}

bool CopyPackFolder(const InventorySource& src, const fs::path& dir, const fs::path& dst,
                    const std::function<void(uint64_t)>& progress, PackFolderCheck* check, std::string* error) {
  PackFolderCheck c = QuickCheckPackFolder(src, dir);
  if (!c.ok()) {
    if (check) *check = c;
    if (error) *error = c.Summary();
    return false;
  }
  const std::map<std::string, fs::path> have = FilesUnder(dir);
  std::vector<char> buf(4 << 20);
  uint64_t done = 0;
  std::error_code ec;
  for (const PackFile& f : src.files) {
    const fs::path from = have.at(Lower(f.path));
    const fs::path to = dst / PathFromUtf8(f.path).make_preferred();  // dst may be \\?\: no '/' there
    fs::create_directories(to.parent_path(), ec);
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) {
      if (error) *error = "cannot copy " + DisplayPath(from);
      return false;
    }
    Sha1 sha;
    while (in) {
      in.read(buf.data(), std::streamsize(buf.size()));
      const std::streamsize n = in.gcount();
      if (n <= 0) break;
      sha.Update(buf.data(), size_t(n));
      out.write(buf.data(), n);
      if (!out) {
        if (error) *error = "write error on " + DisplayPath(to) + " (disk full?)";
        return false;
      }
      done += uint64_t(n);
      if (progress) progress(done);
    }
    // A read error is not the file's end, and the last buffered bytes are written at close: both
    // are checked before the file counts as copied.
    if (in.bad()) {
      if (error) *error = "read error on " + DisplayPath(from);
      return false;
    }
    out.close();
    if (!out) {
      if (error) *error = "write error on " + DisplayPath(to) + " (disk full?)";
      return false;
    }
    if (ToHex(sha.Final()) != Lower(f.sha1)) c.different.push_back(f.path);
  }
  if (check) *check = c;
  if (!c.ok()) {
    if (error) *error = c.Summary();
    return false;
  }
  return true;
}

PackageInfo PackInfoOf(const InventorySource& src) {
  PackageInfo info;
  info.title_id = src.title_id;
  info.content_type = src.content_type ? src.content_type : kContentTypeMarketplace;
  info.display_name = src.header_display_name;
  info.display_name16 = Utf16Of(src.header_display_name);
  info.license_mask = src.license_mask;
  return info;
}

}  // namespace fm4setup
