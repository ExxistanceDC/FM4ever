// Automatic save backups at each launch; see save_backup.h.
#include "save_backup.h"
#include "app/path_text.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <xxhash.h>

REXCVAR_DEFINE_INT32(fm4_save_backups, 3, "FM4",
                     "Save backups: at each launch the signed-in profile's saves are copied to "
                     "<content root>\\..\\backups\\auto-<date-time>\\ when they changed since the "
                     "newest backup, and the newest this many kept; 0 = off");

namespace fm4::save_backup {

namespace fs = std::filesystem;

namespace {

// auto-yyyymmdd-hhmmss exactly: the folders this feature makes, the only ones it ever deletes.
bool IsAutoBackup(const std::string& name) {
  if (name.size() != 20 || name.compare(0, 5, "auto-") != 0 || name[13] != '-') return false;
  for (size_t i = 5; i < name.size(); ++i) {
    if (i != 13 && (name[i] < '0' || name[i] > '9')) return false;
  }
  return true;
}

// The marketplace scratch file, which no backup holds.
bool Skipped(const fs::path& path) {
  return path.filename() == "tmpfile" && path.parent_path().filename() == "marketplace";
}

// The fingerprint of what a backup holds: every file's place, size and bytes under each tree (XXH3,
// 64 bits), in a fixed order. Empty when a file cannot be read (then a backup is made in any case).
std::string TreeHash(const std::vector<std::pair<std::string, fs::path>>& trees) {
  XXH3_state_t* state = XXH3_createState();
  if (!state) return {};
  XXH3_64bits_reset(state);
  bool ok = true;
  std::vector<char> buffer(size_t(1) << 20);
  for (const auto& [label, root] : trees) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) continue;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::end(it); it.increment(ec)) {
      const bool regular = it->is_regular_file(ec);
      if (ec) break;
      if (regular && !Skipped(it->path())) files.push_back(it->path());
    }
    if (ec) {
      ok = false;
      break;
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& file : files) {
      const std::string name = label + "/" + fm4::GenericPathText(file.lexically_relative(root));
      XXH3_64bits_update(state, name.data(), name.size() + 1);  // with its terminator
      std::ifstream in(file, std::ios::binary);
      if (!in) {
        ok = false;
        break;
      }
      uint64_t size = 0;
      while (in) {
        in.read(buffer.data(), std::streamsize(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        XXH3_64bits_update(state, buffer.data(), size_t(got));
        size += uint64_t(got);
      }
      if (in.bad()) {
        ok = false;
        break;
      }
      XXH3_64bits_update(state, &size, sizeof(size));
    }
    if (!ok) break;
  }
  const uint64_t hash = XXH3_64bits_digest(state);
  XXH3_freeState(state);
  if (!ok) return {};
  char text[17];
  std::snprintf(text, sizeof(text), "%016llX", static_cast<unsigned long long>(hash));
  return text;
}

// The file in a backup holding its TreeHash.
constexpr const char* kHashFile = "backup-hash.txt";

std::string ReadHash(const fs::path& backup) {
  std::ifstream in(backup / kHashFile, std::ios::binary);
  std::string hash;
  std::getline(in, hash);
  return hash.size() == 16 ? hash : std::string();
}

// Copies the tree `from` to `to`, leaving out the marketplace scratch file; adds the bytes copied.
bool CopyTree(const fs::path& from, const fs::path& to, uintmax_t& bytes, std::error_code& ec) {
  fs::create_directories(to, ec);
  if (ec) return false;
  for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    const fs::path target = to / fs::relative(it->path(), from, ec);
    if (ec) return false;
    if (it->is_directory(ec)) {
      fs::create_directories(target, ec);
    } else if (Skipped(it->path())) {
      continue;
    } else {
      fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
      if (!ec) bytes += it->file_size(ec);
    }
    if (ec) return false;
  }
  return !ec;
}

}  // namespace

