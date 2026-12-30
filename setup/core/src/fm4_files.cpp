// FM4ever Setup: FM4's own installed files against the original ones (see fm4_files.h).
#include "fm4setup/fm4_files.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <sstream>
#include <system_error>
#include <thread>

#include "fm4setup/install_layout.h"
#include "fm4setup/state.h"
#include "fm4setup/xiso.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

using FileMap = std::map<std::string, std::vector<PackFile>>;

void AddFiles(FileMap& to, const std::vector<PackFile>& files) {
  for (const PackFile& f : files) to[Lower(f.path)].push_back(f);
}

// root / rel with each part's own case (Linux; Windows finds it as it is); empty when it isn't there.
fs::path FindIn(const fs::path& root, const std::string& rel) {
  std::error_code ec;
  const fs::path direct = LongPath(root / PathFromUtf8(rel).make_preferred());
  if (fs::exists(direct, ec)) return direct;
  fs::path p = LongPath(root);
  std::stringstream parts(rel);
  for (std::string part; std::getline(parts, part, '/');) {
    if (part.empty()) continue;
    fs::path q;
    for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
      if (Lower(PathToUtf8(it->path().filename())) == Lower(part)) {
        q = it->path();
        break;
      }
    }
    if (q.empty()) return {};
    p = q;
  }
  return p;
}

// A path as the player's system writes it.
std::string Shown(std::string p) {
#ifdef _WIN32
  std::replace(p.begin(), p.end(), '/', '\\');
#endif
  return p;
}

// "a", "a and b", "a, b and c".
std::string Join(const std::vector<std::string>& parts) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) out += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + parts[i];
  return out;
}

// At most three files by name, then "and N more files".
std::string Files(const std::vector<std::string>& paths) {
  std::vector<std::string> some;
  const size_t named = paths.size() <= 3 ? paths.size() : 2;
  for (size_t i = 0; i < named; ++i) some.push_back(Shown(paths[i]));
  if (paths.size() > named) some.push_back(std::to_string(paths.size() - named) + " more files");
  return Join(some);
}

fs::path FolderOf(const InventorySource& row, const Layout& layout) {
  if (row.kind == "disc") return layout.paths.game;
  if (row.kind == "title_update") return layout.paths.update;
  return ContentStore(layout) / "00000002" / PathFromUtf8(row.file_name);
}

// "Disc 1", "the Title Update", "the November Speed Pack".
std::string NameOf(const InventorySource& row, bool with_the) {
  if (row.kind == "disc") return "Disc 1";
  const std::string name = row.kind == "title_update" ? "Title Update" : row.display_name;
  return (with_the ? "the " : "") + name;
}

const char* FaultWord(Fm4FileFault f) {
  switch (f) {
    case Fm4FileFault::kMissing: return "missing";
    case Fm4FileFault::kChanged: return "different";
    case Fm4FileFault::kNotOriginal: return "not an original file";
    case Fm4FileFault::kUnreadable: return "can't be read";
  }
  return "";
}

}  // namespace

void Fm4FileReport::Add(const Fm4FileReport& other) {
  problems.insert(problems.end(), other.problems.begin(), other.problems.end());
  // (the rows lie in one array, in inventory order)
  auto key = [](const Fm4FileProblem& p) { return std::make_pair(p.src, Lower(p.path)); };
  std::stable_sort(problems.begin(), problems.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
  problems.erase(std::unique(problems.begin(), problems.end(), [&](const auto& a, const auto& b) { return key(a) == key(b); }),
                 problems.end());
  for (const InventorySource* s : other.no_list) {
    if (std::find(no_list.begin(), no_list.end(), s) == no_list.end()) no_list.push_back(s);
  }
  checked += other.checked;
}

std::vector<const InventorySource*> Fm4FileReport::Rows() const {
  std::vector<const InventorySource*> rows;
  for (const Fm4FileProblem& p : problems) {
    if (std::find(rows.begin(), rows.end(), p.src) == rows.end()) rows.push_back(p.src);
  }
  return rows;
}

Fm4Reads LoadFm4Reads(const fs::path& folder, const std::vector<std::string>& names) {
  Fm4Reads out;
  for (const std::string& name : names) {
    std::error_code ec;
    for (fs::directory_iterator it(folder / PathFromUtf8(name), ec), end; !ec && it != end; it.increment(ec)) {
      std::ifstream f(it->path(), std::ios::binary);
      for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find('\t') != std::string::npos) out.insert(line);
      }
    }
  }
  return out;
}

