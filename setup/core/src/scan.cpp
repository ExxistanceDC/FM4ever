// FM4ever Setup: sorting found files.
#include "fm4setup/scan.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>

#include "fm4setup/install_layout.h"
#include "fm4setup/pack_folder.h"
#include "fm4setup/save360.h"
#include "fm4setup/zip.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

bool IsForzaTitle(uint32_t title) {
  return title == kTitleFm4 || title == kTitleFm3 || title == kTitleFh1 || title == kTitleFh2 || title == kTitleFh2ff ||
         title == kTitleFm1;
}

// An original-Xbox disc the inventory knows, by the title id in an .xbe's certificate (it has no default.xex).
const InventorySource* XbeSource(const Inventory& inv, uint32_t title) {
  for (const InventorySource& s : inv.sources) {
    if (s.kind == "disc" && s.title_id == title && s.same_as.empty() && !s.files.empty()) return &s;
  }
  return nullptr;
}

// A game the inventory takes as its file tree ("form": "folder": Forza Horizon 2 Presents Fast & Furious,
// a download with no disc image), by its default.xex's title and media ids. Its files are checked one by
// one when the cars are converted (convert_manifest.json).
const InventorySource* FolderSource(const Inventory& inv, const XexInfo& xex) {
  for (const InventorySource& s : inv.sources) {
    if (s.form == "folder" && s.title_id == xex.title_id && (!s.media_id || s.media_id == xex.media_id)) return &s;
  }
  return nullptr;
}

// A PC game's install folder the inventory knows by its marker files ("form": "marker", Forza Motorsport (2023)): `dir`
// itself, or the folder above it when `dir` lies on the first marker's way (its media\ or media\pcfamily\ added). A few
// stat calls; the folder's own files are never listed. root: the install folder.
const InventorySource* MarkerSource(const Inventory& inv, const fs::path& dir, fs::path* root) {
  for (const InventorySource& s : inv.sources) {
    if (s.form != "marker" || s.markers.empty()) continue;
    std::vector<std::string> parts;  // the first marker's folders, from the install folder down
    for (size_t at = 0, next; (next = s.markers[0].find('/', at)) != std::string::npos; at = next + 1) {
      parts.push_back(Lower(s.markers[0].substr(at, next - at)));
    }
    // dir, then each folder above it while dir is that folder / the marker's first `up` folders
    fs::path r = dir;
    std::vector<std::string> tail;  // dir's last `up` folder names, outermost first
    for (size_t up = 0; up <= parts.size(); ++up) {
      if (up > 0) {
        if (r == r.parent_path()) break;
        tail.insert(tail.begin(), Lower(PathToUtf8(r.filename())));
        r = r.parent_path();
        if (!std::equal(tail.begin(), tail.end(), parts.begin())) continue;
      }
      std::error_code ec;
      bool all = true;
      // (the marker's '/' as the platform's separator: a \\?\ long path takes no other)
      for (const std::string& m : s.markers) all = all && fs::is_regular_file((r / PathFromUtf8(m)).make_preferred(), ec);
      if (all) {
        *root = r;
        return &s;
      }
    }
  }
  return nullptr;
}

// What a package is: one of the inventory, a save, a title update, another Forza package, or
// another game's. `name` is its file name (inside a zip: the entry's).
void ClassifyPackage(FoundFile& f, const Inventory& inv, const fs::path& name) {
  if (const InventorySource* s = MatchPackage(inv, f.info, name, f.size)) {
    f.source_id = s->id;
    f.kind = s->kind == "title_update" ? FoundKind::kTitleUpdate : FoundKind::kKnownPackage;
  } else if (f.info.content_type == kContentTypeSavedGame && f.info.title_id == kTitleFm4) {
    f.kind = FoundKind::kSave;
  } else if (f.info.content_type == kContentTypeTitleUpdate && IsForzaTitle(f.info.title_id)) {
    f.kind = FoundKind::kTitleUpdate;
    // An update of a row's game that isn't the row's file: an older one for its disc (the row's media id at
    // another size: FM3's 1,675,264 bytes against the 3,137,536; Horizon's 4 MB Xbox LIVE package), or one for
    // another edition (another media id: FM4's Japanese tu0000000b 633772A0). Named so the row and the found window
    // can say why it isn't used; nothing else changes.
    // Another print's update setup takes for the row (the European disc's final update, tu00000009 61D62D9F, the
    // same game as 0.0.4.8): that row's file, as that edition, by its header at the edition's size (its SHA-1 is checked
    // when it installs); the same print's other sizes are its older updates.
    for (const InventorySource& s : inv.sources) {
      if (s.kind != "title_update" || s.title_id != f.info.title_id || !s.media_id || !s.same_as.empty()) continue;
      if (const InventorySource* ed = inv.UpdateEdition(s.id, f.info.media_id)) {
        if (ed->size == f.size) {
          f.source_id = s.id;
          f.edition = ed->id;
          f.update_row.clear();
        } else {
          f.update_row = s.id;
          f.update_older = true;
        }
        break;
      }
      if (f.info.media_id == s.media_id) {
        f.update_row = s.id;
        f.update_older = true;
        break;
      }
      if (f.update_row.empty()) f.update_row = s.id;
    }
  } else if (f.info.title_id == kTitleFm4 &&
             (f.info.content_type == kContentTypeGamesOnDemand || f.info.content_type == kContentTypeInstalledGame)) {
    // FM4 that isn't the disc: a Games on Demand package, or a console's hard drive install of the disc. Named
    // as such (the row and the found window say what FM4ever needs instead); never looked inside.
    f.kind = FoundKind::kForzaPackage;
    f.digital = f.info.content_type == kContentTypeGamesOnDemand ? FoundFile::Digital::kGamesOnDemand
                                                                  : FoundFile::Digital::kDiscInstall;
  } else if (IsForzaTitle(f.info.title_id)) {
    f.kind = FoundKind::kForzaPackage;
  } else {
    f.kind = FoundKind::kOtherGame;
  }
}

