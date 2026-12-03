// FM4ever Setup (Linux): the AppImage's copy of the program folder (see program_copy.h).
#include "fm4setup/program_copy.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <set>

#include "fm4setup/desktop_entry.h"
#include "fm4setup/game_version.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/release_update.h"
#include "fm4setup/update_check.h"

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

bool SafeRel(const std::string& rel) {
  if (rel.empty() || rel[0] == '/' || rel.find('\\') != std::string::npos || rel.find(':') != std::string::npos) {
    return false;
  }
  for (const auto& part : PathFromUtf8(rel)) {
    if (part == "..") return false;
  }
  return true;
}

fs::path Under(const fs::path& root, const std::string& rel) { return root / PathFromUtf8(rel); }

int64_t Seconds(fs::file_time_type t) {
  return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

bool Executable(fs::perms p) { return (p & fs::perms::owner_exec) != fs::perms::none; }

std::vector<std::string> ReadList(const fs::path& file) {
  std::vector<std::string> out;
  std::ifstream f(file, std::ios::binary);
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (SafeRel(line)) out.push_back(line);
  }
  return out;
}

bool SameBytes(const fs::path& a, const fs::path& b) {
  std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
  if (!fa || !fb) return false;
  std::vector<char> ba(1 << 20), bb(1 << 20);
  for (;;) {
    fa.read(ba.data(), std::streamsize(ba.size()));
    fb.read(bb.data(), std::streamsize(bb.size()));
    const std::streamsize na = fa.gcount(), nb = fb.gcount();
    if (na != nb || std::memcmp(ba.data(), bb.data(), size_t(na)) != 0) return false;
    if (na == 0 || !fa || !fb) return na == nb && fa.eof() == fb.eof();
  }
}

enum class Diff { kSame, kTouch, kCopy };

// Whether the install's copy of rel is the image's.
Diff Compare(const fs::path& src, const fs::path& dst, bool compare_content) {
  std::error_code ec;
  const fs::file_status s = fs::symlink_status(src, ec);
  const fs::file_status d = fs::symlink_status(dst, ec);
  if (ec) return Diff::kCopy;
  if (fs::is_symlink(s)) {
    if (!fs::is_symlink(d)) return Diff::kCopy;
    std::error_code e1, e2;
    return fs::read_symlink(src, e1) == fs::read_symlink(dst, e2) && !e1 && !e2 ? Diff::kSame : Diff::kCopy;
  }
  if (!fs::is_regular_file(d) || fs::is_symlink(d)) return Diff::kCopy;
  std::error_code e1, e2, e3, e4;
  if (fs::file_size(src, e1) != fs::file_size(dst, e2) || e1 || e2) return Diff::kCopy;
  bool same_meta = Seconds(fs::last_write_time(src, e3)) == Seconds(fs::last_write_time(dst, e4)) && !e3 && !e4;
#ifndef _WIN32
  same_meta = same_meta && Executable(s.permissions()) == Executable(d.permissions());
#endif
  if (same_meta) return Diff::kSame;
  if (!compare_content) return Diff::kCopy;
  return SameBytes(src, dst) ? Diff::kTouch : Diff::kCopy;
}

}  // namespace

bool IsAppImageOnlyFile(const std::string& rel) {
  return rel == "AppRun" || rel == ".DirIcon" || rel == "fm4ever.png" || rel == "fm4ever-setup.desktop";
}

fs::path NormalProgramFolder() {
  const fs::path root = NormalDataRoot();
  return root.empty() ? fs::path() : root / kNormalProgramFolder;
}

bool LooksLikeInstall(const fs::path& folder) {
  std::error_code ec;
  return !folder.empty() && fs::is_regular_file(folder / kGameExeName, ec) &&
         fs::is_regular_file(folder / kSetupExeName, ec);
}

std::vector<fs::path> FindInstalls(const fs::path& appimage_file, const fs::path& home, const fs::path& data_home) {
  std::vector<fs::path> candidates;
  if (!appimage_file.empty()) candidates.push_back(appimage_file.parent_path());
  if (!data_home.empty()) {
    candidates.push_back(DesktopEntryFolder(MenuEntryPaths(data_home).game));
    candidates.push_back(data_home / kDataFolderName / kNormalProgramFolder);
  }
  if (!home.empty()) candidates.push_back(home / "FM4ever");
  std::vector<fs::path> out;
  for (const fs::path& c : candidates) {
    if (!LooksLikeInstall(c)) continue;
    bool seen = false;
    for (const fs::path& o : out) {
      std::error_code ec;
      if (fs::equivalent(o, c, ec)) seen = true;
    }
    if (!seen) out.push_back(c.lexically_normal());
  }
  return out;
}

