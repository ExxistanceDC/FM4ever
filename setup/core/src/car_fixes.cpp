// FM4ever Setup: fixes of FM4's own car models (see car_fixes.h). The edit itself is native\fm4carfix.c.
#include "fm4setup/car_fixes.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <initializer_list>

#include "fm4setup/install.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/inventory.h"
#include "fm4setup/sha1.h"
#include "fm4setup/sha256.h"
#include "fm4setup/stfs.h"
#include "fm4setup/zip.h"
#include "miniz.h"

extern "C" {
int fm4lzx_decompress(const uint8_t* src, size_t src_size, uint8_t* out, size_t out_size, int window_bits,
                      int32_t* stats, char* err, size_t err_size);
int fm4carfix_version(void);
int fm4carfix_count(void);
int fm4carfix_row(int i, const char** media, const char** package, const char** zip, const char** lod0_sha256,
                  const char** lod_sha256, const char** out0_sha256, const char** out1_sha256,
                  const char** cockpit_sha256, const char** out2_sha256);
size_t fm4carfix_bound(int i, size_t lod0_size, size_t lod_size, size_t cockpit_size);
int fm4carfix_apply(int i, int file, const uint8_t* lod0, size_t lod0_size, const uint8_t* lod, size_t lod_size,
                    const uint8_t* cockpit, size_t cockpit_size, uint8_t* out, size_t out_cap, size_t* out_size,
                    char* err, size_t err_size);
int fm4carfix_settings(int i, int k, const char** name, const char** sha256, const char** out_sha256);
int fm4carfix_settings_apply(int i, int k, const uint8_t* src, size_t n, uint8_t* out, size_t out_cap, size_t* out_size,
                             char* err, size_t err_size);
int fm4carfix_models(int i, int k, const char** suffix, const char** sha256, const char** out_sha256);
int fm4carfix_models_apply(int i, int k, const uint8_t* src, size_t n, uint8_t* out, size_t out_cap, size_t* out_size, char* err,
                           size_t err_size);
int fm4carfix_sheets(int i, int k, const char** name, const char** sha256, const char** from, const char** from_sha256,
                     const char** out_sha256);
int fm4carfix_sheets_apply(int i, int k, const uint8_t* src, size_t n, const uint8_t* from, size_t from_n, uint8_t* out, size_t out_cap,
                           size_t* out_size, char* err, size_t err_size);
}

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;

constexpr int kMethodLzx = 21;
constexpr int kWindowBits = 17;                           // FM4's archives (fzip.WINDOW_BITS)
constexpr uint16_t kDosTime = 0x0000, kDosDate = 0x4D21;  // fzip.DOS_TIME / DOS_DATE

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string Sha256Hex(const Bytes& b) {
  Sha256 h;
  h.Update(b.data(), b.size());
  const Sha256Digest d = h.Final();
  return ToHex(d.data(), d.size());
}

// base/parts..., each part matched in any case (the disc's Media\cars on a case-sensitive file system); the exact
// spelling first. Empty when a part is not there.
fs::path PathAnyCase(const fs::path& base, std::initializer_list<std::string> parts) {
  fs::path at = base;
  for (const std::string& part : parts) {
    std::error_code ec;
    const fs::path exact = at / PathFromUtf8(part);
    if (fs::exists(LongPath(exact), ec)) {
      at = exact;
      continue;
    }
    const std::string want = Lower(part);
    fs::path found;
    for (fs::directory_iterator it(LongPath(at), ec), end; !ec && it != end; it.increment(ec)) {
      if (Lower(PathToUtf8(it->path().filename())) == want) {
        found = at / it->path().filename();
        break;
      }
    }
    if (found.empty()) return {};
    at = found;
  }
  return at;
}

