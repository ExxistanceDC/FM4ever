// FM4ever Setup: deciding the lights.
#include "fm4setup/state.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <vector>

#include "fm4setup/json.h"
#include "fm4setup/ports_record.h"
#include "fm4setup/stfs.h"
#include "fm4setup/xiso.h"

namespace fm4setup {

namespace fs = std::filesystem;

const SourceState* ContentState::Find(const std::string& id) const {
  for (const SourceState& s : sources) {
    if (s.src->id == id) return &s;
  }
  return nullptr;
}

bool ContentState::Found(const std::string& id) const {
  for (const SourceState& s : sources) {
    if (s.found.empty()) continue;
    if (s.src->id == id || s.src->same_as == id) return true;
  }
  return false;
}

bool IsPackageInstalled(const Layout& layout, const std::string& file_name) {
  if (file_name.empty()) return false;
  const fs::path store = ContentStore(layout);
  std::error_code ec;
  return fs::is_directory(store / "00000002" / PathFromUtf8(file_name), ec) &&
         fs::exists(store / "Headers" / "00000002" / PathFromUtf8(file_name + ".header"), ec);
}

int StringsPackBuiltRev(const Layout& layout) {
  std::ifstream f(layout.paths.user / kNamesCacheName, std::ios::binary);
  if (!f) return -1;
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  JsonValue v;
  if (!ParseJson(text, v, nullptr) || !v.IsObject()) return 0;
  return std::max(0, int(v.Num("strings_rev")));
}

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// The car folders named in a zip's central directory (media/cars/<MEDIA>/...).
void ZipCarMedia(const fs::path& zip, std::set<std::string>& out) {
  std::ifstream f(zip, std::ios::binary | std::ios::ate);
  if (!f) return;
  const uint64_t size = uint64_t(f.tellg());
  const uint64_t tail = std::min<uint64_t>(size, 0x10000 + 22);
  if (tail < 22) return;  // (too short for a zip: an empty file read t[0] of nothing)
  std::vector<uint8_t> t(tail);
  f.seekg(std::streamoff(size - tail));
  if (!f.read(reinterpret_cast<char*>(t.data()), std::streamsize(tail))) return;
  auto le16 = [](const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; };
  auto le32 = [&le16](const uint8_t* p) { return le16(p) | le16(p + 2) << 16; };
  // End of central directory record (PKWARE APPNOTE 4.3.16), searched from the end.
  size_t eocd = std::string::npos;
  for (size_t i = tail >= 22 ? tail - 22 : 0;; --i) {
    if (le32(&t[i]) == 0x06054B50) {
      eocd = i;
      break;
    }
    if (i == 0) break;
  }
  if (eocd == std::string::npos) return;
  const uint32_t cd_size = le32(&t[eocd + 12]);
  const uint32_t cd_offset = le32(&t[eocd + 16]);
  if (uint64_t(cd_offset) + cd_size > size) return;
  std::vector<uint8_t> cd(cd_size);
  f.seekg(std::streamoff(cd_offset));
  if (!f.read(reinterpret_cast<char*>(cd.data()), std::streamsize(cd_size))) return;
  for (size_t p = 0; p + 46 <= cd.size() && le32(&cd[p]) == 0x02014B50;) {
    const size_t name_len = le16(&cd[p + 28]);
    const size_t next = p + 46 + name_len + le16(&cd[p + 30]) + le16(&cd[p + 32]);
    if (p + 46 + name_len > cd.size()) break;
    const std::string name = Lower(std::string(reinterpret_cast<const char*>(&cd[p + 46]), name_len));
    if (name.compare(0, 11, "media/cars/") == 0) {
      if (const size_t slash = name.find('/', 11); slash != std::string::npos) {
        out.insert(name.substr(11, slash - 11));
      }
    }
    p = next;
  }
}

}  // namespace

