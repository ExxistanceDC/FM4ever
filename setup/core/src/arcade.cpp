// FM4ever Setup: the arcade cars' ROM sets in the arcade folder (see arcade.h).
#include "fm4setup/arcade.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>
#include <set>

#include "fm4setup/json.h"
#include "fm4setup/state.h"
#include "fm4setup/zip.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// base/parts..., each part matched in any case: the disc names the game's folders Media\cars, and a case-sensitive
// file system (Linux) finds them only by their own spelling. The exact spelling is tried first (Windows: always
// found). Empty when a part is not there.
fs::path PathAnyCase(const fs::path& base, std::initializer_list<std::string> parts) {
  fs::path at = base;
  for (const std::string& part : parts) {
    std::error_code ec;
    const fs::path exact = at / PathFromUtf8(part);
    if (fs::exists(exact, ec)) {
      at = exact;
      continue;
    }
    const std::string want = Lower(part);
    fs::path found;
    for (fs::directory_iterator it(at, ec), end; !ec && it != end; it.increment(ec)) {
      if (Lower(PathToUtf8(it->path().filename())) == want) {
        found = it->path();
        break;
      }
    }
    if (found.empty()) return {};
    at = found;
  }
  return at;
}

char Hex(unsigned v) { return "0123456789ABCDEF"[v & 15]; }

std::string Crc(uint32_t v) {
  std::string s(8, '0');
  for (int i = 7; i >= 0; --i, v >>= 4) s[size_t(i)] = Hex(v);
  return s;
}

}  // namespace

// The chips model3car.py and model2car.py read, with their CRC-32s (their VROM_CHIPS / BANKED_CHIPS /
// D2_VROM_CHIPS / D2_CROM0_CHIPS / POLY_PAIRS / TEX_PAIRS / DATA_PAIRS and VOICE_ROMS; the core test checks
// these against the scripts).
const std::vector<ArcadeSet>& ArcadeSets() {
  static const std::vector<ArcadeSet> sets = {
      {"scuda.zip", "Scud Race",
       {// video ROM
        {"mpr-19672.26", 0x588C29FD}, {"mpr-19673.27", 0x156ABAA9}, {"mpr-19674.28", 0xC7B0F98C},
        {"mpr-19675.29", 0xFF113396}, {"mpr-19676.30", 0xFD852EAD}, {"mpr-19677.31", 0xC6AC0347},
        {"mpr-19678.32", 0xB8819CFE}, {"mpr-19679.33", 0xE126C3E3}, {"mpr-19680.34", 0x00EA5CEF},
        {"mpr-19681.35", 0xC949325F}, {"mpr-19682.36", 0xCE5CA065}, {"mpr-19683.37", 0xE5856419},
        {"mpr-19684.38", 0x56F6EC97}, {"mpr-19685.39", 0x42B49304}, {"mpr-19686.40", 0x84EED592},
        {"mpr-19687.41", 0x776CE694},
        // banked CROM
        {"mpr-19661.04", 0x8E3FD241}, {"mpr-19660.03", 0xD999C935}, {"mpr-19659.02", 0xC47E7002},
        {"mpr-19658.01", 0xD523235C}, {"mpr-19665.08", 0xF97C78F9}, {"mpr-19664.07", 0xB9D11294},
        {"mpr-19663.06", 0xF6AF1CA4}, {"mpr-19662.05", 0x3C700EFF}, {"mpr-19669.12", 0xCDC43C61},
        {"mpr-19668.11", 0x0B4DD8D5}, {"mpr-19667.10", 0xA8676799}, {"mpr-19666.09", 0xB53DC97F},
        // the sample ROMs of the voices
        {"mpr-19670.22", 0xBD31CC06}, {"mpr-19671.24", 0x8E8526AB}}},
      {"daytona.zip", "Daytona USA",
       {// polygons
        {"mpr-16523.16", 0x2F484D42}, {"mpr-16518.20", 0xDF683BF7}, {"mpr-16524.17", 0x34658BD7},
        {"mpr-16519.21", 0xFACD1C81}, {"mpr-16525.18", 0xFB517521}, {"mpr-16520.22", 0xD66BD9BD},
        {"mpr-16772.19", 0x770ED912}, {"mpr-16771.23", 0xA2205124},
        // textures
        {"mpr-16522.25", 0x55D39A57}, {"mpr-16521.24", 0xAF1934FB}, {"mpr-16770.27", 0xF9FA7BFB},
        {"mpr-16769.26", 0xE57429E9},
        // main data
        {"mpr-16528.10", 0x9CE591F6}, {"mpr-16529.11", 0xF7095EAF}, {"mpr-16808.8", 0x44F1F5A0},
        {"mpr-16809.9", 0x37A2DD12}, {"epr-16724a.6", 0x469F10FD}, {"epr-16725a.7", 0xBA0DF8DB},
        // the sample ROMs of the voices
        {"mpr-16491.32", 0x89920903}, {"mpr-16494.5", 0x600E1D6C}}},
      {"daytona2.zip", "Daytona USA 2",
       {// video ROM
        {"mpr-20870.26", 0x7C9E573D}, {"mpr-20871.27", 0x47A1B789}, {"mpr-20872.28", 0x2F55B423},
        {"mpr-20873.29", 0xC9000E48}, {"mpr-20874.30", 0x26A9CCA2}, {"mpr-20875.31", 0xBFEFD21E},
        {"mpr-20876.32", 0xFA701B87}, {"mpr-20877.33", 0x2CD072F1}, {"mpr-20878.34", 0xE6D5BC01},
        {"mpr-20879.35", 0xF1D727EC}, {"mpr-20880.36", 0x8B370602}, {"mpr-20881.37", 0x397322E7},
        {"mpr-20882.38", 0x9185BE51}, {"mpr-20883.39", 0xD1E39E83}, {"mpr-20884.40", 0x63C4639A},
        {"mpr-20885.41", 0x61C292CA},
        // banked CROM0
        {"mpr-20848.4", 0x5B6C8B7D}, {"mpr-20847.3", 0xEDA966EE}, {"mpr-20846.2", 0xF44C5C7A},
        {"mpr-20845.1", 0x6037712C}}},
  };
  return sets;
}