// A disc image (opened, or not an image): which disc it is (its default.xex, or an original-Xbox disc's .xbe at its
// root), and the packages it holds (content\...). Reads in ascending order, so a zipped image is one forward pass.
void ScanDiscImage(XisoImage& image, bool opened, const fs::path& path, const std::string& member, uint64_t size,
                   const Inventory& inv, ScanResult& out) {
  FoundFile disc;
  disc.path = path;
  disc.member = member;
  disc.kind = FoundKind::kDiscImage;
  disc.size = size;
  if (!opened) {
    disc.note = "not an Xbox 360 disc image";
    out.files.push_back(std::move(disc));
    return;
  }
  // default.xex and the content packages' headers, by offset.
  struct Read {
    uint64_t offset;
    const XisoEntry* e;
    bool xex;
    bool xbe = false;
  };
  std::vector<Read> reads;
  if (const XisoEntry* xex = image.Find("default.xex")) {
    reads.push_back({image.OffsetOf(*xex), xex, true});
  } else {
    for (const XisoEntry& e : image.entries()) {
      if (!e.dir && e.path.find('/') == std::string::npos && e.path.size() > 4 &&
          Lower(e.path).compare(e.path.size() - 4, 4, ".xbe") == 0) {
        reads.push_back({image.OffsetOf(e), &e, false, true});
      }
    }
  }
  for (const XisoEntry& e : image.entries()) {
    if (e.dir || e.size < 0x1000 || Lower(e.path).compare(0, 8, "content/") != 0) continue;
    reads.push_back({image.OffsetOf(e), &e, false});
  }
  std::sort(reads.begin(), reads.end(), [](const Read& a, const Read& b) { return a.offset < b.offset; });
  int packages = 0;
  std::vector<FoundFile> found;
  for (const Read& r : reads) {
    if (r.xbe) {
      // The files a build reads must be there at their sizes (a partial or cut-down copy is refused here, a changed
      // one by its SHA-1 when they are staged); another print of the disc gets the same answer.
      std::vector<uint8_t> head(std::min<uint32_t>(r.e->size, uint32_t(kXbeHeadBytes)));
      uint32_t title = 0;
      if (!disc.source_id.empty() || !image.ReadAt(r.offset, head.data(), head.size()) ||
          !ParseXbeTitle(head.data(), head.size(), &title)) {
        continue;
      }
      if (const InventorySource* s = XbeSource(inv, title)) {
        disc.source_id = s->id;
        PackFolderCheck c;
        for (const PackFile& f : s->files) {
          const XisoEntry* e = image.Find(f.path);
          if (!e) c.missing.push_back(f.path);
          else if (e->size != f.size) c.different.push_back(f.path);
        }
        if (!c.ok()) {
          disc.problem = c.Describe("the original disc");
          disc.problem_details = c.Details();
        }
      }
      continue;
    }
    if (r.xex) {
      std::vector<uint8_t> head(std::min<uint32_t>(r.e->size, 0x10000));
      XexInfo info;
      if (!image.ReadAt(r.offset, head.data(), head.size()) || !ParseXexInfo(head.data(), head.size(), info)) continue;
      for (const InventorySource& s : inv.sources) {
        if (s.kind != "disc" || s.title_id != info.title_id || s.id.find("disc2") != std::string::npos ||
            !s.same_as.empty()) {
          continue;
        }
        // A Disc 2 (the installer disc, its own default.xex: FM4 media 0F5C87F9, disc 2 of 2; FM3's the
        // same) is its packages, never Disc 1.
        if (info.disc_number >= 2) break;
        // Another edition of the disc the inventory knows by its media id (same_as: FM3's Ultimate Collection
        // Disc 1): found as the original, that edition (the converter stages its files as the original's).
        if (const InventorySource* ed = inv.SameAsByMedia(s.id, info.media_id)) disc.edition = ed->id;
        // FM4: the Disc 1 of a print setup knows, by its media id (the NTSC-U original or an edition);
        // any other print is named.
        if (s.id == "fm4.disc1") {
          const InventorySource* ed = inv.Disc1Edition(info.media_id);
          if (!ed) {
            // (its media id, regions and version, so a report says which print it was)
            disc.note = UnknownPrintText(info);
            disc.unknown_print = true;
            disc.print = info;
            break;
          }
          if (ed != &s) disc.edition = ed->id;
        }
        disc.source_id = s.id;
        break;
      }
      continue;
    }
    uint8_t header[0x1000];
    FoundFile f;
    if (!image.ReadAt(r.offset, header, sizeof(header)) || !ParsePackageInfo(header, sizeof(header), f.info)) continue;
    f.path = path;
    f.member = member;
    f.in_image = true;
    f.offset = r.offset;
    f.size = r.e->size;
    ClassifyPackage(f, inv, PathFromUtf8(r.e->path.substr(r.e->path.rfind('/') + 1)));
    found.push_back(std::move(f));
    ++packages;
  }
  // An installer disc is its packages: name it after them (FM4 Disc 2: "fm4.disc2").
  if (packages) disc.note.clear();
  if (disc.source_id.empty() && packages) {
    for (const FoundFile& f : found) {
      if (f.source_id.empty()) continue;
      if (const InventorySource* s = inv.Find(f.source_id); s && !s->provided_by.empty()) disc.source_id = s->provided_by;
      break;
    }
  }
  for (FoundFile& f : found) out.files.push_back(std::move(f));
  out.files.push_back(std::move(disc));
}

