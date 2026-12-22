// FM4ever Setup: reading content\inventory.json.
#include "fm4setup/inventory.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>

#include "fm4setup/install_layout.h"
#include "fm4setup/json.h"

namespace fm4setup {

const InventorySource* Inventory::Find(std::string_view id) const {
  for (const InventorySource& s : sources) {
    if (s.id == id) return &s;
  }
  return nullptr;
}

const InventorySource* Inventory::FindEdition(std::string_view id) const {
  if (const InventorySource* s = Find(id)) return s;
  for (const InventorySource& e : editions) {
    if (e.id == id) return &e;
  }
  return nullptr;
}

const InventorySource* Inventory::Disc1Edition(uint32_t media_id) const {
  const InventorySource* d1 = Find("fm4.disc1");
  if (d1 && d1->media_id == media_id) return d1;
  for (const InventorySource& e : editions) {
    if (e.edition_of == "fm4.disc1" && e.media_id == media_id) return &e;
  }
  return nullptr;
}

const InventorySource* Inventory::UpdateEdition(std::string_view row, uint32_t media_id) const {
  if (!media_id) return nullptr;
  for (const InventorySource& e : editions) {
    if (e.edition_of == row && e.kind == "title_update" && e.media_id == media_id) return &e;
  }
  return nullptr;
}

const InventorySource* Inventory::SameAsByMedia(std::string_view id, uint32_t media_id) const {
  if (!media_id) return nullptr;
  for (const InventorySource& s : sources) {
    if (s.same_as == id && s.media_id == media_id) return &s;
  }
  return nullptr;
}

std::string Inventory::RowName(const InventorySource& s) const {
  if (s.other_rows.empty()) return s.display_name;
  std::string name;
  for (const InventorySource& o : sources) {
    if (&o != &s && std::find(s.other_rows.begin(), s.other_rows.end(), o.id) == s.other_rows.end()) continue;
    name += (name.empty() ? "" : " or ") + o.display_name;
  }
  return name;
}

bool InventorySource::KnownPackageSha1(std::string_view hash) const {
  if (hash.empty()) return false;
  if (hash == sha1) return true;
  return std::any_of(other_releases.begin(), other_releases.end(), [&](const PackRelease& r) { return r.sha1 == hash; });
}

bool InventorySource::IsOtherReleaseId(std::string_view text) const {
  auto same = [](std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
             return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
  };
  for (const PackRelease& r : other_releases) {
    // the header's 40 hex digits, or the whole file name (those and "4D")
    const std::string_view id = r.content_id;
    if (same(text, id) || (text.size() == 40 && id.size() >= 40 && same(text, id.substr(0, 40)))) return true;
  }
  return false;
}

std::vector<std::string> InventoryTrack::Rows() const {
  std::vector<std::string> rows{source};
  rows.insert(rows.end(), other_sources.begin(), other_sources.end());
  return rows;
}

bool InventoryTrack::IsRow(const std::string& id) const {
  return id == source || std::find(other_sources.begin(), other_sources.end(), id) != other_sources.end();
}

namespace {

uint32_t Hex32(const std::string& text) {
  return text.empty() ? 0 : uint32_t(std::stoul(text, nullptr, 16));
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// A conversion revision: a whole number from 1; absent or anything else is 1.
int Rev(const JsonValue& v) {
  const double r = v.Num("rev", 1);
  return r >= 1 && r <= 1e6 && double(int(r)) == r ? int(r) : 1;
}

InventoryPort ReadPort(const JsonValue& p) {
  InventoryPort port;
  port.media = p.Str("media");
  port.name = p.Str("name", port.media);
  port.game = p.Str("game");
  port.source = p.Str("source");
  if (const JsonValue* other = p.Find("other_sources"); other && other->IsArray()) {
    for (const JsonValue& id : other->array) {
      if (!id.string.empty() && id.string != port.source) port.other_sources.push_back(id.string);
    }
  }
  port.install_default = p.Bool("install_default", true);
  port.package = Lower(p.Str("package"));
  port.rev = Rev(p);
  port.rev_note = p.Str("rev_note");
  port.own_sound = p.Bool("own_sound", false);
  if (const JsonValue* files = p.Find("source_files"); files && files->IsArray()) {
    for (const JsonValue& f : files->array) port.source_files.push_back(f.string);
  }
  if (const JsonValue* needs = p.Find("fm4_bank_needs"); needs && needs->IsArray()) {
    for (const JsonValue& n : needs->array) {
      BankNeed need;
      need.bank = n.Str("bank");
      if (const JsonValue* any = n.Find("any_of"); any && any->IsArray()) {
        for (const JsonValue& id : any->array) need.any_of.push_back(id.string);
      }
      port.bank_needs.push_back(std::move(need));
    }
  }
  return port;
}

}  // namespace

bool LoadInventory(const std::filesystem::path& path, Inventory& out, std::string* error) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (error) *error = "cannot open " + PathToUtf8(path);
    return false;
  }
  std::stringstream text;
  text << file.rdbuf();
  JsonValue root;
  std::string parse_error;
  if (!ParseJson(text.str(), root, &parse_error)) {
    if (error) *error = PathToUtf8(path) + ": " + parse_error;
    return false;
  }
  out = Inventory{};
  try {
    auto read_source = [](const JsonValue& s) {
      InventorySource src;
      src.id = s.Str("id");
      src.game = s.Str("game");
      src.kind = s.Str("kind");
      src.form = s.Str("form");
      src.media_id = Hex32(s.Str("media_id"));
      src.display_name = s.Str("display_name");
      src.content_id = s.Str("content_id");
      src.file_name = s.Str("file_name");
      src.sha1 = s.Str("sha1");
      if (const JsonValue* known = s.Find("image_sha1"); known && known->IsArray()) {
        for (const JsonValue& k : known->array) {
          std::string h = k.string;
          for (char& c : h) c = char(std::tolower(static_cast<unsigned char>(c)));
          src.image_sha1s.push_back(h);
        }
      }
      src.crc32 = Hex32(s.Str("crc32"));
      src.provided_by = s.Str("provided_by");
      src.same_as = s.Str("same_as");
      src.note = s.Str("note");
      src.title_id = Hex32(s.Str("title_id"));
      if (!src.title_id) src.title_id = GameTitleId(src.game);
      src.content_type = Hex32(s.Str("content_type"));
      src.size = uint64_t(s.Num("size"));
      src.offer = int(s.Num("offer", -1));
      src.required = s.Bool("required");
      src.free = s.Bool("free");
      if (const JsonValue* adds = s.Find("adds"); adds && adds->IsObject()) {
        src.cars = int(adds->Num("cars"));
        src.ports = int(adds->Num("ports"));
        src.ports_pending = int(adds->Num("ports_pending"));
        src.packs = int(adds->Num("packs"));
        src.tracks = int(adds->Num("tracks"));  // an FM4 pack's own tracks
      }
      if (const JsonValue* c = s.Find("contains"); c && c->IsObject()) {
        for (const auto& [file, sha] : c->object) src.contains[file] = sha.string;
      }
      if (const JsonValue* fl = s.Find("files"); fl && fl->IsArray()) {
        for (const JsonValue& f : fl->array) {
          if (!f.IsArray() || f.array.size() < 3) continue;
          src.files.push_back({f.array[0].string, uint64_t(f.array[1].number), f.array[2].string});
        }
      }
      if (const JsonValue* h = s.Find("header"); h && h->IsObject()) {
        src.has_header = true;
        src.header_display_name = h->Str("display_name");
        src.license_mask = uint32_t(h->Num("license_mask"));
      }
      src.edition_of = s.Str("edition_of");
      src.short_name = s.Str("short_name");
      src.version = s.Str("version");
      src.needs_update = s.Bool("title_update", true);
      src.has_disc2 = s.Bool("disc2", true);
      if (const JsonValue* m = s.Find("markers"); m && m->IsArray()) {
        for (const JsonValue& f : m->array) src.markers.push_back(f.string);
      }
      src.made_from = s.Str("made_from");
      // Other releases of an FM4 pack: each one's list is the row's with `files_changed` in place. A changed
      // file must be one of the row's (the releases hold the same files): a release naming another, or with no
      // SHA-1 or content id, is left out, so setup refuses that copy rather than accept files it has no list for.
      if (const JsonValue* rel = s.Find("other_releases"); rel && rel->IsArray()) {
        for (const JsonValue& r : rel->array) {
          PackRelease pr;
          pr.content_id = r.Str("content_id");
          pr.sha1 = Lower(r.Str("sha1"));
          pr.files = src.files;
          bool whole = !pr.sha1.empty() && !pr.content_id.empty();
          // (a row without a file list: the package's SHA-1 alone)
          if (const JsonValue* l = r.Find("files_changed"); l && l->IsArray() && !src.files.empty()) {
            for (const JsonValue& f : l->array) {
              if (!f.IsArray() || f.array.size() < 3) {
                whole = false;
                continue;
              }
              const std::string p = Lower(f.array[0].string);
              auto it = std::find_if(pr.files.begin(), pr.files.end(), [&](const PackFile& x) { return Lower(x.path) == p; });
              if (it == pr.files.end()) {
                whole = false;
                continue;
              }
              *it = {it->path, uint64_t(f.array[1].number), Lower(f.array[2].string)};
            }
          }
          if (whole) src.other_releases.push_back(std::move(pr));
        }
      }
      return src;
    };
    if (const JsonValue* sources = root.Find("sources"); sources && sources->IsArray()) {
      for (const JsonValue& s : sources->array) out.sources.push_back(read_source(s));
    }
    // The other prints of Disc 1. An edition's files: those of `files_from` (a source or an edition
    // listed before it) without the ones under `files_skip`, with `files_changed` in place of the same
    // path (or added).
    if (const JsonValue* editions = root.Find("editions"); editions && editions->IsArray()) {
      for (const JsonValue& e : editions->array) {
        InventorySource ed = read_source(e);
        if (ed.title_id == 0) ed.title_id = kTitleFm4;
        std::vector<std::string> skip;
        if (const JsonValue* l = e.Find("files_skip"); l && l->IsArray()) {
          for (const JsonValue& p : l->array) skip.push_back(Lower(p.string));
        }
        std::vector<PackFile> changed;
        if (const JsonValue* l = e.Find("files_changed"); l && l->IsArray()) {
          for (const JsonValue& f : l->array) {
            if (f.IsArray() && f.array.size() >= 3) changed.push_back({f.array[0].string, uint64_t(f.array[1].number), f.array[2].string});
          }
        }
        if (const InventorySource* from = out.FindEdition(e.Str("files_from")); from && !from->files.empty()) {
          for (const PackFile& f : from->files) {
            const std::string p = Lower(f.path);
            if (std::none_of(skip.begin(), skip.end(), [&](const std::string& s) { return p.compare(0, s.size(), s) == 0; })) {
              ed.files.push_back(f);
            }
          }
          for (const PackFile& c : changed) {
            auto it = std::find_if(ed.files.begin(), ed.files.end(), [&](const PackFile& f) { return Lower(f.path) == Lower(c.path); });
            if (it != ed.files.end()) *it = c;
            else ed.files.push_back(c);
          }
        }
        out.editions.push_back(std::move(ed));
      }
    }
    if (const JsonValue* ports = root.Find("ports"); ports && ports->IsArray()) {
      for (const JsonValue& p : ports->array) out.ports.push_back(ReadPort(p));
    }
    // A row's other rows: its ports' other_sources, each once, the ones the inventory has. A row with ports of
    // its own is never one (it shows its own cars); nor is the row itself.
    std::set<std::string> port_rows;
    for (const InventoryPort& p : out.ports) port_rows.insert(p.source);
    for (const InventoryPort& p : out.ports) {
      InventorySource* row = nullptr;
      for (InventorySource& s : out.sources) {
        if (s.id == p.source) row = &s;
      }
      if (!row) continue;
      for (const std::string& id : p.other_sources) {
        if (!out.Find(id) || port_rows.count(id) ||
            std::find(row->other_rows.begin(), row->other_rows.end(), id) != row->other_rows.end()) {
          continue;
        }
        row->other_rows.push_back(id);
      }
    }
    if (const JsonValue* pending = root.Find("pending_ports"); pending && pending->IsArray()) {
      for (const JsonValue& p : pending->array) out.pending.push_back(ReadPort(p));
    }
    // The ported FM3 tracks; each named on the row that offers it.
    if (const JsonValue* tracks = root.Find("track_ports"); tracks && tracks->IsArray()) {
      for (const JsonValue& t : tracks->array) {
        InventoryTrack track;
        track.key = t.Str("key");
        track.name = t.Str("name");
        track.package = t.Str("package");
        track.source = t.Str("source");
        track.builder = t.Str("builder", "fm3env");
        track.note = t.Str("note");
        if (const InventorySource* row = out.Find(track.source)) track.game = row->game;
        track.size = uint64_t(t.Num("size"));
        track.rev = Rev(t);
        track.rev_note = t.Str("rev_note");
        for (const char* list : {"needs", "optional", "other_sources"}) {
          if (const JsonValue* l = t.Find(list); l && l->IsArray()) {
            std::vector<std::string>& dst = list[0] == 'n' ? track.needs : list[1] == 'p' ? track.optional
                                                                                            : track.other_sources;
            for (const JsonValue& id : l->array) dst.push_back(id.string);
          }
        }
        if (const JsonValue* l = t.Find("needs_one_of"); l && l->IsArray()) {
          for (const JsonValue& g : l->array) {
            NeedOneOf need;
            need.text = g.Str("text");
            if (const JsonValue* ids = g.Find("ids"); ids && ids->IsArray()) {
              for (const JsonValue& id : ids->array) need.ids.push_back(id.string);
            }
            track.needs_one_of.push_back(std::move(need));
          }
        }
        out.tracks.push_back(std::move(track));
      }
      // each named on every row that offers it
      for (const InventoryTrack& t : out.tracks) {
        for (InventorySource& s : out.sources) {
          if (t.IsRow(s.id)) (t.scenery() ? s.scenery_names : s.track_names).push_back(t.name);
        }
      }
    }
    // FM4ever's own homespaces
    if (const JsonValue* rooms = root.Find("homespaces"); rooms && rooms->IsArray()) {
      for (const JsonValue& h : rooms->array) {
        InventoryHomespace room;
        room.key = h.Str("key");
        room.name = h.Str("name");
        room.line = h.Str("line");
        room.package = Lower(h.Str("package"));
        room.size = uint64_t(h.Num("size"));
        room.rev = Rev(h);
        room.rev_note = h.Str("rev_note");
        if (const JsonValue* l = h.Find("needs"); l && l->IsArray()) {
          for (const JsonValue& id : l->array) room.needs.push_back(id.string);
        }
        if (room.key.empty() || room.package.empty()) continue;
        out.homespaces.push_back(std::move(room));
      }
    }
    // The shared strings pack's revision
    if (const JsonValue* sp = root.Find("strings_pack"); sp && sp->IsObject()) {
      out.strings_package = Lower(sp->Str("package"));
      out.strings_rev = std::max(0, int(sp->Num("rev")));
    }
  } catch (const std::exception& e) {
    if (error) *error = PathToUtf8(path) + ": " + e.what();
    return false;
  }
  if (out.sources.empty()) {
    if (error) *error = PathToUtf8(path) + ": no sources";
    return false;
  }
  return true;
}

