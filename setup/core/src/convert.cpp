// FM4ever Setup: which ported cars to convert, and what the converter is told (see convert.h).
#include "fm4setup/convert.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "fm4setup/install_layout.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// JSON string literal.
std::string Quote(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += char(c);
        }
    }
  }
  return out + "\"";
}

constexpr uint64_t kCarBytes = kConvertedCarBytes;
// The staged files of a donor game: only those the converters
// read (convert_manifest.json, measured); Horizon's includes
// the download cars' tree the build makes (1.4 GB).
uint64_t GameStageBytes(const std::string& game) {
  if (game == "fm3") return 1900ull << 20;
  if (game == "fh1") return 3100ull << 20;
  if (game == "fh2") return 500ull << 20;
  if (game == "fh2ff") return 150ull << 20;  // its 34 files the converters read: 115 MB
  return 0;
}

// A ported track's own staged files (convert_manifest.json's track_trees, 90 / 256 /
// 236 / 170 MiB), and what every track step stages besides (FM3's database, menu art
// and string tables 153 MiB, FM4's update files, the bundle; 250 MiB with a margin).
uint64_t TrackStageBytes(const std::string& key) {
  if (key == "newyork") return 100ull << 20;
  if (key == "lemansbugatti") return 270ull << 20;
  if (key == "positano") return 250ull << 20;
  if (key == "sidewinder") return 180ull << 20;
  if (key == "crownjewel") return 290ull << 20;  // Montserrat's FM3 scenery: FM3's CrownJewel files, 280 MB
  if (key == "tokyo") return 110ull << 20;       // FM1's five files 60 MiB, the patches 2, the sign pictures 3
  return 300ull << 20;
}
constexpr uint64_t kTrackSharedBytes = 250ull << 20;
// The most a track's build folder holds while it builds: measured 1.85-1.9 x its pack when the zips were stored; its
// working files don't shrink with the LZX zips, so it stays twice the stored pack (/ 25 / 31
// sizes), and twice the installed pack for a track not listed.
uint64_t TrackBuildBytes(const InventoryTrack& t) {
  if (t.key == "newyork") return 2 * 312940030ull;
  if (t.key == "lemansbugatti") return 2 * 645428489ull;
  if (t.key == "positano") return 2 * 539282164ull;
  if (t.key == "sidewinder") return 2 * 359342192ull;
  if (t.key == "crownjewel") return 2 * 14619245ull;
  if (t.key == "tokyo") return 2 * 255572998ull;
  return 2 * t.size;
}

}  // namespace

