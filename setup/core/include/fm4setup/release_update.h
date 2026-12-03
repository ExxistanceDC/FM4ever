// FM4ever Setup (sections 2 to 5 and 7): applying a new FM4ever
// release to an install. Portable C++, no UI, no network: setup's screens come on top, the download is
// release_download.h.
//
// The order, each step undoable until the last:
//
//   UpdatePreflight       a development copy or a read-only folder is refused before anything happens
//   UpdateLock::Acquire   one updater per install folder; the OS drops the lock if the process dies
//   DownloadRelease       (a zip from a file skips this) the signed list, then the zip, into .fm4update\
//   CheckReleaseZip       the signature(s), the list, every zip name and size, the version
//   PlanUpdate            what differs from what is installed
//   StageUpdate           the changed files out of the zip into .fm4update\staging, each hash checked
//   SwapUpdate            old files renamed to <name>.fm4old, staged files renamed into place, in a journal; on
//                         any failure the renames are undone, newest first
//   FinishUpdate          (in the new setup) the .fm4old files deleted; a flat install's game code moved into bin\;
//                         Linux: SettleProgramFiles (execute bits, the AppImage copy's list)
//   CompleteUpdate        the three game-code DLLs in bin\ checked against expected.json, bin\gamecode.stamp written
//   RecoverUpdate         on every start of setup: reads the journal and puts a crash or power cut right
//
// Nothing outside the install folder is written, and a path a list or journal names is only acted on after
// ReleasePathProblem clears it, so the player's files can't be reached by name.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "fm4setup/game_code_stamp.h"
#include "fm4setup/gamebuild.h"
#include "fm4setup/layout.h"
#include "fm4setup/signature.h"
#include "fm4setup/zip.h"