std::map<std::string, InstalledPort> InstalledPorts(const Layout& layout, const Inventory* inv) {
  std::map<std::string, InstalledPort> ports;
  // the package the inventory names for each car (lower case both)
  std::map<std::string, std::string> named;
  if (inv) {
    for (const InventoryPort& p : inv->ports) named[Lower(p.media)] = Lower(p.package);
  }
  const PortsRecord record = LoadPortsRecord(PortsRecordPath(layout));
  const fs::path store = ContentStore(layout);
  std::error_code ec;
  for (fs::directory_iterator it(store / "00000002", ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = Lower(PathToUtf8(it->path().filename()));
    // FM4ever's ports' packages are 4D530910480 + the car id (hzbatch.py OFFER_BASE 0x4D53091048000000).
    if (name.compare(0, 10, "4d53091048") != 0 || !IsPackageInstalled(layout, PathToUtf8(it->path().filename()))) {
      continue;
    }
    std::set<std::string> media;
    std::error_code e2;
    for (fs::directory_iterator z(it->path() / "Media" / "DLCZips", e2), zend; !e2 && z != zend; z.increment(e2)) {
      if (Lower(PathToUtf8(z->path().extension())) == ".zip") ZipCarMedia(z->path(), media);
    }
    for (const std::string& m : media) {
      // two packages with the same car (a copy of one of FM4ever's under another name): the inventory's is the car's
      if (const auto have = ports.find(m); have != ports.end()) {
        const auto n = named.find(m);
        if (n != named.end() && have->second.package == n->second && name != n->second) continue;
      }
      ports[m] = {name, record.Rev(name), record.OwnSound(name), record.TitleUpdate(name), it->path()};
    }
  }
  return ports;
}

bool HasOwnEngineBanks(const fs::path& package_folder) {
  std::error_code ec;
  // each loose folder beside a zip (<offer>_pri_65), its path compared without case
  for (fs::directory_iterator z(LongPath(package_folder / "Media" / "DLCZips"), ec), zend; !ec && z != zend; z.increment(ec)) {
    std::error_code e2;
    if (!z->is_directory(e2)) continue;
    for (fs::recursive_directory_iterator f(z->path(), e2), fend; !e2 && f != fend; f.increment(e2)) {
      std::error_code e3;
      if (!f->is_regular_file(e3)) continue;
      std::string rel = Lower(PathToUtf8(f->path().lexically_relative(z->path())));
      std::replace(rel.begin(), rel.end(), '\\', '/');
      if (rel.rfind("media/audio/cars/engines/soundbanks/lod1/", 0) == 0 && rel.size() > 4 &&
          rel.compare(rel.size() - 4, 4, ".fsb") == 0) {
        return true;
      }
    }
  }
  return false;
}

std::set<std::string> InstalledPortMedia(const Layout& layout) {
  std::set<std::string> media;
  for (const auto& [m, port] : InstalledPorts(layout)) media.insert(m);
  return media;
}

bool IsFm4Package(const Inventory& inv, const std::string& name) {
  const std::string low = Lower(name);
  for (const InventorySource& s : inv.sources) {
    if (s.game == "fm4" && s.content_type == 2 && !s.file_name.empty() && Lower(s.file_name) == low) return true;
  }
  return false;
}

bool IsOwnPackageName(const std::string& name) {
  if (name.size() != 16) return false;
  const std::string low = Lower(name);
  if (low.compare(0, 10, "4d53091048") != 0 && low.compare(0, 10, "4d53091054") != 0) return false;
  return std::all_of(low.begin() + 10, low.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

namespace {

// The display name of an XCONTENT_AGGREGATE_DATA header: UTF-16BE at +8, up to 128 characters, NUL-ended; as UTF-8,
// without control characters. "" when the file isn't there or holds no name.
std::string HeaderDisplayName(const fs::path& header) {
  std::ifstream f(header, std::ios::binary);
  if (!f) return "";
  std::vector<uint8_t> b(8 + 256);
  f.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
  const size_t got = size_t(f.gcount());
  std::string out;
  for (size_t i = 8; i + 1 < got; i += 2) {
    uint32_t c = uint32_t(b[i]) << 8 | b[i + 1];
    if (c == 0) break;
    if (c >= 0xD800 && c <= 0xDBFF && i + 3 < got) {  // a surrogate pair
      const uint32_t lo = uint32_t(b[i + 2]) << 8 | b[i + 3];
      if (lo >= 0xDC00 && lo <= 0xDFFF) {
        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
        i += 2;
      }
    }
    if (c < 0x20 || (c >= 0x7F && c < 0xA0) || (c >= 0xD800 && c <= 0xDFFF)) continue;
    if (c < 0x80) {
      out += char(c);
    } else if (c < 0x800) {
      out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
    } else {
      out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 0x3F)), out += char(0x80 | (c >> 6 & 0x3F)),
          out += char(0x80 | (c & 0x3F));
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

// "<prefix>_pri_<n>.zip" (any case) -> n, else -1.
int ZipPriority(const std::string& file, const char* prefix) {
  const std::string low = Lower(file);
  const std::string head = Lower(prefix) + "_pri_";
  if (low.size() <= head.size() + 4 || low.compare(0, head.size(), head) != 0 ||
      low.compare(low.size() - 4, 4, ".zip") != 0) {
    return -1;
  }
  const std::string digits = low.substr(head.size(), low.size() - head.size() - 4);
  if (digits.empty() || digits.size() > 9 ||
      !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    return -1;
  }
  return std::stoi(digits);
}

// "<name>" or "<display name> (<name>)".
std::string PackageText(const StorePackage& p) { return p.display.empty() ? p.name : p.display + " (" + p.name + ")"; }

}  // namespace

std::vector<StorePackage> ForeignPackages(const Inventory& inv, const Layout& layout) {
  std::vector<StorePackage> out;
  const fs::path store = ContentStore(layout);
  // the cars of FM4ever's packages the inventory names for them (lower case media -> package)
  std::map<std::string, std::string> named;
  for (const InventoryPort& p : inv.ports) named[Lower(p.media)] = Lower(p.package);
  std::error_code ec;
  std::vector<fs::path> folders;
  for (fs::directory_iterator it(LongPath(store / "00000002"), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_directory(e2)) folders.push_back(it->path());
  }
  std::sort(folders.begin(), folders.end(), [](const fs::path& a, const fs::path& b) {
    return Lower(PathToUtf8(a.filename())) < Lower(PathToUtf8(b.filename()));
  });
  for (const fs::path& folder : folders) {
    StorePackage p;
    p.name = PathToUtf8(folder.filename());
    const std::string low = Lower(p.name);
    if (IsFm4Package(inv, p.name)) continue;
    if (IsOwnPackageName(p.name)) {
      // one of FM4ever's names: listed only when it holds a car the inventory gives to another of them (a copy)
      if (low.compare(0, 10, "4d53091048") != 0) continue;
      std::set<std::string> media;
      std::error_code e2;
      for (fs::directory_iterator z(folder / "Media" / "DLCZips", e2), zend; !e2 && z != zend; z.increment(e2)) {
        if (Lower(PathToUtf8(z->path().extension())) == ".zip") ZipCarMedia(z->path(), media);
      }
      for (const std::string& m : media) {
        const auto n = named.find(m);
        if (n != named.end() && n->second != low) p.copies_of.push_back(m);
      }
      if (p.copies_of.empty()) continue;
    }
    const size_t dot = low.rfind('.');
    p.leftover = dot != std::string::npos && (low.substr(dot) == ".fm4old" || low.substr(dot) == ".fm4new") &&
                 IsOwnPackageName(low.substr(0, dot));
    p.display = HeaderDisplayName(store / "Headers" / "00000002" / PathFromUtf8(p.name + ".header"));
    // Media\DLCZips, either case of each folder (a third-party pack may be written in any)
    fs::path dz;
    std::error_code e3;
    for (fs::directory_iterator m(folder, e3), mend; !e3 && m != mend; m.increment(e3)) {
      if (Lower(PathToUtf8(m->path().filename())) != "media") continue;
      std::error_code e4;
      for (fs::directory_iterator d(m->path(), e4), dend; !e4 && d != dend; d.increment(e4)) {
        if (Lower(PathToUtf8(d->path().filename())) == "dlczips") dz = d->path();
      }
    }
    if (!dz.empty()) {
      std::error_code e5;
      for (fs::directory_iterator z(dz, e5), zend; !e5 && z != zend; z.increment(e5)) {
        const std::string file = PathToUtf8(z->path().filename());
        if (const int n = ZipPriority(file, "StringTables"); n >= 0) p.strings.push_back(n);
        if (const int n = ZipPriority(file, "cameras"); n >= 0) p.cameras.push_back(n);
      }
    }
    std::sort(p.strings.begin(), p.strings.end());
    std::sort(p.cameras.begin(), p.cameras.end());
    out.push_back(std::move(p));
  }
  return out;
}

std::vector<std::string> ForeignPackageLogLines(const std::vector<StorePackage>& foreign) {
  std::vector<std::string> out;
  for (const StorePackage& p : foreign) {
    std::string zips;
    for (int n : p.strings) zips += (zips.empty() ? "" : ", ") + std::string("StringTables_pri_") + std::to_string(n) + ".zip";
    for (int n : p.cameras) zips += (zips.empty() ? "" : ", ") + std::string("cameras_pri_") + std::to_string(n) + ".zip";
    std::string line = p.name + (p.display.empty() ? "" : " (\"" + p.display + "\")") + ": ";
    if (p.leftover) {
      line += "left by an install of FM4ever's that stopped part way (the next car or track install moves it out)";
    } else if (!p.copies_of.empty()) {
      line += "named like FM4ever's, holds " + p.copies_of.front() +
              (p.copies_of.size() > 1 ? " and " + std::to_string(p.copies_of.size() - 1) + " more" : "") +
              " that FM4ever's own package holds (a copy; setup reads the inventory's)";
    } else {
      line += "not FM4's or FM4ever's, " + (zips.empty() ? std::string("no string or camera zip") : zips) +
              "; left out of the names, cameras and career opponents";
      if (p.HidesNames() || p.HidesCameras()) {
        line += "; at or above " + std::to_string(kStringsPackPriority) + ": in the game it hides FM4ever's " +
                (p.HidesNames() && p.HidesCameras() ? "names and cameras" : p.HidesNames() ? "names" : "cameras");
      }
    }
    out.push_back(line);
  }
  return out;
}

std::string ForeignPacksNotice(const std::vector<StorePackage>& foreign) {
  std::vector<const StorePackage*> hiding;
  bool names = false, cameras = false;
  for (const StorePackage& p : foreign) {
    if (p.leftover || !p.copies_of.empty() || !(p.HidesNames() || p.HidesCameras())) continue;
    hiding.push_back(&p);
    names = names || p.HidesNames();
    cameras = cameras || p.HidesCameras();
  }
  if (hiding.empty()) return "";
  std::string list;
  for (size_t i = 0; i < hiding.size(); ++i) {
    list += (i == 0 ? "" : i + 1 == hiding.size() ? " and " : ", ") + PackageText(*hiding[i]);
  }
  const bool one = hiding.size() == 1;
  const std::string what = names && cameras ? "car names and car picture cameras" : names ? "car names" : "car picture cameras";
  const std::string shows = names && cameras ? "ported cars and tracks show without names, and ported cars' pictures "
                                               "with the wrong camera"
                            : names ? "ported cars and tracks show without names"
                                    : "ported cars' pictures show with the wrong camera";
  return std::string(one ? "A pack" : "Packs") + " FM4ever didn't install, " + list + ", " +
         (one ? "carries its" : "carry their") + " own " + what +
         " that would hide FM4ever's: the game takes them from the highest-numbered pack only. While " +
         (one ? "it's" : "they're") + " there, " + shows + ". Move " + (one ? "it" : "them") +
         " out of the 00000002 folder to fix this.";
}

const InventorySource* InstalledDisc1Edition(const Inventory& inv, const Layout& layout) {
  XexInfo xex;
  if (!ReadXexInfo(layout.paths.game / "default.xex", xex) || xex.title_id != kTitleFm4) return nullptr;
  return inv.Disc1Edition(xex.media_id);
}

bool IsPortSourceRow(const InventorySource& s) {
  if (s.game == "fm4" || !s.same_as.empty()) return false;
  return s.ports > 0 || s.ports_pending > 0 || !s.track_names.empty() || !s.scenery_names.empty() || s.kind == "title_update" ||
         s.game == "fh2";
}

std::vector<const InventoryTrack*> TracksUsingUpdate(const Inventory& inv, const std::string& id) {
  std::vector<const InventoryTrack*> out;
  for (const InventoryTrack& t : inv.tracks) {
    bool uses = std::find(t.optional.begin(), t.optional.end(), id) != t.optional.end();
    for (const NeedOneOf& g : t.needs_one_of) uses = uses || std::find(g.ids.begin(), g.ids.end(), id) != g.ids.end();
    if (uses) out.push_back(&t);
  }
  return out;
}

const InventorySource* CarsTitleUpdate(const Inventory& inv, const std::string& game) {
  if (game == "fm4") return nullptr;
  for (const InventorySource& s : inv.sources) {
    if (s.game == game && s.kind == "title_update" && TracksUsingUpdate(inv, s.id).empty()) return &s;
  }
  return nullptr;
}

namespace {

// Another game's title update (GitHub issue 26): it has no cars or tracks of its own, so the rule above left it
// Found for good. Installed when what reads it has it: the tracks that read it installed (FM3's: Rally di Positano), or
// (one that feeds its game's car conversion: Forza Horizon's database) every installed car of its game converted with
// it and none to convert now. Found otherwise: used by the install to come, or, found after the cars were converted
// without it, applies when they are next converted (applies_later): setup never claims an update the cars don't have.
void TitleUpdateLight(const Inventory& inv, const std::map<std::string, InstalledPort>& installed_ports,
                      const ContentState& st, SourceState& ss) {
  if (ss.found.empty()) {
    ss.light = Light::kNotProvided;
    return;
  }
  const std::vector<const InventoryTrack*> tracks = TracksUsingUpdate(inv, ss.src->id);
  if (!tracks.empty()) {
    const bool all_in = std::all_of(tracks.begin(), tracks.end(),
                                    [&](const InventoryTrack* t) { return st.installed_tracks.count(t->key) > 0; });
    ss.light = all_in ? Light::kInstalled : Light::kFound;
    return;
  }
  int in = 0, with = 0;
  for (const InventoryPort& p : inv.ports) {
    if (p.game != ss.src->game) continue;
    const auto it = installed_ports.find(Lower(p.media));
    if (it == installed_ports.end()) continue;
    ++in;
    with += it->second.title_update == 1;
  }
  // cars of its game the next install converts (new ones, or installed ones with a newer version): with it
  bool to_convert = false;
  for (const SourceState& o : st.sources) {
    if (o.src->game != ss.src->game || o.found.empty() || &o == &ss) continue;
    to_convert = to_convert || o.ports_default > o.ports_installed + o.ports_waiting || o.ports_update > 0;
  }
  ss.light = in > 0 && with == in && !to_convert ? Light::kInstalled : Light::kFound;
  ss.applies_later = !to_convert && in > with;
}

}  // namespace

ContentState ComputeState(const Inventory& inv, const Layout& layout, const ScanResult& scan) {
  ContentState st;
  const std::map<std::string, InstalledPort> installed_ports = InstalledPorts(layout, &inv);
  for (const auto& [m, port] : installed_ports) st.installed_port_media.insert(m);
  std::set<std::string> installed_packs;

  // FM4 first: the game, the Disc 2 packs, the downloads.
  std::error_code ec;
  // Which print of Disc 1 is installed, and which one found: the installed one decides what else the
  // install needs (the title update, Disc 2), else the one found.
  const bool disc1_in = fs::exists(layout.paths.game / "default.xex", ec);
  const InventorySource* installed_edition = disc1_in ? InstalledDisc1Edition(inv, layout) : nullptr;
  const FoundFile* disc1_file = scan.ForSource("fm4.disc1");
  const InventorySource* found_edition =
      !disc1_file ? nullptr : disc1_file->edition.empty() ? inv.Find("fm4.disc1") : inv.FindEdition(disc1_file->edition);
  st.disc1_edition = disc1_in ? installed_edition : found_edition;
  for (const InventorySource& s : inv.sources) {
    SourceState ss;
    ss.src = &s;
    if (const FoundFile* f = scan.ForSource(s.id)) {
      ss.found = f->path;
      ss.found_offset = f->offset;
      ss.found_member = f->member;
      ss.found_in_image = f->in_image;
      // another game's disc found as another edition of it (same_as: FM3's Ultimate Collection Disc 1)
      if (s.game != "fm4" && !f->edition.empty()) ss.found_edition = inv.Find(f->edition);
      // the European disc's final update found for FM4's Title Update row
      if (s.kind == "title_update" && s.game == "fm4" && !f->edition.empty()) ss.found_edition = inv.FindEdition(f->edition);
    } else {
      for (const FoundFile& f : scan.files) {
        if (f.source_id == s.id && !f.problem.empty()) {
          ss.problem = f.problem;
          ss.problem_details = f.problem_details;
          ss.problem_path = f.path;
          ss.problem_unpacked = f.unpacked;
        }
      }
    }
    if (s.game == "fm4") {
      bool installed = false;
      if (s.id == "fm4.disc1") {
        installed = disc1_in;
        ss.edition = st.disc1_edition;
        ss.found_edition = found_edition;
        // Another print's Disc 1 beside the installed one: named, not used.
        if (installed && installed_edition && found_edition && found_edition != installed_edition) {
          ss.other_edition = found_edition;
        }
      } else if (s.kind == "title_update") {
        installed = fs::exists(layout.paths.update / "default.xexp", ec);
        // Which one is installed: the European disc's final update by the version its default.xexp patches to
        // (a header read; 0.0.3.9 against the US update's 0.0.4.8).
        XexPatchInfo patch;
        if (installed && ReadXexPatchInfo(layout.paths.update / "default.xexp", patch)) {
          for (const InventorySource& e : inv.editions) {
            if (e.edition_of == s.id && e.kind == "title_update" && e.version == XexVersionText(patch.target_version)) {
              ss.edition = &e;
            }
          }
        }
        // Rev 1 and the Essentials Edition have it built in: not needed, and never installed on them.
        if (!st.NeedsUpdate()) installed = ss.not_needed = true;
      } else if (s.id == "fm4.disc2") {
        // Disc 2 is its 4 packs: installed when they are; found when each is found or installed.
        installed = true;
        bool all_there = true;
        for (int pack = 1; pack <= 4; ++pack) {
          const bool in = IsPackageInstalled(layout, "4d5309100000000" + std::to_string(pack));
          installed &= in;
          all_there &= in || scan.ForSource("fm4.pack." + std::to_string(pack)) != nullptr;
        }
        if (!installed && all_there && ss.found.empty()) {
          if (const FoundFile* f = scan.ForSource("fm4.pack.1")) ss.found = f->path.parent_path();
        }
        // The Essentials Edition has no Disc 2: not needed. Its packs (from another print's Disc 2) still
        // install when they are found.
        if (!installed && !all_there && !st.NeedsDisc2()) installed = ss.not_needed = true;
      } else {
        installed = IsPackageInstalled(layout, s.file_name);
      }
      if (installed) installed_packs.insert(s.id);
      ss.light = installed ? Light::kInstalled : !ss.found.empty() ? Light::kFound : Light::kNotFound;
      // Disc 1, Disc 2, the title update, the 4 Disc 2 packs, the 16 downloads: 23 rows.
      ++st.fm4_total;
      if (ss.light == Light::kInstalled) ++st.fm4_installed;
      if (ss.light == Light::kFound) ++st.fm4_found;
    }
    st.sources.push_back(std::move(ss));
  }

  // A title update row not found, and an update of its game found that setup can't use: said on the row. The
  // right file found as well wins (the row reads as normal).
  for (SourceState& ss : st.sources) {
    if (ss.src->kind != "title_update" || !ss.found.empty()) continue;
    for (const FoundFile& f : scan.files) {
      if (f.update_row != ss.src->id) continue;
      if (f.update_older) {
        ss.older_update = true;
        // an older update of a print whose final one setup takes (the European disc's v1 / v2)
        if (!ss.older_edition_update) ss.older_edition_update = inv.UpdateEdition(ss.src->id, f.info.media_id);
      } else if (!ss.other_edition_update) {
        ss.other_edition_update = f.info.media_id;
      }
    }
  }

  // Another edition's copy of a pack (same_as: FM3's Ultimate Collection Disc 2) carries the original's file name,
  // so the scan names a package in that disc image after the original; it is the copy when its size is the
  // copy's. Found as the copy too (Rally di Positano needs FM3's title update or the Ultimate
  // Collection's copy of its pack, which carries the update's cameras). A disc's other edition (FM3's Ultimate
  // Collection Disc 1: the original's size) is the one the scan found as that edition.
  for (SourceState& ss : st.sources) {
    if (!ss.found.empty() || ss.src->same_as.empty()) continue;
    const FoundFile* f = scan.ForSource(ss.src->same_as);
    if (!f || (ss.src->kind == "disc" ? f->edition != ss.src->id : f->size != ss.src->size)) continue;
    ss.found = f->path;
    ss.found_offset = f->offset;
    ss.found_member = f->member;
    ss.found_in_image = f->in_image;
    ss.light = Light::kFound;
  }

  // A pack of ported cars made from another source's files (Forza Motorsport (2023)'s car packs, from the game's
  // install folder): found where that source is, when every car's own file is there (a cut-down copy of the folder
  // without them is no use: the pack is all or nothing).
  for (SourceState& ss : st.sources) {
    if (ss.src->made_from.empty() || !ss.found.empty()) continue;
    const SourceState* from = st.Find(ss.src->made_from);
    if (!from || from->found.empty()) continue;
    std::string missing;
    for (const InventoryPort& p : inv.ports) {
      if (p.source != ss.src->id) continue;
      for (const std::string& file : p.source_files) {
        std::error_code fec;
        // ('/' as the platform's separator: the found folder can be a \\?\ long path)
        if (missing.empty() && !fs::is_regular_file((from->found / PathFromUtf8(file)).make_preferred(), fec)) missing = file;
      }
    }
    if (!missing.empty()) {
      ss.problem = "the game's folder has no " + missing.substr(missing.rfind('/') + 1);
      ss.problem_path = from->found;
      continue;
    }
    ss.found = from->found;
  }

  // A row whose cars another row's package holds as well (Forza Horizon's October Car Pack and LCE: Day1 DLC Pack
  // carry the same cars): found where either is, its own package first. The other row keeps its file too, and only it
  // names that file to the converter (ConvertSourcesJson), so each package is staged and checked as itself.
  for (SourceState& ss : st.sources) {
    if (!ss.found.empty()) continue;
    for (const std::string& id : ss.src->other_rows) {
      const SourceState* o = st.Find(id);
      if (!o || o->found.empty() || !o->found_as.empty()) continue;
      ss.found = o->found;
      ss.found_offset = o->found_offset;
      ss.found_member = o->found_member;
      ss.found_in_image = o->found_in_image;
      ss.found_as = id;
      ss.problem.clear();
      ss.problem_details.clear();
      ss.problem_path.clear();
      ss.problem_unpacked = false;
      break;
    }
  }

  // The ported cars, by source.
  for (SourceState& ss : st.sources) {
    const InventorySource& s = *ss.src;
    if (s.game == "fm4") continue;
    for (const InventoryPort& p : inv.ports) {
      if (p.source != s.id) continue;
      ++st.ports_total;
      if (!p.install_default) {
        ++ss.ports_off;
        continue;
      }
      ++ss.ports_default;
      const std::string media = Lower(p.media);
      if (auto in = installed_ports.find(media); in != installed_ports.end()) {
        ++ss.ports_installed;
        // A newer version: to update when what PlanConversion needs for it is here (its source and its game's
        // disc found, its FM4 packs installed), else waiting; the installed one stays either way. A car that
        // gets its own engine sound but was installed with its sound donor's by a setup that didn't record the
        // sound (Linux before 0.7.2, whose decoder refused) is behind too, once: its rebuild records the sound.
        const bool sound_behind = p.own_sound && in->second.own_sound < 0 && !HasOwnEngineBanks(in->second.folder);
        if (in->second.rev < p.rev || sound_behind) {
          st.behind_ports.insert(media);
          bool can = !ss.found.empty();
          if (const char* disc = GameDiscSource(p.game); can && disc && p.source != disc) {
            const SourceState* ds = st.Find(disc);
            can = ds && !ds->found.empty();
          }
          for (const BankNeed& need : p.bank_needs) {
            can = can && std::any_of(need.any_of.begin(), need.any_of.end(),
                                     [&](const std::string& pack) { return installed_packs.count(pack) > 0; });
          }
          if (can) {
            ++ss.ports_update;
            st.update_ports.insert(media);
          } else {
            ++ss.ports_update_waiting;
          }
        }
        continue;
      }
      // a pack's or download's car waits for its game's disc too (PlanConversion)
      if (const char* disc = GameDiscSource(p.game); disc && p.source != disc) {
        const SourceState* ds = st.Find(disc);
        if (!ds || ds->found.empty()) {
          ++ss.ports_waiting;
          if (ss.waiting_for.empty()) {
            if (const InventorySource* d = inv.Find(disc)) ss.waiting_for = d->display_name;
          }
          continue;
        }
      }
      for (const BankNeed& need : p.bank_needs) {
        bool met = false;
        for (const std::string& pack : need.any_of) met |= installed_packs.count(pack) > 0;
        if (!met) {
          ++ss.ports_waiting;
          if (ss.waiting_for.empty() && !need.any_of.empty()) {
            if (const InventorySource* pack = inv.Find(need.any_of.front())) ss.waiting_for = pack->display_name;
          }
          break;
        }
      }
    }
    st.ports_default += ss.ports_default;
    st.ports_installed += ss.ports_installed;
    st.ports_waiting += ss.ports_waiting;
    st.ports_off += ss.ports_off;
    st.ports_update += ss.ports_update;
    st.ports_update_waiting += ss.ports_update_waiting;
  }

  ComputeTrackState(inv, layout, st);

  // FM4ever's own homespaces
  if (!inv.homespaces.empty()) {
    const PortsRecord record = LoadPortsRecord(PortsRecordPath(layout));
    for (const InventoryHomespace& h : inv.homespaces) {
      if (!IsPackageInstalled(layout, h.package)) continue;
      st.installed_homespaces.insert(h.key);
      if (record.Rev(h.package) < h.rev) st.behind_homespaces.insert(h.key);
    }
  }

  // The shared strings pack built at an older revision (a release that changes what every build of it holds)
  if (inv.strings_rev > 0 && IsPackageInstalled(layout, inv.strings_package)) {
    const int built = StringsPackBuiltRev(layout);
    st.strings_behind = built >= 0 && built < inv.strings_rev;
  } else if (inv.strings_rev > 0 && !inv.strings_package.empty()) {
    st.strings_missing = true;  // not installed: built with the next install (the make logos)
  }

  for (SourceState& ss : st.sources) {
    if (ss.src->game == "fm4") continue;
    if (ss.src->kind == "title_update") {
      TitleUpdateLight(inv, installed_ports, st, ss);
      continue;
    }
    const int total = ss.ports_default + ss.tracks_total;
    const int installed = ss.ports_installed + ss.tracks_installed;
    const int waiting = ss.ports_waiting + ss.tracks_waiting;
    const bool all_in = installed > 0 && installed + waiting >= total;
    if (all_in) ss.light = Light::kInstalled;
    else if (!ss.found.empty()) ss.light = Light::kFound;
    else if (installed > 0) ss.light = Light::kInstalled;
    else ss.light = Light::kNotProvided;
    // Nothing new to install here, but installed ports with a newer version: Update when it can run,
    // else Update waiting. A row with new ports too stays Found; its install takes the updates as well.
    if (ss.light == Light::kInstalled) {
      if (ss.ports_update + ss.tracks_update > 0) ss.light = Light::kUpdate;
      else if (ss.ports_update_waiting + ss.tracks_update_waiting > 0) ss.light = Light::kUpdateWaiting;
    }
  }
  return st;
}

void ComputeTrackState(const Inventory& inv, const Layout& layout, ContentState& st) {
  // The ported FM3 tracks, on every row that offers each (Sidewinder on two): installed (its
  // package is in the store), or waiting for another source its build reads, or for one of a set
  // (needs_one_of: FM3's title update for Rally di Positano). An installed one with a newer version: to
  // update when a row offering it is found and every source its build reads is, else waiting.
  const PortsRecord record = LoadPortsRecord(PortsRecordPath(layout));
  for (const InventoryTrack& t : inv.tracks) {
    std::vector<SourceState*> rows;
    for (const std::string& id : t.Rows()) {
      for (SourceState& s : st.sources) {
        if (s.src->id == id) rows.push_back(&s);
      }
    }
    if (rows.empty()) continue;
    ++st.tracks_total;
    const bool installed = IsPackageInstalled(layout, t.package);
    if (installed) {
      ++st.tracks_installed;
      st.installed_tracks.insert(t.key);
    }
    if (t.scenery()) {
      ++st.scenery_total;
      st.scenery_installed += installed;
    }
    std::string waits_for;
    bool needs_text = false;
    for (const std::string& need : installed ? std::vector<std::string>{} : t.needs) {
      if (t.IsRow(need) || st.Found(need)) continue;
      const InventorySource* d = inv.Find(need);
      waits_for = d ? d->display_name : need;
      break;
    }
    for (const NeedOneOf& g : installed || !waits_for.empty() ? std::vector<NeedOneOf>{} : t.needs_one_of) {
      if (std::any_of(g.ids.begin(), g.ids.end(), [&](const std::string& id) { return st.Found(id); })) continue;
      waits_for = g.text;
      needs_text = true;
      break;
    }
    if (!waits_for.empty()) st.waiting_tracks.insert(t.key);
    const bool behind = installed && record.Rev(t.package) < t.rev;
    bool can_update = false;
    if (behind) {
      st.behind_tracks.insert(t.key);
      can_update = std::any_of(rows.begin(), rows.end(), [](const SourceState* s) { return !s->found.empty(); }) &&
                   std::all_of(t.needs.begin(), t.needs.end(), [&](const std::string& id) {
                     if (st.Found(id)) return true;
                     // a need that is one of the track's rows: any found row stands in (Sidewinder's two packs)
                     return t.IsRow(id) && std::any_of(rows.begin(), rows.end(), [](const SourceState* s) { return !s->found.empty(); });
                   }) &&
                   std::all_of(t.needs_one_of.begin(), t.needs_one_of.end(), [&](const NeedOneOf& g) {
                     return std::any_of(g.ids.begin(), g.ids.end(), [&](const std::string& id) { return st.Found(id); });
                   });
      if (can_update) {
        st.update_tracks.insert(t.key);
        ++st.tracks_update;
      } else {
        ++st.tracks_update_waiting;
      }
    }
    for (SourceState* ss : rows) {
      ++ss->tracks_total;
      ss->scenery_total += t.scenery();
      if (installed) {
        ++ss->tracks_installed;
        // on the row that would build it (the first found, as PlanConversion picks), else waiting on each
        const auto first_found =
            std::find_if(rows.begin(), rows.end(), [](const SourceState* s) { return !s->found.empty(); });
        if (behind && can_update && first_found != rows.end() && *first_found == ss) ++ss->tracks_update;
        else if (behind && !can_update) ++ss->tracks_update_waiting;
      } else if (!waits_for.empty()) {
        ++ss->tracks_waiting;
        if (ss->tracks_waiting_for.empty()) {
          ss->tracks_waiting_for = waits_for;
          ss->tracks_waiting_needs = needs_text;
        }
      }
    }
  }
}

namespace {

bool SameFolder(const fs::path& a, const fs::path& b) {
  std::error_code ec;
  if (fs::equivalent(a, b, ec)) return true;
  return !ec ? false : a.lexically_normal() == b.lexically_normal();
}

}  // namespace

bool RecordProgramFolder(const Layout& layout) {
  std::error_code ec;
  if (layout.paths.portable || layout.from_config || !fs::exists(layout.paths.game / "default.xex", ec)) return true;
  const fs::path record = layout.paths.user / kProgramFolderRecord;
  std::string had;
  {
    std::ifstream in(record, std::ios::binary);
    std::getline(in, had);
  }
  if (!had.empty() && had.back() == '\r') had.pop_back();
  if (!had.empty() && SameFolder(PathFromUtf8(had), layout.exe_dir)) return true;
  fs::create_directories(layout.paths.user, ec);
  std::ofstream out(record, std::ios::binary | std::ios::trunc);
  out << PathToUtf8(layout.exe_dir) << "\n";
  out.close();
  return bool(out);
}

fs::path EarlierInstallWithGame(const Layout& layout) {
  std::error_code ec;
  if (layout.paths.portable || layout.from_config || fs::exists(layout.paths.game / "default.xex", ec)) return {};
  std::ifstream in(layout.paths.user / kProgramFolderRecord, std::ios::binary);
  std::string line;
  std::getline(in, line);
  if (!line.empty() && line.back() == '\r') line.pop_back();
  if (line.empty()) return {};
  const fs::path earlier = PathFromUtf8(line);
  if (SameFolder(earlier, layout.exe_dir)) return {};
  // (its own game folder: a path setting in that install's fm4.toml is not read; the default is what releases use)
  if (!fs::exists(earlier / kSetupExeName, ec) || !fs::exists(earlier / "game" / "default.xex", ec)) return {};
  return earlier;
}
}  // namespace fm4setup