// A disc image inside a zip. Known by the CRC-32 the zip stores for it (no reading); otherwise read
// in one forward pass like a plain image.
void ScanZippedImage(const fs::path& zip, const ZipEntry& e, const Inventory& inv, ScanResult& out) {
  for (const InventorySource& s : inv.sources) {
    if (s.kind != "disc" || !s.crc32 || s.crc32 != e.crc32 || s.size != e.size) continue;
    FoundFile disc;
    disc.path = zip;
    disc.member = e.name;
    disc.kind = FoundKind::kDiscImage;
    disc.size = e.size;
    // another edition of a disc (same_as: FM3's Ultimate Collection Disc 1) is found as the original, that
    // edition, as a scan of the image itself finds it
    disc.source_id = s.same_as.empty() ? s.id : s.same_as;
    if (!s.same_as.empty()) disc.edition = s.id;
    out.files.push_back(disc);
    // The packages it holds: read from it (and checked) when installed.
    for (const InventorySource& p : inv.sources) {
      if (p.provided_by != s.id) continue;
      FoundFile f;
      f.path = zip;
      f.member = e.name;
      f.in_image = true;
      f.kind = FoundKind::kKnownPackage;
      // Another edition's copy of a pack (same_as: FM3's Ultimate Collection Disc 2) is named after the original,
      // as a scan of the image itself names it (the copy carries the original's file name), with the copy's size:
      // ComputeState then finds the original's row and the copy (a zipped Ultimate Collection
      // image left the original rows "not provided").
      f.source_id = p.same_as.empty() ? p.id : p.same_as;
      f.size = p.size;
      f.info.title_id = p.title_id;
      f.info.content_type = p.content_type;
      f.info.display_name = p.display_name;
      out.files.push_back(std::move(f));
    }
    return;
  }
  // Another print of FM4's Disc 1 known by its CRC-32: found as Disc 1, that edition.
  for (const InventorySource& ed : inv.editions) {
    if (!ed.crc32 || ed.crc32 != e.crc32 || ed.size != e.size || ed.edition_of.empty()) continue;
    FoundFile disc;
    disc.path = zip;
    disc.member = e.name;
    disc.kind = FoundKind::kDiscImage;
    disc.size = e.size;
    disc.source_id = ed.edition_of;
    disc.edition = ed.id;
    out.files.push_back(disc);
    return;
  }
  std::string why;
  XisoImage image;
  bool opened = false;
  if (ZipEntryReadable(e, &why)) {
    auto reader = std::make_unique<ZipEntryReader>();
    if (reader->Open(zip, e, &why)) opened = image.Open(std::move(reader), zip, &why);
  }
  ScanDiscImage(image, opened, zip, e.name, e.size, inv, out);
  if (!opened && !why.empty()) out.files.back().note = why;
}

