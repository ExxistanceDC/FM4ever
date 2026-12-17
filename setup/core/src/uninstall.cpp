// FM4ever Setup: the uninstaller (see uninstall.h).
#include "fm4setup/uninstall.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <map>

#include "fm4setup/desktop_entry.h"
#include "fm4setup/packs_move.h"
#include "fm4setup/save360.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool IsHex16(const std::string& s) {
  if (s.size() != 16) return false;
  return std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

// A profile's folder in the content root: <user>\<XUID>\ (not the shared 0000000000000000).
bool IsProfileFolder(const fs::directory_entry& e) {
  std::error_code ec;
  const std::string n = PathToUtf8(e.path().filename());
  return e.is_directory(ec) && IsHex16(n) && n != "0000000000000000";
}

// FM4ever's own files at the top of the game folder: its programs, their DLLs, settings, notices.
bool IsOwnFile(const std::string& name) {
  const std::string n = Lower(name);
  const std::string ext = PathToUtf8(PathFromUtf8(n).extension());
  static const char* kNames[] = {"inventory.json", "third-party-notices.txt", "portable.txt", "imgui.ini",
                                 "fm4-run.log", "license.txt", "license.md", "readme.txt",
                                 "release.json", "release.json.sig", "gamecode.stamp"};
  for (const char* k : kNames) {
    if (n == k) return true;
  }
  if (ext == ".dll" || ext == ".pdb") return true;
  if (ext == ".fm4old") return true;  // a file the update renamed aside, FM4ever-Setup.exe.fm4old
  if (n.rfind("fm4ever", 0) == 0 && ext == ".exe") return true;        // FM4ever.exe, FM4ever-Setup(.old).exe
  if (n.rfind("fm4", 0) == 0 && (ext == ".toml" || ext == ".bak" || ext == ".log" || ext == ".csv" ||
                                 n.find(".toml") != std::string::npos)) {
    return true;  // fm4.toml, fm4.user.toml(.bak), fm4_*.log
  }
#ifndef _WIN32
  // Linux: the programs have no extension, the libraries are .so, and the start scripts .sh.
  if (n == "fm4ever" || n == "fm4ever-setup" || n == "fm4ever-setup.old") return true;
  if (ext == ".so") return true;
  if (n.rfind("fm4ever", 0) == 0 && ext == ".sh") return true;
  if (n == "readme-linux.txt") return true;
#endif
  return false;
}

// A symbolic link, or on Windows a junction (the car converter's link to the installed game):
// removed itself, never followed.
bool IsLink(const fs::directory_entry& e) {
  std::error_code ec;
  const fs::file_type t = e.symlink_status(ec).type();
#ifdef _MSC_VER
  if (t == fs::file_type::junction) return true;
#endif
  return t == fs::file_type::symlink;
}

void AddPart(std::vector<UninstallPart>& parts, uint64_t& total, std::string what, const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec)) return;
  UninstallPart p;
  p.what = std::move(what);
  p.path = path;
  std::tie(p.bytes, p.files) = TreeSize(path);
  total += p.bytes;
  parts.push_back(std::move(p));
}

// The saves under a content root: one part per profile, named by its gamertag.
void AddProfiles(const UninstallPlan& plan, const Layout& layout, std::vector<UninstallPart>& parts, uint64_t& total) {
  std::map<uint64_t, std::string> names;
  for (const auto& [xuid, tag] : SavedProfiles(layout)) names[xuid] = tag;
  const fs::path toml = plan.exe_dir / "fm4.user.toml";
  const uint64_t play = ReadPlayProfile(toml);
  if (play && names[play].empty()) names[play] = ReadPlayGamertag(toml);
  std::error_code ec;
  std::vector<fs::directory_entry> entries;
  for (fs::directory_iterator it(layout.paths.user, ec), end; !ec && it != end; it.increment(ec)) entries.push_back(*it);
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path() < b.path(); });
  for (const fs::directory_entry& e : entries) {
    if (!IsProfileFolder(e)) continue;
    uint64_t xuid = 0;
    try {
      xuid = std::stoull(PathToUtf8(e.path().filename()), nullptr, 16);
    } catch (...) {
    }
    std::string tag = names.count(xuid) ? names[xuid] : std::string();
    if (xuid == kDefaultXuid && tag.empty()) tag = "the default profile";
    AddPart(parts, total, "Profile " + (tag.empty() ? PathToUtf8(e.path().filename()) : tag), e.path());
  }
}

}  // namespace

