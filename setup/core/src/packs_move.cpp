// FM4ever Setup: the packs folder and moving it; see packs_move.h.
#include "fm4setup/packs_move.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <thread>

#include "fm4setup/install.h"
#include "fm4setup/jobs.h"
#include "fm4setup/music_folder.h"  // TomlString
#include "fm4setup/save360.h"       // SetUserSetting

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pwd.h>
#include <unistd.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr const char* kMoveSuffix = ".fm4move";
// Kept free on the destination's drive beyond the packs themselves.
constexpr uint64_t kSpaceMargin = 256ull << 20;

std::string SizeWords(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1000000000ull) std::snprintf(buf, sizeof(buf), "%.2f GB", double(bytes) / 1e9);
  else std::snprintf(buf, sizeof(buf), "%.0f MB", double(bytes) / 1e6);
  return buf;
}

// Two folders as written, made plain (Windows: without case).
bool SamePath(const fs::path& a, const fs::path& b) {
  std::string x = DisplayPath(a.lexically_normal()), y = DisplayPath(b.lexically_normal());
  while (x.size() > 1 && (x.back() == '\\' || x.back() == '/')) x.pop_back();
  while (y.size() > 1 && (y.back() == '\\' || y.back() == '/')) y.pop_back();
#ifdef _WIN32
  for (char& c : x) c = char(std::tolower(static_cast<unsigned char>(c)));
  for (char& c : y) c = char(std::tolower(static_cast<unsigned char>(c)));
#endif
  return x == y;
}

bool Inside(const fs::path& path, const fs::path& folder) {
  if (path.empty() || folder.empty() || SamePath(path, folder)) return false;
  fs::path p = path.lexically_normal();
  while (p.has_relative_path()) {
    const fs::path up = p.parent_path();
    if (up == p) break;
    p = up;
    if (SamePath(p, folder)) return true;
  }
  return false;
}

// A symbolic link, or on Windows a junction: never followed, never copied.
bool IsLink(const fs::directory_entry& e) {
  std::error_code ec;
  const fs::file_type t = e.symlink_status(ec).type();
#ifdef _MSC_VER
  if (t == fs::file_type::junction) return true;
#endif
  return t == fs::file_type::symlink;
}

bool IsLinkPath(const fs::path& p) { return IsLink(fs::directory_entry(p)); }

// --- the journal (the user folder's fm4_packs_move.txt) ---------------------------------------------------------

struct Journal {
  std::string state;  // rename, copy, ready, switched
  std::string mode;   // rename, copy
  std::string from, to, from_setting, to_setting;
};

fs::path JournalPath(const Layout& layout) { return LongPath(layout.paths.user) / kPacksMoveJournal; }

bool WriteJournal(const Layout& layout, const Journal& j) {
  std::error_code ec;
  fs::create_directories(LongPath(layout.paths.user), ec);
  const fs::path file = JournalPath(layout);
  fs::path temp = file;
  temp += ".tmp";
  {
    std::ofstream f(temp, std::ios::binary | std::ios::trunc);
    f << "# FM4ever Setup: a move of the packs folder. Setup finishes or undoes it at its next start.\n"
      << "state=" << j.state << "\nmode=" << j.mode << "\nfrom=" << j.from << "\nto=" << j.to
      << "\nfrom_setting=" << j.from_setting << "\nto_setting=" << j.to_setting << "\n";
    f.flush();
    if (!f) return false;
  }
  fs::rename(temp, file, ec);
  return !ec;
}

bool ReadJournal(const Layout& layout, Journal* j) {
  std::ifstream f(JournalPath(layout), std::ios::binary);
  if (!f) return false;
  for (std::string line; std::getline(f, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const size_t eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
    const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "state") j->state = v;
    else if (k == "mode") j->mode = v;
    else if (k == "from") j->from = v;
    else if (k == "to") j->to = v;
    else if (k == "from_setting") j->from_setting = v;
    else if (k == "to_setting") j->to_setting = v;
  }
  return !j->state.empty() && !j->from.empty() && !j->to.empty();
}