bool ReadAll(const fs::path& p, Bytes& out) {
  std::ifstream f(LongPath(p), std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const std::streamoff n = f.tellg();
  if (n < 0) return false;
  f.seekg(0);
  out.resize(size_t(n));
  return n == 0 || bool(f.read(reinterpret_cast<char*>(out.data()), n));
}

bool WriteAll(const fs::path& p, const Bytes& b) {
  std::error_code ec;
  fs::create_directories(LongPath(p.parent_path()), ec);
  std::ofstream f(LongPath(p), std::ios::binary | std::ios::trunc);
  if (!f) return false;
  if (!b.empty()) f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
  f.close();
  return bool(f);
}

bool HasEntry(const std::vector<ZipEntry>& dir, const std::string& name) {
  const std::string want = Lower(name);
  return std::any_of(dir.begin(), dir.end(), [&](const ZipEntry& e) { return Lower(e.name) == want; });
}

// One entry of a Forza zip, unpacked (stored or LZX).
bool ReadEntry(const fs::path& zip, const std::vector<ZipEntry>& dir, const std::string& name, Bytes& out,
               std::string* why) {
  const std::string want = Lower(name);
  const auto it = std::find_if(dir.begin(), dir.end(), [&](const ZipEntry& e) { return Lower(e.name) == want; });
  if (it == dir.end()) {
    *why = name + " is not in it";
    return false;
  }
  std::ifstream f(LongPath(zip), std::ios::binary);
  uint8_t h[30];
  f.seekg(std::streamoff(it->local_offset));
  if (!f.read(reinterpret_cast<char*>(h), 30) || h[0] != 0x50 || h[1] != 0x4B || h[2] != 3 || h[3] != 4) {
    *why = name + ": a damaged entry";
    return false;
  }
  const uint32_t skip = uint32_t(h[26] | h[27] << 8) + uint32_t(h[28] | h[29] << 8);
  f.seekg(std::streamoff(skip), std::ios::cur);
  Bytes body(size_t(it->compressed));
  if (!body.empty() && !f.read(reinterpret_cast<char*>(body.data()), std::streamsize(body.size()))) {
    *why = name + ": a cut entry";
    return false;
  }
  if (it->method == 0) {
    out = std::move(body);
  } else if (it->method == kMethodLzx) {
    out.assign(size_t(it->size), 0);
    char err[256] = {};
    if (fm4lzx_decompress(body.data(), body.size(), out.data(), out.size(), kWindowBits, nullptr, err, sizeof err) != 0) {
      *why = name + ": " + err;
      return false;
    }
  } else {
    *why = name + ": compression method " + std::to_string(it->method);
    return false;
  }
  if (out.size() != it->size || uint32_t(mz_crc32(MZ_CRC32_INIT, out.data(), out.size())) != it->crc32) {
    *why = name + ": fails its CRC-32";
    return false;
  }
  return true;
}

void Put16(Bytes& b, uint32_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
void Put32(Bytes& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}

// fzip.write_zip's layout (as the Photo Studio's zips), every entry stored: local headers version 10, flags 0, no
// extra; central records made-by 10 with one extra field 0x1123 (the entry data's offset); no comment.
Bytes StoredZip(const std::vector<std::pair<std::string, Bytes>>& entries) {
  Bytes out, central;
  for (const auto& [name, data] : entries) {
    const uint32_t crc = uint32_t(mz_crc32(MZ_CRC32_INIT, data.data(), data.size()));
    const uint32_t lho = uint32_t(out.size());
    Put32(out, 0x04034B50);
    Put16(out, 10);
    Put16(out, 0);
    Put16(out, 0);
    Put16(out, kDosTime);
    Put16(out, kDosDate);
    Put32(out, crc);
    Put32(out, uint32_t(data.size()));
    Put32(out, uint32_t(data.size()));
    Put16(out, uint32_t(name.size()));
    Put16(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    const uint32_t data_off = uint32_t(out.size());
    out.insert(out.end(), data.begin(), data.end());
    Put32(central, 0x02014B50);
    Put16(central, 10);
    Put16(central, 10);
    Put16(central, 0);
    Put16(central, 0);
    Put16(central, kDosTime);
    Put16(central, kDosDate);
    Put32(central, crc);
    Put32(central, uint32_t(data.size()));
    Put32(central, uint32_t(data.size()));
    Put16(central, uint32_t(name.size()));
    Put16(central, 8);
    Put16(central, 0);
    Put16(central, 0);
    Put16(central, 0);
    Put32(central, 0);
    Put32(central, lho);
    central.insert(central.end(), name.begin(), name.end());
    Put16(central, 0x1123);
    Put16(central, 4);
    Put32(central, data_off);
  }
  const uint32_t cd_off = uint32_t(out.size());
  out.insert(out.end(), central.begin(), central.end());
  Put32(out, 0x06054B50);
  Put16(out, 0);
  Put16(out, 0);
  Put16(out, uint32_t(entries.size()));
  Put16(out, uint32_t(entries.size()));
  Put32(out, uint32_t(central.size()));
  Put32(out, cd_off);
  Put16(out, 0);
  return out;
}

// The package's files below its folder, and its header.
struct Package {
  std::vector<std::pair<std::string, Bytes>> files;  // '/'-separated, below the package folder
  Bytes header;
};

Package MakePackage(const std::vector<std::pair<std::string, Bytes>>& entries) {
  Package p;
  const std::string offer = std::to_string(kCarFixesOffer);
  p.files.emplace_back("Media/" + offer + ".puboffer", Bytes{0x20, 0x0D, 0x0A});  // as the official packs' files
  p.files.emplace_back("Media/DLCZips/" + offer + "_pri_" + std::to_string(kCarFixesPriority) + ".zip", StoredZip(entries));
  PackageInfo info;
  info.content_type = kContentTypeMarketplace;
  for (const char* c = kCarFixesDisplayName; *c; ++c) info.display_name16 += char16_t(uint8_t(*c));
  info.license_mask = 1;
  p.header = MakeContentHeader(info, kCarFixesPackage, kTitleFm4);
  return p;
}

// Whether the installed package is exactly this one (no other file in it).
bool Installed(const Layout& layout, const Package& p) {
  const fs::path folder = CarFixesFolder(layout);
  Bytes have;
  if (!ReadAll(CarFixesHeader(layout), have) || have != p.header) return false;
  size_t files = 0;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(LongPath(folder), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2)) ++files;
  }
  if (ec || files != p.files.size()) return false;
  for (const auto& [rel, data] : p.files) {
    if (!ReadAll(folder / PathFromUtf8(rel).make_preferred(), have) || have != data) return false;
  }
  return true;
}

// The package written beside the content store's 00000002 (never inside it: the game reads every folder there), then
// swapped in for the installed one; on any failure the installed one is put back.
bool Swap(const Layout& layout, const Package* p, std::string* error) {
  const fs::path store = ContentStore(layout);
  const fs::path stage = store / (std::string(".fm4new-") + kCarFixesPackage);
  const fs::path pkg = CarFixesFolder(layout), hdr = CarFixesHeader(layout);
  std::error_code ec;
  fs::remove_all(LongPath(stage), ec);
  const fs::path new_pkg = stage / "package", new_hdr = stage / "header";
  if (p) {
    for (const auto& [rel, data] : p->files) {
      if (!WriteAll(new_pkg / PathFromUtf8(rel).make_preferred(), data)) {
        if (error) *error = "cannot write " + PathToUtf8(new_pkg / PathFromUtf8(rel));
        fs::remove_all(LongPath(stage), ec);
        return false;
      }
    }
    if (!WriteAll(new_hdr, p->header)) {
      if (error) *error = "cannot write " + PathToUtf8(new_hdr);
      fs::remove_all(LongPath(stage), ec);
      return false;
    }
  }
  const fs::path old_pkg = stage / "old_package", old_hdr = stage / "old_header";
  fs::create_directories(LongPath(stage), ec);
  fs::create_directories(LongPath(pkg.parent_path()), ec);
  fs::create_directories(LongPath(hdr.parent_path()), ec);
  const bool had_pkg = fs::exists(LongPath(pkg), ec), had_hdr = fs::exists(LongPath(hdr), ec);
  std::string why;
  bool pkg_aside = false, hdr_aside = false, pkg_in = false;
  auto step = [&](const fs::path& from, const fs::path& to, const char* what) {
    std::error_code e;
    fs::rename(LongPath(from), LongPath(to), e);
    if (e) why = std::string(what) + ": " + e.message();
    return !e;
  };
  bool ok = (!had_pkg || (pkg_aside = step(pkg, old_pkg, "the installed car fixes couldn't be moved aside"))) &&
            (!had_hdr || (hdr_aside = step(hdr, old_hdr, "the installed car fixes' header couldn't be moved aside")));
  if (ok && p) {
    ok = (pkg_in = step(new_pkg, pkg, "the car fixes couldn't be put in place")) &&
         step(new_hdr, hdr, "the car fixes' header couldn't be put in place");
  }
  if (!ok) {
    if (pkg_in) fs::remove_all(LongPath(pkg), ec);
    if (pkg_aside) fs::rename(LongPath(old_pkg), LongPath(pkg), ec);
    if (hdr_aside) fs::rename(LongPath(old_hdr), LongPath(hdr), ec);
    if (error) *error = why;
  }
  fs::remove_all(LongPath(stage), ec);
  return ok;
}

}  // namespace