namespace fm4setup {

// The one public key setup trusts, built in from FM4EVER_RELEASE_PUBLIC_KEY in setup/CMakeLists.txt. There is
// deliberately no setting, environment variable or file that replaces it at run time.
const Ed25519PublicKey& BuiltInReleaseKey();

// What setup refuses in a release (a file over 1 GB, over 3 GB in all, a list over 16 MB).
inline constexpr uint64_t kMaxReleaseFileBytes = 1ull << 30;
inline constexpr uint64_t kMaxReleaseTotalBytes = 3ull << 30;
inline constexpr uint64_t kMaxReleaseListBytes = 16ull << 20;

struct ReleaseFileEntry {
  std::string path;  // inside the program folder, '/'-separated
  uint64_t size = 0;
  std::string sha256;
  bool exec = false;
  std::string replace;  // "changed", or "always" for fm4.toml (an edited copy is kept as fm4.toml.old)
  bool operator==(const ReleaseFileEntry&) const = default;
};

// release.json (the release script writes it).
struct ReleaseList {
  std::string version;
  std::string flavour;
  std::vector<std::string> notes;
  std::string zip_sha256;  // empty in the list inside the zip, which can't hold the hash of the zip it is in
  uint64_t zip_size = 0;   // 0 there, likewise
  std::string min_setup_version;
  std::string game_code;  // none / hooks / kit
  std::vector<std::string> retired;
  std::vector<std::string> built_by_setup;
  std::vector<ReleaseFileEntry> files;
};

// Why this path may not be in a list (empty: it may): ZipNameProblem's rules, then the protected names of the
// design's section 2 (the same tables as scripts\build\ReleaseFiles.ps1; a core test compares them).
std::string ReleasePathProblem(std::string_view path);

// The text of a list. False + why for anything malformed or unsafe: a protected or unsafe name, names that
// differ only by case, a list naming itself, sizes over the limits, a bad hash, version or field.
bool ParseReleaseList(std::string_view text, ReleaseList& out, std::string* error);

// A list and its signature file (one line of hex), checked before the list is even parsed.
bool VerifyReleaseList(std::string_view text, std::string_view signature_text, const Ed25519PublicKey& key,
                       ReleaseList& out, std::string* error);

// The list beside the zip against the list inside it: everything equal, the inner's zip fields empty.
bool ReleaseListsAgree(const ReleaseList& outer, const ReleaseList& inner);

struct ReleaseCheckInput {
  std::filesystem::path zip;
  // The list and signature downloaded beside the zip. Left empty for a zip from a file, which is checked by
  // the list inside it alone.
  std::string outer_list, outer_signature;
  Ed25519PublicKey key = BuiltInReleaseKey();  // tests give their own key here
  std::string installed_version;
  std::string setup_version;     // this setup's: the release's min_setup_version must not be above it
  bool allow_not_newer = false;  // the player said yes to an older or the same version
};

struct CheckedRelease {
  ReleaseList list;  // the list inside the zip
  std::string inner_list, inner_signature;
  std::filesystem::path zip;
  std::map<std::string, ZipEntry> entries;  // by path inside the program folder
  bool not_newer = false;                   // refused (or allowed) because the version is not newer
  bool setup_too_old = false;               // refused: this setup can't apply it, the release page has it
};

// Reads nothing beyond the zip's directory and its two list files, plus the whole zip's hash when there is an
// outer list. False + why when the release is not to be used.
bool CheckReleaseZip(const ReleaseCheckInput& in, CheckedRelease& out, std::string* error);

// CheckReleaseZip's checks after the zip's own hash, on a directory read some other way (reads it by ranges
// over the network): every entry's name and size, the signed list inside (read_text gives an entry's bytes), its
// agreement with the outer list (already verified, or null), the versions. Hashes no file: whoever stages from it
// checks every file against the list, as StageUpdate does. in.outer_list and in.zip are not read; out.zip is in.zip.
bool CheckReleaseDirectory(const ReleaseCheckInput& in, const ReleaseList* outer, const std::vector<ZipEntry>& entries,
                           const std::function<bool(const ZipEntry& entry, std::string& text, std::string* error)>& read_text,
                           CheckedRelease& out, std::string* error);

// One thing the swap does. kReplace: path -> path.fm4old, staged -> path. kAdd: staged -> path. kRemove:
// path -> path.fm4old (so it can come back).
struct UpdateAction {
  enum class Kind { kReplace, kAdd, kRemove };
  Kind kind = Kind::kReplace;
  std::string path;
  std::string sha256;     // of the new file (not for kRemove)
  uint64_t size = 0;      // of the new file
  bool keep_old = false;  // fm4.toml the player edited: path.fm4old becomes path.old when finishing
};

struct UpdatePlan {
  std::vector<UpdateAction> actions;  // bin/gamecode.stamp first, FM4ever-Setup.exe last
  uint64_t stage_bytes = 0;           // what staging writes
  size_t unchanged = 0;               // files already right
  bool settings_kept = false;         // an edited fm4.toml will be kept as fm4.toml.old
};

// Hooks for steps 3 and 4, and for tests.
struct UpdateControl {
  int rename_tries = 10;  // antivirus can hold a file for a moment
  int rename_wait_ms = 200;
  int delete_tries = 25;  // the old setup may take a moment to close
  int delete_wait_ms = 200;
  const std::atomic<bool>* cancel = nullptr;
  // PlanUpdate and staging: bytes. SwapUpdate: actions.
  std::function<void(uint64_t done, uint64_t total)> progress;
  // Tests: called before each step that can fail (the point's name, the path). True: that step fails. Throwing
  // stops the update on the spot, as a power cut would.
  std::function<bool(std::string_view point, std::string_view path)> fault;
};

// The update's working folder inside the install: the lock, the journal, the download, staging.
inline std::filesystem::path UpdateFolder(const std::filesystem::path& exe_dir) { return exe_dir / ".fm4update"; }

// One updater per install folder: a file in .fm4update\ held open without sharing. The OS drops it when the
// process ends, however it ends. Setup's own restart must release it first, or wait (wait_ms) for the old one.
class UpdateLock {
 public:
  UpdateLock() = default;
  ~UpdateLock() { Release(); }
  UpdateLock(const UpdateLock&) = delete;
  UpdateLock& operator=(const UpdateLock&) = delete;
  bool Acquire(const std::filesystem::path& exe_dir, int wait_ms, std::string* error);
  void Release();  // also removes .fm4update\ when nothing else is in it
  bool held() const { return held_; }
  bool busy() const { return busy_; }  // the last Acquire failed because another setup holds it