void DropJournal(const Layout& layout) {
  std::error_code ec;
  fs::remove(JournalPath(layout), ec);
}

// --- trees ------------------------------------------------------------------------------------------------------

// Removes a file or a tree; a link inside goes itself, never what it points at. False when something stayed (*why:
// the first one).
bool RemoveTreeNoFollow(const fs::path& shown, std::string* why) {
  const fs::path path = LongPath(shown);
  std::error_code ec;
  const fs::file_status st = fs::symlink_status(path, ec);
  if (ec || !fs::exists(st)) return true;
  bool ok = true;
  auto remove_one = [&](const fs::path& p) {
    std::error_code e;
    if (!fs::remove(p, e) && e) {
      std::error_code e2;
      fs::permissions(p, fs::perms::owner_write, fs::perm_options::add, e2);
      e.clear();
      fs::remove(p, e);
    }
    if (e) {
      if (ok && why) *why = DisplayPath(p) + ": " + e.message();
      ok = false;
    }
  };
  if (!fs::is_directory(st) || IsLinkPath(path)) {
    remove_one(path);
    return ok;
  }
  std::vector<fs::path> dirs{path}, files;
  for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (IsLink(*it)) {
      files.push_back(it->path());
      it.disable_recursion_pending();
    } else if (it->is_directory(e2)) {
      dirs.push_back(it->path());
    } else {
      files.push_back(it->path());
    }
  }
  for (const fs::path& f : files) remove_one(f);
  std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) { return a.native().size() > b.native().size(); });
  for (const fs::path& d : dirs) remove_one(d);
  return ok;
}

struct TreeFile {
  fs::path rel;  // below the entry ("" for an entry that is a file)
  uint64_t size = 0;
};

// The folders and files of one entry (a file or a folder); false when a link is inside (*why names it).
bool ListEntry(const fs::path& entry, std::vector<fs::path>* dirs, std::vector<TreeFile>* files, std::string* why) {
  const fs::path io = LongPath(entry);
  std::error_code ec;
  if (IsLinkPath(io)) {
    if (why) *why = DisplayPath(entry) + " is a link";
    return false;
  }
  if (fs::is_regular_file(io, ec)) {
    files->push_back({fs::path(), uint64_t(fs::file_size(io, ec))});
    return true;
  }
  for (fs::recursive_directory_iterator it(io, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (IsLink(*it)) {
      if (why) *why = DisplayPath(it->path()) + " is a link";
      return false;
    }
    const fs::path rel = it->path().lexically_relative(io);
    if (it->is_directory(e2)) {
      dirs->push_back(rel);
    } else if (it->is_regular_file(e2)) {
      files->push_back({rel, uint64_t(it->file_size(e2))});
    }
  }
  if (ec) {
    if (why) *why = DisplayPath(entry) + ": " + ec.message();
    return false;
  }
  return true;
}

bool FolderEmpty(const fs::path& folder) {
  std::error_code ec;
  return fs::is_directory(LongPath(folder), ec) && fs::is_empty(LongPath(folder), ec);
}

// The setting's value as TOML text.
bool WriteSetting(const fs::path& user_toml, const std::string& setting, std::string* error) {
  return SetUserSetting(user_toml, kContentRootKey, TomlString(setting), error);
}

// After the switch: the old copy and setup's staging removed from the old place, then the old packs folder itself
// when it is one of its own (not the user folder, not the program folder) and empty. *warning when something stayed.
void CleanUpOld(const Layout& layout, const fs::path& from, bool remove_entries, std::string* warning) {
  std::string why;
  bool ok = true;
  if (remove_entries) {
    for (const std::string& e : PacksEntries()) ok = RemoveTreeNoFollow(from / e, &why) && ok;
  }
  for (const std::string& e : PacksStagingEntries()) ok = RemoveTreeNoFollow(from / e, &why) && ok;
  if (!SamePath(from, layout.paths.user) && !SamePath(from, layout.exe_dir) && FolderEmpty(from)) {
    std::error_code ec;
    fs::remove(LongPath(from), ec);
  }
  if (!ok && warning) {
    *warning = "The old copy of the optional content couldn't be removed completely (a file may be open in another program). "
               "Setup tries again when it next starts.";
    *warning += "\n" + why;
  }
}

// The copy's names renamed into place (<name>.fm4move -> <name>), and the store folder made when there was none to
// move (an install with nothing in it yet), so the game finds the folder. False + why when a rename failed.
bool RenameIntoPlace(const fs::path& to, std::string* why) {
  std::error_code ec;
  for (const std::string& e : PacksEntries()) {
    const fs::path staged = LongPath(to / (e + kMoveSuffix)), final_name = LongPath(to / e);
    if (!fs::exists(fs::symlink_status(staged, ec))) continue;
    // What may be in the way: an empty store folder, a paint table an older copy left (derived from the store).
    if (fs::exists(fs::symlink_status(final_name, ec))) {
      if (!RemoveTreeNoFollow(to / e, why)) return false;
    }
    fs::rename(staged, final_name, ec);
    if (ec) {
      if (why) *why = DisplayPath(staged) + ": " + ec.message();
      return false;
    }
  }
  fs::create_directories(LongPath(to / "0000000000000000"), ec);
  if (ec) {
    if (why) *why = DisplayPath(to / "0000000000000000") + ": " + ec.message();
    return false;
  }
  return true;
}

}  // namespace