bool PathInside(const fs::path& path, const fs::path& folder) {
  if (path.empty() || folder.empty()) return false;
  const fs::path rel = path.lexically_normal().lexically_relative(folder.lexically_normal());
  return !rel.empty() && rel != "." && *rel.begin() != "..";
}

fs::path SavesCopyPath(const UninstallPlan& plan, const fs::path& part) {
  auto below = [&](const fs::path& folder) -> fs::path {
    if (!PathInside(part, folder)) return {};
    return part.lexically_normal().lexically_relative(folder.lexically_normal());
  };
  if (fs::path rel = below(plan.data_root); !rel.empty()) return rel;
  if (fs::path rel = below(plan.exe_dir); !rel.empty()) return plan.portable ? rel : fs::path("Program folder") / rel;
  return {};
}

std::pair<uint64_t, uint64_t> TreeSize(const fs::path& shown) {
  const fs::path path = LongPath(shown);  // installed packs go past MAX_PATH in a deep install
  std::error_code ec;
  if (fs::is_regular_file(path, ec)) return {fs::file_size(path, ec), 1};
  uint64_t bytes = 0, files = 0;
  for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2)) {
      bytes += it->file_size(e2);
      ++files;
    }
  }
  return {bytes, files};
}

UninstallPlan PlanUninstall(const Layout& layout) {
  UninstallPlan plan;
  plan.portable = layout.paths.portable;
  plan.exe_dir = layout.exe_dir;
  plan.data_root = layout.paths.data_root;
  if (layout.from_config || layout.user_override) {
    plan.refused =
        "This is a development copy: its folders are set by hand, so setup can't tell what to remove. "
        "Remove it yourself.";
    return plan;
  }
  std::error_code ec;
  const fs::path exe_dir = layout.exe_dir;
  if (!layout.content_setting.empty() &&
      PacksFolder(layout).lexically_normal() != layout.paths.user.lexically_normal()) {
    plan.packs_folder = PacksFolder(layout);
  }
  // The game folder: FM4ever's entries by name.
  std::vector<fs::directory_entry> top;
  for (fs::directory_iterator it(exe_dir, ec), end; !ec && it != end; it.increment(ec)) top.push_back(*it);
  std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.path() < b.path(); });
  AddPart(plan.remove, plan.remove_bytes, "Game (Disc 1)", layout.paths.game);
  AddPart(plan.remove, plan.remove_bytes, "Title Update", layout.paths.update);
  uint64_t prog_bytes = 0, prog_files = 0;
  std::vector<fs::path> prog;
  for (const fs::directory_entry& e : top) {
    const std::string name = PathToUtf8(e.path().filename());
    const std::string n = Lower(name);
    std::error_code e2;
    if (e.is_directory(e2)) {
      if (n == "game" || n == "update" || n == "logs" || n == "screenshots" || n == "benchmarks") continue;
      // The packs kept next to the game files: planned below with the packs folder.
      if (!plan.packs_folder.empty() && e.path().lexically_normal() == plan.packs_folder.lexically_normal()) continue;
      // The arcade folder (setup makes it, CreateArcadeFolder): empty, it goes with the program folder (RunUninstall,
      // only when still empty then); with anything in it (the player's ROM zips) it is left and named, as before.
      if (n == "arcade" && fs::is_empty(e.path(), e2) && !e2) continue;
      bool program_folder = n == "bin" || n == "python" || n == "convert" || n == "gamebuild" || n == "benchmark" ||
                            n == "art" || n == ".fm4update";
      // what an install of Disc 1 or the update left when it stopped (game.setup-staging, update.setup-old, ...)
      program_folder = program_folder || n.rfind("game.setup-", 0) == 0 || n.rfind("update.setup-", 0) == 0;
#ifndef _WIN32
      program_folder = program_folder || n == "fonts";  // setup's own fonts (Linux has no Segoe UI / Bahnschrift)
#endif
      if (program_folder) {
        // the program's DLLs and data files, the game code among them (fm4setup::BinFolder); the car
        // converter setup brings: its Python and scripts, with the programs; what it
        // builds the game code with, its generated code and objects included; RUN
        // BENCHMARK's shipped replay (fm4_benchmark_replays); the shipped wide art
        // (fm4_wide_art_dir, the pictures wide_art.cpp loads); and an update's staging folder
        prog.push_back(e.path());
        prog_bytes += TreeSize(e.path()).first;
        continue;
      }
      // Below, with the saves' folder; backups\ is the game's save backups (the content root's sibling,
      // fm4\src\app\save_backup.h), so it goes with the saves; dlss\ (the player's DLSS file) below.
      if (plan.portable && (n == "cache" || n == "user" || n == "backups" || n == "dlss")) continue;
      plan.others.push_back(e.path());
    } else if (IsOwnFile(name)) {
      prog.push_back(e.path());
      prog_bytes += e.file_size(e2);
      ++prog_files;
    } else {
      plan.others.push_back(e.path());
    }
  }
  // The programs as one line (the folder), each file removed by name.
  for (const fs::path& p : prog) {
    UninstallPart part;
    part.what = "FM4ever's programs";
    part.path = p;
    std::tie(part.bytes, part.files) = TreeSize(p);
    plan.remove.push_back(part);
  }
  plan.remove_bytes += prog_bytes;
  (void)prog_files;
  if (!plan.portable) AddPart(plan.remove, plan.remove_bytes, "Logs", exe_dir / "logs");  // an empty one (finding 11)

  // The saves' folder: the shared content store (packs), caches, setup's notes; the profiles are saves.
  const fs::path user = layout.paths.user;
  std::vector<fs::directory_entry> users;
  for (fs::directory_iterator it(user, ec), end; !ec && it != end; it.increment(ec)) users.push_back(*it);
  std::sort(users.begin(), users.end(), [](const auto& a, const auto& b) { return a.path() < b.path(); });
  for (const fs::directory_entry& e : users) {
    if (IsProfileFolder(e)) continue;
    const std::string n = Lower(PathToUtf8(e.path().filename()));
    if (n == "achievements") continue;  // saved with the profiles (the game backs them up together)
    const char* what = n == "0000000000000000"  ? "Installed optional content"
                       : n == "fm4_installed"   ? "Installed optional content"
                       // which revision of each converted pack setup installed: goes with them
                       : n == "fm4_ports.json"  ? "Installed optional content"
                       // made from the ported cars at their install, so they go with them: their paint names
                       // (PROFILE_TABLE) and their names cache (kNamesCache, setup_app.cpp)
                       : n == "fm4_port_paints.tsv" || n == "fm4_ported_names.json" ? "Installed optional content"
                       : n == "guest_cache"     ? "Game cache"
                       : n == "fm4_setup_staging" || n == "fm4_convert" ? "Unfinished install"
                                                  : "Other game data";
    AddPart(plan.remove, plan.remove_bytes, what, e.path());
  }
  // The packs folder the player moved them to: only FM4ever's own entries there, by name.
  if (!plan.packs_folder.empty()) {
    for (const std::string& n : PacksEntries()) {
      AddPart(plan.remove, plan.remove_bytes, "Installed optional content", plan.packs_folder / n);
    }
    for (const std::string& n : PacksStagingEntries()) {
      AddPart(plan.remove, plan.remove_bytes, "Unfinished install", plan.packs_folder / n);
    }
  }
  AddPart(plan.remove, plan.remove_bytes, "Shader cache", layout.paths.cache);
  AddPart(plan.remove, plan.remove_bytes, "Logs", layout.paths.logs);
  // The DLSS file the player added (setup's DLSS line copied it in, from NVIDIA's download):
  // the data root's own dlss\, never a folder fm4_dlss_dir names (that one is the player's).
  AddPart(plan.remove, plan.remove_bytes, "Your DLSS file", layout.paths.data_root / "dlss");
  if (!plan.portable) {
    // %LOCALAPPDATA%\FM4ever is FM4ever's: whatever else is at its top goes too. Not the program folder when it is
    // in there (the Linux AppImage's normal install, ~/.local/share/FM4ever/program): it is planned above.
    for (fs::directory_iterator it(plan.data_root, ec), end; !ec && it != end; it.increment(ec)) {
      const std::string n = Lower(PathToUtf8(it->path().filename()));
      if (n == "user" || n == "cache" || n == "logs" || n == "backups" || n == "screenshots" || n == "dlss") continue;
      std::error_code e2;
      if (fs::equivalent(it->path(), exe_dir, e2)) continue;
      AddPart(plan.remove, plan.remove_bytes, "Other game data", it->path());
    }
  }