ConvertPlan PlanConversion(const Inventory& inv, const ContentState& state, const std::set<std::string>& unticked) {
  ConvertPlan plan;
  std::set<std::string> fm4_installed;
  for (const SourceState& ss : state.sources) {
    // Installed, or found and ticked: the same install puts the packs in first.
    if (ss.src->game == "fm4" && (ss.light == Light::kInstalled || (ss.light == Light::kFound && !unticked.count(ss.src->id)))) {
      fm4_installed.insert(ss.src->id);
    }
  }
  std::set<std::string> sources;
  for (const InventoryPort& p : inv.ports) {
    if (!p.install_default) continue;
    // installed: only with a newer version, and only when its source is here and ticked, as a new car
    const bool update = state.behind_ports.count(Lower(p.media)) > 0;
    if (state.installed_port_media.count(Lower(p.media)) && !update) continue;
    // (its row found as itself or as one of its other rows, the row's tick decides either way)
    const SourceState* ss = state.Find(p.source);
    if (!ss || ss->found.empty() || unticked.count(p.source)) continue;
    // A car from a pack or a download is converted with its game's disc as well: without the disc it
    // isn't offered (ComputeState counts it as waiting for the disc).
    if (const char* disc = GameDiscSource(p.game); disc && p.source != disc) {
      const SourceState* ds = state.Find(disc);
      if (!ds || ds->found.empty()) continue;
    }
    // A car whose engine sound is in an FM4 pack that isn't installed waits (fm4_bank_needs).
    const bool waits = std::any_of(p.bank_needs.begin(), p.bank_needs.end(), [&](const BankNeed& n) {
      return std::none_of(n.any_of.begin(), n.any_of.end(), [&](const std::string& id) { return fm4_installed.count(id) > 0; });
    });
    if (waits) continue;
    plan.cars.push_back(&p);
    plan.update_cars += update ? 1 : 0;
    sources.insert(p.source);
    plan.games.insert(ss->src->game);
  }
  plan.sources.assign(sources.begin(), sources.end());
  for (const std::string& g : plan.games) plan.stage_bytes += GameStageBytes(g);
  // A car pack's cars (the Mid-engine Madness Launch Pack, ~13 MB each): its measured size shared out, not the estimate.
  for (const InventoryPort* p : plan.cars) {
    const SourceState* ss = state.Find(p->source);
    const InventorySource& src = *ss->src;
    plan.install_bytes += src.kind == "car_pack" && src.size && src.ports > 0 ? src.size / src.ports : kCarBytes;
  }
  plan.stage_bytes += 2 * plan.install_bytes;

  // The ported tracks: a row that offers each found and ticked (Sidewinder has two, finding 27), every source the
  // build reads found (a missing pack or disc: not offered, finding 23), FM3's Disc 1 for all of them, and one of
  // each needs_one_of set (Rally di Positano: FM3's title update, or the Ultimate Collection's copy of its pack).
  uint64_t build_folder = 0;
  for (const InventoryTrack& t : inv.tracks) {
    const bool update = state.behind_tracks.count(t.key) > 0;  // installed with a newer version
    if (state.installed_tracks.count(t.key) && !update) continue;
    const SourceState* row = nullptr;
    for (const std::string& id : t.Rows()) {
      const SourceState* s = state.Find(id);
      if (s && !s->found.empty() && !unticked.count(id)) {
        row = s;
        break;
      }
    }
    if (!row) continue;
    if (!std::all_of(t.needs.begin(), t.needs.end(),
                     [&](const std::string& id) { return t.IsRow(id) || state.Found(id); })) {
      continue;
    }
    if (!std::all_of(t.needs_one_of.begin(), t.needs_one_of.end(), [&](const NeedOneOf& g) {
          return std::any_of(g.ids.begin(), g.ids.end(), [&](const std::string& id) { return state.Found(id); });
        })) {
      continue;
    }
    plan.tracks.push_back(&t);
    plan.update_tracks += update ? 1 : 0;
    plan.track_stage_bytes += TrackStageBytes(t.key);
    // a track's build folder (TrackBuildBytes); deleted before the next
    build_folder = std::max(build_folder, TrackBuildBytes(t));
    plan.track_builds_extra += TrackBuildBytes(t);
    plan.track_install_bytes += t.size;
  }
  if (!plan.tracks.empty()) plan.track_stage_bytes += kTrackSharedBytes + build_folder;
  plan.track_builds_extra -= build_folder;  // the largest is counted in track_stage_bytes
  return plan;
}

ConvertPlan TracksOnly(const ConvertPlan& plan) {
  ConvertPlan t;
  t.tracks = plan.tracks;
  t.update_tracks = plan.update_tracks;
  t.track_stage_bytes = plan.track_stage_bytes;
  t.track_builds_extra = plan.track_builds_extra;
  t.track_install_bytes = plan.track_install_bytes;
  for (const InventoryTrack* track : t.tracks) t.games.insert(track->game);
  return t;
}

ConverterFiles FindConverter(const fs::path& exe_dir) {
  ConverterFiles c;
  std::error_code ec;
#ifdef _WIN32
  // pythonw: no console window for it or the processes it starts
  const fs::path py = exe_dir / "python" / "pythonw.exe";
#else
  const fs::path py = exe_dir / "python" / "bin" / "python3";
#endif
  if (fs::exists(py, ec)) c.python = py;
  if (fs::exists(exe_dir / "convert" / "scripts" / "data" / "hzbatch.py", ec)) c.root = exe_dir / "convert";
  return c;
}