std::vector<std::string> PacksEntries() { return {"0000000000000000", "fm4_port_paints.tsv"}; }

std::vector<std::string> PacksStagingEntries() { return {"fm4_setup_staging", "fm4_convert", "fm4_arcade"}; }

PacksChoice CurrentPacksChoice(const Layout& layout) {
  if (layout.content_setting.empty()) return PacksChoice::kWithSaves;
  if (SamePath(PacksFolder(layout), layout.exe_dir / kPacksNextToGame)) return PacksChoice::kNextToGame;
  return PacksChoice::kOther;
}

PacksTarget PacksTargetFor(const Layout& layout, PacksChoice choice, const fs::path& picked) {
  PacksTarget t;
  t.choice = choice;
  switch (choice) {
    case PacksChoice::kWithSaves:
      t.folder = layout.paths.user;
      break;
    case PacksChoice::kNextToGame:
      t.setting = kPacksNextToGame;
      t.folder = layout.exe_dir / kPacksNextToGame;
      break;
    case PacksChoice::kOther: {
      fs::path folder = picked.lexically_normal();
      std::error_code ec;
      const bool is_packs = PathToUtf8(folder.filename()) == kPacksFolderName || SamePath(folder, PacksFolder(layout)) ||
                            fs::is_directory(LongPath(folder) / "0000000000000000", ec);
      if (!is_packs) folder /= kPacksFolderName;
      t.folder = folder;
      t.setting = PathToUtf8(folder);
      break;
    }
  }
  return t;
}