#ifndef _WIN32
  // The app menu's entries and icon that point at this install (desktop_entry.h).
  for (const fs::path& f : MenuEntriesFor(exe_dir, XdgDataHome())) AddPart(plan.remove, plan.remove_bytes, "Menu entries", f);
#endif

  AddProfiles(plan, layout, plan.saves, plan.saves_bytes);
  // The game's own save backups (fm4_save_backups, at each launch) and the achievements are saves too:
  // kept, copied out or deleted with them.
  AddPart(plan.saves, plan.saves_bytes, "Achievements", user / "achievements");
  AddPart(plan.saves, plan.saves_bytes, "Save backups", user.parent_path() / "backups");
  // Screenshots: a normal install's in
  // %LOCALAPPDATA%\FM4ever\screenshots, older ones beside the exe.
  AddPart(plan.saves, plan.saves_bytes, "Screenshots", exe_dir / "screenshots");
  if (!plan.portable && plan.data_root != exe_dir) {
    AddPart(plan.saves, plan.saves_bytes, "Screenshots", plan.data_root / "screenshots");
  }
  // RUN BENCHMARK's results (fm4_benchmark_dir, next to the exe): the player's, kept with the saves.
  AddPart(plan.saves, plan.saves_bytes, "Benchmark results", exe_dir / "benchmarks");
  return plan;
}

