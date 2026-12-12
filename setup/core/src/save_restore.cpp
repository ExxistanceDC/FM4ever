// FM4ever Setup: restoring one of the game's automatic save backups; see fm4setup/save_restore.h.
#include "fm4setup/save_restore.h"

#include <algorithm>
#include <cstdio>
#include <system_error>
#include <tuple>

#include "fm4setup/install_layout.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr const char* kAutoPrefix = "auto-";              // the game's (save_backup.cpp IsAutoBackup)
constexpr const char* kBeforePrefix = "before-restore-";  // Setup's
constexpr const char* kPartial = ".partial";              // a before-restore copy still being made
constexpr const char* kAchievements = "achievements";
constexpr const char* kHashFile = "backup-hash.txt";      // the game's fingerprint of a backup, not a save file

bool Digits(const std::string& s, size_t at, size_t n) {
  if (s.size() < at + n) return false;
  for (size_t i = at; i < at + n; ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
  }
  return true;
}

int Number(const std::string& s, size_t at, size_t n) {
  int v = 0;
  for (size_t i = at; i < at + n; ++i) v = v * 10 + (s[i] - '0');
  return v;
}

// yyyymmdd-hhmmss at s[at] (15 characters).
bool ParseStamp(const std::string& s, size_t at, SaveBackup* b) {
  if (!Digits(s, at, 8) || s.size() < at + 15 || s[at + 8] != '-' || !Digits(s, at + 9, 6)) return false;
  b->year = Number(s, at, 4);
  b->month = Number(s, at + 4, 2);
  b->day = Number(s, at + 6, 2);
  b->hour = Number(s, at + 9, 2);
  b->minute = Number(s, at + 11, 2);
  b->second = Number(s, at + 13, 2);
  return b->month >= 1 && b->month <= 12 && b->day >= 1 && b->day <= 31 && b->hour < 24 && b->minute < 60 &&
         b->second < 61;
}

bool IsXuidName(const std::string& s, uint64_t* xuid) {
  if (s.size() != 16) return false;
  uint64_t v = 0;
  for (char c : s) {
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else return false;
    v = (v << 4) | uint64_t(d);
  }
  if (xuid) *xuid = v;
  return true;
}

std::string NameOf(const fs::path& p) { return PathToUtf8(p.filename()); }

// The marketplace scratch file, which the game's backups leave out (save_backup.cpp Skipped).
bool Skipped(const fs::path& path) {
  return path.filename() == "tmpfile" && path.parent_path().filename() == "marketplace";
}

std::tm LocalTime(std::time_t t) {
  std::tm local = {};
#if defined(_WIN32)
  localtime_s(&local, &t);
#else
  localtime_r(&t, &local);
#endif
  return local;
}

// Days since 1970-01-01 of a civil date (H. Hinnant's days_from_civil).
long long DaysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = unsigned(y - era * 400);
  const unsigned doy = unsigned((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long long)doe - 719468;
}

// The trees a backup holds, relative to the content root: achievements, and <XUID>\<entry> for each entry of an XUID
// folder (the game's: <XUID>\<title>). Anything else in the backup (its fingerprint file) is not a save.
bool BackupTrees(const fs::path& backup, std::vector<fs::path>* trees, std::string* error) {
  std::error_code ec;
  for (auto it = fs::directory_iterator(backup, ec); !ec && it != fs::end(it); it.increment(ec)) {
    std::error_code dir_ec;
    if (!it->is_directory(dir_ec)) continue;
    const std::string name = NameOf(it->path());
    if (name == kAchievements) {
      trees->push_back(fs::path(kAchievements));
    } else if (IsXuidName(name, nullptr)) {
      for (auto sub = fs::directory_iterator(it->path(), ec); !ec && sub != fs::end(sub); sub.increment(ec)) {
        trees->push_back(fs::path(it->path().filename()) / sub->path().filename());
      }
    }
    if (ec) break;
  }
  if (ec) {
    *error = "reading " + DisplayPath(backup) + ": " + ec.message();
    return false;
  }
  std::sort(trees->begin(), trees->end());
  return true;
}

// Copies the file or folder `from` to `to`, replacing files, leaving out the marketplace scratch file. created (when
// given): the files that weren't there before. *files: files copied. On a failure *error says which file.
bool CopyTree(const fs::path& from, const fs::path& to, std::vector<fs::path>* created, uint64_t* files,
              std::string* error) {
  std::error_code ec;
  auto copy_one = [&](const fs::path& src, const fs::path& dst) {
    std::error_code e;
    const bool there = fs::exists(dst, e);
    if (!fs::copy_file(src, dst, fs::copy_options::overwrite_existing, e) || e) {
      *error = "copying " + DisplayPath(src) + " to " + DisplayPath(dst) + ": " + e.message();
      return false;
    }
    if (created && !there) created->push_back(dst);
    ++*files;
    return true;
  };
  if (!fs::is_directory(from, ec)) {
    if (Skipped(from)) return true;
    fs::create_directories(to.parent_path(), ec);
    return copy_one(from, to);
  }
  fs::create_directories(to, ec);
  if (ec) {
    *error = "creating " + DisplayPath(to) + ": " + ec.message();
    return false;
  }
  for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::end(it); it.increment(ec)) {
    const fs::path target = to / it->path().lexically_relative(from);
    std::error_code e;
    if (it->is_directory(e)) {
      fs::create_directories(target, e);
      if (e) {
        *error = "creating " + DisplayPath(target) + ": " + e.message();
        return false;
      }
    } else if (it->is_regular_file(e) && !Skipped(it->path())) {
      if (!copy_one(it->path(), target)) return false;
    }
  }
  if (ec) {
    *error = "reading " + DisplayPath(from) + ": " + ec.message();
    return false;
  }
  return true;
}