PacksMovePlan PlanPacksMove(const Layout& layout, const PacksTarget& target) {
  PacksMovePlan plan;
  plan.from = PacksFolder(layout);
  plan.to = target.folder;
  plan.from_setting = layout.content_setting;
  plan.to_setting = target.setting;
  if (SamePath(plan.from, plan.to)) {
    plan.refused = "The optional content is already there.";
    return plan;
  }
  if (PacksFolderMissing(layout)) {
    plan.refused = "Setup can't find the optional content folder " + DisplayPath(plan.from) +
                   ". Connect the drive it is on, then try again.";
    plan.detail = DisplayPath(plan.from / "0000000000000000") + " is missing";
    return plan;
  }
  if (plan.to.empty() || !plan.to.is_absolute()) {
    plan.refused = "Pick a folder on a drive.";
    plan.detail = "destination: " + PathToUtf8(plan.to);
    return plan;
  }
  if (Inside(plan.to, plan.from / "0000000000000000") || Inside(plan.from, plan.to / "0000000000000000")) {
    plan.refused = "Pick a folder outside the optional content itself.";
    plan.detail = DisplayPath(plan.from) + " -> " + DisplayPath(plan.to);
    return plan;
  }
  std::error_code ec;
  const fs::path to_store = LongPath(plan.to / "0000000000000000");
  if (fs::exists(fs::symlink_status(to_store, ec)) && !(fs::is_directory(to_store, ec) && fs::is_empty(to_store, ec))) {
    plan.refused = "That folder already has FM4ever's optional content in it. Pick another folder.";
    plan.detail = DisplayPath(plan.to / "0000000000000000") + " is there";
    return plan;
  }
  for (const std::string& e : PacksEntries()) {
    const fs::path entry = plan.from / e;
    if (!fs::exists(fs::symlink_status(LongPath(entry), ec))) continue;
    std::vector<fs::path> dirs;
    std::vector<TreeFile> files;
    std::string why;
    if (!ListEntry(entry, &dirs, &files, &why)) {
      plan.refused = "Setup can't move the optional content: something in it can't be read.";
      plan.detail = why;
      return plan;
    }
    for (const TreeFile& f : files) plan.bytes += f.size;
    plan.files += files.size();
  }
  plan.same_drive = SameDrive(plan.from, plan.to);
  const uint64_t need = plan.same_drive ? 0 : plan.bytes + kSpaceMargin;
  const SpaceCheck space = CheckSpace(plan.to, need);
  plan.free = space.free;
  if (!space.ok && space.probe.empty()) {
    plan.refused = "Setup can't reach " + DisplayPath(plan.to) + ". Connect the drive, or pick another folder.";
    plan.detail = "no existing folder above " + DisplayPath(plan.to);
    return plan;
  }
  return plan;
}

namespace {

// The space check, with a test's made-up free space.
bool EnoughSpace(const PacksMovePlan& plan, const PacksMoveTestHooks* test, std::string* error, std::string* detail) {
  if (plan.same_drive && !(test && test->force_copy)) return true;
  const uint64_t free = test && test->free_override ? test->free_override : plan.free;
  if (free >= plan.bytes + kSpaceMargin) return true;
  std::string drive = DisplayPath(plan.to.root_path());
  if (drive.empty()) drive = DisplayPath(plan.to);
  *error = "There isn't enough space on " + drive + ": the optional content needs " + SizeWords(plan.bytes + kSpaceMargin) +
           ", and " + SizeWords(free) + " is free. Nothing was moved.";
  *detail = "free " + std::to_string(free) + " bytes, needed " + std::to_string(plan.bytes + kSpaceMargin);
  return false;
}

}  // namespace