fs::path CarFixesFolder(const Layout& layout) { return ContentStore(layout) / "00000002" / kCarFixesPackage; }

fs::path CarFixesHeader(const Layout& layout) {
  return ContentStore(layout) / "Headers" / "00000002" / (std::string(kCarFixesPackage) + ".header");
}

bool ApplyCarFixes(const Layout& layout, CarFixesResult* result, std::string* error) {
  CarFixesResult r;
  if (fm4carfix_version() != 6) {
    if (error) *error = "the car fixes' table is of another version";
    return false;
  }
  std::vector<std::pair<std::string, Bytes>> entries;
  const fs::path store = ContentStore(layout);
  for (int i = 0; i < fm4carfix_count(); ++i) {
    const char *media, *package, *zip, *s0, *s1, *o0, *o1, *s2, *o2;
    fm4carfix_row(i, &media, &package, &zip, &s0, &s1, &o0, &o1, &s2, &o2);
    const bool with_cockpit = *s2 != 0;
    const bool disc1 = !*package;
    const std::string low = Lower(media);
    // A pack car: media/cars/<media>/<file> in the pack's zip. A Disc 1 car: the files at the root of the game
    // folder's Media\cars\<media>.zip.
    const fs::path z = disc1 ? (layout.paths.game.empty() ? fs::path()
                                                           : PathAnyCase(layout.paths.game, {"Media", "cars", media + std::string(".zip")}))
                             : store / "00000002" / package / PathFromUtf8(zip).make_preferred();
    std::error_code ec;
    if (z.empty() || !fs::is_regular_file(LongPath(z), ec)) {
      ++r.not_installed;
      r.lines.push_back(std::string(media) + (disc1 ? ": not fixed, its Disc 1 file isn't in the game folder"
                                                    : std::string(": not fixed, its package ") + package + " isn't installed"));
      continue;
    }
    std::vector<ZipEntry> dir;
    std::string why;
    const std::string in = disc1 ? std::string() : std::string("media/cars/") + media + "/";
    const std::string base = std::string("media/cars/") + media + "/";
    Bytes lod0, lod, cockpit;
    if (!ReadZipDirectory(LongPath(z), dir, &why) || !ReadEntry(z, dir, in + low + "_lod0.carbin", lod0, &why) ||
        !ReadEntry(z, dir, in + low + ".carbin", lod, &why) ||
        (with_cockpit && !ReadEntry(z, dir, in + low + "_cockpit.carbin", cockpit, &why))) {
      ++r.refused;
      r.lines.push_back(std::string(media) + ": not fixed, its model files can't be read (" + why + ")");
      continue;
    }
    if (Sha256Hex(lod0) != s0 || Sha256Hex(lod) != s1 || (with_cockpit && Sha256Hex(cockpit) != s2)) {
      ++r.refused;
      r.lines.push_back(std::string(media) + ": not fixed, its model files are not the ones the fix was made for");
      continue;
    }
    // The shader settings files the row changes (the player's own, "" when the car has none), its further models (the
    // brakes) and its sheets (each made from two), checked like the models.
    struct Text {
      std::string name;
      const char* out_sha256;
      Bytes src;
      int (*make)(int, int, const uint8_t*, size_t, uint8_t*, size_t, size_t*, char*, size_t);
      int number;
      Bytes from;  // a sheet's: the one it takes from
    };
    std::vector<Text> texts;
    bool texts_right = true;
    const char *name, *had, *made;
    for (int k = 0; texts_right && fm4carfix_settings(i, k, &name, &had, &made) == 0; ++k) {
      Text t{name, made, {}, fm4carfix_settings_apply, k, {}};
      const bool there = HasEntry(dir, in + name);
      texts_right = *had ? there && ReadEntry(z, dir, in + name, t.src, &why) && Sha256Hex(t.src) == had : !there;
      texts.push_back(std::move(t));
    }
    for (int k = 0; texts_right && fm4carfix_models(i, k, &name, &had, &made) == 0; ++k) {
      Text t{low + name, made, {}, fm4carfix_models_apply, k, {}};
      texts_right = ReadEntry(z, dir, in + t.name, t.src, &why) && Sha256Hex(t.src) == had;
      texts.push_back(std::move(t));
    }
    const char *from, *from_had;
    for (int k = 0; texts_right && fm4carfix_sheets(i, k, &name, &had, &from, &from_had, &made) == 0; ++k) {
      Text t{name, made, {}, nullptr, k, {}};
      texts_right = ReadEntry(z, dir, in + name, t.src, &why) && Sha256Hex(t.src) == had && ReadEntry(z, dir, in + from, t.from, &why) &&
                    Sha256Hex(t.from) == from_had;
      texts.push_back(std::move(t));
    }
    if (!texts_right) {
      ++r.refused;
      r.lines.push_back(std::string(media) + ": not fixed, its " + texts.back().name + " is not the one the fix was made for");
      continue;
    }
    // Each file the row changes: made, then checked against the recorded result. A car goes in whole or not at all.
    std::vector<std::pair<std::string, Bytes>> files;
    std::string fault;
    static const char* const kSuffix[3] = {"_lod0.carbin", ".carbin", "_cockpit.carbin"};
    for (int f = 0; f < (with_cockpit ? 3 : 2) && fault.empty(); ++f) {
      Bytes out(fm4carfix_bound(i, lod0.size(), lod.size(), cockpit.size()));
      size_t n = 0;
      char err[512] = {};
      const int rc = fm4carfix_apply(i, f, lod0.data(), lod0.size(), lod.data(), lod.size(),
                                     with_cockpit ? cockpit.data() : nullptr, cockpit.size(), out.data(), out.size(),
                                     &n, err, sizeof err);
      if (rc == 1) continue;
      if (rc != 0) {
        fault = std::string("(") + err + ")";
        break;
      }
      out.resize(n);
      if (Sha256Hex(out) != (f == 0 ? o0 : f == 1 ? o1 : o2)) {
        fault = "the result is not the recorded one";
        break;
      }
      files.emplace_back(base + low + kSuffix[f], std::move(out));
    }
    for (size_t k = 0; k < texts.size() && fault.empty(); ++k) {
      Bytes out(2 * texts[k].src.size() + 65536);
      size_t n = 0;
      char err[512] = {};
      const Text& t = texts[k];
      if ((t.make ? t.make(i, t.number, t.src.data(), t.src.size(), out.data(), out.size(), &n, err, sizeof err)
                  : fm4carfix_sheets_apply(i, t.number, t.src.data(), t.src.size(), t.from.data(), t.from.size(), out.data(), out.size(),
                                           &n, err, sizeof err)) != 0) {
        fault = std::string("(") + err + ")";
        break;
      }
      out.resize(n);
      if (Sha256Hex(out) != texts[k].out_sha256) {
        fault = "the result is not the recorded one";
        break;
      }
      files.emplace_back(base + texts[k].name, std::move(out));
    }
    if (!fault.empty() || files.empty()) {
      ++r.refused;
      r.lines.push_back(std::string(media) + ": not fixed, " + (fault.empty() ? "nothing to fix" : fault));
      continue;
    }
    for (auto& f : files) entries.push_back(std::move(f));
    ++r.fixed;
    r.lines.push_back(std::string(media) + ": fixed");
  }
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  bool ok = true;
  std::error_code ec;
  if (entries.empty()) {
    if (fs::exists(LongPath(CarFixesFolder(layout)), ec) || fs::exists(LongPath(CarFixesHeader(layout)), ec)) {
      ok = RemoveCarFixes(layout, error);
      r.changed = ok;
    }
  } else {
    const Package p = MakePackage(entries);
    if (!Installed(layout, p)) {
      ok = Swap(layout, &p, error);
      r.changed = ok;
    }
  }
  if (result) *result = std::move(r);
  return ok;
}

bool RemoveCarFixes(const Layout& layout, std::string* error) {
  std::error_code ec;
  fs::remove_all(LongPath(CarFixesFolder(layout)), ec);
  if (ec) {
    if (error) *error = "the car fixes couldn't be removed: " + ec.message();
    return false;
  }
  fs::remove(LongPath(CarFixesHeader(layout)), ec);
  return true;
}

}  // namespace fm4setup