// A .zip: disc images, packages (title updates, saves, downloads) inside it. Entries with other
// extensions (a game's own archives, documents) are not looked at.
void ScanZip(const fs::path& zip, const Inventory& inv, ScanResult& out) {
  std::vector<ZipEntry> entries;
  std::string error;
  size_t before = out.files.size();
  if (ReadZipDirectory(zip, entries, &error)) {
    for (const ZipEntry& e : entries) {
      if (e.dir()) continue;
      const std::string name = Lower(e.name);
      const std::string base = name.substr(name.rfind('/') + 1);
      const std::string ext = base.rfind('.') == std::string::npos ? std::string() : base.substr(base.rfind('.'));
      if (ext == ".iso" || ext == ".xiso") {
        ScanZippedImage(zip, e, inv, out);
        continue;
      }
      // Packages carry no extension on the 360 (content ids, tu00000008_00000000, ForzaProfile). A title update
      // under Xbox LIVE's name has digits for one (FM3's TU_16L622D_000000G000000.0000000000104), and a renamed
      // update file anything: any entry named tu... is looked at too (its header says what it is).
      const bool digits = ext.size() > 1 && std::all_of(ext.begin() + 1, ext.end(), [](char c) { return c >= '0' && c <= '9'; });
      if (!ext.empty() && ext != ".con" && ext != ".stfs" && !digits && base.rfind("tu", 0) != 0) continue;
      if (e.size < 0x1000 || !ZipEntryReadable(e, nullptr)) continue;
      ZipEntryReader r;
      uint8_t header[0x1000];
      FoundFile f;
      if (!r.Open(zip, e, nullptr) || !r.ReadAt(0, header, sizeof(header)) ||
          !ParsePackageInfo(header, sizeof(header), f.info)) {
        continue;
      }
      f.path = zip;
      f.member = e.name;
      f.size = e.size;
      ClassifyPackage(f, inv, PathFromUtf8(e.name.substr(e.name.rfind('/') + 1)));
      out.files.push_back(std::move(f));
    }
  }
  if (out.files.size() == before) {
    ++out.not_packages;
    if (out.not_package_names.size() < 8) out.not_package_names.push_back(PathToUtf8(zip.filename()));
  }
}

}  // namespace

void ScanResult::Merge(const ScanResult& b) {
  for (const FoundFile& f : b.files) {
    const bool have = std::any_of(files.begin(), files.end(), [&](const FoundFile& g) {
      return g.path == f.path && g.member == f.member && g.offset == f.offset && g.kind == f.kind &&
             g.source_id == f.source_id;
    });
    if (!have) files.push_back(f);
  }
  files_seen += b.files_seen;
  bytes_seen += b.bytes_seen;
  not_packages += b.not_packages;
  for (const std::string& n : b.not_package_names) {
    if (not_package_names.size() < 8) not_package_names.push_back(n);
  }
}

const FoundFile* ScanResult::ForSource(const std::string& id) const {
  // The last one found: what the player added most recently wins over what setup remembered from
  // before (an older, different Disc 1 image in Downloads, scanned first,
  // was installed instead of the one just picked, and refused by its SHA-1).
  for (auto it = files.rbegin(); it != files.rend(); ++it) {
    if (it->source_id == id && it->problem.empty()) return &*it;
  }
  return nullptr;
}

void ScanResult::Reject(const fs::path& path, const std::string& member, const std::string& source_id,
                        const std::string& problem) {
  for (FoundFile& f : files) {
    if (f.path == path && f.member == member && f.source_id == source_id) f.problem = problem;
  }
}

