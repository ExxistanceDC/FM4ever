// FM4ever Setup: applying a new release (see release_update.h).
#include "fm4setup/release_update.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <thread>

#include "durable_file.h"
#include "fm4setup/game_version.h"
#include "fm4setup/install.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/json.h"
#include "fm4setup/program_copy.h"
#include "fm4setup/sha1.h"
#include "fm4setup/sha256.h"
#include "fm4setup/update_check.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifndef FM4EVER_RELEASE_PUBLIC_KEY
#error FM4EVER_RELEASE_PUBLIC_KEY comes from setup/CMakeLists.txt
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr const char* kLockName = "update.lock";
constexpr const char* kZipRoot = "FM4ever/";
constexpr const char* kListName = "release.json";
constexpr const char* kSignatureName = "release.json.sig";
// gamecode.stamp's path in the list's terms: in bin\, and at the top of the folder in an install from before bin\
// (whose own update, run by the older setup, takes that one aside).
constexpr const char* kStampPath = "bin/gamecode.stamp";
constexpr const char* kFlatStampPath = "gamecode.stamp";
constexpr const char* kOldSuffix = ".fm4old";

std::string Lower(std::string_view text) {
  std::string s(text);
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

fs::path StagingFolder(const fs::path& dir) { return UpdateFolder(dir) / "staging"; }
fs::path JournalPath(const fs::path& dir) { return UpdateFolder(dir) / "journal.json"; }
fs::path Under(const fs::path& base, std::string_view rel) { return (base / PathFromUtf8(rel)).make_preferred(); }
fs::path OldOf(const fs::path& dir, const std::string& rel) { return Under(dir, rel + kOldSuffix); }

bool Exists(const fs::path& p) {
  std::error_code ec;
  const fs::file_status s = fs::symlink_status(LongPath(p), ec);
  return !ec && fs::exists(s);
}

bool IsFile(const fs::path& p) {
  std::error_code ec;
  return fs::is_regular_file(fs::symlink_status(LongPath(p), ec));
}

bool Fault(const UpdateControl& c, std::string_view point, std::string_view path) {
  return c.fault && c.fault(point, path);
}

void WaitMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// So a rename survives a power cut on Linux and macOS; NTFS's own log does it on Windows.
void FlushFolder(const fs::path& folder) {
#ifndef _WIN32
  const int fd = open(folder.c_str(), O_RDONLY);
  if (fd >= 0) {
    fsync(fd);
    close(fd);
  }
#else
  (void)folder;
#endif
}

bool RenameOnce(const fs::path& from, const fs::path& to, std::string* why) {
  std::error_code ec;
  fs::rename(LongPath(from), LongPath(to), ec);
  if (ec && why) *why = ec.message();
  return !ec;
}

// A rename blocked by antivirus is tried again.
bool RenameFile(const fs::path& from, const fs::path& to, std::string_view point, const UpdateControl& c, std::string* why) {
  if (Fault(c, point, PathToUtf8(to))) {
    if (why) *why = "a test's failure";
    return false;
  }
  for (int i = 0; i < std::max(1, c.rename_tries); ++i) {
    if (i) WaitMs(c.rename_wait_ms);
    if (RenameOnce(from, to, why)) {
      FlushFolder(to.parent_path());
      return true;
    }
  }
  return false;
}

bool RemoveFile(const fs::path& p, std::string_view point, const UpdateControl& c, std::string* why) {
  if (Fault(c, point, PathToUtf8(p))) {
    if (why) *why = "a test's failure";
    return false;
  }
  const fs::path lp = LongPath(p);
  std::error_code ec;
  for (int i = 0; i < std::max(1, c.delete_tries); ++i) {
    if (i) WaitMs(c.delete_wait_ms);
    fs::remove(lp, ec);
    if (!ec) return true;
    // A read-only file: unzipping tools can keep that mark, and Windows won't delete it with the mark on.
    std::error_code e2;
    fs::permissions(lp, fs::perms::owner_write, fs::perm_options::add, e2);
  }
  if (why) *why = ec.message();
  return false;
}

// Folders left empty on the way from a removed file up to, not including, the install folder.
void PruneEmptyParents(const fs::path& dir, const std::string& rel) {
  for (fs::path p = PathFromUtf8(rel).parent_path(); !p.empty(); p = p.parent_path()) {
    const fs::path full = LongPath(Under(dir, PathToUtf8(p)));
    std::error_code ec;
    if (!fs::is_directory(full, ec) || !fs::is_empty(full, ec) || ec) return;
    fs::remove(full, ec);
    if (ec) return;
  }
}

bool ReadAllText(const fs::path& p, std::string& out) {
  std::ifstream f(LongPath(p), std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !f.bad();
}

std::string Sha256Hex(std::string_view bytes) {
  Sha256 s;
  s.Update(bytes.data(), bytes.size());
  const Sha256Digest d = s.Final();
  return ToHex(d.data(), d.size());
}

bool IsSha256Hex(std::string_view s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool GetSize(const JsonValue* v, uint64_t& out) {
  if (!v || !v->IsNumber() || v->number < 0 || v->number > 9007199254740992.0) return false;
  out = uint64_t(v->number);
  return double(out) == v->number;
}

bool GetStrings(const JsonValue& root, const char* key, std::vector<std::string>& out) {
  const JsonValue* v = root.Find(key);
  if (!v || !v->IsArray()) return false;
  out.clear();
  for (const JsonValue& e : v->array) {
    if (!e.IsString()) return false;
    out.push_back(e.string);
  }
  return true;
}

bool Refuse(std::string* error, std::string text) {
  if (error) *error = std::move(text);
  return false;
}

// --- The journal --------------------------------------------------------------------------------------------

const char* StateName(UpdateState s) {
  switch (s) {
    case UpdateState::kDownloading: return "downloading";
    case UpdateState::kStaged: return "staged";
    case UpdateState::kSwapping: return "swapping";
    case UpdateState::kSwapped: return "swapped";
    case UpdateState::kFinishing: return "finishing";
    case UpdateState::kDone: return "done";
  }
  return "";
}

// Journal paths and versions are plain ASCII (checked when read and when planned), so nothing needs escaping
// but the two JSON specials.
std::string Quote(std::string_view s) {
  std::string q = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') q.push_back('\\');
    q.push_back(c);
  }
  q.push_back('"');
  return q;
}

// Written beside itself and renamed over, so a power cut leaves the whole old journal or the whole new one.
bool WriteJournal(const fs::path& dir, const UpdateJournal& j, const UpdateControl& c, std::string* why) {
  std::string t = "{\n  \"state\": " + Quote(StateName(j.state)) + ",\n  \"from\": " + Quote(j.from) + ",\n  \"to\": " + Quote(j.to) +
                  ",\n  \"actions\": [";
  for (size_t i = 0; i < j.actions.size(); ++i) {
    const UpdateAction& a = j.actions[i];
    const char* kind = a.kind == UpdateAction::Kind::kReplace ? "replace" : a.kind == UpdateAction::Kind::kAdd ? "add" : "remove";
    t += std::string(i ? ",\n" : "\n") + "    {\"kind\":\"" + kind + "\",\"path\":" + Quote(a.path) + ",\"sha256\":" + Quote(a.sha256) +
         ",\"size\":" + std::to_string(a.size) + ",\"keep_old\":" + (a.keep_old ? "true" : "false") + "}";
  }
  t += "\n  ]\n}\n";
  const fs::path path = JournalPath(dir);
  fs::path temp = path;
  temp += ".tmp";
  if (Fault(c, "journal-write", StateName(j.state))) return Refuse(why, "a test's failure");
  {
    DurableFile f;
    if (!f.Open(temp) || !f.Write(t.data(), t.size()) || !f.Finish()) return Refuse(why, "cannot write the update's journal");
  }
  if (Fault(c, "journal-rename", StateName(j.state))) return Refuse(why, "a test's failure");
  if (!RenameOnce(temp, path, why)) return false;
  FlushFolder(UpdateFolder(dir));
  return true;
}

// The folder's contents but the lock (the update is over, or never moved a file): the journal goes last, so a
// power cut part-way only repeats this.
bool ClearUpdateFolder(const fs::path& dir, const UpdateControl& c, std::string* why) {
  const fs::path folder = LongPath(UpdateFolder(dir));
  const fs::path journal = LongPath(JournalPath(dir));
  std::error_code ec;
  std::vector<fs::path> items;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path name = it->path().filename();
    if (name != kLockName && name != "journal.json") items.push_back(it->path());
  }
  bool ok = true;
  for (const fs::path& p : items) {
    if (Fault(c, "clear", PathToUtf8(p.filename()))) {
      ok = false;
      continue;
    }
    std::error_code e2;
    fs::remove_all(p, e2);
    if (e2) {
      if (why) *why = e2.message();
      ok = false;
    }
  }
  if (!ok) return false;
  if (Fault(c, "journal-remove", "")) return Refuse(why, "a test's failure");
  std::error_code e3;
  fs::remove(journal, e3);
  if (e3) return Refuse(why, e3.message());
  FlushFolder(UpdateFolder(dir));
  return true;
}

// The internal names the update itself moves, beyond what a list may name.
bool JournalPathAllowed(const UpdateAction& a) {
  if (a.path == kStampPath || a.path == kFlatStampPath) return a.kind == UpdateAction::Kind::kRemove;
  if (a.path == kListName || a.path == kSignatureName) return a.kind != UpdateAction::Kind::kRemove;
  return ReleasePathProblem(a.path).empty();
}

// --- The swap and the way back --------------------------------------------------------------------------------

// Undoes whatever the actions got done, newest first; safe to repeat after a power cut part-way. What won't move
// goes in blocked, and the rest is still tried.
bool RollBack(const fs::path& dir, const UpdateJournal& j, const UpdateControl& c, std::vector<std::string>& blocked) {
  for (auto it = j.actions.rbegin(); it != j.actions.rend(); ++it) {
    const UpdateAction& a = *it;
    const fs::path path = Under(dir, a.path);
    const fs::path old = OldOf(dir, a.path);
    std::string why;
    if (Exists(old)) {
      if (Exists(path) && !RemoveFile(path, "rollback-delete", c, &why)) {
        blocked.push_back(a.path);
        continue;
      }
      if (!RenameFile(old, path, "rollback-rename", c, &why)) {
        blocked.push_back(a.path);
        continue;
      }
    } else if (a.kind == UpdateAction::Kind::kAdd && Exists(path) && !Exists(Under(StagingFolder(dir), a.path))) {
      if (!RemoveFile(path, "rollback-delete", c, &why)) {
        blocked.push_back(a.path);
        continue;
      }
    }
    if (a.kind == UpdateAction::Kind::kAdd) PruneEmptyParents(dir, a.path);
  }
  return blocked.empty();
}

// Whether every action of the journal is in fact done, each new file's hash checked.
bool AllActionsDone(const fs::path& dir, const UpdateJournal& j) {
  for (const UpdateAction& a : j.actions) {
    const fs::path path = Under(dir, a.path);
    const fs::path old = OldOf(dir, a.path);
    switch (a.kind) {
      case UpdateAction::Kind::kRemove:
        if (Exists(path) || !Exists(old)) return false;
        break;
      case UpdateAction::Kind::kReplace:
        if (!Exists(old)) return false;
        [[fallthrough]];
      case UpdateAction::Kind::kAdd:
        if (!IsFile(path) || Sha256File(LongPath(path)) != a.sha256) return false;
        break;
    }
  }
  return true;
}

UpdateResult GoBack(const fs::path& dir, const UpdateJournal& j, const UpdateControl& c, std::string error) {
  UpdateResult r;
  r.error = std::move(error);
  if (!RollBack(dir, j, c, r.blocked)) {
    r.outcome = UpdateOutcome::kCouldNotGoBack;
    return r;
  }
  std::string why;
  if (!ClearUpdateFolder(dir, c, &why)) {
    // Everything is back; a leftover journal is only cleared again on the next start.
    r.blocked.push_back("the update's working folder");
    r.outcome = UpdateOutcome::kCouldNotGoBack;
    return r;
  }
  r.outcome = UpdateOutcome::kRolledBack;
  return r;
}

UpdateResult Abandon(const fs::path& dir, const UpdateControl& c, std::string error) {
  UpdateResult r;
  r.outcome = UpdateOutcome::kNothingChanged;
  r.error = std::move(error);
  std::string why;
  ClearUpdateFolder(dir, c, &why);  // if this fails, the next start's recovery clears it
  return r;
}

// The .fm4old files that are left, and the folders that leaves empty. False if one wouldn't go.
bool RemoveOldFiles(const fs::path& dir, const UpdateJournal& j, const UpdateControl& c) {
  bool all = true;
  for (const UpdateAction& a : j.actions) {
    const fs::path old = OldOf(dir, a.path);
    std::string why;
    if (Exists(old)) {
      const bool gone = a.keep_old ? RenameFile(old, Under(dir, a.path + ".old"), "finish-keep", c, &why) : RemoveFile(old, "finish-delete", c, &why);
      if (!gone) all = false;
    }
    if (a.kind == UpdateAction::Kind::kRemove) PruneEmptyParents(dir, a.path);
  }
  return all;
}

// MoveFlatGameCode (the header's).
bool MoveFlatGameCodeIn(const fs::path& dir, const UpdateControl& c) {
#ifndef _WIN32
  // Linux: the game code's place is beside FM4ever (GameCodeFolder); there is no older, flat layout to move from.
  (void)dir;
  (void)c;
  return true;
#endif
  bool all = true;
  std::error_code ec;
  const fs::path bin = BinFolder(dir);
  for (const GameModule& m : kGameModules) {
    const fs::path flat = dir / m.dll;
    if (!IsFile(flat)) continue;
    std::string why;
    fs::create_directories(LongPath(bin), ec);
    // bin\'s own copy wins: it is the one a build or an earlier move put there.
    const bool gone = Exists(bin / m.dll) ? RemoveFile(flat, "move-game-code", c, &why)
                                          : RenameFile(flat, bin / m.dll, "move-game-code", c, &why);
    if (!gone) all = false;
  }
  // A flat stamp names the DLLs beside the exe: never the right one now. bin\'s is written once they are checked.
  const fs::path flat_stamp = Under(dir, kFlatStampPath);
  std::string why;
  if (IsFile(flat_stamp) && !RemoveFile(flat_stamp, "move-game-code", c, &why)) all = false;
  return all;
}

UpdateResult FinishFromJournal(const fs::path& dir, UpdateJournal j, const UpdateControl& c) {
  UpdateResult r;
  r.outcome = UpdateOutcome::kNeedsGameCode;
  if (j.state != UpdateState::kFinishing) {
    j.state = UpdateState::kFinishing;
    std::string why;
    if (!WriteJournal(dir, j, c, &why)) {
      r.outcome = UpdateOutcome::kNeedsFinish;
      r.error = why;
      return r;
    }
  }
  for (const UpdateAction& a : j.actions) {
    const fs::path old = OldOf(dir, a.path);
    std::string why;
    if (Exists(old)) {
      if (a.keep_old) {
        const fs::path kept = Under(dir, a.path + ".old");
        if (!RenameFile(old, kept, "finish-keep", c, &why)) r.blocked.push_back(a.path + kOldSuffix);
      } else if (!RemoveFile(old, "finish-delete", c, &why)) {
        r.blocked.push_back(a.path + kOldSuffix);
      }
    }
    if (a.kind == UpdateAction::Kind::kRemove) PruneEmptyParents(dir, a.path);
  }
  // From a flat install (an older setup applied this release's list, which knows nothing of the game code): the
  // game code into bin\ now, so the new setup's check finds it there and builds only if it is really stale.
  MoveFlatGameCodeIn(dir, c);
#ifndef _WIN32
  // Linux: every listed program runnable, and the AppImage copy's list the release's. Not a reason to stop:
  // the files are in place either way.
  SettleProgramFiles(dir, nullptr);
#endif
  std::error_code ec;
  fs::remove_all(LongPath(StagingFolder(dir)), ec);
  return r;
}

}  // namespace

