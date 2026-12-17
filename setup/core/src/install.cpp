// FM4ever Setup: installing packages.
#include "fm4setup/install.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

#include <cctype>
#include <map>
#include <set>
#include <thread>

#include "fm4setup/install_layout.h"
#include "fm4setup/inventory.h"
#include "fm4setup/pack_folder.h"
#include "fm4setup/sha1.h"
#include "fm4setup/xiso.h"
#include "fm4setup/zip.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

std::vector<InstallItem> PlanInstall(const ContentState& state) {
  std::vector<InstallItem> items;
  auto add = [&](const SourceState& ss, InstallItem::Kind kind) {
    const InventorySource& s = *ss.src;
    InstallItem item;
    item.kind = kind;
    item.source_id = s.id;
    item.display_name = s.display_name;
    item.package = ss.found;
    item.offset = ss.found_offset;
    item.member = ss.found_member;
    item.in_image = ss.found_in_image || (ss.found_offset != 0);
    item.size = s.size;
    item.install_name = s.file_name;
    item.sha1 = s.sha1;
    item.src = &s;
    items.push_back(std::move(item));
  };
  for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
    const SourceState* ss = state.Find(id);
    if (ss && ss->light == Light::kFound) {
      add(*ss, std::string(id) == "fm4.disc1" ? InstallItem::Kind::kDisc1 : InstallItem::Kind::kTitleUpdate);
      // Disc 1 of another print: checked and named as that print, installed as Disc 1. Likewise the European
      // disc's final update: checked by its own SHA-1 / file list, installed as the Title Update.
      if (const InventorySource* ed = ss->found_edition; ed && ed != ss->src) {
        InstallItem& d1 = items.back();
        d1.display_name = ed->display_name;
        d1.size = ed->size;
        d1.sha1 = ed->sha1;
        d1.src = ed;
      }
    }
  }
  for (const SourceState& ss : state.sources) {
    const InventorySource& s = *ss.src;
    if (s.game != "fm4" || ss.light != Light::kFound) continue;
    if (s.kind != "dlc" && s.kind != "disc2_pack") continue;
    add(ss, InstallItem::Kind::kPackage);
  }
  return items;
}

namespace {

uint64_t FolderBytes(const fs::path& folder) {
  uint64_t total = 0;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2)) total += it->file_size(e2);
  }
  return total;
}

// Copies a folder tree; progress(bytes done).
bool CopyTree(const fs::path& from, const fs::path& to, const std::function<void(uint64_t)>& progress,
              std::string* error) {
  std::error_code ec;
  fs::create_directories(to, ec);
  uint64_t done = 0;
  std::vector<char> buf(8 << 20);
  for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    const fs::path rel = fs::relative(it->path(), from, e2);
    if (e2 || rel.empty()) {
      if (error) *error = "cannot copy " + PathToUtf8(it->path());
      return false;
    }
    const fs::path dst = to / rel;
    if (it->is_directory(e2)) {
      fs::create_directories(dst, e2);
      continue;
    }
    fs::create_directories(dst.parent_path(), e2);
    std::ifstream in(it->path(), std::ios::binary);
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!in || !out) {
      if (error) *error = "cannot copy " + PathToUtf8(it->path());
      return false;
    }
    while (in) {
      in.read(buf.data(), std::streamsize(buf.size()));
      const std::streamsize n = in.gcount();
      if (n <= 0) break;
      out.write(buf.data(), n);
      if (!out) {
        if (error) *error = "write error on " + PathToUtf8(dst) + " (disk full?)";
        return false;
      }
      done += uint64_t(n);
      if (progress) progress(done);
    }
    // A read error is not the file's end, and the last buffered bytes are written at close: both
    // are checked before the file counts as copied.
    if (in.bad()) {
      if (error) *error = "read error on " + PathToUtf8(it->path());
      return false;
    }
    out.close();
    if (!out) {
      if (error) *error = "write error on " + PathToUtf8(dst) + " (disk full?)";
      return false;
    }
  }
  if (ec) {
    // (The walk itself failed part-way: a short copy is not a copy.)
    if (error) *error = "cannot read the folder " + PathToUtf8(from);
    return false;
  }
  return true;
}

// The folder that holds the title update's files (default.xexp, media.zip): the folder itself or
// its disc001\.
fs::path UpdateFilesIn(const fs::path& folder) {
  std::error_code ec;
  for (const fs::path& f : {folder, folder / "disc001"}) {
    if (fs::exists(f / "default.xexp", ec) && fs::exists(f / "media.zip", ec)) return f;
  }
  return {};
}

// Replaces `final` by `staging` (same drive). The old copy is renamed aside (<final>.setup-old), the new one renamed
// in, and only then is the old one removed; when the new one can't go in, the old one is put back. A file of the old
// copy held open elsewhere (antivirus, a preview pane) stops the first rename and leaves it whole.
bool Swap(const fs::path& staging, const fs::path& final, std::string* error) {
  std::error_code ec;
  fs::path old = final;
  old += ".setup-old";
  // A swap that stopped between its two renames: the old copy goes back first.
  if (fs::exists(old, ec) && !fs::exists(final, ec)) fs::rename(old, final, ec);
  fs::remove_all(old, ec);
  ec.clear();
  const bool had = fs::exists(final, ec);
  if (had) {
    fs::rename(final, old, ec);
    if (ec) {
      if (error) *error = "cannot replace " + PathToUtf8(final) + ": " + ec.message() + " (a file in it may be open in another program)";
      return false;
    }
  }
  fs::create_directories(final.parent_path(), ec);
  ec.clear();
  fs::rename(staging, final, ec);
  if (ec) {
    std::error_code back;
    if (had) fs::rename(old, final, back);
    if (error) *error = "cannot move " + PathToUtf8(staging) + " to " + PathToUtf8(final) + ": " + ec.message();
    return false;
  }
  if (had) fs::remove_all(old, ec);  // what a held file keeps of it goes at the next swap
  return true;
}