fs::path DefaultSavesCopyFolder() {
  fs::path docs;
#ifdef _WIN32
  PWSTR p = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)) && p) docs = p;
  if (p) CoTaskMemFree(p);
#else
  if (const char* h = std::getenv("HOME")) docs = fs::path(h) / "Documents";
#endif
  if (docs.empty()) docs = NormalDataRoot().parent_path();
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  char stamp[32];
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M", &local);
  fs::path out = docs / "FM4ever saves" / stamp;
  std::error_code ec;
  for (int n = 2; fs::exists(out, ec); ++n) out = docs / "FM4ever saves" / (std::string(stamp) + " (" + std::to_string(n) + ")");
  return out;
}

namespace {

bool LoadedHere(const fs::path& file) {
#ifdef _WIN32
  return GetModuleHandleW(file.c_str()) != nullptr;
#else
  (void)file;
  return false;
#endif
}

std::string Why(const std::error_code& ec) {
#ifdef _WIN32
  if (ec.value() == ERROR_SHARING_VIOLATION || ec.value() == ERROR_LOCK_VIOLATION) return "in use by another program";
  if (ec.value() == ERROR_ACCESS_DENIED) return "access denied (in use, or Windows doesn't allow it)";
#endif
  return ec.message();
}

struct Remover {
  const fs::path& exe_path;
  UninstallResult& result;
  UninstallProgress& prog;
  const std::function<void(const UninstallProgress&)>& report;
  uint64_t last_report = 0;

  // io: the file as RemoveTree found it (\\?\); its plain form is what is reported and compared.
  void RemoveFile(const fs::path& io, uint64_t size) {
    const fs::path f = PathFromUtf8(DisplayPath(io));
    std::error_code ec;
    if (!fs::remove(io, ec) && ec) {
      // A read-only file: clear the attribute and try again.
      std::error_code e2;
      fs::permissions(io, fs::perms::owner_write, fs::perm_options::add, e2);
      ec.clear();
      fs::remove(io, ec);
    }
    if (ec) {
      std::error_code e3;
      if (fs::equivalent(f, exe_path, e3) || LoadedHere(f)) {
        result.deferred.push_back(f);
      } else {
        result.left.emplace_back(f, Why(ec));
      }
    } else {
      result.freed += size;
    }
    prog.done += size;
    prog.current = f;
    if (report && (prog.done - last_report > (64ull << 20) || size == 0)) {
      last_report = prog.done;
      report(prog);
    }
  }

  // Files first, then the folders bottom up (a folder that keeps a file that could not go stays).
  void RemoveTree(const fs::path& shown) {
    const fs::path path = LongPath(shown);  // installed packs go past MAX_PATH in a deep install
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (ec || !fs::exists(st)) return;
    if (!fs::is_directory(st)) {
      RemoveFile(path, fs::file_size(path, ec));
      return;
    }
    std::vector<fs::path> dirs{path};
    std::vector<std::pair<fs::path, uint64_t>> files;
    for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code e2;
      if (IsLink(*it)) {
        files.emplace_back(it->path(), 0);  // the link itself, never what it points at
        it.disable_recursion_pending();
      } else if (it->is_directory(e2)) {
        dirs.push_back(it->path());
      } else {
        files.emplace_back(it->path(), it->file_size(e2));
      }
    }
    for (const auto& [f, size] : files) RemoveFile(f, size);
    std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) {
      return a.native().size() > b.native().size();
    });
    for (const fs::path& d : dirs) {
      std::error_code e2;
      if (fs::is_empty(d, e2)) fs::remove(d, e2);
    }
  }
};