// --- Linux's program files after an update -------------------------------------------------------

bool ProgramNeedsExecBit(const ReleaseFileEntry& f, bool is_regular_file, fs::perms now) {
  constexpr fs::perms kRun = fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec;
  return f.exec && is_regular_file && (now & kRun) != kRun;
}

bool SettleProgramFiles(const fs::path& dir, std::string* error) {
  std::string text;
  ReleaseList list;
  if (!ReadAllText(Under(dir, kListName), text)) return Refuse(error, "no release.json beside the program");
  if (!ParseReleaseList(text, list, error)) return false;
  bool ok = true;
  std::vector<std::string> files;
  for (const ReleaseFileEntry& f : list.files) {
    files.push_back(f.path);
    const fs::path p = Under(dir, f.path);
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(LongPath(p), ec);
    if (ec || !ProgramNeedsExecBit(f, fs::is_regular_file(st), st.permissions())) continue;
    fs::permissions(LongPath(p), fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
    if (ec) {
      ok = false;
      if (error) *error = f.path + " can't be made runnable: " + ec.message();
    }
  }
  files.push_back(kListName);
  files.push_back(kSignatureName);
  std::sort(files.begin(), files.end());
  std::string why;
  if (!WriteProgramList(dir, files, &why)) return Refuse(error, why);
  return ok;
}

// --- The key and the names -------------------------------------------------------------------------------------

const Ed25519PublicKey& BuiltInReleaseKey() {
  // With its label, so the release scripts can read which key an exe holds (ReleaseFiles.ps1, Get-SetupExeProblems).
  static const char kLabelled[] = "FM4EVER-RELEASE-KEY:" FM4EVER_RELEASE_PUBLIC_KEY;
  static const Ed25519PublicKey key = [] {
    Ed25519PublicKey k{};
    ParsePublicKeyText(kLabelled + 20, k);  // setup/CMakeLists.txt refuses anything but 64 hex digits
    return k;
  }();
  return key;
}

std::string ReleasePathProblem(std::string_view path) {
  std::string problem = ZipNameProblem(path);
  if (!problem.empty()) return problem;
  const std::string p = Lower(path);
  // The design's "never touched" table, as scripts\build\ReleaseFiles.ps1 has it. The game code and its stamp in bin\,
  // and where an install from before bin\ has them (setup moves those into bin\: MoveFlatGameCode).
  // Linux: its game code beside FM4ever, and the AppImage copy's own list of what it brought.
  static const char* const kFiles[] = {"fm4.user.toml", "fm4.user.toml.bak", "fm4.toml.old", "portable.txt", "fm4-run.log",
                                       "imgui.ini", "nvngx_dlss.dll", "fm4_setup.txt", "bin/gamecode.stamp", "bin/fm4_game.dll",
                                       "bin/fm4_xmediafacade_default.dll", "bin/fm4_speechfacade_default.dll", "gamecode.stamp",
                                       "fm4_game.dll", "fm4_xmediafacade_default.dll", "fm4_speechfacade_default.dll",
                                       "fm4_game.so", "fm4_xmediafacade_default.so", "fm4_speechfacade_default.so",
                                       "bin/program-files.txt"};
  static const char* const kFolders[] = {"game", "update", "user", "cache", "logs", "backups", "dlss", "screenshots",
                                         "benchmarks", "arcade", "gamebuild/work", "fm4_installed", "fm4_convert", ".fm4update",
                                         "optional content"};  // the optional content kept next to the game files
  for (const char* f : kFiles) {
    if (p == f) return std::string("the protected file ") + f;
  }
  for (const char* d : kFolders) {
    const std::string dir = std::string(d) + "/";
    if (p == d || p.rfind(dir, 0) == 0) return std::string("the protected folder ") + d;
  }
  const std::string name = PathToUtf8(PathFromUtf8(p).filename());
  static const char* const kNames[] = {"nvngx_dlss.dll", "nvngx_dlssg.dll", "sl.dlss_g.dll", "loading.png", "fpk.exe",
                                       "fm4ever_release_sign.exe", "fm4ever_update_tool.exe"};
  for (const char* n : kNames) {
    if (name == n) return std::string("the protected name ") + n;
  }
  static const char* const kEndings[] = {".new", kOldSuffix, ".fm4key"};
  for (const char* e : kEndings) {
    const size_t n = std::strlen(e);
    if (name.size() >= n && name.compare(name.size() - n, n, e) == 0) return std::string("a name ending in ") + e;
  }
  return {};
}

bool ParseReleaseList(std::string_view text, ReleaseList& out, std::string* error) {
  if (text.size() > kMaxReleaseListBytes) return Refuse(error, "the release's list is too large");
  JsonValue root;
  std::string why;
  if (!ParseJson(text, root, &why) || !root.IsObject()) return Refuse(error, "the release's list is not valid: " + why);
  ReleaseList l;
  auto str = [&](const char* key, std::string& to) {
    const JsonValue* v = root.Find(key);
    if (!v || !v->IsString()) return false;
    to = v->string;
    return true;
  };
  if (!str("version", l.version) || !str("flavour", l.flavour) || !str("zip_sha256", l.zip_sha256) ||
      !str("min_setup_version", l.min_setup_version) || !str("game_code", l.game_code) || !GetSize(root.Find("zip_size"), l.zip_size) ||
      !GetStrings(root, "notes", l.notes) || !GetStrings(root, "retired", l.retired) ||
      !GetStrings(root, "built_by_setup", l.built_by_setup)) {
    return Refuse(error, "the release's list lacks a field or has one of the wrong kind");
  }
  if (!ParseVersion(l.version, nullptr) || !ParseVersion(l.min_setup_version, nullptr)) return Refuse(error, "the release's list has a bad version");
  if (l.flavour != "development" && l.flavour != "end-user") return Refuse(error, "the release's list has an unknown flavour");
  if (l.game_code != "none" && l.game_code != "hooks" && l.game_code != "kit") return Refuse(error, "the release's list has an unknown game_code");
  if (!l.zip_sha256.empty() && !IsSha256Hex(l.zip_sha256)) return Refuse(error, "the release's list has a bad zip hash");
  if (l.notes.size() > 20) return Refuse(error, "the release's list has too many notes");
  const JsonValue* files = root.Find("files");
  if (!files || !files->IsArray()) return Refuse(error, "the release's list has no files");
  std::set<std::string> seen;
  uint64_t total = 0;
  for (const JsonValue& v : files->array) {
    ReleaseFileEntry f;
    const JsonValue* path = v.Find("path");
    const JsonValue* sha = v.Find("sha256");
    const JsonValue* exec = v.Find("exec");
    const JsonValue* replace = v.Find("replace");
    if (!path || !path->IsString() || !sha || !sha->IsString() || !exec || exec->type != JsonValue::Type::kBool || !replace ||
        !replace->IsString() || !GetSize(v.Find("size"), f.size)) {
      return Refuse(error, "the release's list has a file entry that isn't complete");
    }
    f.path = path->string;
    f.sha256 = sha->string;
    f.exec = exec->boolean;
    f.replace = replace->string;
    const std::string problem = ReleasePathProblem(f.path);
    if (!problem.empty()) return Refuse(error, "the release's list names " + f.path + ": " + problem);
    const std::string lower = Lower(f.path);
    if (lower == kListName || lower == kSignatureName) return Refuse(error, "the release's list names itself");
    if (!seen.insert(lower).second) return Refuse(error, "the release's list names " + f.path + " twice (case doesn't count)");
    if (!IsSha256Hex(f.sha256)) return Refuse(error, "the release's list has a bad hash for " + f.path);
    if (f.replace != "changed" && f.replace != "always") return Refuse(error, "the release's list has an unknown replace for " + f.path);
    if (f.size > kMaxReleaseFileBytes) return Refuse(error, f.path + " is too large for a release");
    total += f.size;
    if (total > kMaxReleaseTotalBytes) return Refuse(error, "the release is too large");
    l.files.push_back(std::move(f));
  }
  for (const std::string& r : l.retired) {
    const std::string problem = ReleasePathProblem(r);
    if (!problem.empty()) return Refuse(error, "the release's list would remove " + r + ": " + problem);
  }
  for (const std::string& b : l.built_by_setup) {
    // This platform's names, or the other's (Windows' .dll, Linux's .so; a list of either is read on both, as
    // the release scripts' tools do). Every one of them is protected by name either way (ReleasePathProblem).
    const bool known = std::any_of(std::begin(kGameModules), std::end(kGameModules), [&](const GameModule& m) {
      const std::string dll = m.dll;
      const std::string stem = dll.substr(0, dll.rfind('.'));
      return b == stem + ".dll" || b == stem + ".so";
    });
    if (!known) return Refuse(error, "the release's list names an unknown game-code file: " + b);
  }
  out = std::move(l);
  return true;
}

bool VerifyReleaseList(std::string_view text, std::string_view signature_text, const Ed25519PublicKey& key, ReleaseList& out,
                       std::string* error) {
  Ed25519Signature sig;
  if (!ParseSignatureText(signature_text, sig)) return Refuse(error, "the release's signature file isn't a signature");
  if (!VerifyEd25519(key, text.data(), text.size(), sig)) {
    return Refuse(error, "the release's signature doesn't match: it was changed, or it isn't an FM4ever release");
  }
  return ParseReleaseList(text, out, error);
}

bool ReleaseListsAgree(const ReleaseList& outer, const ReleaseList& inner) {
  return inner.zip_sha256.empty() && inner.zip_size == 0 && outer.version == inner.version && outer.flavour == inner.flavour &&
         outer.notes == inner.notes && outer.min_setup_version == inner.min_setup_version && outer.game_code == inner.game_code &&
         outer.retired == inner.retired && outer.built_by_setup == inner.built_by_setup && outer.files == inner.files;
}

// --- The check ---------------------------------------------------------------------------------------------------

namespace {

bool ReadEntryText(const fs::path& zip, const ZipEntry& e, std::string& out, std::string* error) {
  if (e.size > kMaxReleaseListBytes) return Refuse(error, "the release's list is too large");
  ZipEntryReader r;
  if (!r.Open(zip, e, error)) return false;
  out.resize(size_t(e.size));
  if (e.size && !r.ReadAt(0, out.data(), out.size())) return Refuse(error, "the zip's entry " + e.name + " is damaged");
  return r.Finish(error);
}

}  // namespace

bool CheckReleaseZip(const ReleaseCheckInput& in, CheckedRelease& out, std::string* error) {
  out = CheckedRelease{};
  out.zip = in.zip;
  ReleaseList outer;
  const bool has_outer = !in.outer_list.empty() || !in.outer_signature.empty();
  if (has_outer) {
    if (!VerifyReleaseList(in.outer_list, in.outer_signature, in.key, outer, error)) return false;
    if (!IsSha256Hex(outer.zip_sha256)) return Refuse(error, "the release's list has no hash for its zip");
    std::error_code ec;
    if (fs::file_size(LongPath(in.zip), ec) != outer.zip_size || ec) return Refuse(error, "the zip isn't the size the release's list says");
    if (Sha256File(LongPath(in.zip)) != outer.zip_sha256) return Refuse(error, "the zip isn't the one the release's list names");
  }
  std::vector<ZipEntry> entries;
  if (!ReadZipDirectory(LongPath(in.zip), entries, error)) return false;
  const fs::path zip = LongPath(in.zip);
  return CheckReleaseDirectory(in, has_outer ? &outer : nullptr, entries,
                               [&](const ZipEntry& e, std::string& text, std::string* why) { return ReadEntryText(zip, e, text, why); }, out, error);
}

bool CheckReleaseDirectory(const ReleaseCheckInput& in, const ReleaseList* outer, const std::vector<ZipEntry>& entries,
                           const std::function<bool(const ZipEntry&, std::string&, std::string*)>& read_text, CheckedRelease& out, std::string* error) {
  out = CheckedRelease{};
  out.zip = in.zip;
  const bool has_outer = outer != nullptr;
  std::set<std::string> seen;
  const ZipEntry* inner_list = nullptr;
  const ZipEntry* inner_sig = nullptr;
  const std::string root = kZipRoot;
  std::map<std::string, ZipEntry> files;
  uint64_t total = 0;
  for (const ZipEntry& e : entries) {
    const std::string problem = ZipEntryProblem(e);
    if (!problem.empty()) return Refuse(error, "the zip's entry " + e.name + " is refused: " + problem);
    if (e.name.rfind(root, 0) != 0) return Refuse(error, "the zip's entry " + e.name + " is outside its FM4ever folder");
    const std::string rel = e.name.substr(root.size());
    if (!seen.insert(Lower(rel)).second) return Refuse(error, "the zip names " + rel + " twice (case doesn't count)");
    if (e.size > kMaxReleaseFileBytes) return Refuse(error, rel + " is too large for a release");
    total += e.size;
    if (total > kMaxReleaseTotalBytes) return Refuse(error, "the release is too large");
    if (rel == kListName) {
      inner_list = &e;
    } else if (rel == kSignatureName) {
      inner_sig = &e;
    } else {
      files[rel] = e;
    }
  }
  if (!inner_list || !inner_sig) return Refuse(error, "the zip has no signed list: it isn't an FM4ever release");
  if (inner_list->size > kMaxReleaseListBytes || inner_sig->size > kMaxReleaseListBytes) return Refuse(error, "the release's list is too large");
  if (!read_text(*inner_list, out.inner_list, error) || !read_text(*inner_sig, out.inner_signature, error)) return false;
  if (!VerifyReleaseList(out.inner_list, out.inner_signature, in.key, out.list, error)) return false;
  // The list inside can't name the zip it is in: its zip fields are empty, always.
  if (!out.list.zip_sha256.empty() || out.list.zip_size != 0) return Refuse(error, "the list inside the zip has zip fields it can't have");
  if (has_outer && !ReleaseListsAgree(*outer, out.list)) return Refuse(error, "the list inside the zip isn't the list beside it");
  // Every entry is listed, every listed file is there at the listed size. Only the two list files go unlisted.
  std::set<std::string> listed;
  for (const ReleaseFileEntry& f : out.list.files) {
    listed.insert(f.path);
    const auto it = files.find(f.path);
    if (it == files.end()) return Refuse(error, "the release's list names " + f.path + ", which isn't in the zip");
    if (it->second.size != f.size) return Refuse(error, f.path + " in the zip isn't the size the release's list says");
  }
  for (const auto& [rel, e] : files) {
    if (!listed.count(rel)) return Refuse(error, "the zip holds " + rel + ", which its list doesn't name");
  }
  out.entries = std::move(files);
  // This setup must be able to apply it, and it must be newer unless the player said otherwise.
  bool ok = false;
  const int setup_cmp = CompareVersions(in.setup_version, out.list.min_setup_version, &ok);
  if (!ok || setup_cmp < 0) {
    out.setup_too_old = true;
    return Refuse(error, "this setup is too old to apply version " + out.list.version);
  }
  const int cmp = CompareVersions(out.list.version, in.installed_version, &ok);
  if (!ok) return Refuse(error, "the installed version can't be read");
  if (cmp <= 0) {
    out.not_newer = true;
    if (!in.allow_not_newer) {
      return Refuse(error, "version " + out.list.version + " isn't newer than the installed " + in.installed_version);
    }
  }
  return true;
}

// --- The lock ----------------------------------------------------------------------------------------------------

bool UpdateLock::Acquire(const fs::path& exe_dir, int wait_ms, std::string* error) {
  Release();
  busy_ = false;
  dir_ = exe_dir;
  std::error_code ec;
  fs::create_directories(LongPath(UpdateFolder(exe_dir)), ec);
  if (ec) return Refuse(error, "the update's working folder can't be made: " + ec.message());
  const fs::path file = LongPath(UpdateFolder(exe_dir) / kLockName);
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
  for (;;) {
#ifdef _WIN32
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      handle_ = h;
      held_ = true;
      return true;
    }
    const DWORD err = GetLastError();
    // Access denied also covers a lock file on its way out, for a moment.
    busy_ = err == ERROR_SHARING_VIOLATION || (err == ERROR_ACCESS_DENIED && Exists(UpdateFolder(exe_dir) / kLockName));
#else
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0) {
      fd_ = fd;
      held_ = true;
      return true;
    }
    busy_ = fd >= 0;
    if (fd >= 0) close(fd);
#endif
    if (!busy_ || std::chrono::steady_clock::now() >= until) break;
    WaitMs(50);
  }
  std::error_code e2;
  fs::remove(LongPath(UpdateFolder(exe_dir)), e2);  // only when empty; this call may have made it
  return Refuse(error, busy_ ? "another FM4ever Setup is updating this folder" : "the update's lock can't be made here");
}