void Run(const fs::path& content_root, uint64_t xuid, uint32_t title_id) {
  const int32_t keep = REXCVAR_GET(fm4_save_backups);
  if (keep <= 0) return;
  char xuid_name[17], title_name[9];
  std::snprintf(xuid_name, sizeof(xuid_name), "%016llX", static_cast<unsigned long long>(xuid));
  std::snprintf(title_name, sizeof(title_name), "%08X", title_id);
  const fs::path root = content_root.lexically_normal();
  const fs::path profile = root / xuid_name / title_name;
  std::error_code ec;
  if (!fs::is_directory(profile, ec)) {
    REXLOG_INFO("[backup] no saves yet in {}; nothing backed up", fm4::PathText(profile));
    return;
  }

  // data\user -> data\backups; any other content root -> data\backups\<its name>.
  const fs::path name = root.has_filename() ? root.filename() : root.parent_path().filename();
  fs::path backups = root.parent_path() / "backups";
  if (name != "user") backups /= name;

  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::tm local = {};
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  std::strftime(stamp, sizeof(stamp), "auto-%Y%m%d-%H%M%S", &local);
  const fs::path folder = backups / stamp;
  if (fs::exists(folder, ec)) {
    REXLOG_WARN("[backup] {} already exists; not backed up again", fm4::PathText(folder));
    return;
  }

  // The auto-* folders, oldest first (names sort by date).
  auto list_autos = [&backups] {
    std::vector<std::string> autos;
    std::error_code list_ec;
    for (auto it = fs::directory_iterator(backups, list_ec); !list_ec && it != fs::end(it);
         it.increment(list_ec)) {
      const std::string entry_name = fm4::PathText(it->path().filename());
      std::error_code dir_ec;
      if (IsAutoBackup(entry_name) && it->is_directory(dir_ec)) autos.push_back(entry_name);
    }
    std::sort(autos.begin(), autos.end());
    return autos;
  };

  // Saves unchanged since the newest backup: no new one, so starts without play never push a good
  // backup out. The newest holds the same files (its hash, written when it was made).
  const auto start = std::chrono::steady_clock::now();
  const fs::path achievements = root / "achievements";
  const std::string hash = TreeHash({{std::string(xuid_name) + "/" + title_name, profile},
                                     {"achievements", achievements}});
  if (const std::vector<std::string> before = list_autos(); !hash.empty() && !before.empty() &&
                                                            ReadHash(backups / before.back()) == hash) {
    REXLOG_INFO("[backup] saves unchanged since the backup {}: none made ({} ms)", before.back(),
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
                    .count());
    return;
  }

  uintmax_t bytes = 0;
  bool ok = CopyTree(profile, folder / xuid_name / title_name, bytes, ec);
  if (ok && fs::is_directory(achievements, ec)) {
    ok = CopyTree(achievements, folder / "achievements", bytes, ec);
  }
  if (!ok) {
    REXLOG_ERROR("[backup] copying {} to {} failed: {}", fm4::PathText(profile), fm4::PathText(folder),
                 ec.message());
    std::error_code ignored;
    fs::remove_all(folder, ignored);  // a partial copy is not a backup
    return;
  }
  // The hash of what was there before the copy; a save written meanwhile only means the next start
  // makes a backup again. (The game has not read its profile yet: nothing writes it now.)
  if (!hash.empty()) {
    std::ofstream(folder / kHashFile, std::ios::binary) << hash << '\n';
  }
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count();

  // The newest `keep` auto-* folders stay.
  const std::vector<std::string> autos = list_autos();
  size_t pruned = 0;
  for (size_t i = 0; i + size_t(keep) < autos.size(); ++i) {
    std::error_code remove_ec;
    fs::remove_all(backups / autos[i], remove_ec);
    if (remove_ec) {
      REXLOG_WARN("[backup] could not delete old backup {}: {}", autos[i], remove_ec.message());
    } else {
      ++pruned;
    }
  }
  REXLOG_INFO("[backup] saves backed up to {} ({} bytes, {} ms); {} old backups deleted, newest {} "
              "kept",
              fm4::PathText(folder), bytes, ms, pruned, keep);
}

}  // namespace fm4::save_backup