const InventorySource* MatchPackage(const Inventory& inv, const PackageInfo& info,
                                    const fs::path& file, uint64_t size) {
  const std::string name = Lower(PathToUtf8(file.filename()));
  const std::string display = Lower(info.display_name);
  const InventorySource* by_name = nullptr;
  const InventorySource* by_header = nullptr;
  const InventorySource* by_display = nullptr;
  for (const InventorySource& s : inv.sources) {
    if (s.title_id != info.title_id) continue;
    if (s.content_type && s.content_type != info.content_type) continue;
    if (s.kind == "disc") continue;
    // A title update by its header, whatever the file is called (GitHub issue 26: Xbox LIVE's TU_... names, a
    // renamed copy): content type 0x000B0000 and the media id of the disc it patches (0x354; FM3's update measured:
    // 0CC8C158, its disc's), at the row's size, which keeps the game's other updates (other sizes) off the row. The
    // SHA-1 check when it is read (the install's for FM4's, the conversion's for another game's) stays the guard.
    if (!by_header && s.kind == "title_update" && s.media_id && info.content_type == kContentTypeTitleUpdate &&
        info.media_id == s.media_id && s.size == size) {
      by_header = &s;
    }
    // A downloaded package's 360 file name is the header's content id (0x32C, 40 hex digits)
    // followed by "4D" (content\inventory.json; every package in data\dlc matches).
    if (s.content_id.size() >= 40 && Lower(s.content_id.substr(0, 40)) == Lower(info.content_id)) {
      return &s;
    }
    // Another release of the same pack, by its own content id.
    if (info.content_id.size() == 40 && s.IsOtherReleaseId(info.content_id)) return &s;
    if (!by_name && !s.file_name.empty() && Lower(s.file_name) == name) by_name = &s;
    if (!by_display && !display.empty() && Lower(s.display_name) == display && s.size == size) {
      by_display = &s;
    }
  }
  return by_name ? by_name : by_header ? by_header : by_display;
}

std::string FoundUpdateGame(const Inventory& inv, const FoundFile& f) {
  if (f.kind != FoundKind::kTitleUpdate) return {};
  if (const InventorySource* s = f.source_id.empty() ? nullptr : inv.Find(f.source_id)) return s->game;
  return f.info.title_id == kTitleFm4 ? "fm4" : std::string();
}

std::string UnknownPrintText(const XexInfo& x) {
  char id[16];
  std::snprintf(id, sizeof(id), "%08X", x.media_id);
  std::string s = "a Forza Motorsport 4 disc FM4ever doesn't know (media ID " + std::string(id);
  if (x.has_regions) s += ", " + XexRegionText(x.regions);
  if (x.version) s += ", version " + XexVersionText(x.version);
  return s + ")";
}

std::string SupportedPrintsText(const Inventory& inv) {
  std::vector<std::string> names;
  if (const InventorySource* d1 = inv.Find("fm4.disc1"); d1 && !d1->short_name.empty()) names.push_back(d1->short_name);
  for (const InventorySource& e : inv.editions) {
    if (e.edition_of == "fm4.disc1" && !e.short_name.empty()) names.push_back(e.short_name);
  }
  std::string s;
  for (size_t i = 0; i < names.size(); ++i) s += (i ? ", " : "") + names[i];
  return names.empty() ? std::string() : "FM4ever takes these Disc 1s: " + s + ".";
}

std::string UpdateFileText(const InventorySource& update) {
  char size[32];
  std::snprintf(size, sizeof(size), "%.1f MB", double(update.size) / 1e6);
  return update.file_name + " (about " + size + ")";
}

std::string FinalUpdatesText(const Inventory& inv) {
  std::string s;
  for (const InventorySource& e : inv.editions) {
    if (e.edition_of == "fm4.tu8" && e.kind == "title_update") s += ", or the " + e.short_name + " disc's final update";
  }
  return s;
}

std::string OlderEditionUpdateText(const InventorySource& final_update) {
  std::string who = final_update.short_name;  // "European / Australian": "European"
  if (const size_t slash = who.find(" / "); slash != std::string::npos) who.resize(slash);
  std::string n;
  const size_t dot = final_update.version.rfind('.');
  const size_t dot2 = dot == std::string::npos || dot == 0 ? std::string::npos : final_update.version.rfind('.', dot - 1);
  if (dot2 != std::string::npos) n = " (v" + final_update.version.substr(dot2 + 1, dot - dot2 - 1) + ")";
  return "an older " + who + " update: FM4ever needs its final update" + n + " or the US Title Update 0.0.4.8";
}

std::string DigitalCopyText(FoundFile::Digital d) {
  switch (d) {
    case FoundFile::Digital::kGamesOnDemand:
      return "This is a Games on Demand (digital) copy of Forza Motorsport 4. FM4ever needs the disc: its image, or an "
             "unchanged copy of its files.";
    case FoundFile::Digital::kDiscInstall:
      return "This is a console's hard drive install of Forza Motorsport 4. FM4ever needs the disc itself: its image, or "
             "an unchanged copy of its files.";
    case FoundFile::Digital::kNone: break;
  }
  return {};
}