void UpdateLock::Release() {
  if (!held_) return;
#ifdef _WIN32
  CloseHandle(static_cast<HANDLE>(handle_));
  handle_ = nullptr;
#else
  std::error_code e1;
  fs::remove(UpdateFolder(dir_) / kLockName, e1);
  close(fd_);
  fd_ = -1;
#endif
  held_ = false;
  std::error_code ec;
  fs::remove(LongPath(UpdateFolder(dir_)), ec);  // only when empty
}

// --- The plan --------------------------------------------------------------------------------------------------

std::string UpdatePreflight(const Layout& layout) {
  if (layout.from_config || layout.user_override) {
    return "This is a development copy: its folders are set by hand, so it isn't updated this way.";
  }
  std::string why;
  if (!CanWriteTo(layout.exe_dir, &why)) return "FM4ever's folder can't be written to: " + why;
  return {};
}

bool PlanUpdate(const fs::path& dir, const CheckedRelease& release, UpdatePlan& plan, const UpdateControl& c, std::string* error) {
  plan = UpdatePlan{};
  const ReleaseList& list = release.list;
  // The list of the version installed. A damaged one, or none (an install from before lists), counts as none.
  ReleaseList installed;
  bool have_installed = false;
  std::string text;
  if (ReadAllText(Under(dir, kListName), text)) have_installed = ParseReleaseList(text, installed, nullptr);
  std::map<std::string, std::string> installed_hash;
  for (const ReleaseFileEntry& f : installed.files) installed_hash[Lower(f.path)] = f.sha256;

  std::set<std::string> wanted;
  uint64_t total = 0, done = 0;
  for (const ReleaseFileEntry& f : list.files) total += f.size;
  std::vector<UpdateAction> changes;
  for (const ReleaseFileEntry& f : list.files) {
    wanted.insert(Lower(f.path));
    const fs::path path = Under(dir, f.path);
    UpdateAction a;
    a.path = f.path;
    a.sha256 = f.sha256;
    a.size = f.size;
    if (!Exists(path)) {
      a.kind = UpdateAction::Kind::kAdd;
    } else {
      // A symbolic link where the list has a file (Linux: an install from before the package, Python's
      // bin/python3): renamed aside as a file would be, whatever it points at.
      std::error_code lec;
      const bool link = fs::is_symlink(fs::symlink_status(LongPath(path), lec));
      if (!link && !IsFile(path)) return Refuse(error, f.path + " is a folder in this install");
      const std::string now = link ? std::string() : Sha256File(LongPath(path));
      if (!link && now.empty()) return Refuse(error, f.path + " can't be read");
      if (!link && now == f.sha256) {
        ++plan.unchanged;
        done += f.size;
        continue;
      }
      a.kind = UpdateAction::Kind::kReplace;
      if (f.replace == "always") {
        // The player's edit is kept: its hash isn't the one the installed list has (or there is no list to tell).
        const auto it = installed_hash.find(Lower(f.path));
        a.keep_old = it == installed_hash.end() || it->second != now;
        plan.settings_kept = plan.settings_kept || a.keep_old;
      }
    }
    plan.stage_bytes += f.size;
    changes.push_back(std::move(a));
    done += f.size;
    if (c.progress) c.progress(done, total);
  }
  // What no longer ships: in the installed list and not in this one, or named by this one's retired list. A file
  // in neither stays, whoever's it is. A damaged name in either never gets this far (ParseReleaseList).
  std::set<std::string> gone;
  std::vector<UpdateAction> removals;
  auto remove = [&](const std::string& rel) {
    const std::string lower = Lower(rel);
    if (wanted.count(lower) || !gone.insert(lower).second || !IsFile(Under(dir, rel))) return;
    if (!ReleasePathProblem(rel).empty()) return;
    UpdateAction a;
    a.kind = UpdateAction::Kind::kRemove;
    a.path = rel;
    removals.push_back(std::move(a));
  };
  if (have_installed) {
    for (const ReleaseFileEntry& f : installed.files) remove(f.path);
  }
  for (const std::string& r : list.retired) remove(r);

  // The stamp first, so the game can't start half-updated; setup's own exe last, so a new setup can only ever be
  // running when everything else is in place. A flat install's stamp too, if one is left.
  for (const char* stamp : {kStampPath, kFlatStampPath}) {
    if (!IsFile(Under(dir, stamp))) continue;
    UpdateAction a;
    a.kind = UpdateAction::Kind::kRemove;
    a.path = stamp;
    plan.actions.push_back(std::move(a));
  }
  plan.actions.insert(plan.actions.end(), removals.begin(), removals.end());
  // Setup's own file by this platform's name (FM4ever-Setup on Linux).
  const std::string setup_name = Lower(kSetupExeName);
  const auto setup_last = [&setup_name](const UpdateAction& x, const UpdateAction& y) {
    const bool sx = Lower(x.path) == setup_name, sy = Lower(y.path) == setup_name;
    if (sx != sy) return sy;
    return x.path < y.path;
  };
  std::stable_sort(changes.begin(), changes.end(), setup_last);
  // The list goes in just before setup: an install's list names what is really there, when it is complete.
  auto list_action = [&](const char* name, const std::string& bytes) {
    UpdateAction a;
    a.kind = Exists(Under(dir, name)) ? UpdateAction::Kind::kReplace : UpdateAction::Kind::kAdd;
    a.path = name;
    a.sha256 = Sha256Hex(bytes);
    a.size = bytes.size();
    plan.stage_bytes += a.size;
    return a;
  };
  const bool setup_changes = !changes.empty() && Lower(changes.back().path) == setup_name;
  const auto lists_at = changes.end() - (setup_changes ? 1 : 0);
  const UpdateAction list_a = list_action(kListName, release.inner_list), sig_a = list_action(kSignatureName, release.inner_signature);
  plan.actions.insert(plan.actions.end(), changes.begin(), lists_at);
  plan.actions.push_back(list_a);
  plan.actions.push_back(sig_a);
  plan.actions.insert(plan.actions.end(), lists_at, changes.end());
  return true;
}