Fm4FileChecker::Fm4FileChecker(const Inventory& inv, const Layout& layout) {
  std::error_code ec;
  for (const InventorySource& s : inv.sources) {
    if (s.game != "fm4") continue;
    order_.push_back(&s);
    if (s.id == "fm4.disc1") {
      game_.src = &s;
      game_.folder = layout.paths.game;
      AddFiles(game_.any, s.files);
      if (const InventorySource* own = InstalledDisc1Edition(inv, layout)) AddFiles(game_.own, own->files);
    } else if (s.id == "fm4.tu8") {
      update_.src = &s;
      update_.folder = layout.paths.update;
      AddFiles(update_.any, s.files);
      // which update it is, by the version its default.xexp makes
      XexPatchInfo patch;
      if (ReadXexPatchInfo(layout.paths.update / "default.xexp", patch)) {
        const std::string version = XexVersionText(patch.target_version);
        const InventorySource* own = version == "0.0.4.8" ? &s : nullptr;
        for (const InventorySource& e : inv.editions) {
          if (e.edition_of == s.id && e.kind == "title_update" && e.version == version) own = &e;
        }
        if (own) AddFiles(update_.own, own->files);
      }
    } else if ((s.kind == "disc2_pack" || s.kind == "dlc") && !s.file_name.empty()) {
      Place& p = packs_[Lower(s.file_name)];
      p.src = &s;
      p.folder = FolderOf(s, layout);
      if (!fs::is_directory(LongPath(p.folder), ec)) p.folder.clear();  // not installed
      AddFiles(p.own, s.files);
      for (const PackRelease& r : s.other_releases) AddFiles(p.own, r.files);
      p.any = p.own;
    }
  }
  for (const InventorySource& e : inv.editions) {
    if (e.edition_of == "fm4.disc1") AddFiles(game_.any, e.files);
    if (e.edition_of == "fm4.tu8") AddFiles(update_.any, e.files);
  }
  // The update's .xexp files are kept beside Disc 1's executables too (install.cpp).
  for (const auto& [path, files] : update_.any) {
    if (path.size() > 5 && path.compare(path.size() - 5, 5, ".xexp") == 0) {
      std::vector<PackFile>& to = game_.any[path];
      to.insert(to.end(), files.begin(), files.end());
    }
  }
}

const Fm4FileChecker::Place* Fm4FileChecker::PlaceOf(const std::string& place, std::string& path) const {
  if (place == "game") return game_.src ? &game_ : nullptr;
  if (place == "update") return update_.src ? &update_ : nullptr;
  if (place != "store") return nullptr;
  const size_t slash = path.find('/');
  if (slash == std::string::npos) return nullptr;
  const auto it = packs_.find(Lower(path.substr(0, slash)));
  if (it == packs_.end() || it->second.folder.empty()) return nullptr;
  path.erase(0, slash + 1);
  return &it->second;
}