std::string FoundProblemLogLine(const Inventory& inv, const FoundFile& f) {
  std::string where = DisplayPath(f.path);
  if (!f.member.empty()) where += " (" + f.member + ")";
  char buf[160];
  if (f.unknown_print) {
    std::snprintf(buf, sizeof(buf), "title %08X, media %08X, version %s, base %s, disc %u of %u, regions %08X",
                  f.print.title_id, f.print.media_id, XexVersionText(f.print.version).c_str(),
                  XexVersionText(f.print.base_version).c_str(), unsigned(f.print.disc_number), unsigned(f.print.disc_count),
                  f.print.regions);
    return "FM4 Disc 1 not used: " + where + ": " + f.note + " [" + buf + "]. " + SupportedPrintsText(inv);
  }
  if (f.digital != FoundFile::Digital::kNone) {
    std::snprintf(buf, sizeof(buf), "content type %08X, media %08X, %llu bytes", f.info.content_type, f.info.media_id,
                  static_cast<unsigned long long>(f.size));
    return std::string("FM4 ") + (f.digital == FoundFile::Digital::kGamesOnDemand ? "Games on Demand package" : "hard drive install") +
           " not used: " + where + " [" + buf + "]";
  }
  if (f.kind == FoundKind::kTitleUpdate && f.info.title_id == kTitleFm4 && f.source_id.empty()) {
    std::snprintf(buf, sizeof(buf), "media %08X, %llu bytes", f.info.media_id, static_cast<unsigned long long>(f.size));
    const InventorySource* ed = inv.Disc1Edition(f.info.media_id);
    const InventorySource* final_ed = inv.UpdateEdition("fm4.tu8", f.info.media_id);
    const std::string what = f.update_older && final_ed ? "an older update for the " + final_ed->short_name + " disc"
                             : f.update_older           ? "an older update for the US disc"
                             : ed                       ? "the " + ed->short_name + " disc's own update"
                                                        : std::string("an update setup doesn't know");
    return "FM4 Title Update not used: " + where + ": " + what + ", not Title Update 0.0.4.8 [" + buf + "]";
  }
  if ((f.source_id == "fm4.disc1" || f.source_id == "fm4.tu8") && !f.problem.empty()) {
    return std::string(f.source_id == "fm4.tu8" ? "FM4 Title Update" : "FM4 Disc 1") + " refused: " + where + ": " + f.problem;
  }
  if (f.source_id == "fm4.tu8") {
    const InventorySource* ed = f.edition.empty() ? nullptr : inv.FindEdition(f.edition);
    return "FM4 Title Update found: " + where + (ed ? " (the " + ed->short_name + " disc's final update)" : std::string());
  }
  return {};
}