// Copies one file; false + why. The copy's size must be the original's.
bool CopyOneFile(const fs::path& from, const fs::path& to, uint64_t& size, std::string* error) {
  std::error_code ec;
  if (!fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec)) {
    *error = PathToUtf8(from) + ": " + ec.message();
    return false;
  }
  size = fs::file_size(from, ec);
  std::error_code e2;
  if (ec || fs::file_size(to, e2) != size || e2) {
    *error = PathToUtf8(to) + ": the copy is not the size of the original";
    return false;
  }
  return true;
}

// Copies a tree (or a file) to dest; false + why on the first failure.
bool CopyTree(const fs::path& from, const fs::path& dest, UninstallProgress& prog,
              const std::function<void(const UninstallProgress&)>& report, std::string* error) {
  std::error_code ec;
  uint64_t size = 0;
  if (fs::is_regular_file(from, ec)) {
    fs::create_directories(dest.parent_path(), ec);
    if (!CopyOneFile(from, dest, size, error)) return false;
    prog.done += size;
    return true;
  }
  fs::create_directories(dest, ec);
  if (ec) {
    *error = PathToUtf8(dest) + ": " + ec.message();
    return false;
  }
  for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path to = dest / it->path().lexically_relative(from);
    std::error_code e2;
    if (it->is_directory(e2)) {
      fs::create_directories(to, e2);
    } else if (it->is_regular_file(e2)) {
      if (!CopyOneFile(it->path(), to, size, error)) return false;
      prog.done += size;
      prog.current = it->path();
      if (report) report(prog);
    }
    if (e2) {
      *error = PathToUtf8(it->path()) + ": " + e2.message();
      return false;
    }
  }
  if (ec) {
    *error = PathToUtf8(from) + ": " + ec.message();
    return false;
  }
  return true;
}

}  // namespace