PacksMoveResult MovePacks(const Layout& layout, const fs::path& user_toml, const PacksMovePlan& plan,
                          const std::atomic<bool>& cancel, const std::function<void(const PacksMoveProgress&)>& progress,
                          int jobs, const PacksMoveTestHooks* test) {
  PacksMoveResult r;
  if (!plan.refused.empty()) {
    r.error = plan.refused;
    r.detail = plan.detail;
    return r;
  }
  if (!EnoughSpace(plan, test, &r.error, &r.detail)) return r;
  std::string why;
  if (!CanWriteTo(plan.to, &why)) {
    r.error = "Setup can't write to " + DisplayPath(plan.to) + ". Nothing was moved.";
    r.detail = why;
    return r;
  }
  PacksMoveProgress prog;
  prog.total = plan.bytes;
  auto report = [&](const char* phase) {
    prog.phase = phase;
    if (progress) progress(prog);
  };
  Journal j;
  j.from = PathToUtf8(plan.from);
  j.to = PathToUtf8(plan.to);
  j.from_setting = plan.from_setting;
  j.to_setting = plan.to_setting;
  std::error_code ec;
  // An empty store folder at the destination (made by hand, or left by an earlier start of the game) gives way.
  if (FolderEmpty(plan.to / "0000000000000000")) fs::remove(LongPath(plan.to / "0000000000000000"), ec);

  // The same drive: each entry renamed.
  bool renamed = false;
  if (plan.same_drive && !(test && test->force_copy)) {
    j.state = j.mode = "rename";
    if (!WriteJournal(layout, j)) {
      r.error = "Setup couldn't write in your user folder. Nothing was moved.";
      r.detail = DisplayPath(JournalPath(layout));
      return r;
    }
    report("moving");
    std::vector<std::string> done;
    std::string failed;
    for (const std::string& e : PacksEntries()) {
      const fs::path src = LongPath(plan.from / e), dst = LongPath(plan.to / e);
      if (!fs::exists(fs::symlink_status(src, ec))) continue;
      if (fs::exists(fs::symlink_status(dst, ec)) && !RemoveTreeNoFollow(plan.to / e, &why)) {
        failed = why;
        break;
      }
      fs::rename(src, dst, ec);
      if (ec) {
        failed = DisplayPath(src) + ": " + ec.message();
        break;
      }
      done.push_back(e);
    }
    if (failed.empty()) {
      renamed = true;
    } else {
      for (const std::string& e : done) fs::rename(LongPath(plan.to / e), LongPath(plan.from / e), ec);
      if (!done.empty()) {
        DropJournal(layout);
        r.error = "The optional content couldn't be moved (a file may be open in another program). Nothing was changed.";
        r.detail = failed;
        return r;
      }
      // Nothing renamed: another file system under the same drive (a mounted folder): copied instead.
    }
  }

  if (!renamed) {
    j.state = j.mode = "copy";
    if (!WriteJournal(layout, j)) {
      r.error = "Setup couldn't write in your user folder. Nothing was moved.";
      r.detail = DisplayPath(JournalPath(layout));
      return r;
    }
    // Every file of every entry, into <entry>.fm4move at the destination.
    struct Item {
      fs::path src, dst;
      uint64_t size;
    };
    std::vector<Item> items;
    for (const std::string& e : PacksEntries()) {
      const fs::path entry = plan.from / e;
      if (!fs::exists(fs::symlink_status(LongPath(entry), ec))) continue;
      std::vector<fs::path> dirs;
      std::vector<TreeFile> files;
      if (!ListEntry(entry, &dirs, &files, &why)) {
        DropJournal(layout);
        r.error = "Setup can't move the optional content: something in it can't be read. Nothing was changed.";
        r.detail = why;
        return r;
      }
      const fs::path staged = plan.to / (e + kMoveSuffix);
      RemoveTreeNoFollow(staged, nullptr);  // an earlier copy that stopped
      const bool is_file = files.size() == 1 && files[0].rel.empty();
      if (!is_file) {
        fs::create_directories(LongPath(staged), ec);
        for (const fs::path& d : dirs) fs::create_directories(LongPath(staged / d), ec);
      }
      for (const TreeFile& f : files) {
        items.push_back({LongPath(f.rel.empty() ? entry : entry / f.rel),
                         LongPath(f.rel.empty() ? staged : staged / f.rel), f.size});
      }
    }
    // The largest first, so the copies end together; several at once (an SSD and a card reader both keep up).
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.size > b.size; });
    int workers = jobs > 0 ? jobs : std::min(InstallJobs(0), 8);
    workers = std::max(1, std::min<int>(workers, int(std::max<size_t>(items.size(), 1))));
    std::atomic<size_t> next{0}, copied{0};
    std::atomic<int> ended{0};
    std::atomic<uint64_t> done_bytes{0};
    std::atomic<bool> failed{false}, test_stop{false};
    std::mutex err_mu;
    std::string first_error;
    auto worker = [&] {
      for (;;) {
        if (failed || cancel || test_stop) return;
        const size_t i = next++;
        if (i >= items.size()) return;
        const Item& it = items[i];
        std::error_code e;
        fs::copy_file(it.src, it.dst, fs::copy_options::overwrite_existing, e);
        std::error_code e2;
        if (!e && fs::file_size(it.dst, e2) != it.size) e = std::make_error_code(std::errc::io_error);
        if (e) {
          std::lock_guard<std::mutex> lock(err_mu);
          if (first_error.empty()) first_error = DisplayPath(it.src) + ": " + e.message();
          failed = true;
          return;
        }
        done_bytes += it.size;
        const size_t n = ++copied;
        if (test && test->stop_at == 1 && n * 2 >= items.size()) test_stop = true;
      }
    };
    report("copying");
    std::vector<std::thread> pool;
    for (int k = 0; k < workers; ++k) {
      pool.emplace_back([&] {
        worker();
        ++ended;
      });
    }
    while (ended.load() < workers) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      prog.done = done_bytes;
      report("copying");
    }
    for (std::thread& t : pool) t.join();
    prog.done = done_bytes;
    if (test_stop) {
      r.error = "stopped part way (test)";
      return r;  // as a crash: the journal and the part copy stay
    }
    if (failed || cancel) {
      for (const std::string& e : PacksEntries()) RemoveTreeNoFollow(plan.to / (e + kMoveSuffix), nullptr);
      if (!SamePath(plan.to, layout.paths.user) && !SamePath(plan.to, layout.exe_dir) && FolderEmpty(plan.to)) {
        fs::remove(LongPath(plan.to), ec);
      }
      DropJournal(layout);
      if (cancel && !failed) {
        r.cancelled = true;
        r.error = "The move was canceled. The optional content stays where it was.";
        return r;
      }
      r.error = "The optional content couldn't be copied, so nothing was changed: it stays where it was.";
      r.detail = first_error;
      return r;
    }
    // The copy, checked once more as a whole: every file there at its size.
    report("checking");
    for (const Item& it : items) {
      std::error_code e;
      if (fs::file_size(it.dst, e) != it.size || e) {
        for (const std::string& n : PacksEntries()) RemoveTreeNoFollow(plan.to / (n + kMoveSuffix), nullptr);
        DropJournal(layout);
        r.error = "The copy of the optional content didn't check out, so nothing was changed: it stays where it was.";
        r.detail = DisplayPath(it.dst) + " is not the size of " + DisplayPath(it.src);
        return r;
      }
    }
    j.state = "ready";
    WriteJournal(layout, j);
    if (test && test->stop_at == 2) {
      r.error = "stopped with the copy complete (test)";
      return r;
    }
    if (!RenameIntoPlace(plan.to, &why)) {
      r.error = "The optional content couldn't be put in place. Setup finishes the move when it next starts.";
      r.detail = why;
      return r;
    }
  } else {
    // Renamed: only the store folder to make, when there was nothing to move.
    fs::create_directories(LongPath(plan.to / "0000000000000000"), ec);
    j.state = "ready";
    WriteJournal(layout, j);
    prog.done = prog.total;
  }

  // The switch: from here the game and setup use the new place.
  std::string setting_error;
  if (!WriteSetting(user_toml, plan.to_setting, &setting_error)) {
    // Back as it was: renamed entries back; a copy dropped (the old one is complete).
    if (renamed) {
      for (const std::string& e : PacksEntries()) {
        if (fs::exists(fs::symlink_status(LongPath(plan.to / e), ec)) &&
            !fs::exists(fs::symlink_status(LongPath(plan.from / e), ec))) {
          fs::rename(LongPath(plan.to / e), LongPath(plan.from / e), ec);
        }
      }
    } else {
      for (const std::string& e : PacksEntries()) RemoveTreeNoFollow(plan.to / e, nullptr);
    }
    DropJournal(layout);
    r.error = "Setup couldn't save the new place in fm4.user.toml, so nothing was changed.";
    r.detail = setting_error;
    return r;
  }
  j.state = "switched";
  WriteJournal(layout, j);
  if (test && test->stop_at == 3) {
    r.error = "stopped after the switch (test)";
    return r;
  }
  report("removing the old copy");
  CleanUpOld(layout, plan.from, !renamed, &r.warning);
  if (r.warning.empty()) DropJournal(layout);
  prog.done = prog.total;
  report("done");
  r.ok = true;
  return r;
}