std::string ConvertSourcesJson(const Inventory& inv, const ContentState& state, const Layout& layout,
                               const ConvertPlan& plan) {
  std::string j = "{\n";
  j += "  \"fm4_game\": " + Quote(PathToUtf8(layout.paths.game)) + ",\n";
  j += "  \"fm4_update\": " + Quote(PathToUtf8(layout.paths.update)) + ",\n";
  j += "  \"content_store\": " + Quote(DisplayPath(ContentStore(layout))) + ",\n";
  j += "  \"sources\": [";
  bool first = true;
  for (const SourceState& ss : state.sources) {
    // Every found source of the games being converted: their databases are made from all of them.
    // (a row found as another row's package, that row names it, as itself)
    if (ss.found.empty() || !ss.found_as.empty() || !plan.games.count(ss.src->game)) continue;
    j += std::string(first ? "\n" : ",\n") + "    {\"id\": " + Quote(ss.src->id) + ", \"path\": " +
         Quote(PathToUtf8(ss.found)) + ", \"member\": " + Quote(ss.found_member) +
         ", \"in_image\": " + (ss.found_in_image ? "true" : "false") + ", \"offset\": " +
         std::to_string(ss.found_offset) + ", \"file_name\": " + Quote(ss.src->file_name) + ", \"game\": " +
         Quote(ss.src->game) + "}";
    first = false;
  }
  j += "\n  ],\n  \"cars\": [";
  for (size_t i = 0; i < plan.cars.size(); ++i) j += (i ? ", " : "") + Quote(plan.cars[i]->media);
  j += "],\n  \"tracks\": [";
  for (size_t i = 0; i < plan.tracks.size(); ++i) j += (i ? ", " : "") + Quote(plan.tracks[i]->key);
  j += "]\n}\n";
  (void)inv;
  return j;
}

bool ParseProgressLine(const std::string& line, ConvertProgress& out) {
  static const std::string kTag = "@progress ";
  const size_t at = line.find(kTag);
  if (at == std::string::npos) return false;
  JsonValue v;
  if (!ParseJson(std::string_view(line).substr(at + kTag.size()), v, nullptr) || !v.IsObject()) return false;
  out = {};
  out.step = v.Str("step");
  out.car = v.Str("car");
  out.what = v.Str("what");
  out.status = v.Str("status");
  out.done = uint64_t(v.Num("done"));
  out.total = uint64_t(v.Num("total"));
  return true;
}

void InstallTracker::OnProgress(const ConvertProgress& p) {
  if (p.step == "install" && !p.car.empty()) started_.push_back(p.car);
  if (p.step == "built" && p.status == "OK" && p.what == "donor engine sound") donor_sound_.insert(Lower(p.car));
}

std::vector<std::string> InstallTracker::Installed(bool exit_ok) const {
  std::vector<std::string> in = started_;
  if (!exit_ok && !in.empty()) in.pop_back();  // the one it was on when it stopped: not known to be complete
  return in;
}

std::map<std::string, int> CarRevisions(const ConvertPlan& plan, const std::vector<std::string>& media) {
  std::map<std::string, int> out;
  for (const std::string& m : media) {
    for (const InventoryPort* p : plan.cars) {
      if (Lower(p->media) == Lower(m) && !p->package.empty()) out[p->package] = p->rev;
    }
  }
  return out;
}

std::map<std::string, bool> CarSounds(const ConvertPlan& plan, const std::vector<std::string>& media,
                                      const InstallTracker& tracker) {
  std::map<std::string, bool> out;
  for (const std::string& m : media) {
    for (const InventoryPort* p : plan.cars) {
      if (p->own_sound && Lower(p->media) == Lower(m) && !p->package.empty()) {
        out[p->package] = !tracker.DonorSound().count(Lower(m));
      }
    }
  }
  return out;
}

std::map<std::string, bool> CarTitleUpdates(const Inventory& inv, const ContentState& state, const ConvertPlan& plan,
                                            const std::vector<std::string>& media) {
  std::map<std::string, bool> out;
  for (const std::string& m : media) {
    for (const InventoryPort* p : plan.cars) {
      if (Lower(p->media) != Lower(m) || p->package.empty()) continue;
      const InventorySource* tu = CarsTitleUpdate(inv, p->game);
      if (!tu) continue;
      const SourceState* ss = state.Find(tu->id);
      out[p->package] = ss && !ss->found.empty();
    }
  }
  return out;
}

}  // namespace fm4setup