fs::path ArcadeFolder(const Layout& layout) { return layout.exe_dir / "arcade"; }

bool CreateArcadeFolder(const Layout& layout, const std::vector<ArcadeCar>* cars, std::string* note) {
  if (note) note->clear();
  const fs::path folder = ArcadeFolder(layout);
  std::error_code ec;
  if (layout.exe_dir.empty() || fs::exists(folder, ec)) return false;
  if (!cars) {
    if (note) *note = "arcade: the folder isn't made (the cars' list wasn't read)";
    return false;
  }
  for (const ArcadeCar& c : *cars) {
    if (IsPackageInstalled(layout, c.package)) {
      if (note) *note = "arcade: the folder isn't made: arcade cars are installed without it (an empty one would remove them)";
      return false;
    }
  }
  if (!fs::create_directory(folder, ec) || ec) {
    if (note) *note = "arcade: the folder " + PathToUtf8(folder) + " couldn't be made: " + ec.message();
    return false;
  }
  if (note) *note = "arcade: made the folder for the ROM zips, " + PathToUtf8(folder);
  return true;
}

ArcadeScan ScanArcadeFolder(const fs::path& folder) {
  ArcadeScan scan;
  std::error_code ec;
  if (!fs::is_directory(folder, ec)) return scan;
  scan.folder = true;
  std::vector<fs::path> zips;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code fe;
    if (it->is_regular_file(fe) && Lower(PathToUtf8(it->path().extension())) == ".zip") zips.push_back(it->path());
  }
  std::sort(zips.begin(), zips.end(),
            [](const fs::path& a, const fs::path& b) { return Lower(PathToUtf8(a.filename())) < Lower(PathToUtf8(b.filename())); });
  for (const fs::path& zip : zips) {
    const std::string name = PathToUtf8(zip.filename());
    std::vector<ZipEntry> entries;
    std::string err;
    if (!ReadZipDirectory(zip, entries, &err)) {
      scan.log.push_back("arcade: " + name + ": not read as a zip (" + err + ")");
      continue;
    }
    std::map<std::string, uint32_t> crcs;
    for (const ZipEntry& e : entries) crcs[Lower(e.name)] = e.crc32;
    bool any = false;
    for (const ArcadeSet& set : ArcadeSets()) {
      size_t have = 0;
      std::string problem;
      for (const ArcadeChip& c : set.chips) {
        auto f = crcs.find(Lower(c.name));
        if (f == crcs.end()) {
          if (problem.empty()) problem = std::string(c.name) + " missing";
          continue;
        }
        ++have;
        if (f->second != c.crc32 && problem.empty()) {
          problem = std::string(c.name) + " has CRC-32 " + Crc(f->second) + ", expected " + Crc(c.crc32);
        }
      }
      if (have == 0) continue;
      any = true;
      if (problem.empty()) {
        if (scan.sets.count(set.key)) {
          scan.log.push_back("arcade: " + name + ": " + set.game + " again (" + PathToUtf8(scan.sets[set.key].filename()) +
                             " is used)");
        } else {
          scan.sets[set.key] = zip;
          scan.log.push_back("arcade: " + name + ": " + set.game);
        }
      } else {
        scan.log.push_back("arcade: " + name + ": " + std::to_string(have) + " of " + set.game + "'s " +
                           std::to_string(set.chips.size()) + " chips, not the set FM4ever converts (" + problem + ")");
      }
    }
    if (!any) scan.log.push_back("arcade: " + name + ": no arcade set FM4ever converts");
  }
  return scan;
}