std::string RecoverPacksMove(const Layout& layout, const fs::path& user_toml) {
  Journal j;
  if (!ReadJournal(layout, &j)) {
    std::error_code ec;
    if (fs::exists(JournalPath(layout), ec)) DropJournal(layout);  // damaged: nothing it says can be acted on
    return {};
  }
  const fs::path from = PathFromUtf8(j.from), to = PathFromUtf8(j.to);
  std::error_code ec;
  // The setting already names the destination (the switch was written, the journal not yet): finish.
  const bool switched = j.state == "switched" || SamePath(PacksFolder(layout), to);
  if (!switched && (j.state == "rename" || j.state == "copy")) {
    // Undo: the setting still names the old place.
    for (const std::string& e : PacksEntries()) {
      if (j.state == "rename") {
        if (fs::exists(fs::symlink_status(LongPath(to / e), ec)) &&
            !fs::exists(fs::symlink_status(LongPath(from / e), ec))) {
          fs::rename(LongPath(to / e), LongPath(from / e), ec);
        }
      } else {
        RemoveTreeNoFollow(to / (e + kMoveSuffix), nullptr);
      }
    }
    if (!SamePath(to, layout.paths.user) && !SamePath(to, layout.exe_dir) && FolderEmpty(to / "0000000000000000")) {
      fs::remove(LongPath(to / "0000000000000000"), ec);
    }
    if (!SamePath(to, layout.paths.user) && !SamePath(to, layout.exe_dir) && FolderEmpty(to)) fs::remove(LongPath(to), ec);
    DropJournal(layout);
    return "packs move: it stopped part way; undone, the packs stay in " + DisplayPath(from);
  }
  if (!switched) {
    // ready: the copy (or the renamed entries) complete at the destination: put in place, then switch.
    std::string why;
    if (!RenameIntoPlace(to, &why)) return "packs move: couldn't finish (tried again next time): " + why;
    if (!WriteSetting(user_toml, j.to_setting, &why)) return "packs move: couldn't switch the setting (tried again next time): " + why;
    j.state = "switched";
    WriteJournal(layout, j);
  }
  // switched: the old copy goes. Never the folder the setting names.
  const fs::path live = switched ? PacksFolder(layout) : to;
  if (SamePath(live, from)) {
    DropJournal(layout);
    return "packs move: the setting names " + DisplayPath(from) + " again; nothing removed";
  }
  std::string warning;
  CleanUpOld(layout, from, j.mode != "rename", &warning);
  if (warning.empty()) DropJournal(layout);
  return "packs move: finished; the packs are in " + DisplayPath(to) +
         (warning.empty() ? std::string() : " (the old copy not all removed yet)");
}