UninstallResult RunUninstall(const UninstallPlan& plan, SavesChoice saves, const fs::path& copy_to,
                             const fs::path& exe_path, const std::function<void(const UninstallProgress&)>& progress) {
  UninstallResult result;
  if (!plan.refused.empty()) {
    result.error = plan.refused;
    return result;
  }
  UninstallProgress prog;
  if (saves == SavesChoice::kCopyOut && !plan.saves.empty()) {
    // The saves first, each part checked by its files and bytes: a failed copy removes nothing. Never into the
    // folders that go.
    prog.phase = "copying your saves";
    prog.total = plan.saves_bytes;
    std::string error;
    if (copy_to.empty() || !copy_to.is_absolute() || copy_to.lexically_normal() == plan.exe_dir.lexically_normal() ||
        copy_to.lexically_normal() == plan.data_root.lexically_normal() || PathInside(copy_to, plan.exe_dir) ||
        PathInside(copy_to, plan.data_root)) {
      result.error = "Your saves could not be copied, so nothing was removed. Choose a folder outside FM4ever's folders.";
      result.detail = "copy to: " + PathToUtf8(copy_to);
      return result;
    }
    for (const UninstallPart& p : plan.saves) {
      const fs::path rel = SavesCopyPath(plan, p.path);
      if (rel.empty()) {
        result.error = "Your saves could not be copied, so nothing was removed.";
        result.detail = PathToUtf8(p.path) + " is in neither of the install's folders";
        return result;
      }
      const fs::path dest = copy_to / rel;
      if (!CopyTree(p.path, dest, prog, progress, &error)) {
        result.error = "Your saves could not be copied, so nothing was removed. Check there is space in Documents.";
        result.detail = error;
        return result;
      }
      const auto [from_bytes, from_files] = TreeSize(p.path);
      const auto [to_bytes, to_files] = TreeSize(dest);
      if (to_bytes < from_bytes || to_files < from_files) {
        result.error = "Your saves could not be copied completely, so nothing was removed.";
        result.detail = "the copy in " + PathToUtf8(dest) + " has " + std::to_string(to_files) + " files, " +
                        std::to_string(to_bytes) + " bytes; the saves " + std::to_string(from_files) + ", " +
                        std::to_string(from_bytes);
        return result;
      }
    }
    const fs::path toml = plan.exe_dir / "fm4.user.toml";  // the profile it plays as, and the settings
    std::error_code ec;
    if (fs::exists(toml, ec)) CopyTree(toml, copy_to / "fm4.user.toml", prog, progress, &error);
    if (TreeSize(copy_to).first < plan.saves_bytes) {
      result.error = "Your saves could not be copied completely, so nothing was removed.";
      result.detail = "the copy in " + PathToUtf8(copy_to) + " is smaller than the saves";
      return result;
    }
    result.saves_copied_to = copy_to;
  }
  prog.phase = "removing";
  prog.done = 0;
  prog.total = plan.remove_bytes + (saves == SavesChoice::kKeep ? 0 : plan.saves_bytes);
  Remover r{exe_path, result, prog, progress};
  for (const UninstallPart& p : plan.remove) r.RemoveTree(p.path);
  if (saves != SavesChoice::kKeep) {
    for (const UninstallPart& p : plan.saves) r.RemoveTree(p.path);
  }
  // The folders themselves, when nothing is left in them (now, or after this program exits).
  // The arcade folder setup made, when still empty (fs::remove takes no folder with anything in it: never a ROM zip).
  {
    std::error_code ec;
    const fs::path arcade = plan.exe_dir / "arcade";
    if (fs::is_directory(arcade, ec) && fs::is_empty(arcade, ec)) fs::remove(arcade, ec);
  }
  std::vector<fs::path> folders;
  // The packs folder, when FM4ever's entries were all that was in it.
  if (!plan.packs_folder.empty()) folders.push_back(plan.packs_folder);
  if (plan.portable || saves != SavesChoice::kKeep) {
    folders.push_back(plan.data_root / "user");
  }
  if (!plan.portable) folders.push_back(plan.data_root);
  folders.push_back(plan.exe_dir);
  // A program folder inside the data folder (the Linux AppImage's normal install) goes before it.
  if (!plan.portable && PathInside(plan.exe_dir, plan.data_root)) std::swap(folders[folders.size() - 2], folders.back());
  for (const fs::path& d : folders) {
    std::error_code ec;
    if (fs::exists(d, ec) && fs::is_empty(d, ec)) fs::remove(d, ec);
    if (fs::exists(d, ec)) result.empty_folders.push_back(d);
  }
  result.ok = true;
  if (progress) progress(prog);
  return result;
}

bool HandOffDelete(const std::vector<fs::path>& files, const std::vector<fs::path>& folders) {
  if (files.empty() && folders.empty()) return true;
#ifdef _WIN32
  // cmd.exe expands %...% even inside quotes, and a quote ends the argument: such a path is left.
  auto quoted = [](const fs::path& p, std::wstring& out) {
    const std::wstring s = p.wstring();
    if (s.find(L'%') != std::wstring::npos || s.find(L'"') != std::wstring::npos) return false;
    out += L" \"" + s + L"\"";
    return true;
  };
  wchar_t sys[MAX_PATH] = {};
  GetSystemDirectoryW(sys, MAX_PATH);
  const std::wstring exe = std::wstring(sys) + L"\\cmd.exe";
  // A wait of about two seconds (ping by its full path: PATH / PATHEXT may not find it).
  const std::wstring wait = L"\"" + std::wstring(sys) + L"\\PING.EXE\" -n 3 127.0.0.1 >nul 2>nul";
  std::wstring del;
  for (const fs::path& f : files) quoted(f, del);
  std::wstring cmd = wait;
  if (!del.empty()) {
    // Twice: the first may still meet this program's files open while it closes.
    cmd += L" & del /f /q" + del + L" 2>nul & " + wait + L" & del /f /q" + del + L" 2>nul";
  }
  for (const fs::path& d : folders) {
    std::wstring q;
    if (quoted(d, q)) cmd += L" & rmdir" + q + L" 2>nul";  // only when empty: never /s
  }
  // cmd /c drops the first and the last quote of a line that starts with one: wrap it in a pair.
  cmd = L"/d /c \"" + cmd + L"\"";
  std::wstring line = L"\"" + exe + L"\" " + cmd;
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, sys, &si, &pi)) {
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
#else
  std::error_code ec;
  for (const fs::path& f : files) fs::remove(f, ec);
  for (const fs::path& d : folders) {
    if (fs::is_empty(d, ec)) fs::remove(d, ec);
  }
  return true;
#endif
}

}  // namespace fm4setup