fs::path PortableTarget(const fs::path& picked) {
  std::error_code ec;
  if (!fs::exists(picked, ec) || LooksLikeInstall(picked)) return picked;
  if (fs::is_directory(picked, ec) && fs::is_empty(picked, ec)) return picked;
  return picked / "FM4ever";
}

bool CanHoldProgram(const fs::path& folder, std::string* why) {
#ifdef _WIN32
  (void)folder;
  (void)why;
  return true;
#else
  std::error_code ec;
  const bool made = !fs::exists(folder, ec);
  fs::create_directories(folder, ec);
  if (ec) {
    *why = "can't make " + folder.string() + ": " + ec.message();
    return false;
  }
  auto undo = [&] {
    std::error_code e;
    if (made && fs::is_empty(folder, e)) fs::remove(folder, e);
  };
  struct statvfs vfs = {};
  if (statvfs(folder.c_str(), &vfs) == 0 && (vfs.f_flag & ST_NOEXEC)) {
    *why = "the drive is mounted without permission to run programs (noexec)";
    undo();
    return false;
  }
  const fs::path file = folder / ".fm4ever-check";
  const fs::path link = folder / ".fm4ever-check-link";
  bool ok = true;
  {
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << "#!/bin/sh\n";
    if (!f) {
      *why = "can't write in " + folder.string();
      ok = false;
    }
  }
  struct stat st = {};
  if (ok && (chmod(file.c_str(), 0755) != 0 || stat(file.c_str(), &st) != 0 || !(st.st_mode & S_IXUSR) ||
             access(file.c_str(), X_OK) != 0)) {
    *why = "files there can't be made runnable";
    ok = false;
  }
  if (ok && symlink(".fm4ever-check", link.c_str()) != 0) {
    *why = "symbolic links can't be made there";
    ok = false;
  }
  fs::remove(link, ec);
  fs::remove(file, ec);
  if (!ok) undo();
  return ok;
#endif
}