void ScanPaths(const std::vector<fs::path>& roots, const Inventory& inv, ScanResult& out,
               const std::atomic<bool>* cancel, const std::function<void(uint64_t)>& progress) {
  auto visit = [&](const fs::path& path) {
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    if (ec) return;
    ++out.files_seen;
    out.bytes_seen += size;
    if (progress && (out.files_seen % 64) == 0) progress(out.files_seen);
    const std::string ext = Lower(PathToUtf8(path.extension()));
    if (ext == ".iso" || ext == ".xiso") {
      XisoImage image;
      std::string error;
      const bool opened = image.Open(path, &error);
      ScanDiscImage(image, opened, path, {}, size, inv, out);
      return;
    }
    if (ext == ".zip") {
      ScanZip(path, inv, out);
      return;
    }
    // An extracted Disc 1 (its default.xex) or title update (default.xexp beside media.zip): the folder.
    const std::string fname = Lower(PathToUtf8(path.filename()));
    std::error_code e2;
    if (ext == ".xbe") {
      // An extracted original-Xbox disc: every file a build reads there at its size, SHA-1s when they are staged.
      std::ifstream in(path, std::ios::binary);
      std::vector<uint8_t> head(kXbeHeadBytes);
      in.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()));
      uint32_t title = 0;
      const InventorySource* s = ParseXbeTitle(head.data(), size_t(in.gcount()), &title) ? XbeSource(inv, title) : nullptr;
      if (s) {
        FoundFile f;
        f.path = path.parent_path();
        f.kind = FoundKind::kDiscImage;
        f.size = size;
        f.source_id = s->id;
        const PackFolderCheck c = QuickCheckPackFolder(*s, f.path);
        if (!c.ok()) {
          f.problem = c.Describe("the original disc");
          f.problem_details = c.Details();
        }
        out.files.push_back(std::move(f));
        return;
      }
    }
    if (fname == "default.xex") {
      XexInfo xex;
      const bool read = ReadXexInfo(path, xex);
      if (const InventorySource* s = read ? FolderSource(inv, xex) : nullptr) {
        FoundFile f;
        f.path = path.parent_path();
        f.kind = FoundKind::kDiscImage;
        f.size = size;
        f.source_id = s->id;
        out.files.push_back(std::move(f));
        return;
      }
      if (read && xex.title_id == kTitleFm4) {
        FoundFile f;
        f.path = path.parent_path();
        f.kind = FoundKind::kDiscImage;
        f.size = size;
        if (const InventorySource* ed = xex.disc_number >= 2 ? nullptr : inv.Disc1Edition(xex.media_id)) {
          // The NTSC-U original or another print setup knows, by the media id.
          f.source_id = ed->edition_of.empty() ? ed->id : ed->edition_of;
          if (!ed->edition_of.empty()) f.edition = ed->id;
          // Every file against that disc's list (a tester's extracted Disc 1 had changed
          // files): sizes now, SHA-1s while it is installed. A changed or missing one: refused, and so is a
          // folder that mixes two prints' files (the executables of one, the data of another).
          if (!ed->files.empty()) {
            const PackFolderCheck c = QuickCheckPackFolder(*ed, f.path);
            if (!c.ok()) {
              f.problem = c.Describe("the original disc");
              f.problem_details = c.Details();
            }
          }
        } else if (xex.disc_number >= 2) {
          // An extracted Disc 2 (the installer disc, media 0F5C87F9, disc 2 of 2): its car packs, found
          // as packages in its content\ folder, are what count; it is no other edition of Disc 1.
          f.label = "Forza Motorsport 4, Disc 2";
        } else {
          // a print setup doesn't know: named with its media id, regions and version
          f.note = UnknownPrintText(xex);
          f.unknown_print = true;
          f.print = xex;
        }
        out.files.push_back(std::move(f));
        return;
      }
    }
    if (fname == "default.xexp" && fs::exists(path.parent_path() / "media.zip", e2)) {
      for (const InventorySource& s : inv.sources) {
        auto it = s.contains.find("default.xexp");
        if (it == s.contains.end()) continue;
        const std::string sha = HashFile(path, {});
        FoundFile f;
        f.path = path.parent_path();
        f.kind = FoundKind::kTitleUpdate;
        f.source_id = s.id;
        f.size = size;
        // Another FM4 update as a folder (Xenia keeps updates unpacked, ...\000B0000\tu0000000x_00000000\disc001\):
        // its patch says which executable version it patches. Another print's own update (the European disc's
        // tu00000009) or an older US one is named as the package would be, not as a changed copy.
        // Another print's final update setup takes for this row (the European disc's, by its default.xexp's
        // SHA-1): the row's file, as that edition, checked against that edition's file list.
        const InventorySource* as = &s;
        for (const InventorySource& e : inv.editions) {
          auto ex = e.contains.find("default.xexp");
          if (e.edition_of == s.id && ex != e.contains.end() && Lower(ex->second) == sha) as = &e;
        }
        if (as != &s) f.edition = as->id;
        const std::string want = Lower(as->contains.at("default.xexp"));
        XexPatchInfo patch;
        const InventorySource* from = nullptr;
        if (want != sha && s.title_id == kTitleFm4 && ReadXexPatchInfo(path, patch)) {
          const std::string v = XexVersionText(patch.source_version);
          if (const InventorySource* d1 = inv.Find("fm4.disc1"); d1 && d1->version == v) from = d1;
          for (const InventorySource& e : inv.editions) {
            if (!from && e.edition_of == "fm4.disc1" && e.version == v) from = &e;
          }
        }
        const bool us_older = from && from->id == "fm4.disc1" && patch.target_version != 0x00000408;
        // the print's final update known (the European disc's, 0.0.0.9 to 0.0.3.9): a patch to another version is an
        // older one of that print's updates; one to the same version, a changed copy of it
        const InventorySource* print_final = from ? inv.UpdateEdition(s.id, from->media_id) : nullptr;
        const bool print_older = print_final && XexVersionText(patch.target_version) != print_final->version;
        if (print_final && !print_older) {
          f.problem = "default.xexp differs from the original update";
          f.problem_details = "different: default.xexp (SHA-1 " + sha + ", the original's " +
                              Lower(print_final->contains.at("default.xexp")) + ")\n";
        } else if (from && (from->id != "fm4.disc1" || us_older)) {
          f.source_id.clear();
          f.update_row = s.id;
          f.update_older = us_older || print_older;
          f.info.title_id = kTitleFm4;
          f.info.content_type = kContentTypeTitleUpdate;
          f.info.media_id = from->media_id;
        } else if (want != sha) {
          // the update's files, but not the original 0.0.4.8's
          f.problem = "default.xexp differs from the original update";
          f.problem_details = "different: default.xexp (SHA-1 " + sha + ", the original's " + want + ")\n";
        } else if (!as->files.empty()) {
          // its other files too (media.zip and the facade .xexp files): sizes now, SHA-1s when installed
          const PackFolderCheck c = QuickCheckPackFolder(*as, f.path);
          if (!c.ok()) {
            f.problem = c.Describe("the original update");
            f.problem_details = c.Details();
          }
        }
        out.files.push_back(std::move(f));
        return;
      }
    }
    PackageInfo info;
    if (size < 0x1000 || !ReadPackageInfo(path, info)) {
      ++out.not_packages;
      if (out.not_package_names.size() < 8) out.not_package_names.push_back(PathToUtf8(path.filename()));
      return;
    }
    FoundFile f;
    f.path = path;
    f.info = info;
    f.size = size;
    ClassifyPackage(f, inv, path);
    out.files.push_back(std::move(f));
  };

  // A pack as an unpacked folder (a Xenia dump, pack_folder.h): FM4's are checked by their files'
  // names and sizes now (SHA-1s when installed); FM3's and Horizon's are named, but the converter reads
  // those only as package files.
  // A Xenia save folder (save360.h): a save as its package would be, the folder as its path.
  auto visit_save_folder = [&](const fs::path& dir) {
    FoundFile f;
    f.path = dir;
    f.unpacked = true;
    SaveInfo s;
    std::string why;
    if (InspectSave(dir, s, &why)) {
      f.kind = FoundKind::kSave;
      f.info.title_id = kTitleFm4;
      f.info.content_type = kContentTypeSavedGame;
      f.info.profile_id = s.xuid;
      f.info.display_name = s.gamertag;
      f.size = s.bytes;
    } else {
      f.kind = FoundKind::kOtherGame;  // another game's save of the same names
      f.note = why;
    }
    ++out.files_seen;
    out.bytes_seen += f.size;
    out.files.push_back(std::move(f));
  };

  auto visit_folder = [&](const fs::path& dir) -> bool {
    // A PC game's install folder (Forza Motorsport (2023)'s is over 150 GB): known by its markers, never walked.
    fs::path game_root;
    if (const InventorySource* g = MarkerSource(inv, dir, &game_root)) {
      FoundFile f;
      f.path = game_root;
      f.kind = FoundKind::kDiscImage;
      f.source_id = g->id;
      f.label = g->display_name;
      ++out.files_seen;
      out.files.push_back(std::move(f));
      return true;
    }
    if (const fs::path save = XeniaSaveFolder(dir); !save.empty()) {
      visit_save_folder(save);
      return true;
    }
    const InventorySource* s = MatchPackFolder(inv, dir);
    if (!s) return false;
    FoundFile f;
    f.path = dir;
    f.unpacked = true;
    f.kind = FoundKind::kKnownPackage;
    f.source_id = s->id;
    f.info.title_id = s->title_id;
    f.info.content_type = s->content_type;
    f.info.display_name = s->display_name;
    if (s->game == "fm4" && !s->files.empty()) {
      const PackFolderCheck c = QuickCheckPackFolder(*s, dir);
      f.size = c.bytes;
      if (!c.ok()) {
        f.problem = c.Summary();
        f.problem_details = c.Details();
      }
    } else {
      f.problem = "setup reads this pack only as its package file";
    }
    ++out.files_seen;
    out.bytes_seen += f.size;
    out.files.push_back(std::move(f));
    return true;
  };

  for (const fs::path& root0 : roots) {
    if (cancel && *cancel) return;
    const fs::path root = LongPath(root0);  // deep folders (over MAX_PATH) are read too
    std::error_code ec;
    if (fs::is_regular_file(root, ec)) {
      // A Xenia save's .header or one of its files, picked: the save folder.
      if (const fs::path save = XeniaSaveFolder(root); !save.empty()) {
        visit_save_folder(save);
      } else {
        visit(root);
      }
      continue;
    }
    if (!fs::is_directory(root, ec)) continue;
    if (visit_folder(root)) continue;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
      if (cancel && *cancel) return;
      std::error_code e2;
      if (it->is_directory(e2)) {
        if (visit_folder(it->path())) it.disable_recursion_pending();
        continue;
      }
      if (it->is_regular_file(e2)) visit(it->path());
    }
  }
  if (progress) progress(out.files_seen);
}

}  // namespace fm4setup