std::map<std::string, PackNeeds> ComputePackNeeds(const Inventory& inv) {
  std::map<std::string, std::set<std::string>> hard, soft;
  for (const InventoryPort& p : inv.ports) {
    for (const BankNeed& need : p.bank_needs) {
      for (const std::string& pack : need.any_of) {
        (need.any_of.size() == 1 ? hard : soft)[pack].insert(p.media);
      }
    }
  }
  std::map<std::string, PackNeeds> out;
  for (const auto& [pack, cars] : hard) out[pack].hard = int(cars.size());
  for (const auto& [pack, cars] : soft) {
    int n = 0;
    for (const std::string& car : cars) {
      if (!hard[pack].count(car)) ++n;
    }
    out[pack].soft = n;
  }
  return out;
}

std::string NeededByText(const PackNeeds& n) {
  auto cars = [](int count) {
    return std::to_string(count) + (count == 1 ? " ported car" : " ported cars");
  };
  if (n.hard && n.soft) return "Needed by " + cars(n.hard) + ", used by " + std::to_string(n.soft) + " more";
  if (n.hard) return "Needed by " + cars(n.hard);
  if (n.soft) return "Used by " + cars(n.soft);
  return {};
}

const char* GameName(std::string_view game) {
  if (game == "fm4") return "Forza Motorsport 4";
  if (game == "fm3") return "Forza Motorsport 3";
  if (game == "fh1") return "Forza Horizon";
  if (game == "fh2") return "Forza Horizon 2";
  if (game == "fh2ff") return "Forza Horizon 2 Presents Fast & Furious";
  if (game == "fm1") return "Forza Motorsport";
  if (game == "fm2023") return "Forza Motorsport (2023)";
  return "?";
}