// Makes the tree `to` hold only what the backup's tree `from` holds: its regular files `from` doesn't have are removed
// (all but the marketplace scratch file), then its folders `from` doesn't have, when empty. *removed: files removed.
bool PruneTree(const fs::path& from, const fs::path& to, uint64_t* removed, std::string* error) {
  std::error_code ec;
  if (!fs::is_directory(to, ec) || !fs::is_directory(from, ec)) return true;
  std::vector<fs::path> files, folders;
  for (auto it = fs::recursive_directory_iterator(to, ec); !ec && it != fs::end(it); it.increment(ec)) {
    const fs::path rel = it->path().lexically_relative(to);
    std::error_code e;
    if (it->is_directory(e)) {
      if (!fs::is_directory(from / rel, e)) folders.push_back(it->path());
    } else if (it->is_regular_file(e) && !Skipped(it->path()) && !fs::is_regular_file(from / rel, e)) {
      files.push_back(it->path());
    }
  }
  if (ec) {
    *error = "reading " + DisplayPath(to) + ": " + ec.message();
    return false;
  }
  for (const fs::path& f : files) {
    std::error_code e;
    if (!fs::remove(f, e) || e) {
      *error = "removing " + DisplayPath(f) + ": " + (e ? e.message() : std::string("not removed"));
      return false;
    }
    ++*removed;
  }
  // Deepest first; a folder still holding something (the scratch file) stays.
  std::sort(folders.begin(), folders.end(), [](const fs::path& a, const fs::path& b) {
    return a.native().size() > b.native().size();
  });
  for (const fs::path& d : folders) {
    std::error_code e;
    if (fs::is_empty(d, e) && !e) fs::remove(d, e);
  }
  return true;
}

}  // namespace

fs::path SaveBackupsFolder(const fs::path& user) {
  const fs::path root = user.lexically_normal();
  // The game's own rule, to the letter (save_backup.cpp Run), so both look in the same folder.
  const fs::path name = root.has_filename() ? root.filename() : root.parent_path().filename();
  fs::path backups = root.parent_path() / "backups";
  if (name != "user") backups /= name;
  return backups;
}

bool ParseSaveBackupName(const std::string& name, SaveBackup* out) {
  SaveBackup b;
  const size_t auto_len = std::char_traits<char>::length(kAutoPrefix);
  const size_t before_len = std::char_traits<char>::length(kBeforePrefix);
  if (name.compare(0, auto_len, kAutoPrefix) == 0) {
    if (name.size() != auto_len + 15 || !ParseStamp(name, auto_len, &b)) return false;
  } else if (name.compare(0, before_len, kBeforePrefix) == 0) {
    if (!ParseStamp(name, before_len, &b)) return false;
    const size_t end = before_len + 15;
    // A second one in the same second: -2, -3, ...
    if (name.size() != end && (name.size() < end + 2 || name[end] != '-' || !Digits(name, end + 1, name.size() - end - 1))) {
      return false;
    }
    b.before_restore = true;
  } else {
    return false;
  }
  b.name = name;
  if (out) *out = b;
  return true;
}

std::vector<SaveBackup> ListSaveBackups(const fs::path& user) {
  std::vector<SaveBackup> out;
  const fs::path folder = SaveBackupsFolder(user);
  std::error_code ec;
  for (auto it = fs::directory_iterator(LongPath(folder), ec); !ec && it != fs::end(it); it.increment(ec)) {
    std::error_code dir_ec;
    SaveBackup b;
    if (!it->is_directory(dir_ec) || !ParseSaveBackupName(NameOf(it->path()), &b)) continue;
    b.folder = folder / it->path().filename();
    std::error_code sub_ec;
    for (auto sub = fs::directory_iterator(it->path(), sub_ec); !sub_ec && sub != fs::end(sub); sub.increment(sub_ec)) {
      uint64_t xuid = 0;
      std::error_code e;
      if (sub->is_directory(e) && IsXuidName(NameOf(sub->path()), &xuid)) b.profiles.push_back(xuid);
    }
    std::sort(b.profiles.begin(), b.profiles.end());
    out.push_back(std::move(b));
  }
  std::sort(out.begin(), out.end(), [](const SaveBackup& a, const SaveBackup& b) {
    const auto ka = std::make_tuple(a.year, a.month, a.day, a.hour, a.minute, a.second, a.before_restore, a.name);
    const auto kb = std::make_tuple(b.year, b.month, b.day, b.hour, b.minute, b.second, b.before_restore, b.name);
    return ka > kb;
  });
  return out;
}