Fm4FileChecker::Result Fm4FileChecker::Look(const Place& place, const std::string& path) const {
  Result r;
  r.path = path;
  const std::string low = Lower(path);
  const auto own = place.own.find(low), any = place.any.find(low);
  // the path as the disc writes it, for the message
  if (own != place.own.end()) r.path = own->second.front().path;
  else if (any != place.any.end()) r.path = any->second.front().path;
  std::error_code ec;
  const fs::path file = FindIn(place.folder, path);
  if (file.empty()) {
    // Looked for and not there: a fault only when it is one of the installed edition's own files (a conversion also looks
    // for files FM4 never had).
    if (own != place.own.end()) r.verdict = Verdict::kProblem, r.fault = Fm4FileFault::kMissing;
    return r;
  }
  if (!fs::is_regular_file(file, ec)) return r;  // a folder
  const uint64_t size = fs::file_size(file, ec);
  if (any != place.any.end()) {
    const std::vector<PackFile>& originals = any->second;
    if (std::any_of(originals.begin(), originals.end(), [&](const PackFile& f) { return f.size == size; })) {
      const std::string sha = HashFile(file, {});
      if (sha.empty()) {
        r.verdict = Verdict::kProblem, r.fault = Fm4FileFault::kUnreadable;
        return r;
      }
      if (std::any_of(originals.begin(), originals.end(),
                      [&](const PackFile& f) { return f.size == size && Lower(f.sha1) == sha; })) {
        return r;  // an original: the installed edition's or another's
      }
    }
  }
  if (place.own.empty()) {
    r.verdict = Verdict::kNoList;
    return r;
  }
  r.verdict = Verdict::kProblem;
  r.fault = any != place.any.end() ? Fm4FileFault::kChanged : Fm4FileFault::kNotOriginal;
  return r;
}

Fm4FileReport Fm4FileChecker::Run(const std::vector<std::pair<const Place*, std::string>>& files, int jobs,
                                  const std::atomic<bool>* stop) {
  std::vector<Result> results(files.size());
  std::atomic<size_t> next{0};
  auto work = [&] {
    for (size_t i; (i = next.fetch_add(1)) < files.size();) {
      if (stop && *stop) return;
      const std::pair<const Place*, std::string> key{files[i].first, Lower(files[i].second)};
      {
        std::lock_guard<std::mutex> lock(mu_);
        if (const auto it = known_.find(key); it != known_.end()) {
          results[i] = it->second;
          continue;
        }
      }
      results[i] = Look(*files[i].first, files[i].second);
      std::lock_guard<std::mutex> lock(mu_);
      known_[key] = results[i];
    }
  };
  std::vector<std::thread> threads;
  const size_t n = std::min<size_t>(files.size(), size_t(std::max(1, jobs)));
  for (size_t i = 1; i < n; ++i) threads.emplace_back(work);
  work();
  for (std::thread& t : threads) t.join();

  Fm4FileReport report;
  report.checked = files.size();
  std::set<std::pair<const InventorySource*, std::string>> said;
  for (const InventorySource* src : order_) {
    for (size_t i = 0; i < files.size(); ++i) {
      if (files[i].first->src != src) continue;
      const Result& r = results[i];
      if (r.verdict == Verdict::kNoList && (report.no_list.empty() || report.no_list.back() != src)) report.no_list.push_back(src);
      if (r.verdict != Verdict::kProblem || !said.insert({src, Lower(r.path)}).second) continue;
      report.problems.push_back({src, r.fault, r.path});
    }
  }
  return report;
}

Fm4FileReport Fm4FileChecker::Check(const Fm4Reads& reads, int jobs, const std::atomic<bool>* stop) {
  std::vector<std::pair<const Place*, std::string>> files;
  for (const std::string& line : reads) {
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    std::string path = line.substr(tab + 1);
    if (const Place* p = PlaceOf(line.substr(0, tab), path); p && !path.empty()) files.push_back({p, path});
  }
  return Run(files, jobs, stop);
}

Fm4FileReport Fm4FileChecker::CheckPack(const InventorySource& pack, int jobs, const std::atomic<bool>* stop) {
  const auto it = packs_.find(Lower(pack.file_name));
  if (it == packs_.end() || it->second.folder.empty()) return {};
  const Place& p = it->second;
  std::set<std::string> listed;
  std::vector<std::pair<const Place*, std::string>> files;
  for (const auto& [low, f] : p.own) {
    listed.insert(low);
    files.push_back({&p, f.front().path});
  }
  std::error_code ec;
  const fs::path root = LongPath(p.folder);
  for (fs::recursive_directory_iterator f(root, ec), end; !ec && f != end; f.increment(ec)) {
    std::error_code fec;
    if (!f->is_regular_file(fec)) continue;
    std::string rel = PathToUtf8(f->path().lexically_relative(root));
    std::replace(rel.begin(), rel.end(), '\\', '/');
    if (!listed.count(Lower(rel))) files.push_back({&p, rel});
  }
  return Run(files, jobs, stop);
}