bool LoadArcadeRegistry(const fs::path& path, std::vector<ArcadeCar>& out, std::string* error, int* set_rev) {
  out.clear();
  if (set_rev) *set_rev = 1;
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (error) *error = "cannot read " + PathToUtf8(path);
    return false;
  }
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  JsonValue v;
  if (!ParseJson(text, v, error) || !v.IsObject()) return false;
  const JsonValue* cars = v.Find("cars");
  if (!cars || !cars->IsArray()) {
    if (error) *error = PathToUtf8(path) + ": no cars";
    return false;
  }
  if (set_rev) {
    const double r = v.Num("rev", 1);
    *set_rev = r >= 1 && r <= 1e6 && double(int(r)) == r ? int(r) : 1;
  }
  for (const JsonValue& c : cars->array) {
    ArcadeCar a{c.Str("media"), Lower(c.Str("rom")), c.Str("unlock"), c.Str("package"), c.Str("donor"),
                c.Str("templates"), {}};
    if (a.templates.empty()) a.templates = a.donor;
    if (const JsonValue* t = c.Find("text"); t && t->IsObject()) a.short_name = t->Str("DisplayName");
    // "911 GT2 (Scud Race)" -> "911 GT2"
    if (const size_t p = a.short_name.rfind(" ("); p != std::string::npos && !a.short_name.empty() &&
                                                   a.short_name.back() == ')') {
      a.short_name.resize(p);
    }
    if (a.short_name.empty()) a.short_name = a.media;
    if (a.media.empty() || a.rom.empty() || a.package.empty()) continue;  // not allocated yet
    out.push_back(std::move(a));
  }
  return true;
}

ArcadeDonorCheck ArcadeDonorsOf(const fs::path& fm4packs_json, const Layout& layout) {
  // lower-case MediaName -> (package, display name)
  auto index = std::make_shared<std::map<std::string, std::pair<std::string, std::string>>>();
  std::ifstream f(fm4packs_json, std::ios::binary);
  if (f) {
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    JsonValue v;
    if (ParseJson(text, v, nullptr) && v.IsObject()) {
      if (const JsonValue* cars = v.Find("cars"); cars && cars->IsObject()) {
        for (const auto& [key, rec] : cars->object) (*index)[Lower(key)] = {rec.Str("package"), rec.Str("display")};
      }
    }
  }
  return [index, layout](const std::string& media) -> std::string {
    std::error_code ec;
    if (fs::is_regular_file(PathAnyCase(layout.paths.game, {"Media", "cars", media + ".zip"}), ec)) return {};
    auto it = index->find(Lower(media));
    if (it == index->end()) return "FM4's " + media;
    if (IsPackageInstalled(layout, it->second.first)) return {};
    return "FM4's " + (it->second.second.empty() ? it->second.first : it->second.second);
  };
}