uint64_t SaveBackupBytes(const fs::path& folder) {
  const fs::path root = LongPath(folder);
  uint64_t bytes = 0;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::end(it); it.increment(ec)) {
    std::error_code e;
    if (!it->is_regular_file(e)) continue;
    if (it->path().parent_path() == root && it->path().filename() == kHashFile) continue;
    const uintmax_t size = it->file_size(e);
    if (!e) bytes += size;
  }
  return bytes;
}

std::string SaveBackupTimeText(const SaveBackup& b, std::time_t now) {
  const std::tm today = LocalTime(now);
  const long long day = DaysFromCivil(b.year, b.month, b.day);
  const long long diff = DaysFromCivil(today.tm_year + 1900, today.tm_mon + 1, today.tm_mday) - day;
  char clock[8];
  std::snprintf(clock, sizeof(clock), "%02d:%02d", b.hour, b.minute);
  if (diff == 0) return std::string("Today ") + clock;
  if (diff == 1) return std::string("Yesterday ") + clock;
  static const char* const kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const int wday = int(day >= -4 ? (day + 4) % 7 : (day + 5) % 7 + 6);  // 1970-01-01 was a Thursday
  char text[48];
  if (b.year == today.tm_year + 1900) {
    std::snprintf(text, sizeof(text), "%s %d %s %s", kDays[wday], b.day, kMonths[b.month - 1], clock);
  } else {
    std::snprintf(text, sizeof(text), "%s %d %s %d %s", kDays[wday], b.day, kMonths[b.month - 1], b.year, clock);
  }
  return text;
}

RestoreOutcome RestoreSaveBackup(const fs::path& user, const fs::path& backup, std::time_t now) {
  RestoreOutcome r;
  const fs::path root = LongPath(user), from = LongPath(backup);
  std::vector<fs::path> trees;
  if (!BackupTrees(from, &trees, &r.error)) return r;
  if (trees.empty()) {
    r.error = DisplayPath(backup) + " holds no saves";
    return r;
  }

  // 1. The current save's same trees to a before-restore copy, made under a staging name and renamed when complete,
  // so a copy cut short never shows as a backup.
  const fs::path backups_shown = SaveBackupsFolder(user);
  const fs::path backups = LongPath(backups_shown);
  std::error_code ec;
  fs::create_directories(backups, ec);
  const std::tm local = LocalTime(now);
  char stamp[48];
  std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
  std::string name = std::string(kBeforePrefix) + stamp;
  for (int n = 2; n < 1000 && (fs::exists(backups / name, ec) || fs::exists(backups / (name + kPartial), ec)); ++n) {
    name = std::string(kBeforePrefix) + stamp + "-" + std::to_string(n);
  }
  const fs::path staging = backups / (name + kPartial);
  uint64_t saved = 0;
  for (const fs::path& t : trees) {
    std::error_code e;
    if (!fs::exists(root / t, e)) continue;
    if (!CopyTree(root / t, staging / t, nullptr, &saved, &r.error)) {
      r.error = "backing up the current save: " + r.error;
      fs::remove_all(staging, e);
      return r;
    }
  }
  fs::path undo;
  if (saved) {
    fs::rename(staging, backups / name, ec);
    if (ec) {
      r.error = "naming " + DisplayPath(staging) + ": " + ec.message();
      std::error_code e;
      fs::remove_all(staging, e);
      return r;
    }
    undo = backups / name;
    r.undo = backups_shown / name;
  } else {
    fs::remove_all(staging, ec);  // nothing of the save was there: nothing to keep
  }

  // 2. Each tree an exact copy of the backup's: its files over the content root's, then what it doesn't have removed
  // (the before-restore copy holds every one of them).
  std::vector<fs::path> created;
  for (const fs::path& t : trees) {
    if (CopyTree(from / t, root / t, &created, &r.files, &r.error) &&
        PruneTree(from / t, root / t, &r.removed, &r.error)) {
      continue;
    }
    r.error = "restoring: " + r.error;
    // Back as it was: what the restore added goes, what it replaced or removed comes back from the before-restore copy.
    bool back = true;
    for (const fs::path& c : created) {
      std::error_code e;
      fs::remove(c, e);
      back = back && !e;
    }
    if (!undo.empty()) {
      uint64_t n = 0;
      for (const fs::path& u : trees) {
        std::error_code e;
        std::string why;
        if (fs::exists(undo / u, e) && !CopyTree(undo / u, root / u, nullptr, &n, &why)) {
          back = false;
          r.error += "; putting the save back: " + why;
        }
      }
    }
    r.changed = !back;
    return r;
  }
  r.ok = true;
  return r;
}

}  // namespace fm4setup