const char* GameShortName(std::string_view game) {
  if (game == "fm4") return "FM4";
  if (game == "fm1") return "FM1";
  if (game == "fm3") return "FM3";
  if (game == "fh1") return "FH1";
  if (game == "fh2") return "FH2 (360)";
  if (game == "fh2ff") return "FH2 F&F (360)";
  if (game == "fm2023") return "FM 2023";
  return "?";
}

// The converters read the disc's database (a pack's patch applies over it) and, for Horizon's download
// cars, the disc's audio tuning zips (hzbatch.py make_dlc_root); a pack or download alone converts nothing.
// FM2023's car packs are made from the game's install folder (fm23car.py reads it in place).
const char* GameDiscSource(std::string_view game) {
  if (game == "fm3") return "fm3.disc1";
  if (game == "fh1") return "fh1.disc";
  if (game == "fm2023") return "fm2023.steam";
  return nullptr;
}

uint32_t GameTitleId(std::string_view game) {
  if (game == "fm4") return kTitleFm4;
  if (game == "fm3") return kTitleFm3;
  if (game == "fh1") return kTitleFh1;
  if (game == "fh2") return kTitleFh2;
  if (game == "fh2ff") return kTitleFh2ff;
  if (game == "fm1") return kTitleFm1;
  return 0;
}

}  // namespace fm4setup