bool PlanProgramCopy(const fs::path& image, const fs::path& install, ProgramCopyPlan* plan, std::string* error,
                     bool compare_content) {
  *plan = ProgramCopyPlan{};
  std::error_code ec;
  for (fs::recursive_directory_iterator it(image, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::file_status st = it->symlink_status(ec);
    if (ec) break;
    if (fs::is_directory(st)) continue;
    // (lexically: fs::relative would follow a link to its target, and python/bin/python3 is one)
    const std::string rel = it->path().lexically_relative(image).generic_string();
    if (!SafeRel(rel)) continue;
    if (IsAppImageOnlyFile(rel)) continue;
    plan->all.push_back(rel);
  }
  if (ec) {
    *error = "can't read " + PathToUtf8(image) + ": " + ec.message();
    return false;
  }
  std::sort(plan->all.begin(), plan->all.end());
  for (const std::string& rel : plan->all) {
    const Diff diff = Compare(Under(image, rel), Under(install, rel), compare_content);
    if (diff == Diff::kSame) continue;
    if (diff == Diff::kTouch) {
      plan->touch.push_back(rel);
      continue;
    }
    plan->copy.push_back(rel);
    std::error_code e;
    if (!fs::is_symlink(fs::symlink_status(Under(image, rel), e))) plan->copy_bytes += fs::file_size(Under(image, rel), e);
  }
  const std::set<std::string> now(plan->all.begin(), plan->all.end());
  for (const std::string& rel : ReadList(BinFolder(install) / kProgramListName)) {
    std::error_code e;
    if (!now.count(rel) && fs::exists(fs::symlink_status(Under(install, rel), e))) plan->remove.push_back(rel);
  }
  return true;
}

bool CopyProgram(const fs::path& image, const fs::path& install, const ProgramCopyPlan& plan,
                 const std::function<void(uint64_t, uint64_t)>& progress, const std::atomic<bool>* cancel,
                 std::string* error) {
  std::error_code ec;
  fs::create_directories(install, ec);
  if (ec) {
    *error = "can't make " + PathToUtf8(install) + ": " + ec.message();
    return false;
  }
  // Folders first, empty ones too (the image has the program's whole tree).
  for (fs::recursive_directory_iterator it(image, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e;
    if (it->is_directory(e) && !it->is_symlink(e)) fs::create_directories(install / it->path().lexically_relative(image), e);
  }
  uint64_t done = 0;
  for (const std::string& rel : plan.copy) {
    if (cancel && *cancel) {
      *error = "stopped";
      return false;
    }
    const fs::path src = Under(image, rel), dst = Under(install, rel);
    const fs::path tmp = dst.parent_path() / (PathToUtf8(dst.filename()) + ".fm4new");
    fs::create_directories(dst.parent_path(), ec);
    fs::remove(tmp, ec);
    const fs::file_status st = fs::symlink_status(src, ec);
    if (fs::is_symlink(st)) {
      const fs::path target = fs::read_symlink(src, ec);
      if (!ec) fs::create_symlink(target, tmp, ec);
    } else {
      fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
#ifndef _WIN32
      if (!ec) fs::permissions(tmp, st.permissions() | fs::perms::owner_write, ec);
#endif
      if (!ec) fs::last_write_time(tmp, fs::last_write_time(src, ec), ec);
    }
    if (!ec) {
      // A folder where the image has a file (or the reverse is left to the folder walk above): replaced.
      std::error_code e;
      if (fs::is_directory(fs::symlink_status(dst, e))) fs::remove_all(dst, e);
      fs::rename(tmp, dst, ec);
    }
    if (ec) {
      *error = rel + ": " + ec.message();
      std::error_code e;
      fs::remove(tmp, e);
      return false;
    }
    std::error_code e;
    if (!fs::is_symlink(st)) done += fs::file_size(dst, e);
    if (progress) progress(done, plan.copy_bytes);
  }
  for (const std::string& rel : plan.touch) {
    // The same bytes: the image's time and modes, so the next start sees nothing to do.
    const fs::path src = Under(image, rel), dst = Under(install, rel);
    std::error_code e;
#ifndef _WIN32
    fs::permissions(dst, fs::status(src, e).permissions() | fs::perms::owner_write, e);
#endif
    fs::last_write_time(dst, fs::last_write_time(src, e), e);
  }
  for (const std::string& rel : plan.remove) {
    const fs::path p = Under(install, rel);
    std::error_code e;
    if (fs::is_directory(fs::symlink_status(p, e))) continue;  // only files and links a list named
    fs::remove(p, e);
    for (fs::path d = p.parent_path(); d != install && d.has_parent_path() && fs::is_empty(d, e) && !e;
         d = d.parent_path()) {
      fs::remove(d, e);
    }
  }
  // The list last: until it is written, a later run sees the copy as unfinished and finishes it.
  if (!WriteProgramList(install, plan.all, error)) return false;
  if (progress) progress(plan.copy_bytes, plan.copy_bytes);
  return true;
}

std::string ProgramCopyRefusal(const fs::path& install, std::string_view image_version) {
  // A journal the installed setup can act on: it settles it first. A damaged one it can't: the copy is the way out
  // (the setup then finds the install complete by its list and clears it, ClearDamagedUpdateIfComplete).
  UpdateJournal journal;
  bool exists = false;
  if (ReadUpdateJournal(install, journal, &exists, nullptr)) return "an update isn't finished there yet";
  const InstalledGame game = ReadInstalledGame(install);
  bool ok = false;
  if (!game.version.empty() && CompareVersions(game.version, image_version, &ok) > 0 && ok) {
    return "it holds FM4ever " + game.version + ", newer than this file's " + std::string(image_version);
  }
  return {};
}

bool WriteProgramList(const fs::path& install, const std::vector<std::string>& files, std::string* error) {
  const fs::path list = BinFolder(install) / kProgramListName;
  const fs::path tmp = list.parent_path() / (std::string(kProgramListName) + ".fm4new");
  std::error_code ec;
  fs::create_directories(list.parent_path(), ec);
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    for (const std::string& rel : files) f << rel << '\n';
    if (!f) {
      if (error) *error = "can't write " + PathToUtf8(tmp);
      return false;
    }
  }
  fs::rename(tmp, list, ec);
  if (ec) {
    if (error) *error = "can't write " + PathToUtf8(list) + ": " + ec.message();
    return false;
  }
  return true;
}

}  // namespace fm4setup