 private:
  std::filesystem::path dir_;
  bool held_ = false;
  bool busy_ = false;
#ifdef _WIN32
  void* handle_ = nullptr;
#else
  int fd_ = -1;
#endif
};

// Why this install can't be updated at all (empty: it can): a development copy, a folder that can't be written.
// Whether the game is running is for the app to check before this (SetupApp::GameRunning).
std::string UpdatePreflight(const Layout& layout);

bool PlanUpdate(const std::filesystem::path& exe_dir, const CheckedRelease& release, UpdatePlan& plan,
                const UpdateControl& control, std::string* error);

// Disk the update needs: the zip while it is still there, the staged files, the game-code build unless the list
// says the game code doesn't change. CheckSpace adds the 1 GB kept free.
uint64_t UpdateSpaceNeeded(const UpdatePlan& plan, const ReleaseList& list, uint64_t zip_bytes);

// The journal's states (.fm4update\journal.json), in order.
enum class UpdateState { kDownloading, kStaged, kSwapping, kSwapped, kFinishing, kDone };

struct UpdateJournal {
  UpdateState state = UpdateState::kDownloading;
  std::string from, to;
  std::vector<UpdateAction> actions;
};

// False when there is none (*exists false) or it can't be used (*exists true, *error says why).
bool ReadUpdateJournal(const std::filesystem::path& exe_dir, UpdateJournal& out, bool* exists, std::string* error);

// The journal's first state, for a download into .fm4update\ (step 3). StageUpdate starts it if this wasn't called.
bool BeginUpdate(const UpdateLock& lock, const std::filesystem::path& exe_dir, const std::string& from,
                 const std::string& to, const UpdateControl& control, std::string* error);

// False + why, with everything it staged deleted and the install as it was (also when cancelled).
bool StageUpdate(const UpdateLock& lock, const std::filesystem::path& exe_dir, const CheckedRelease& release,
                 const std::string& from, const UpdatePlan& plan, const UpdateControl& control, std::string* error);

enum class UpdateOutcome {
  kNoUpdate,        // no journal: nothing to do
  kNothingChanged,  // stopped before any file moved; what it had staged is deleted
  kRolledBack,      // files had moved; they are back, the old version is complete
  kCouldNotGoBack,  // a file wouldn't go back (blocked lists them); the journal stays, try RecoverUpdate again
  kNeedsFinish,     // the new files are all in place: start the new setup, which calls FinishUpdate
  kNeedsGameCode,   // finished but for the game code: build it if needed, then CompleteUpdate
  kDone,            // all done
  kDamaged,         // the journal can't be read: nothing was touched; unzipping the release by hand repairs it
};

struct UpdateResult {
  UpdateOutcome outcome = UpdateOutcome::kNoUpdate;
  std::string error;
  std::vector<std::string> blocked;  // kCouldNotGoBack: what didn't go back; FinishUpdate: .fm4old files left
};

UpdateResult SwapUpdate(const UpdateLock& lock, const std::filesystem::path& exe_dir, const UpdateControl& control);

// The old files deleted (an edited fm4.toml kept as fm4.toml.old), emptied folders removed, staging deleted, and
// the game code of an install from before bin\ moved there (MoveFlatGameCode). Outcome kNeedsGameCode. Safe to call
// again.
UpdateResult FinishUpdate(const UpdateLock& lock, const std::filesystem::path& exe_dir, const UpdateControl& control);

// Checks the three DLLs against the kit's expected.json. If right, writes the stamp and ends the update. False +
// why if they aren't: the journal stays in its finishing state, and the app builds the game code and calls again.
bool CompleteUpdate(const UpdateLock& lock, const std::filesystem::path& exe_dir, const GameBuildKit& kit,
                    const UpdateControl& control, std::string* error);

// The same end when there is nothing to check yet: the game's files aren't installed, so no game code exists or can be
// built (the first install builds it and writes the stamp). No stamp is written.
bool CompleteUpdateWithoutGameCode(const UpdateLock& lock, const std::filesystem::path& exe_dir, const UpdateControl& control,
                                   std::string* error);

// Puts things right on a start of setup, by the journal: before the swap, staging deleted; during it, rolled back
// (or forward, if every action had in fact finished); after it, what is left to do is the outcome.
UpdateResult RecoverUpdate(const UpdateLock& lock, const std::filesystem::path& exe_dir, const UpdateControl& control);

// A damaged journal (kDamaged) touches nothing, and can't tell what to undo. What it can tell: whether the install is
// complete by the list beside FM4ever.exe, every file there with its hash, as it is after the player unzipped the
// release by hand. Only then are the journal, what is left in .fm4update\ and the listed files' .fm4old copies deleted.
// False: nothing was touched.
bool ClearDamagedUpdateIfComplete(const UpdateLock& lock, const std::filesystem::path& exe_dir, const UpdateControl& control,
                                  std::string* error);

// Every file of the list read out of the zip, its hash checked. For a zip from a file, which has no hash of its own:
// so "it is the real release, unchanged" can be said before the player answers. Cancel: false.
bool VerifyReleaseZipFiles(const CheckedRelease& release, const UpdateControl& control, std::string* error);

// gamecode.stamp in bin\, beside the game code: FM4ever's version, the kit's identity (form 2) and the three DLLs'
// sizes, for the game to compare without hashing (the design's section 5). Written only after the hash check. A
// release's update removes it before its first swap, so the game can't start half-updated (its
// fm4_require_game_stamp). The text and the comparison, GameCodeStampMatches among them, are
// fm4setup/game_code_stamp.h's: the game uses them too. version and form are the installed game's, never setup's own
// (fm4setup/game_version.h's ReadInstalledGame).
bool WriteGameCodeStamp(const std::filesystem::path& exe_dir, const std::string& version, std::string* error,
                        int form = kGameCodeStampForm);

// Linux, at the end of FinishUpdate: every file release.json beside the program marks exec gets its execute
// bits (a tool that unpacked it may have dropped them; staging sets them on what it wrote), and bin/program-files.txt,
// the AppImage copy's list of what it brought, becomes the release's files and the two list files, so a later AppImage
// removes exactly what this release shipped and the image no longer has. Callable anywhere (the tests run it on
// Windows, where the bits don't exist). False + why if the list can't be read or a file wouldn't change.
bool SettleProgramFiles(const std::filesystem::path& exe_dir, std::string* error);
// Whether a listed file must be given its execute bits: listed exec, a regular file (not a link), and not already
// runnable by owner, group and others.
bool ProgramNeedsExecBit(const ReleaseFileEntry& f, bool is_regular_file, std::filesystem::perms now);

// An install from before bin\ (0.4.12 and older) has the game code at the top of its folder, where FM4ever no
// longer loads it from: each of the three DLLs moved into bin\, or deleted where bin\ has its own, and a stamp
// there deleted (bin\'s is written once the DLLs are checked). Moving keeps the build: a release whose game code
// didn't change needs none. FinishUpdate and CompleteUpdate do it; setup also does before it checks the game code
// (an install unzipped by hand over a flat one). Safe to repeat. False if a file wouldn't go; it stays, unused.
bool MoveFlatGameCode(const std::filesystem::path& exe_dir, const UpdateControl& control);

}  // namespace fm4setup