// SHA-1 (lower-case hex) of `size` bytes of a file from `offset` (size 0: to its end); empty on a short read or
// when stopped.
std::string HashRange(const fs::path& file, uint64_t offset, uint64_t size, const std::atomic<bool>& stop) {
  std::ifstream f(file, std::ios::binary);
  if (!f) return {};
  f.seekg(std::streamoff(offset));
  Sha1 sha;
  std::vector<char> buf(4 << 20);
  uint64_t left = size ? size : ~0ull;
  while (left && !stop) {
    f.read(buf.data(), std::streamsize(std::min<uint64_t>(buf.size(), left)));
    const std::streamsize n = f.gcount();
    if (n <= 0) break;
    sha.Update(buf.data(), size_t(n));
    left -= uint64_t(n);
  }
  if (stop || (size && left)) return {};
  return ToHex(sha.Final());
}

fs::path StagingFor(const fs::path& final) {
  fs::path p = final;
  p += ".setup-staging";
  return p;
}

}  // namespace

namespace {

const ZipEntry* FindEntry(const std::vector<ZipEntry>& entries, const std::string& name) {
  for (const ZipEntry& e : entries) {
    if (e.name == name) return &e;
  }
  return nullptr;
}

std::string LowerName(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// A package file's whole SHA-1 is the row's, or one of the pack's other releases' (the January Jalopnik Pack
// was published twice, the second time with only its CHT / JP / KO car-name tables and its zips' times changed).
bool KnownPackageSha1(const InstallItem& item, const std::string& sha) {
  if (sha.empty()) return false;
  if (sha == item.sha1) return true;
  return item.kind == InstallItem::Kind::kPackage && item.src && item.src->KnownPackageSha1(sha);
}

// A copy of the row's own package whose whole SHA-1 setup doesn't know, but whose content is provably the same:
// No-Intro's list holds another SHA-1 under the same content id and size for 11 of FM4's download packs (and 9 of
// Forza Horizon's), the Collector's Edition pack under three. Its content
// id is the row's (or a known other release's), its header from 0x344 on hashes to that id (HeaderMatchesContentId:
// what differs can only be the magic, signature, licences and header size before it, and setup writes its own content
// header on install), it is a read-only package of the row's size. Its hash tree is then checked block by block as it
// is extracted (CheckHashTree). Disc 2's packs (rows named by file name, not content id) keep the whole-file check.
bool SameContentAsRow(StfsPackage& pkg, const InstallItem& item, uint64_t size, std::string* why) {
  if (item.kind != InstallItem::Kind::kPackage || !item.src || item.src->content_id.size() < 40) return false;
  const std::string& id = pkg.info().content_id;  // 40 hex digits, upper case
  if (LowerName(item.src->content_id.substr(0, 40)) != LowerName(id) && !item.src->IsOtherReleaseId(id)) return false;
  if (pkg.info().title_id != kTitleFm4 || pkg.info().content_type != kContentTypeMarketplace) return false;
  if (item.size && size != item.size) return false;
  return pkg.HeaderMatchesContentId(why);
}

// The technical line under), naming
// every SHA-1 setup takes for the pack.
std::string PackageShaError(const InstallItem& item, const std::string& sha) {
  std::string expected = item.sha1;
  if (item.kind == InstallItem::Kind::kPackage && item.src) {
    for (const PackRelease& r : item.src->other_releases) expected += " or " + r.sha1;
  }
  return "this isn't the right file for " + item.display_name + ": its SHA-1 doesn't match (another version, or "
         "a damaged copy). SHA-1 expected " + expected + ", this file " + (sha.empty() ? "unreadable" : sha);
}

}  // namespace

bool PrepareInstall(std::vector<InstallItem>& items, std::string* error) {
  std::error_code ec;
  std::set<std::pair<fs::path, std::string>> images;  // zipped images already counted
  for (InstallItem& item : items) {
    std::string e;
    if (!item.member.empty()) {
      // Inside a zip: the entry must be there and readable; the sizes come from the inventory. A
      // package is unzipped, then installed; packages of a zipped disc image are read out of it in
      // one pass (counted on the first of them); Disc 1 is one pass (check and copy together).
      std::vector<ZipEntry> entries;
      const ZipEntry* entry = ReadZipDirectory(item.package, entries, &e) ? FindEntry(entries, item.member) : nullptr;
      if (!entry) {
        if (error) *error = item.display_name + ": " + (e.empty() ? item.member + " is no longer in the zip" : e);
        return false;
      }
      if (!ZipEntryReadable(*entry, &e)) {
        if (error) *error = item.display_name + ": " + e;
        return false;
      }
      if (item.install_name.empty()) item.install_name = PathToUtf8(PathFromUtf8(item.member).filename());
      const uint64_t size = item.size ? item.size : entry->size;
      // A zipped image is read about twice: the folder tables (they reach far into it), then the files.
      if (item.kind == InstallItem::Kind::kDisc1) {
        item.bytes = 2 * entry->size;
      } else if (item.kind == InstallItem::Kind::kTitleUpdate) {
        item.bytes = 3 * size;
      } else if (item.in_image) {
        item.bytes = size + (images.insert({item.package, item.member}).second ? 2 * entry->size : 0);
      } else {
        item.bytes = 2 * size;
      }
      continue;
    }
    if (item.kind == InstallItem::Kind::kPackage && fs::is_directory(item.package, ec)) {
      // an unpacked folder: its listed files, read once (checked as they are copied)
      if (!item.src || item.src->files.empty()) {
        if (error) *error = item.display_name + ": setup can't check this pack's folder";
        return false;
      }
      item.bytes = 0;
      for (const PackFile& f : item.src->files) item.bytes += f.size;
      if (item.install_name.empty()) item.install_name = item.src->file_name;
      continue;
    }
    if (item.kind == InstallItem::Kind::kPackage) {
      StfsPackage pkg;
      if (!pkg.Open(item.package, &e, item.offset)) {
        if (error) *error = item.display_name + ": " + e;
        return false;
      }
      item.bytes = pkg.FileBytes();
      if (item.install_name.empty()) item.install_name = PathToUtf8(item.package.filename());
    } else if (fs::is_directory(item.package, ec)) {
      item.bytes = FolderBytes(item.package);
    } else if (item.kind == InstallItem::Kind::kDisc1) {
      XisoImage image;
      if (!image.Open(item.package, &e)) {
        if (error) *error = item.display_name + ": " + e;
        return false;
      }
      // the files checked as they are copied (one pass); without the disc's list, the whole image first
      const bool listed = item.src && !item.src->files.empty();
      item.bytes = (listed ? 0 : fs::file_size(item.package, ec)) + image.FileBytes();
    } else {
      item.bytes = 2 * fs::file_size(item.package, ec);
    }
  }
  return true;
}

namespace {

// The title update's patches of the three executables, which go next to them in the game folder.
const char* const kUpdatePatches[] = {"default.xexp", "SpeechFacade_default.xexp", "XMediaFacade_default.xexp"};

// The checked copy of Disc 1 in staging becomes the game folder, and the title update follows the
// print: one with the update built in (Rev 1, the Essentials Edition) must never get it, so an
// update installed earlier goes; one that takes it gets its patches next to the new executables
// again when the update is installed already (installing Disc 1 replaces the whole folder).
bool PlaceDisc1(const fs::path& staging, const InstallItem& item, const Layout& layout, std::string* error) {
  if (!Swap(staging, layout.paths.game, error)) return false;
  std::error_code ec;
  if (item.src && !item.src->needs_update) {
    if (fs::exists(layout.paths.update / "default.xexp", ec) || fs::exists(layout.paths.update / "media.zip", ec)) {
      fs::remove_all(layout.paths.update, ec);
      if (ec) {
        if (error) *error = "cannot remove the Title Update in " + DisplayPath(layout.paths.update) + ": " + ec.message();
        return false;
      }
    }
    return true;
  }
  for (const char* name : kUpdatePatches) {
    if (fs::exists(layout.paths.update / name, ec)) {
      fs::copy_file(layout.paths.update / name, layout.paths.game / name, fs::copy_options::overwrite_existing, ec);
    }
  }
  return true;
}

// The disc an image is checked as, for messages.
std::string ImageName(const InstallItem& item) {
  return item.src && !item.src->edition_of.empty() ? item.src->display_name : std::string("the NTSC-U disc");
}

// A disc image known by its whole SHA-1: the inventory's, or another known dump of the same disc.
bool KnownImage(const InstallItem& item, const std::string& sha1) {
  if (!item.sha1.empty() && sha1 == item.sha1) return true;
  if (item.src) {
    for (const std::string& s : item.src->image_sha1s) {
      if (s == sha1) return true;
    }
  }
  return false;
}
}  // namespace

bool InstallDisc1(const InstallItem& item, const Layout& layout,
                  const std::function<void(uint64_t, const char*)>& progress, std::string* error,
                  PackFolderCheck* check) {
  std::error_code ec;
  const fs::path staging = StagingFor(layout.paths.game);
  fs::remove_all(staging, ec);
  if (!item.member.empty()) {
    // A zipped image: one forward pass that copies the files out and hashes every byte; the copy is
    // kept only if the whole image's SHA-1 (and the zip's CRC-32) match.
    std::vector<ZipEntry> entries;
    std::string e;
    const ZipEntry* entry = ReadZipDirectory(item.package, entries, &e) ? FindEntry(entries, item.member) : nullptr;
    auto reader = std::make_unique<ZipEntryReader>();
    if (!entry || !reader->Open(item.package, *entry, &e)) {
      if (error) *error = e.empty() ? item.member + " is no longer in the zip" : e;
      return false;
    }
    ZipEntryReader* r = reader.get();
    r->OnProgress([&](uint64_t n) { progress(n, "unzipping, checking and copying"); });
    XisoImage image;
    // The folder pass first (no hash: the files' pass starts the image over), then the files with
    // the hash of every byte, and each game file's against the original disc's list.
    const bool listed = item.src && !item.src->files.empty();
    PackFolderCheck files;
    bool ok = image.Open(std::move(reader), item.package, &e);
    if (ok) r->HashAll(true);
    if (!ok || !image.ExtractAll(staging, {}, &e, listed ? &item.src->files : nullptr, &files) || !r->Finish(&e)) {
      fs::remove_all(staging, ec);
      if (error) *error = e;
      return false;
    }
    // A known image (FM4ever's, Redump's) by its SHA-1; any other by its game files (the
    // Redump dump of the same disc differs only outside the file system).
    const std::string sha1 = r->Sha1Hex();
    if (!KnownImage(item, sha1) && (!listed || !files.ok())) {
      fs::remove_all(staging, ec);
      if (listed) {
        if (check) *check = files;
        if (error) *error = files.Summary();
      } else if (error) {
        *error = "this isn't the Disc 1 FM4ever is made for: its SHA-1 doesn't match " + ImageName(item) +
                 " (another edition, or a damaged copy). SHA-1 expected " + item.sha1 + ", this file " + sha1;
      }
      return false;
    }
    return PlaceDisc1(staging, item, layout, error);
  }
  if (fs::is_directory(item.package, ec)) {
    // An extracted Disc 1: its default.xex must be the print the scan found (the NTSC-U original, or the
    // edition item.src is).
    XexInfo info;
    if (!ReadXexInfo(item.package / "default.xex", info)) {
      if (error) *error = "this folder has no Forza Motorsport 4 default.xex";
      return false;
    }
    const uint32_t media = item.src && item.src->media_id ? item.src->media_id : 0x26FF1101;
    if (info.title_id != kTitleFm4 || info.media_id != media) {
      char buf[200];
      std::snprintf(buf, sizeof(buf),
                    "this isn't the Disc 1 setup found here (its default.xex: title %08X, media %08X; needs "
                    "4D530910, media %08X)",
                    info.title_id, info.media_id, media);
      if (error) *error = buf;
      return false;
    }
    const bool listed = item.src && !item.src->files.empty();
    const bool copied =
        listed ? CopyPackFolder(*item.src, item.package, staging, [&](uint64_t n) { progress(n, "copying and checking"); },
                                check, error)
               : CopyTree(item.package, staging, [&](uint64_t n) { progress(n, "copying"); }, error);
    if (!copied) {
      fs::remove_all(staging, ec);
      return false;
    }
    return PlaceDisc1(staging, item, layout, error);
  }
  // A disc image: one pass, every game file checked by its SHA-1 against the original disc's list
  // (any dump of the NTSC-U disc passes - FM4ever's, Redump's - and only the game files count).
  if (item.src && !item.src->files.empty()) {
    XisoImage image;
    std::string e;
    if (!image.Open(item.package, &e)) {
      if (error) *error = e;
      return false;
    }
    PackFolderCheck files;
    if (!image.ExtractAll(staging, [&](uint64_t n) { progress(n, "copying and checking"); }, error,
                          &item.src->files, &files)) {
      fs::remove_all(staging, ec);
      return false;
    }
    if (!files.ok()) {
      fs::remove_all(staging, ec);
      if (check) *check = files;
      if (error) *error = files.Summary();
      return false;
    }
    return PlaceDisc1(staging, item, layout, error);
  }
  // Without the list: the whole image against the known SHA-1.
  const uint64_t image_size = fs::file_size(item.package, ec);
  const std::string sha1 = HashFile(item.package, [&](uint64_t n) { progress(n, "checking"); });
  if (sha1.empty()) {
    if (error) *error = "cannot read the image";
    return false;
  }
  if (!item.sha1.empty() && sha1 != item.sha1) {
    if (error) {
      *error = "this isn't the Disc 1 FM4ever is made for: its SHA-1 doesn't match " + ImageName(item) +
               " (another edition, or a damaged copy). SHA-1 expected " + item.sha1 + ", this file " + sha1;
    }
    return false;
  }
  XisoImage image;
  std::string e;
  if (!image.Open(item.package, &e)) {
    if (error) *error = e;
    return false;
  }
  if (!image.ExtractAll(staging, [&](uint64_t n) { progress(image_size + n, "copying"); }, error)) {
    fs::remove_all(staging, ec);
    return false;
  }
  return PlaceDisc1(staging, item, layout, error);
}

bool InstallTitleUpdate(const InstallItem& item, const Layout& layout,
                        const std::function<void(uint64_t, const char*)>& progress, std::string* error,
                        PackFolderCheck* check) {
  std::error_code ec;
  if (!item.member.empty()) {
    // In a zip: unzipped next to the update folder first, then installed like the package file.
    std::vector<ZipEntry> entries;
    std::string e;
    const ZipEntry* entry = ReadZipDirectory(item.package, entries, &e) ? FindEntry(entries, item.member) : nullptr;
    if (!entry) {
      if (error) *error = e.empty() ? item.member + " is no longer in the zip" : e;
      return false;
    }
    fs::path unzipped = StagingFor(layout.paths.update);
    unzipped += "-zip";
    if (!UnzipEntryTo(item.package, *entry, unzipped, nullptr, [&](uint64_t n) { progress(n, "unzipping"); }, error)) {
      return false;
    }
    InstallItem from_file = item;
    from_file.package = unzipped;
    from_file.member.clear();
    const bool ok = InstallTitleUpdate(from_file, layout, [&](uint64_t n, const char* phase) { progress(entry->size + n, phase); },
                                       error);
    fs::remove(unzipped, ec);
    return ok;
  }
  const fs::path staging = StagingFor(layout.paths.update);
  fs::remove_all(staging, ec);
  fs::path files;  // the update's files, once copied or extracted
  if (fs::is_directory(item.package, ec)) {
    const fs::path from = UpdateFilesIn(item.package);
    if (from.empty()) {
      if (error) *error = "this folder doesn't hold the Title Update's files";
      return false;
    }
    const bool listed = item.src && !item.src->files.empty();
    const bool copied =
        listed ? CopyPackFolder(*item.src, from, staging, [&](uint64_t n) { progress(n, "copying and checking"); },
                                check, error)
               : CopyTree(from, staging, [&](uint64_t n) { progress(n, "copying"); }, error);
    if (!copied) {
      fs::remove_all(staging, ec);
      return false;
    }
    files = staging;
  } else {
    const uint64_t size = fs::file_size(item.package, ec);
    const std::string sha1 = HashFile(item.package, [&](uint64_t n) { progress(n, "checking"); });
    if (!item.sha1.empty() && sha1 != item.sha1) {
      if (error) {
        const bool other = item.src && !item.src->edition_of.empty();  // the European disc's final update
        *error = "this isn't " + (other ? "the " + item.src->short_name + " disc's final update" : std::string("Title Update 0.0.4.8")) +
                 ": its SHA-1 doesn't match. SHA-1 expected " + item.sha1 + ", this file " + sha1;
      }
      return false;
    }
    StfsPackage pkg;
    std::string e;
    fs::path unpacked = staging;
    unpacked += "-package";
    fs::remove_all(unpacked, ec);
    if (!pkg.Open(item.package, &e) ||
        !pkg.Extract(unpacked, [&](uint64_t n) { progress(size + n, "copying and checking"); }, &e)) {
      fs::remove_all(unpacked, ec);
      if (error) *error = e;
      return false;
    }
    // The package holds disc001\ (the files) and disc002\ (a stub).
    fs::rename(unpacked / "disc001", staging, ec);
    fs::remove_all(unpacked, ec);
    if (ec || !fs::exists(staging / "default.xexp", ec)) {
      if (error) *error = "the package doesn't hold the Title Update's files";
      return false;
    }
    files = staging;
  }
  // The .xexp files next to Disc 1's executables, as the dev tree keeps them.
  for (const char* name : kUpdatePatches) {
    if (fs::exists(files / name, ec) && fs::is_directory(layout.paths.game, ec)) {
      fs::copy_file(files / name, layout.paths.game / name, fs::copy_options::overwrite_existing, ec);
    }
  }
  return Swap(staging, layout.paths.update, error);
}
std::vector<uint8_t> MakeContentHeader(const PackageInfo& info, const std::string& file_name,
                                       uint32_t title_id) {
  // Layout (SDK XCONTENT_AGGREGATE_DATA; also Fm4App::InstallBuiltinContent): device id 1 (HDD)
  // at 0, content type at 4, display name UTF-16BE at 8 (128 characters), file name at 0x108 (42
  // characters), XUID 0 at 0x138, title id at 0x140. Then the license mask, little-endian.
  std::vector<uint8_t> data(0x148, 0);
  data[3] = 1;
  const uint32_t type = info.content_type ? info.content_type : kContentTypeMarketplace;
  for (int i = 0; i < 4; ++i) data[4 + i] = uint8_t(type >> (24 - 8 * i));
  std::u16string name = info.display_name16;
  if (name.empty()) {
    for (char c : file_name) name += char16_t(uint8_t(c));
  }
  for (size_t i = 0; i < name.size() && i < 127; ++i) {
    data[8 + i * 2] = uint8_t(name[i] >> 8);
    data[8 + i * 2 + 1] = uint8_t(name[i]);
  }
  std::memcpy(data.data() + 0x108, file_name.data(), std::min<size_t>(file_name.size(), 42));
  for (int i = 0; i < 4; ++i) data[0x140 + i] = uint8_t(title_id >> (24 - 8 * i));
  if (info.license_mask) {
    for (int i = 0; i < 4; ++i) data.push_back(uint8_t(info.license_mask >> (8 * i)));
  }
  return data;
}

namespace {
bool FinishInstall(const fs::path& partial, const PackageInfo& info, const InstallItem& item, const Layout& layout,
                   std::string* error);
}  // namespace

bool InstallPackage(const InstallItem& item, const Layout& layout,
                    const std::function<void(uint64_t)>& progress, std::string* error) {
  StfsPackage pkg;
  std::string e;
  if (!pkg.Open(item.package, &e, item.offset)) {
    if (error) *error = e;
    return false;
  }
  if (pkg.info().title_id != kTitleFm4 || pkg.info().content_type != kContentTypeMarketplace) {
    if (error) *error = "not a Forza Motorsport 4 content package";
    return false;
  }
  // The whole file against the inventory's SHA-1, as a zipped package is checked (its block hashes are the
  // package's own, and a changed package carries its own): read on a thread of its own while the blocks are
  // copied, so the check costs no time of its own. A package inside a disc image: its bytes there.
  struct Hasher {
    std::atomic<bool> stop{false};
    std::string sha1;
    std::thread thread;
    ~Hasher() {
      stop = true;
      if (thread.joinable()) thread.join();
    }
  } whole;
  const bool check_whole = !item.sha1.empty() && (item.offset == 0 || item.size != 0);
  // The row's content by its own proof: then every hash table is checked up to the header as it is extracted,
  // and the whole file's SHA-1 need not be one setup knows.
  std::error_code size_ec;
  const uint64_t size = item.offset ? item.size : uint64_t(fs::file_size(item.package, size_ec));
  const bool same_content = SameContentAsRow(pkg, item, size, nullptr);
  if (same_content && !pkg.CheckHashTree(&e)) {
    if (error) *error = "this copy of " + item.display_name + " is damaged: " + e + ". Copy it again from the console.";
    return false;
  }
  if (check_whole) {
    whole.thread = std::thread([&] { whole.sha1 = HashRange(item.package, item.offset, item.offset ? item.size : 0, whole.stop); });
  }
  // Staged outside 00000002\: ContentManager::ListContent takes every folder there as a package,
  // so a half-extracted one (a crash, a pulled drive) must never sit in it. Same drive, so the
  // final move is a rename.
  const fs::path partial = LongPath(PacksFolder(layout)) / "fm4_setup_staging" / PathFromUtf8(item.install_name);
  std::error_code ec;
  fs::remove_all(partial, ec);
  const bool extracted = pkg.Extract(partial, progress, &e);
  if (!extracted) whole.stop = true;
  if (whole.thread.joinable()) whole.thread.join();
  if (!extracted) {
    fs::remove_all(partial, ec);
    if (error) *error = e;
    return false;
  }
  // Installed under the row's name whichever release it is (item.install_name, the inventory's file_name): one folder
  // per pack, where setup's own check (IsPackageInstalled), the converters (convert_sources.py installed_pack: the
  // folder whose name starts with the row's content id) and a later reinstall look for it.
  if (check_whole && !KnownPackageSha1(item, whole.sha1) && !same_content) {
    fs::remove_all(partial, ec);
    if (error) *error = PackageShaError(item, whole.sha1);
    return false;
  }
  // The content header as the row's own package makes it: a re-licensed copy's licence entries (outside what its
  // content id covers) give way to the row's licence mask; everything else the header takes is inside it.
  PackageInfo info = pkg.info();
  if (same_content && item.src && item.src->has_header) info.license_mask = item.src->license_mask;
  return FinishInstall(partial, info, item, layout, error);
}

bool InstallPackFolder(const InstallItem& item, const Layout& layout, const std::function<void(uint64_t)>& progress,
                       PackFolderCheck* check, std::string* error) {
  if (!item.src || item.src->files.empty() || !item.src->has_header) {
    if (error) *error = "setup can't check this pack's folder";
    return false;
  }
  const fs::path partial = LongPath(PacksFolder(layout)) / "fm4_setup_staging" / PathFromUtf8(item.install_name);
  std::error_code ec;
  fs::remove_all(partial, ec);
  if (!CopyPackFolder(*item.src, item.package, partial, progress, check, error)) {
    fs::remove_all(partial, ec);
    std::error_code ec2;
    fs::remove(partial.parent_path(), ec2);  // the staging folder, when empty
    return false;
  }
  return FinishInstall(partial, PackInfoOf(*item.src), item, layout, error);
}

namespace {

// The installed form from a whole extracted copy at `partial`: moved to <store>\00000002\<name>, the
// header written, then the fm4_installed marker.
bool FinishInstall(const fs::path& partial, const PackageInfo& info, const InstallItem& item, const Layout& layout,
                   std::string* error) {
  const fs::path store = ContentStore(layout);
  const fs::path name = PathFromUtf8(item.install_name);
  const fs::path folder = store / "00000002" / name;
  const fs::path header = store / "Headers" / "00000002" / PathFromUtf8(item.install_name + ".header");
  const fs::path marker = MarkerFolder(layout) / name;
  std::error_code ec;
  // An earlier copy (one the game left half done, a reinstall) is renamed aside into the staging folder (never
  // beside it in 00000002\, where every folder is a package to the game), the new one renamed in, and only then
  // is the old one removed; when the new one can't go in, the old one is put back with its marker.
  fs::path old = partial.parent_path() / name;
  old += ".old";
  if (fs::exists(old, ec) && !fs::exists(folder, ec)) fs::rename(old, folder, ec);  // a swap that stopped half way
  fs::remove_all(old, ec);
  ec.clear();
  const bool had = fs::exists(folder, ec);
  const bool had_marker = fs::exists(marker, ec);
  auto drop_partial = [&] {
    std::error_code e2;
    fs::remove_all(partial, e2);
    fs::remove(partial.parent_path(), e2);  // the staging folder, when empty
  };
  if (had) {
    fs::rename(folder, old, ec);
    if (ec) {
      if (error) {
        *error = "cannot replace " + DisplayPath(folder) + ": " + ec.message() + " (a file in it may be open in another program)";
      }
      drop_partial();
      return false;
    }
  }
  fs::remove(marker, ec);
  fs::create_directories(folder.parent_path(), ec);
  ec.clear();
  fs::rename(partial, folder, ec);
  if (ec) {
    if (error) *error = "cannot rename " + DisplayPath(partial) + ": " + ec.message();
    std::error_code back;
    if (had) {
      fs::rename(old, folder, back);
      if (!back && had_marker) std::ofstream(marker, std::ios::binary | std::ios::trunc) << "installed\n";
    }
    drop_partial();
    return false;
  }
  if (had) fs::remove_all(old, ec);  // what a held file keeps of it goes at the next install of this pack
  std::error_code ec2;
  fs::remove(partial.parent_path(), ec2);  // the staging folder, when empty (its own error: not one)
  fs::create_directories(header.parent_path(), ec);
  const std::vector<uint8_t> data = MakeContentHeader(info, item.install_name, kTitleFm4);
  {
    std::ofstream out(header, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    if (!out) {
      if (error) *error = "cannot write " + DisplayPath(header);
      return false;
    }
  }
  // The game's marker (Fm4App::InstallPackageOnce): its presence means "installed, skip".
  fs::create_directories(marker.parent_path(), ec);
  std::ofstream(marker, std::ios::binary | std::ios::trunc) << "installed\n";
  if (!fs::exists(marker, ec)) {
    if (error) *error = "cannot write " + DisplayPath(marker);
    return false;
  }
  return true;
}

}  // namespace

namespace {

// FM4 packages in zips go through <user>\fm4_setup_staging\<name>.package: unzipped, or read out of
// a zipped disc image (all of that image's packages in this queue in one forward pass), each
// checked against the inventory's SHA-1; then they install like a package file (every block checked
// again). progress(bytes read).
bool StageZipped(const std::vector<InstallItem>& items, size_t first, const Layout& layout,
                 std::map<size_t, fs::path>& staged, const std::function<void(uint64_t)>& progress,
                 std::string* error) {
  const InstallItem& lead = items[first];
  const fs::path dir = LongPath(PacksFolder(layout)) / "fm4_setup_staging";
  std::error_code ec;
  fs::create_directories(dir, ec);
  std::vector<ZipEntry> entries;
  std::string e;
  const ZipEntry* entry = ReadZipDirectory(lead.package, entries, &e) ? FindEntry(entries, lead.member) : nullptr;
  if (!entry) {
    if (error) *error = e.empty() ? lead.member + " is no longer in the zip" : e;
    return false;
  }
  auto matches = [&](const InstallItem& it, const std::string& sha, const fs::path& file) {
    if (it.sha1.empty() || KnownPackageSha1(it, sha)) return true;  // the pack's or another release's
    {
      // the row's content by its own proof: InstallPackage checks its hash tree as it extracts it
      StfsPackage p;
      std::error_code e2;
      if (p.Open(file, nullptr) && SameContentAsRow(p, it, fs::file_size(file, e2), nullptr)) return true;
    }
    fs::remove(file, ec);
    if (error) *error = PackageShaError(it, sha);
    return false;
  };
  if (!lead.in_image) {
    const fs::path out = dir / PathFromUtf8(lead.install_name + ".package");
    std::string sha;
    if (!UnzipEntryTo(lead.package, *entry, out, &sha, progress, error) || !matches(lead, sha, out)) return false;
    staged[first] = out;
    return true;
  }
  auto reader = std::make_unique<ZipEntryReader>();
  if (!reader->Open(lead.package, *entry, &e)) {
    if (error) *error = e;
    return false;
  }
  reader->OnProgress(progress);
  XisoImage image;
  if (!image.Open(std::move(reader), lead.package, &e)) {
    if (error) *error = lead.member + ": " + e;
    return false;
  }
  struct Want {
    uint64_t offset;
    uint32_t size;
    size_t index;
  };
  std::vector<Want> wants;
  for (size_t i = first; i < items.size(); ++i) {
    const InstallItem& it = items[i];
    if (it.kind != InstallItem::Kind::kPackage || !it.in_image || it.package != lead.package || it.member != lead.member) {
      continue;
    }
    // Its file in the image: where the scan found it, or by its name under content\.
    const XisoEntry* x = nullptr;
    for (const XisoEntry& xe : image.entries()) {
      if (xe.dir) continue;
      const std::string p = LowerName(xe.path);
      const bool hit = it.offset ? image.OffsetOf(xe) == it.offset
                                 : p.compare(0, 8, "content/") == 0 &&
                                       p.substr(p.rfind('/') + 1) == LowerName(it.install_name);
      if (hit) {
        x = &xe;
        break;
      }
    }
    if (!x) {
      if (error) *error = it.display_name + " is not on the disc image " + lead.member;
      return false;
    }
    wants.push_back({image.OffsetOf(*x), x->size, i});
  }
  std::sort(wants.begin(), wants.end(), [](const Want& a, const Want& b) { return a.offset < b.offset; });
  std::vector<uint8_t> buf(4 << 20);
  for (const Want& w : wants) {
    const InstallItem& it = items[w.index];
    const fs::path out = dir / PathFromUtf8(it.install_name + ".package");
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    Sha1 sha;
    bool ok = bool(f);
    for (uint64_t at = 0; ok && at < w.size;) {
      const size_t n = size_t(std::min<uint64_t>(buf.size(), w.size - at));
      ok = image.ReadAt(w.offset + at, buf.data(), n);
      if (ok) {
        sha.Update(buf.data(), n);
        f.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(n));
        ok = bool(f);
      }
      at += n;
    }
    f.close();
    if (!ok) {
      fs::remove(out, ec);
      if (error) *error = it.display_name + ": read or write error while unzipping (disk full, or a damaged zip)";
      return false;
    }
    if (!matches(it, ToHex(sha.Final()), out)) return false;
    staged[w.index] = out;
  }
  return true;
}

}  // namespace

InstallOutcome InstallPackages(const std::vector<InstallItem>& items, const Layout& layout,
                               const std::atomic<bool>& cancel,
                               const std::function<void(const InstallProgress&)>& progress) {
  std::map<size_t, fs::path> staged;  // packages unzipped, waiting to install
  struct Cleanup {
    std::map<size_t, fs::path>& files;
    fs::path dir;
    ~Cleanup() {
      std::error_code ec;
      for (const auto& [i, p] : files) fs::remove(p, ec);
      fs::remove(dir, ec);  // when empty
    }
  } cleanup{staged, LongPath(PacksFolder(layout)) / "fm4_setup_staging"};
  InstallOutcome outcome;
  InstallProgress p;
  p.count = items.size();
  for (const InstallItem& item : items) p.overall_total += item.bytes;
  uint64_t before = 0;
  for (size_t i = 0; i < items.size(); ++i) {
    if (cancel) {
      outcome.status = InstallStatus::kCancelled;
      return outcome;
    }
    const InstallItem& item = items[i];
    p.index = i;
    p.current = item.display_name;
    p.current_total = item.bytes;
    p.current_done = 0;
    p.overall_done = before;
    if (progress) progress(p);
    std::string error;
    auto step = [&](uint64_t done, const char* phase) {
      p.current_done = std::min(done, item.bytes);
      p.overall_done = before + p.current_done;
      p.phase = phase;
      if (progress) progress(p);
    };
    bool ok = false;
    switch (item.kind) {
      case InstallItem::Kind::kPackage:
        if (!item.member.empty()) {
          // In a zip: unzipped first (with the rest of its disc image's packages), then installed.
          const uint64_t pre = item.bytes > item.size ? item.bytes - item.size : 0;
          ok = staged.count(i) ||
               StageZipped(items, i, layout, staged, [&](uint64_t done) { step(done, "unzipping and checking"); }, &error);
          if (ok) {
            InstallItem from_file = item;
            from_file.package = staged[i];
            from_file.member.clear();
            from_file.offset = 0;
            from_file.in_image = false;
            from_file.sha1.clear();  // checked as it was unzipped (StageZipped)
            ok = InstallPackage(from_file, layout, [&](uint64_t done) { step(pre + done, "copying and checking"); }, &error);
            std::error_code ec;
            fs::remove(staged[i], ec);
            staged.erase(i);
          }
        } else if (std::error_code dec; fs::is_directory(item.package, dec)) {
          // an unpacked folder (a Xenia dump): every file checked as it is copied
          PackFolderCheck check;
          ok = InstallPackFolder(item, layout, [&](uint64_t done) { step(done, "copying and checking"); }, &check, &error);
          if (!ok && !check.ok()) {
            outcome.reason = "isn't complete in its folder: " + check.Summary() +
                             ". Copy the folder again from where you got it, or use the pack's package file.";
            error = check.Details();
          }
        } else {
          ok = InstallPackage(item, layout, [&](uint64_t done) { step(done, "copying and checking"); }, &error);
        }
        break;
      case InstallItem::Kind::kDisc1:
      case InstallItem::Kind::kTitleUpdate: {
        // A folder of changed files is refused: say which.
        PackFolderCheck check;
        const bool disc = item.kind == InstallItem::Kind::kDisc1;
        ok = disc ? InstallDisc1(item, layout, step, &error, &check) : InstallTitleUpdate(item, layout, step, &error, &check);
        if (!ok && !check.ok()) {
          // named by its full path: the player may have more than one copy
          std::error_code dec;
          const bool folder = fs::is_directory(item.package, dec);
          outcome.reason = "can't be installed from " + DisplayPath(item.package) +
                           (item.member.empty() ? std::string() : " \xE2\x80\xBA " + item.member) + ": " +
                           check.Describe(disc ? "the original disc" : "the original update") + ". Use " +
                           (folder ? (disc ? "the disc image, or an unchanged copy of the disc."
                                           : "the update file, or an unchanged copy of it.")
                                   : "another copy of the disc.");
          error = check.Details();
        }
        break;
      }
    }
    if (!ok) {
      outcome.status = InstallStatus::kFailed;
      outcome.failed = item.display_name;
      outcome.failed_path = item.package;
      outcome.failed_member = item.member;
      outcome.failed_index = i;
      outcome.failed_source_id = item.source_id;
      outcome.error = error;
      return outcome;
    }
    before += item.bytes;
    ++outcome.installed;
  }
  p.index = items.size();
  p.overall_done = before;
  if (progress) progress(p);
  return outcome;
}

InstallOutcome InstallPackagesWithAlternatives(
    std::vector<InstallItem> items, const Layout& layout, const std::atomic<bool>& cancel,
    const std::function<void(const InstallProgress&)>& progress,
    const std::function<bool(const InstallItem& bad, InstallItem& replacement)>& alternative) {
  size_t installed = 0;
  InstallOutcome outcome = InstallPackages(items, layout, cancel, progress);
  // refused for what it holds (its SHA-1, or its game files against the original's list)
  for (int tries = 0; tries < 16 && outcome.status == InstallStatus::kFailed && !cancel &&
                      (outcome.error.find("SHA-1 doesn't match") != std::string::npos || !outcome.reason.empty());
       ++tries) {
    const InstallItem bad = items[outcome.failed_index];
    std::vector<InstallItem> retry{bad};
    if (!alternative || !alternative(bad, retry[0])) break;
    std::string e;
    if (!PrepareInstall(retry, &e)) break;
    installed += outcome.installed;
    items.erase(items.begin(), items.begin() + std::ptrdiff_t(outcome.failed_index));
    items[0] = retry[0];
    outcome = InstallPackages(items, layout, cancel, progress);
  }
  outcome.installed += installed;
  return outcome;
}

bool RejectAndNext(ScanResult& scan, const InstallItem& bad, InstallItem& next) {
  const std::string where = DisplayPath(bad.package) + (bad.member.empty() ? std::string() : " \xE2\x80\xBA " + bad.member);
  scan.Reject(bad.package, bad.member, bad.source_id,
              where + " isn't the version FM4ever needs (another edition or dump, or a damaged copy)");
  const FoundFile* f = scan.ForSource(bad.source_id);
  if (!f) return false;
  next = bad;
  next.package = f->path;
  next.member = f->member;
  next.offset = f->offset;
  next.in_image = f->in_image || f->offset != 0;
  next.bytes = 0;
  return true;
}

SpaceCheck CheckSpace(const fs::path& target, uint64_t needed) {
  SpaceCheck c;
  c.needed = needed;
  fs::path probe = target;
  std::error_code ec;
  while (!probe.empty() && !fs::exists(probe, ec)) {
    const fs::path parent = probe.parent_path();
    if (parent == probe) break;
    probe = parent;
  }
  c.probe = probe;
  const fs::space_info info = fs::space(probe, ec);
  if (ec) return c;  // unknown: let the install find out
  c.free = info.available;
  c.ok = c.free >= needed + kSpaceReserve;
  return c;
}

bool SameDrive(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
  return a.root_name() == b.root_name();
#else
  auto device = [](fs::path p) -> long long {
    std::error_code ec;
    while (!p.empty() && !fs::exists(p, ec)) {
      const fs::path parent = p.parent_path();
      if (parent == p) break;
      p = parent;
    }
    struct stat st {};
    return stat(p.c_str(), &st) == 0 ? (long long)st.st_dev : -1;
  };
  const long long da = device(a), db = device(b);
  return da == db;
#endif
}
bool CanWriteTo(const fs::path& folder, std::string* error) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  if (ec) {
    if (error) *error = ec.message();
    return false;
  }
  const fs::path probe = folder / ".fm4ever-write-test";
  {
    std::ofstream out(probe, std::ios::binary | std::ios::trunc);
    if (!out || !(out << "x")) {
      if (error) *error = "creating a file there: access denied";
      return false;
    }
  }
  fs::remove(probe, ec);
  return true;
}

}  // namespace fm4setup
