// FM4ever Setup: which FM4ever the program folder holds, so setup and the game decide the game code by one
// rule. The game checks gamecode.stamp against the version it was built as (fm4_require_game_stamp); setup used to
// write the stamp with its own version, so a setup of one version beside a game of another wrote a stamp the game
// refused while setup itself called it right, and the game's "the game code needs to be made" led to a setup with
// nothing to do (game 0.4.12, setup 0.7.0).
//
// The installed game's version is read from the game's own file, so whatever is beside setup is what is described:
//   1. the info FM4ever.exe carries for this (FM4SETUP_GAME_INFO, fm4setup/game_code_stamp.h): its version and the
//      stamp's form, read by a scan of the file (about 30 MB, tens of milliseconds, on the game-code check's thread);
//   2. a game from before it (0.7.0 and older): on Windows the exe's version resource (every package's FM4ever.exe has
//      one, fm4\src\fm4ever.rc.in), stamp form 1;
//   3. failing both, release.json's version beside it, stamp form 1.
// The kit (gamebuild\) names the version it was staged with in gamebuild/version.txt (scripts\build\stage_gamebuild.py;
// kits from before it have none), so game code built from a kit of another version than the game is never stamped.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace fm4setup {

struct InstalledGame {
  std::string version;  // what FM4ever.exe compares its stamp with; empty: not known (no game, or unreadable)
  int stamp_form = 1;   // the stamp's form that game reads (fm4setup/game_code_stamp.h)
  bool has_info = false;  // read from the game's own info (1.), not a fallback
  std::string from;     // for the log: where it was read
};

// FM4SETUP_GAME_INFO's text in a file's bytes: the first well-formed one. False when there is none.
bool FindGameInfo(std::string_view bytes, InstalledGame& out);
// The same over a file, read in pieces.
bool ReadGameInfo(const std::filesystem::path& file, InstalledGame& out);
// The game in this program folder (kGameExeName beside exe_dir), by the order above.
InstalledGame ReadInstalledGame(const std::filesystem::path& exe_dir);
// gamebuild/version.txt's version; empty when the kit has none.
std::string ReadKitVersion(const std::filesystem::path& exe_dir);

// The program folder's versions against each other.
enum class VersionMix {
  kNone,       // the game, setup and the kit agree (or what isn't known can't disagree)
  kGameOlder,  // setup is newer than the game: setup alone replaced, or an update that didn't reach the game
  kGameNewer,  // the game is newer than setup
  kKitOther,   // the kit setup builds with is of another version than the game: no game code from it fits the game
};
VersionMix CompareInstall(const std::string& game, const std::string& setup, const std::string& kit);

// What setup does about the game code. The one rule: kNothing
// only when the game's own check passes; any other state
// leads to the action that fixes it, or says why setup can't.
struct GameCodeFacts {
  bool game_accepts = false;   // the game's own check (stamp, version, form, kit, sizes) passes as things are now
  bool kit_ok = false;         // the kit is complete
  bool kit_fits = false;       // the kit is the game's version (or doesn't say)
  bool dlls_ok = false;        // the DLLs are the kit's for this PC (GameCodeReady)
  bool game_files_in = false;  // Disc 1 and its update are installed: the game code can be made
  // The game said its game code wouldn't load (fm4_game.dll or a name in it missing: --game-code-for with
  // --game-code-load), which no stamp shows: DLLs that are the kit's then mean a kit of another build than the game.
  bool load_failed = false;
  // This setup made the game code after the game sent the player here (the build Linux starts by itself at the first
  // look, or an update's): the game's load report is about the files that build replaced, so it no longer counts
  // (right after a good build). A
  // kit of another build than the game still shows: the game fails again and its next start of setup says so.
  bool made_since = false;
};
enum class GameCodeNext {
  kNothing,       // the game starts
  kMake,          // make the game code (the Install button of Required game files)
  kGameFiles,     // Disc 1 and the update first, then the game code
  kProgramFiles,  // FM4ever's own files are of mixed versions or incomplete: update, or unzip the download again
  kStampFailed,   // the game code is right but setup couldn't save the stamp (a folder it can't write)
};
GameCodeNext NextForGameCode(const GameCodeFacts& f);

struct GameBuildKit;

// Setup's look at the game code, by the game's rule: the DLLs against the kit's hashes, the kit's version
// against the game's. With may_write (an install setup may stamp, no update half-done): the game's stamp (its version
// and form) written when the DLLs are the kit's and the kit is the game's; a stamp removed when the DLLs aren't the
// kit's, so the game refuses them as setup does whatever their sizes. Then the game's own check as things stand
// (require_stamp: the game checks at all; the dev tree's doesn't).
struct GameCodeCheck {
  GameCodeFacts facts;  // all but game_files_in and load_failed, which are the app's
  VersionMix mix = VersionMix::kNone;
  std::string kit_version;
  bool stamp_written = false, stamp_removed = false;
  std::string stamp_error;  // a stamp that was due wasn't written
};
GameCodeCheck CheckGameCode(const std::filesystem::path& exe_dir, const GameBuildKit& kit, const InstalledGame& game,
                            const std::string& setup_version, bool may_write, bool require_stamp);

}  // namespace fm4setup