uint64_t UpdateSpaceNeeded(const UpdatePlan& plan, const ReleaseList& list, uint64_t zip_bytes) {
  return zip_bytes + plan.stage_bytes + (list.game_code == "none" ? 0 : kGameBuildBytes);
}

// --- The journal's reader -----------------------------------------------------------------------------------------

bool ReadUpdateJournal(const fs::path& dir, UpdateJournal& out, bool* exists, std::string* error) {
  if (exists) *exists = false;
  out = UpdateJournal{};
  if (!Exists(JournalPath(dir))) return false;
  if (exists) *exists = true;
  std::string text;
  if (!ReadAllText(JournalPath(dir), text)) return Refuse(error, "the update's journal can't be read");
  JsonValue root;
  std::string why;
  if (!ParseJson(text, root, &why) || !root.IsObject()) return Refuse(error, "the update's journal is damaged: " + why);
  const std::string state = root.Str("state");
  bool known = false;
  for (UpdateState s : {UpdateState::kDownloading, UpdateState::kStaged, UpdateState::kSwapping, UpdateState::kSwapped,
                        UpdateState::kFinishing, UpdateState::kDone}) {
    if (state == StateName(s)) {
      out.state = s;
      known = true;
    }
  }
  if (!known) return Refuse(error, "the update's journal has an unknown state");
  out.from = root.Str("from");
  out.to = root.Str("to");
  const JsonValue* actions = root.Find("actions");
  if (!actions || !actions->IsArray()) return Refuse(error, "the update's journal has no actions");
  for (const JsonValue& v : actions->array) {
    UpdateAction a;
    const std::string kind = v.Str("kind");
    a.kind = kind == "replace" ? UpdateAction::Kind::kReplace : kind == "add" ? UpdateAction::Kind::kAdd : UpdateAction::Kind::kRemove;
    if (kind != "replace" && kind != "add" && kind != "remove") return Refuse(error, "the update's journal has an unknown action");
    a.path = v.Str("path");
    a.sha256 = v.Str("sha256");
    a.keep_old = v.Bool("keep_old");
    if (!GetSize(v.Find("size"), a.size)) return Refuse(error, "the update's journal has an action without a size");
    // A changed journal gets no further than the names any list is held to.
    if (!JournalPathAllowed(a)) return Refuse(error, "the update's journal names " + a.path + ", which it may not touch");
    if (a.kind != UpdateAction::Kind::kRemove && !IsSha256Hex(a.sha256)) return Refuse(error, "the update's journal has a bad hash");
    out.actions.push_back(std::move(a));
  }
  return true;
}