bool ForgetPacksFolder(const fs::path& user_toml, std::string* error) { return WriteSetting(user_toml, "", error); }

DriveKind LinuxDriveKind(const std::string& device, const std::string& fs_type, const std::string& mount_point,
                         int removable_flag) {
  static const char* const kNetwork[] = {"nfs", "nfs4", "cifs", "smb3", "smbfs", "fuse.sshfs", "sshfs", "9p",
                                         "davfs", "fuse.davfs2", "afs", "ceph", "glusterfs", "fuse.rclone"};
  for (const char* n : kNetwork) {
    if (fs_type == n) return DriveKind::kNetwork;
  }
  if (device.rfind("//", 0) == 0) return DriveKind::kNetwork;  // //server/share
  if (device.rfind("/dev/mmcblk", 0) == 0) return DriveKind::kRemovable;  // an SD card (the Steam Deck's slot)
  if (removable_flag == 1) return DriveKind::kRemovable;
  if (mount_point.rfind("/run/media/", 0) == 0 || mount_point.rfind("/media/", 0) == 0) return DriveKind::kRemovable;
  return DriveKind::kLocal;
}

DriveKind DriveKindOf(const fs::path& folder) {
  std::error_code ec;
  fs::path p = folder.lexically_normal();
  while (!p.empty() && !fs::exists(p, ec)) {
    const fs::path up = p.parent_path();
    if (up == p) break;
    p = up;
  }
#ifdef _WIN32
  if (p.empty()) return DriveKind::kLocal;
  const std::wstring w = fs::absolute(p, ec).wstring();
  if (w.rfind(L"\\\\", 0) == 0 && w.rfind(L"\\\\?\\", 0) != 0) return DriveKind::kNetwork;  // \\server\share
  wchar_t volume[MAX_PATH + 1] = {};
  if (!GetVolumePathNameW(w.c_str(), volume, MAX_PATH)) return DriveKind::kLocal;
  switch (GetDriveTypeW(volume)) {
    case DRIVE_REMOTE: return DriveKind::kNetwork;
    case DRIVE_REMOVABLE: return DriveKind::kRemovable;
    default: return DriveKind::kLocal;
  }
#else
  const fs::path real = fs::weakly_canonical(p, ec);
  const std::string path = (ec ? p : real).string();
  std::ifstream mounts("/proc/self/mounts");
  std::string best_dev, best_type, best_mount;
  for (std::string line; std::getline(mounts, line);) {
    // device mount-point type options ...; spaces in names are written \040
    auto unescape = [](std::string s) {
      std::string out;
      for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
          out += char(std::stoi(s.substr(i + 1, 3), nullptr, 8));
          i += 3;
        } else {
          out += s[i];
        }
      }
      return out;
    };
    std::string dev, mnt, type;
    {
      size_t a = line.find(' ');
      if (a == std::string::npos) continue;
      size_t b = line.find(' ', a + 1);
      if (b == std::string::npos) continue;
      size_t c = line.find(' ', b + 1);
      dev = unescape(line.substr(0, a));
      mnt = unescape(line.substr(a + 1, b - a - 1));
      type = line.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
    }
    const bool under = path == mnt || mnt == "/" || path.rfind(mnt + "/", 0) == 0;
    if (under && mnt.size() >= best_mount.size()) {
      best_dev = dev;
      best_type = type;
      best_mount = mnt;
    }
  }
  int removable = -1;
  if (best_dev.rfind("/dev/", 0) == 0) {
    // /dev/sdb1 -> /sys/class/block/sdb1/../removable (the disk's flag), else the device's own
    const std::string name = best_dev.substr(5);
    for (const fs::path& f : {fs::path("/sys/class/block") / name / ".." / "removable",
                              fs::path("/sys/class/block") / name / "removable"}) {
      std::ifstream r(f);
      int v = -1;
      if (r >> v) {
        removable = v;
        break;
      }
    }
  }
  return LinuxDriveKind(best_dev, best_type, best_mount, removable);
#endif
}

std::vector<fs::path> RemovableDrives() {
  std::vector<fs::path> out;
#ifndef _WIN32
  std::string user;
  if (const char* u = std::getenv("USER"); u && *u) user = u;
  if (user.empty()) {
    if (const passwd* pw = getpwuid(getuid()); pw && pw->pw_name) user = pw->pw_name;
  }
  if (user.empty()) return out;
  for (const char* base : {"/run/media/", "/media/"}) {
    std::error_code ec;
    const fs::path dir = fs::path(base) / user;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code e2;
      if (it->is_directory(e2)) out.push_back(it->path());
    }
    if (!out.empty()) break;
  }
  std::sort(out.begin(), out.end());
#endif
  return out;
}

}  // namespace fm4setup