std::string RestoreFm4Text(const std::vector<const InventorySource*>& rows, const Layout& layout, const std::string& after) {
  std::vector<std::string> folders, names, needs;
  for (const InventorySource* row : rows) {
    folders.push_back(DisplayPath(FolderOf(*row, layout)));
    // what it installs from, wanted again once the folder is gone
    const bool disc = row->kind == "disc" || row->kind == "disc2_pack";
    const std::string need = disc ? std::string("your Forza Motorsport 4 disc files") : NameOf(*row, true) + "'s file";
    if (std::find(needs.begin(), needs.end(), need) == needs.end()) needs.push_back(need);
    const std::string name = row->kind == "disc2_pack" ? std::string("Disc 2") : NameOf(*row, true);  // Disc 2 installs its packs
    if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
  }
  if (rows.empty()) return {};
  return "You'll need " + Join(needs) + " again. To restore the original files, close Setup and delete the " + (folders.size() == 1 ? "folder " : "folders ") +
         Join(folders) + ". Open Setup again and install " + Join(names) + (after.empty() ? "" : ", then " + after) + ".";
}

std::string Fm4FilesText(const Fm4FileReport& report) {
  std::string text;
  for (const InventorySource* row : report.Rows()) {
    std::vector<std::string> what;
    auto add = [&](Fm4FileFault fault, const char* one, const char* many) {
      std::vector<std::string> paths;
      for (const Fm4FileProblem& p : report.problems) {
        if (p.src == row && p.fault == fault) paths.push_back(p.path);
      }
      if (!paths.empty()) what.push_back(Files(paths) + (paths.size() == 1 ? one : many));
    };
    add(Fm4FileFault::kMissing, " is missing", " are missing");
    add(Fm4FileFault::kChanged, " was changed or is damaged", " were changed or are damaged");
    add(Fm4FileFault::kNotOriginal, " isn't one of its original files", " aren't its original files");
    add(Fm4FileFault::kUnreadable, " can't be read", " can't be read");
    std::string s = "In your installed " + NameOf(*row, false) + ", ";
    for (size_t i = 0; i < what.size(); ++i) s += (i ? "; " : "") + what[i];
    text += (text.empty() ? "" : " ") + s + ".";
  }
  return text;
}

std::string Fm4FilesDetails(const Fm4FileReport& report) {
  std::string s;
  for (const Fm4FileProblem& p : report.problems) {
    s += p.src->display_name + ": " + FaultWord(p.fault) + ": " + Shown(p.path) + "\n";
  }
  for (const InventorySource* row : report.no_list) s += row->display_name + ": no list of its original files, not checked\n";
  return s;
}

std::string CareerPacksNotice(const Inventory& inv, const Layout& layout, const std::set<std::string>& packages, int jobs,
                              Fm4FileReport* found) {
  if (packages.empty()) return {};
  Fm4FileChecker checker(inv, layout);
  std::string text;
  std::vector<std::string> unexplained;
  for (const std::string& package : packages) {
    const std::string low = Lower(package);
    const InventorySource* pack = nullptr;
    for (const InventorySource& s : inv.sources) {
      if (s.game == "fm4" && (s.kind == "disc2_pack" || s.kind == "dlc") && Lower(s.file_name) == low) pack = &s;
    }
    if (pack) {
      const Fm4FileReport report = checker.CheckPack(*pack, jobs);
      if (!report.problems.empty()) {
        if (found) found->Add(report);
        text += (text.empty() ? "" : " ") + std::string("The cars of the ") + pack->display_name +
                " were left out of the career races. " + Fm4FilesText(report);
        continue;
      }
    }
    std::string name = pack ? "the " + pack->display_name : package;
    for (const InventoryPort& p : inv.ports) {
      if (Lower(p.package) == low) name = "the " + p.name;
    }
    unexplained.push_back(name);
  }
  if (!unexplained.empty()) {
    text += (text.empty() ? "" : " ") + std::string("Setup left ") + Join(unexplained) +
            " out of the career races, because a file couldn't be used.";
  }
  return text;
}

}  // namespace fm4setup