// --- Staging ---------------------------------------------------------------------------------------------------

bool BeginUpdate(const UpdateLock& lock, const fs::path& dir, const std::string& from, const std::string& to, const UpdateControl& c,
                 std::string* error) {
  if (!lock.held()) return Refuse(error, "the update's lock isn't held");
  bool exists = false;
  UpdateJournal j;
  ReadUpdateJournal(dir, j, &exists, nullptr);
  if (exists) return Refuse(error, "an earlier update isn't finished");
  if (!ParseVersion(from, nullptr) || !ParseVersion(to, nullptr)) return Refuse(error, "a bad version");
  j.state = UpdateState::kDownloading;
  j.from = from;
  j.to = to;
  return WriteJournal(dir, j, c, error);
}

namespace {

bool StageEntry(const fs::path& zip, const ZipEntry& e, const fs::path& to, const std::string& sha256, bool exec, const UpdateControl& c,
                uint64_t& done, uint64_t total, std::string* error) {
  ZipEntryReader r;
  if (!r.Open(LongPath(zip), e, error)) return false;
  std::error_code ec;
  fs::create_directories(LongPath(to.parent_path()), ec);
  if (ec) return Refuse(error, "cannot make a staging folder: " + ec.message());
  DurableFile f;
  if (!f.Open(to)) return Refuse(error, "cannot write " + PathToUtf8(to.filename()));
  Sha256 sha;
  std::vector<uint8_t> buf(4 << 20);
  for (uint64_t at = 0; at < e.size;) {
    if (c.cancel && c.cancel->load()) return Refuse(error, "cancelled");
    const size_t n = size_t(std::min<uint64_t>(buf.size(), e.size - at));
    if (!r.ReadAt(at, buf.data(), n)) return Refuse(error, "the zip's entry " + e.name + " is damaged (read or inflate error)");
    sha.Update(buf.data(), n);
    if (Fault(c, "stage-write", e.name) || !f.Write(buf.data(), n)) return Refuse(error, "write error on " + PathToUtf8(to.filename()) + " (disk full?)");
    at += n;
    done += n;
    if (c.progress) c.progress(done, total);
  }
  // An empty entry still gets a chance to fail, as any other would.
  if (e.size == 0 && Fault(c, "stage-write", e.name)) return Refuse(error, "write error on " + PathToUtf8(to.filename()));
  if (!r.Finish(error)) return false;
  const Sha256Digest d = sha.Final();
  if (ToHex(d.data(), d.size()) != sha256) return Refuse(error, "the zip's " + e.name + " isn't what the release's list says: it was changed");
  if (!f.Finish()) return Refuse(error, "write error on " + PathToUtf8(to.filename()) + " (disk full?)");
#ifndef _WIN32
  // The list says what runs; zip attributes made on Windows don't.
  if (exec) fs::permissions(to, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
#else
  (void)exec;
#endif
  return true;
}

bool StageText(const fs::path& to, const std::string& bytes, const UpdateControl& c, std::string* error) {
  if (Fault(c, "stage-write", PathToUtf8(to.filename()))) return Refuse(error, "a test's failure");
  std::error_code ec;
  fs::create_directories(LongPath(to.parent_path()), ec);
  DurableFile f;
  if (ec || !f.Open(to) || !f.Write(bytes.data(), bytes.size()) || !f.Finish()) return Refuse(error, "write error on the release's list");
  return true;
}

}  // namespace

bool StageUpdate(const UpdateLock& lock, const fs::path& dir, const CheckedRelease& release, const std::string& from, const UpdatePlan& plan,
                 const UpdateControl& c, std::string* error) {
  if (!lock.held()) return Refuse(error, "the update's lock isn't held");
  UpdateJournal j;
  bool exists = false;
  std::string why;
  ReadUpdateJournal(dir, j, &exists, nullptr);
  if (!exists) {
    if (!BeginUpdate(lock, dir, from, release.list.version, c, error)) return false;
  } else if (j.state != UpdateState::kDownloading) {
    return Refuse(error, "an earlier update isn't finished");
  }
  j.state = UpdateState::kDownloading;
  j.from = from;
  j.to = release.list.version;

  const auto fail = [&](std::string text) {
    Abandon(dir, c, {});
    return Refuse(error, std::move(text));
  };
  const SpaceCheck space = CheckSpace(dir, plan.stage_bytes);
  if (!space.ok) return fail("there isn't enough free space on the drive");
  std::map<std::string, const ReleaseFileEntry*> listed;
  for (const ReleaseFileEntry& f : release.list.files) listed[f.path] = &f;
  const fs::path staging = StagingFolder(dir);
  std::error_code ec;
  fs::remove_all(LongPath(staging), ec);
  uint64_t done = 0;
  for (const UpdateAction& a : plan.actions) {
    if (a.kind == UpdateAction::Kind::kRemove) continue;
    const fs::path to = Under(staging, a.path);
    // ZipNameProblem has cleared the name already: this is the second lock on leaving the staging folder.
    const fs::path rel = to.lexically_normal().lexically_relative(staging.lexically_normal());
    if (rel.empty() || *rel.begin() == "..") return fail("the release's list names a path outside its folder");
    if (a.path == kListName) {
      if (!StageText(to, release.inner_list, c, &why)) return fail(why);
      continue;
    }
    if (a.path == kSignatureName) {
      if (!StageText(to, release.inner_signature, c, &why)) return fail(why);
      continue;
    }
    const auto entry = release.entries.find(a.path);
    const auto file = listed.find(a.path);
    if (entry == release.entries.end() || file == listed.end()) return fail(a.path + " isn't in the release");
    if (!StageEntry(release.zip, entry->second, to, file->second->sha256, file->second->exec, c, done, plan.stage_bytes, &why)) return fail(why);
  }
  // What an earlier, finished update couldn't delete: these names must be free for the swap.
  for (const UpdateAction& a : plan.actions) {
    const fs::path old = OldOf(dir, a.path);
    if (Exists(old) && !RemoveFile(old, "stage-clear-old", c, &why)) return fail(a.path + kOldSuffix + " can't be deleted: " + why);
  }
  j.state = UpdateState::kStaged;
  j.actions = plan.actions;
  if (!WriteJournal(dir, j, c, &why)) return fail(why);
  return true;
}

// --- The swap ------------------------------------------------------------------------------------------------------

UpdateResult SwapUpdate(const UpdateLock& lock, const fs::path& dir, const UpdateControl& c) {
  UpdateResult r;
  r.outcome = UpdateOutcome::kNothingChanged;
  if (!lock.held()) {
    r.error = "the update's lock isn't held";
    return r;
  }
  UpdateJournal j;
  bool exists = false;
  if (!ReadUpdateJournal(dir, j, &exists, &r.error) || j.state != UpdateState::kStaged) {
    if (r.error.empty()) r.error = "the update isn't staged";
    return r;
  }
  // Read back from the disk: nothing runs that doesn't match the signed list as it is now.
  for (const UpdateAction& a : j.actions) {
    if (a.kind == UpdateAction::Kind::kRemove) continue;
    if (Fault(c, "verify", a.path) || Sha256File(LongPath(Under(StagingFolder(dir), a.path))) != a.sha256) {
      return Abandon(dir, c, "a staged file changed after it was checked: " + a.path);
    }
  }
  j.state = UpdateState::kSwapping;
  std::string why;
  if (!WriteJournal(dir, j, c, &why)) return Abandon(dir, c, why);
  uint64_t moved = 0;
  for (const UpdateAction& a : j.actions) {
    const fs::path path = Under(dir, a.path);
    const fs::path old = OldOf(dir, a.path);
    if (c.progress) c.progress(moved++, j.actions.size());
    if (a.kind != UpdateAction::Kind::kAdd && !RenameFile(path, old, "swap-to-old", c, &why)) {
      return GoBack(dir, j, c, a.path + " wouldn't move aside: " + why);
    }
    if (a.kind == UpdateAction::Kind::kRemove) continue;
    std::error_code ec;
    fs::create_directories(LongPath(path.parent_path()), ec);
    if (ec) return GoBack(dir, j, c, "a folder for " + a.path + " can't be made: " + ec.message());
    if (!RenameFile(Under(StagingFolder(dir), a.path), path, "swap-to-new", c, &why)) {
      return GoBack(dir, j, c, a.path + " wouldn't move into place: " + why);
    }
  }
  j.state = UpdateState::kSwapped;
  if (!WriteJournal(dir, j, c, &why)) return GoBack(dir, j, c, why);
  r.outcome = UpdateOutcome::kNeedsFinish;
  return r;
}

UpdateResult FinishUpdate(const UpdateLock& lock, const fs::path& dir, const UpdateControl& c) {
  UpdateResult r;
  r.outcome = UpdateOutcome::kNoUpdate;
  if (!lock.held()) {
    r.error = "the update's lock isn't held";
    return r;
  }
  UpdateJournal j;
  bool exists = false;
  if (!ReadUpdateJournal(dir, j, &exists, &r.error)) {
    if (exists) r.outcome = UpdateOutcome::kDamaged;
    return r;
  }
  if (j.state != UpdateState::kSwapped && j.state != UpdateState::kFinishing) {
    r.error = "the update isn't at that point";
    return r;
  }
  return FinishFromJournal(dir, j, c);
}

bool CompleteUpdate(const UpdateLock& lock, const fs::path& dir, const GameBuildKit& kit, const UpdateControl& c, std::string* error) {
  if (!lock.held()) return Refuse(error, "the update's lock isn't held");
  UpdateJournal j;
  if (!ReadUpdateJournal(dir, j, nullptr, error)) return false;
  if (j.state != UpdateState::kFinishing && j.state != UpdateState::kDone) return Refuse(error, "the update isn't at that point");
  if (j.state == UpdateState::kFinishing) {
    MoveFlatGameCodeIn(dir, c);  // done when finishing; again here, in case that was cut short
    if (!GameCodeReady(kit, dir)) return Refuse(error, "the game code isn't the tested build yet");
    // The stamp the game now in the folder reads: its own version and form, read from its file; the
    // release's version when the game can't be read.
    const InstalledGame game = ReadInstalledGame(dir);
    if (!WriteGameCodeStamp(dir, game.version.empty() ? j.to : game.version, error,
                            game.version.empty() ? kGameCodeStampForm : game.stamp_form)) {
      return false;
    }
    j.state = UpdateState::kDone;
    if (!WriteJournal(dir, j, c, error)) return false;
  }
  // Whatever the first pass couldn't delete (the old setup still closing) gets one more try. If a file still
  // won't go, the journal stays for the next start to try once more: the update itself is complete either way.
  if (!RemoveOldFiles(dir, j, c)) return true;
  return ClearUpdateFolder(dir, c, error);
}

bool CompleteUpdateWithoutGameCode(const UpdateLock& lock, const fs::path& dir, const UpdateControl& c, std::string* error) {
  if (!lock.held()) return Refuse(error, "the update's lock isn't held");
  UpdateJournal j;
  if (!ReadUpdateJournal(dir, j, nullptr, error)) return false;
  if (j.state != UpdateState::kFinishing && j.state != UpdateState::kDone) return Refuse(error, "the update isn't at that point");
  if (j.state == UpdateState::kFinishing) {
    MoveFlatGameCodeIn(dir, c);
    j.state = UpdateState::kDone;
    if (!WriteJournal(dir, j, c, error)) return false;
  }
  if (!RemoveOldFiles(dir, j, c)) return true;
  return ClearUpdateFolder(dir, c, error);
}

bool MoveFlatGameCode(const fs::path& dir, const UpdateControl& c) { return MoveFlatGameCodeIn(dir, c); }

bool ClearDamagedUpdateIfComplete(const UpdateLock& lock, const fs::path& dir, const UpdateControl& c, std::string* error) {
  if (!lock.held()) return Refuse(error, "the update's lock isn't held");
  ReleaseList list;
  std::string text;
  if (!ReadAllText(Under(dir, kListName), text) || !ParseReleaseList(text, list, error)) {
    return Refuse(error, "no usable list beside the program");
  }
  for (const ReleaseFileEntry& f : list.files) {
    if (!IsFile(Under(dir, f.path)) || Sha256File(LongPath(Under(dir, f.path))) != f.sha256) {
      return Refuse(error, f.path + " isn't the list's");
    }
  }
  for (const ReleaseFileEntry& f : list.files) {
    std::string why;
    const fs::path old = OldOf(dir, f.path);
    if (Exists(old)) RemoveFile(old, "finish-delete", c, &why);  // what won't go bothers nothing: the next update clears it
  }
  return ClearUpdateFolder(dir, c, error);
}

bool VerifyReleaseZipFiles(const CheckedRelease& release, const UpdateControl& c, std::string* error) {
  uint64_t total = 0, done = 0;
  for (const ReleaseFileEntry& f : release.list.files) total += f.size;
  std::vector<uint8_t> buf(4 << 20);
  for (const ReleaseFileEntry& f : release.list.files) {
    const auto entry = release.entries.find(f.path);
    if (entry == release.entries.end()) return Refuse(error, f.path + " isn't in the zip");
    ZipEntryReader r;
    if (!r.Open(LongPath(release.zip), entry->second, error)) return false;
    Sha256 sha;
    for (uint64_t at = 0; at < f.size;) {
      if (c.cancel && c.cancel->load()) return Refuse(error, "cancelled");
      const size_t n = size_t(std::min<uint64_t>(buf.size(), f.size - at));
      if (!r.ReadAt(at, buf.data(), n)) return Refuse(error, "the zip's entry " + f.path + " is damaged (read or inflate error)");
      sha.Update(buf.data(), n);
      at += n;
      done += n;
      if (c.progress) c.progress(done, total);
    }
    if (!r.Finish(error)) return false;
    const Sha256Digest d = sha.Final();
    if (ToHex(d.data(), d.size()) != f.sha256) return Refuse(error, "the zip's " + f.path + " isn't what the release's list says: it was changed");
  }
  return true;
}

UpdateResult RecoverUpdate(const UpdateLock& lock, const fs::path& dir, const UpdateControl& c) {
  UpdateResult r;
  if (!lock.held()) {
    r.outcome = UpdateOutcome::kCouldNotGoBack;
    r.error = "the update's lock isn't held";
    return r;
  }
  UpdateJournal j;
  bool exists = false;
  if (!ReadUpdateJournal(dir, j, &exists, &r.error)) {
    if (exists) {
      r.outcome = UpdateOutcome::kDamaged;
      return r;
    }
    // No journal: anything else in the folder is a leftover of a finished update or an unfinished start.
    std::string why;
    ClearUpdateFolder(dir, c, &why);
    r.outcome = UpdateOutcome::kNoUpdate;
    return r;
  }
  switch (j.state) {
    case UpdateState::kDownloading:
    case UpdateState::kStaged:
      return Abandon(dir, c, {});
    case UpdateState::kSwapping: {
      if (AllActionsDone(dir, j)) {
        // Every file made it, and only the journal's last word didn't: this is the new version, complete.
        j.state = UpdateState::kSwapped;
        std::string why;
        if (!WriteJournal(dir, j, c, &why)) {
          r.outcome = UpdateOutcome::kCouldNotGoBack;
          r.error = why;
          return r;
        }
        r.outcome = UpdateOutcome::kNeedsFinish;
        return r;
      }
      return GoBack(dir, j, c, {});
    }
    case UpdateState::kSwapped:
      r.outcome = UpdateOutcome::kNeedsFinish;
      return r;
    case UpdateState::kFinishing:
      return FinishFromJournal(dir, j, c);
    case UpdateState::kDone: {
      // The last try: a file that still won't go bothers nothing. The next update clears it, the uninstaller
      // knows the name.
      RemoveOldFiles(dir, j, c);
      std::string why;
      if (!ClearUpdateFolder(dir, c, &why)) r.error = why;
      r.outcome = UpdateOutcome::kDone;
      return r;
    }
  }
  return r;
}

// --- The stamp -----------------------------------------------------------------------------------------------------

bool WriteGameCodeStamp(const fs::path& dir, const std::string& version, std::string* error, int form) {
  std::string text;
  if (!GameCodeStampText(dir, version, text, form)) return Refuse(error, "a game-code file is missing");
  const fs::path path = GameCodeFolder(dir) / kGameCodeStampName;  // where the DLLs are, or GameCodeStampText said no
  fs::path temp = path;
  temp += ".tmp";
  {
    DurableFile f;
    if (!f.Open(temp) || !f.Write(text.data(), text.size()) || !f.Finish()) return Refuse(error, "cannot write the game-code stamp");
  }
  return RenameOnce(temp, path, error);
}

}  // namespace fm4setup