std::string ArcadeGameName(const std::string& unlock) {
  if (unlock == "scud") return "Scud Race";
  if (unlock == "daytona") return "Daytona USA";
  return unlock;
}

std::string ArcadeUnlockVoiceSet(const std::string& unlock) {
  if (unlock == "scud") return "scuda.zip";
  if (unlock == "daytona") return "daytona.zip";
  return {};
}

ArcadePlan PlanArcade(const std::vector<ArcadeCar>& cars, const ArcadeScan& scan, const Layout& layout,
                      const ArcadeDonorCheck& donor_missing, const ArcadeRevision* rev) {
  ArcadePlan plan;
  plan.set_rev = rev ? rev->set_rev : 1;
  std::error_code ec;
  const fs::path store = ContentStore(layout) / "00000002";
  auto installed = [&](const ArcadeCar& c) { return IsPackageInstalled(layout, c.package); };
  auto voiced = [&](const ArcadeCar& c) {
    return fs::exists(store / PathFromUtf8(c.package) / "FM4ever" / "unlock.wav", ec);
  };
  auto game_of_set = [](const std::string& key) {
    for (const ArcadeSet& s : ArcadeSets()) {
      if (key == s.key) return std::string(s.game);
    }
    return key;
  };
  // One set, all six cars or none. Every ROM
  // set: each car's own and each unlock voice's.
  std::vector<std::string> sets;
  auto need_set = [&](const std::string& k) {
    if (!k.empty() && std::find(sets.begin(), sets.end(), k) == sets.end()) sets.push_back(k);
  };
  for (const ArcadeCar& c : cars) {
    need_set(c.rom);
    need_set(ArcadeUnlockVoiceSet(c.unlock));
  }
  std::vector<std::string> missing;
  bool any_found = false;
  for (const std::string& k : sets) {
    if (scan.sets.count(k)) {
      any_found = true;
    } else {
      missing.push_back(game_of_set(k));
    }
  }
  // every donor and template car (FM4's disc 1 or an installed pack)
  for (const ArcadeCar& c : cars) {
    std::set<std::string> seen;
    for (const std::string& m : {c.donor, c.templates}) {
      if (m.empty() || !seen.insert(Lower(m)).second || !donor_missing) continue;
      const std::string what = donor_missing(m);
      if (!what.empty()) missing.push_back(what + " (for the " + c.short_name + ")");
    }
  }
  if (missing.empty() && !cars.empty()) {
    // complete: every car not installed (or installed without its unlock voice, from before: replaced); one installed
    // with an older revision than the set's only when the player asked for the update
    for (const ArcadeCar& c : cars) {
      if (installed(c) && voiced(c)) {
        if (!rev) continue;
        int recorded = 1;
        if (auto r = rev->recorded.find(Lower(c.package)); r != rev->recorded.end()) recorded = r->second;
        if (recorded >= rev->set_rev) continue;
        ++plan.behind;
        if (!rev->update) continue;
      }
      ArcadeJob j;
      j.car = c;
      j.rom = scan.sets.at(c.rom);
      j.voice_roms = scan.sets;
      plan.jobs.push_back(std::move(j));
    }
    return plan;
  }
  // can't be complete: nothing is built, and every installed arcade car goes
  for (const ArcadeCar& c : cars) {
    if (installed(c)) plan.remove.push_back(c);
  }
  // said only when part of it is here (a set found) or something is removed
  if (!any_found && plan.remove.empty()) return plan;
  std::string line = "arcade cars: not installed, needs ";
  for (size_t i = 0; i < missing.size(); ++i) line += (i ? ", " : "") + missing[i];
  plan.log.push_back(line);
  return plan;
}
std::vector<std::string> ArcadeBuildArgs(const ArcadeJob& job, const fs::path& out, const fs::path& fm4_store) {
  std::vector<std::string> a = {"build", job.car.media, "--rom", PathToUtf8(job.rom)};
  for (const auto& [key, zip] : job.voice_roms) {
    a.push_back("--voice-rom");
    a.push_back(key + "=" + PathToUtf8(zip));
  }
  a.insert(a.end(), {"--out", PathToUtf8(out), "--fm4-store", DisplayPath(fm4_store)});
  return a;
}

}  // namespace fm4setup
