// FM4ever Setup: the pages (picked layout 1B: a sidebar of pages; 3A: the content list).
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "fm4setup/arcade.h"
#include "fm4setup/convert.h"
#include "fm4setup/dlss_import.h"
#include "fm4setup/fm4_files.h"
#include "fm4setup/game_language.h"
#include "fm4setup/game_version.h"
#include "fm4setup/gamebuild.h"
#include "fm4setup/install.h"
#include "fm4setup/inventory.h"
#include "fm4setup/jobs.h"
#include "fm4setup/layout.h"
#include "fm4setup/music_folder.h"
#include "fm4setup/packs_move.h"
#include "fm4setup/save360.h"
#include "fm4setup/save_restore.h"
#include "fm4setup/setup_notes.h"
#include "fm4setup/scan.h"
#include "fm4setup/state.h"
#include "fm4setup/uninstall.h"
#include "fm4setup/update_check.h"
#include "fm4setup/update_flow.h"
#include "fm4setup/update_record.h"

namespace fm4setup {

// How the app runs: the player's normal start leaves all of these empty.
struct SetupOptions {
  std::string user_override;  // --user-data: another content root (tests)
  std::string user_config;    // --user-config: another fm4.user.toml (tests)
  // --shots: act as if installed in this folder (its fm4.toml, if any), scan these roots, write
  // nothing anywhere (no settings, no remembered folders).
  std::string install_dir;
  std::vector<std::string> roots;
  bool no_writes = false;
  std::vector<std::string> only_cars;  // --only-cars (tests): convert only these ported cars (MediaNames)
  // --only-tracks (tests): build only these ported tracks (fm3env.py keys). With either --only option, only
  // what is named is converted (--only-cars alone: no tracks; --only-tracks alone: no cars).
  std::vector<std::string> only_tracks;
  bool no_update_check = false;        // --install-game / --install-optional: never look for a new version
  int arcade_stop_after_s = 0;         // --install-arcade --arcade-stop-after=<s> (tests): stop the step then
  // --jobs=<n> (debugging): the install's jobs at once (the game code's compilers, the cars' and tracks'
  // converters, the arcade cars'); 0: every core; 1: every step one after another, each one job at a time, as before.
  int jobs = 0;
  // --install-all (tests): --install-optional with the required game files and the game code too, as the
  // "what setup found" dialog's Install does (the steps side by side, as on a first install).
  bool install_all = false;
  // The update: --finish-update, started by the setup that put the new files in place (it may still
  // be closing); --update-downloaded=<bytes>, that it downloaded them, for the progress page; no window, no scan of
  // the player's folders, for --update-from and --finish-update --headless.
  bool finish_update = false;
  uint64_t update_downloaded = 0;
  bool headless_update = false;
  // --game-code-for=<version>: started by FM4ever's "Open setup" after its game-code check refused, with the
  // version that game checks for. Setup acts on it after its first look: makes the game code, or says what's needed.
  std::string game_code_for;
  bool game_code_load = false;  // --game-code-load with it: the game code wouldn't load (a DLL or a name missing)
};

// The game in the program folder, read once per run (setup_app.cpp, GameInFolderOnce): shared with the update
// check's thread, which may outlive the window.
struct GameInFolderCache {
  std::once_flag once;
  InstalledGame game;
};
const InstalledGame& GameInFolderOnce(GameInFolderCache& cache, const std::filesystem::path& exe_dir,
                                      const std::string& game_said);

// A one-way signal between the install's steps that run side by side: Open once, Wait until it is.
class StepGate {
 public:
  void Open();
  void Wait();

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  bool open_ = false;
};
// What the install's steps side by side share. budget null: one step after another, one job at a time.
struct StepOverlap {
  JobBudget* budget = nullptr;
  // RunConversion: called once the tracks' files are staged with the cars' (the tracks may build).
  std::function<void()> staged;
  StepGate* prepared = nullptr;   // RunConversion opens it once the strings pack is built; the track installs wait for it
  StepGate* cars_done = nullptr;  // opened after RunConversion; the tracks' names and cleanup wait for it
};

// One screen for --shots (FM4ever-Setup.exe --shots=<dir>): a page, maybe a dialog over it.
struct ShotSpec {
  enum class Page { kInstall, kGame, kProfile, kContent, kSave, kDlss, kMusic, kOptions, kProgress, kUninstall, kUninstalling, kUninstalled } page = Page::kInstall;
  enum class Dialog { kNone, kFound, kSpace, kReadOnly, kWrongDisc, kInstalled, kImported, kDeleteSaves, kRestoreSave, kRestored, kUpdateHelp } dialog = Dialog::kNone;
  int profile_mode = 0;  // Profile with no profile yet: 0 new, 1 360 career, 2 later
  const char* name = "";
  bool end = false;      // scrolled to the end of the page
  // Uninstall pages: 0 normal install, 1 portable, 2 the game running / files left, 3 a development setup; 4 any dialog: its Details open.
  // User profile: 5 Japanese picked while the game runs, 6 the language list open.
  // Content: 7 at FM3's group, 8 at Forza Motorsport's, 9 at Forza Motorsport (2023)'s, 10 FM4ever's own homespaces as on a
  // new install (not installed yet).
  // Custom music: 0 the Music folder with songs, 1 a chosen folder, 2 a chosen folder without songs, 3 a
  // chosen folder that is gone, 4 a chosen folder while the game runs, 5 still counting.
  int variant = 0;
  // The NVIDIA DLSS page: 0 not set up, 1 NVIDIA DLSS 4.5 added, 2 a picked file
  // refused, 3 no NVIDIA card, 4 added but its certificate unchecked, 5 added, the game running: 6 downloading
  // from NVIDIA, 7 a download from NVIDIA that failed (no network).
  int dlss = 0;
  // The update checker: 0 answered (nothing shown), 1 not asked yet (the
  // question), 2 checking, a newer version found, 3 the same with its notice hidden, 4 checking, up to date.
  int update = 0;
  // The arcade cars' toast: its progress in percent; -1 none.
  int arcade = -1;
  // The update: a state of its screens, as the pictures show them.
  enum Updating {
    kUNone, kUOffer, kUConfirm, kUConfirmNoNotes, kUDownloading, kUReplacing, kUGameCode, kUDone, kUFailed, kUPartWay,
    kUOptions, kUFileChecking, kUFileAccepted, kUFileRefused, kUOtherSetup, kUGameRunning, kUDevCopy, kUNotNewer,
    kUSameVersion, kUTooOld, kUDamaged, kUAnother, kUReadOnly, kUBuildFailed, kUNoSpace, kUBusy, kURolledBackOnStart,
    kUDoneNoGameCode,
    kUPortsCheck,  // The fifth row, looking for ported cars with a newer version
    kUDonePorts    // the done page with its Ported cars / Ported tracks rows and Show the cars to update
  };
  int updating = kUNone;
  // Ported cars and tracks with a newer version, on a made-up install: 1 Optional content as the player's
  // 05A (cars to update, a source not found, the arcade set); 2 the same at Forza Motorsport's group (a track to update);
  // Forza Motorsport (2023)'s car pack not installed: 3 ready, 4 waiting for two FM4 packs, 5 the game's folder not added.
  int ports = 0;
  // The game code banner over the pages (Disc 1 and the update installed, the game code not built for this PC).
  bool code_needed = false;
  // The packs folder's card on Install type, on a made-up install with its packs on another drive: 1 the
  // choices, 2 asking to move them to an SD card, 3 moving, 4 moved, 5 not enough space, 6 the drive not connected,
  // 7 asking to move them to a network drive, 8 a portable install (no card).
  int packs = 0;
};

class SetupApp {
 public:
  SetupApp(SDL_Window* window, float scale, const SetupOptions& options);
  // --shots: show this screen at this text size and scaling (nothing is written).
  void ShotSetup(const ShotSpec& shot, bool large_text, float scale);
  // Tests (--install-game): the required game files the scan found installed and the game code built, as
  // the Install button does, without the window; progress lines to stdout. False on a failure;
  // report says what happened.
  bool AutoInstallGame(std::string* report);
  // Tests (--install-optional): the same for Optional content: the found packs and the ported cars
  // (only --only-cars, if given), as its Install button does.
  bool AutoInstallOptional(std::string* report);
  // Tests (--install-arcade): the arcade step as setup runs it on start (the arcade folder's ROM
  // sets converted and installed), without the window; waits for it. False when a car failed or nothing ran.
  bool AutoInstallArcade(std::string* report);
  // Tests (--refresh-strings): the step an FM4ever update runs after the game code (QuietStringsStep: the
  // manufacturer logos and career opponents when the installed strings pack is missing or behind), after the first
  // scan, without the window. False when it ran and failed.
  bool AutoRefreshStrings(std::string* report);
  // The update without a window, on the same functions as the buttons; both return an exit code
  // (main.cpp lists them). --update-from=<zip>: the zip's check, then the update, up to starting the new setup.
  int AutoUpdateFrom(const std::filesystem::path& zip, std::string* report);
  // --finish-update --headless: what a start of setup does with an earlier update, and nothing else.
  int AutoFinishUpdate(std::string* report);
#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
  // The test build's --update-latest: the update check, then the download, as Update now does.
  int AutoUpdateLatest(std::string* report);
#endif
  bool Idle() const { return worker_done_ && !worker_.joinable(); }  // no background work running
  ~SetupApp();

  void SetLogo(ImTextureID tex, int w, int h);
  void Frame();
  void OnDrop(const char* path);
  void OnDropComplete();
  bool CanClose();  // false while installing (asks to cancel first)
  bool WantsQuit() const { return quit_; }  // the uninstalled screen's Close
  // At exit, after an uninstall: this program's own files and the emptied folders go once it has
  // exited (HandOffDelete), unless something could not be removed (then it stays to run again).
  void HandOff();
  // After an update's swap on Linux: the new setup's command line, taken once (empty: none asked). main
  // runs it with RestartWith once SDL is shut down.
  std::vector<std::string> TakeRestartArgs();
  // The new setup in this process's place (ExecInPlace), else started beside it. Returns only when it was started
  // beside (0) or couldn't start at all (13: any later start of setup finishes the update).
  static int RestartWith(const std::vector<std::string>& args);
  void Shutdown();
  void SetDpiScale(float scale);  // the window moved to a display with other scaling

  // From the SDL file / folder dialogs (any thread).
  void QueuePaths(std::vector<std::filesystem::path> paths);
  // From the DLSS page's file dialogs (any thread): the file to check and add; frame_gen: the frame
  // generation card's (sl.dlss_g.dll and its model beside it).
  void QueueDlssPick(std::filesystem::path path, bool frame_gen = false);
  // From App options' "Choose a zip file..." (any thread).
  void QueueUpdateZip(std::filesystem::path path);
  // From Custom music's folder dialog (any thread).
  void QueueMusicPick(std::filesystem::path path);
  // From the packs folder's "Another folder..." dialog (any thread).
  void QueuePacksPick(std::filesystem::path path);
  // Tests (--move-packs=<with-saves|next-to-game|folder>): the packs folder moved as the card's Move does,
  // without the window, after the first look; progress lines to stdout. 0 moved, 1 failed or refused (nothing
  // changed), 2 already there.
  int AutoMovePacks(const std::string& where, std::string* report);
  // Tests (--uninstall=<keep-saves|delete-saves>): the uninstall as its page runs it, without the window.
  int AutoUninstall(const std::string& saves, std::string* report);

 private:
  enum class Page { kInstall, kGame, kProfile, kContent, kSave, kDlss, kMusic, kOptions, kUninstall };
  enum class Job { kNone, kScan, kInstall, kImport, kUninstall, kUpdate, kUpdateCheck, kRestore, kMovePacks };
  struct Modal {
    enum class Kind {
      kNone, kFound, kError, kInstallDone, kDeleteSaves,
      kRestoreSave,     // Saves' Restore a save...: the backups to pick from
      kUpdateConfirm,   // 01A: Update now's box
      kUpdateFile,      // 07B: a zip that checked out
      kUpdateNotNewer,  // a good zip, not newer: asks
      kUpdateChecking,  // a zip being checked
      kUpdateRefused,   // 07C and the other reasons an update doesn't start: yellow, with the release page maybe
    } kind = Kind::kNone;
    std::string title;
    std::string text;
    std::string text2;  // the update's boxes: a second paragraph
    std::vector<std::pair<std::string, std::string>> details;
    std::string tech;  // technical details (an error's cause, SHA-1s): behind "Details", with "Copy details"
    ScanResult found;  // kFound: what the last added paths held
    std::vector<std::string> notes;  // the update's boxes: "What's new", from the signed list
    bool release_page = false;       // kUpdateRefused: offer the release page
    bool good = false;               // kError: a plain message with a green tick (the game code put right)
    bool info = false;               // kError: help, not an error (the update's "Where is it?")
  };

  // Work on the background thread.
  void StartScan(std::vector<std::filesystem::path> roots, bool user_added);
  // What an Install button takes: the Required game files page (Disc 1, the update, Disc 2's packs),
  // the Optional content page (the downloads), or everything found (the "what setup found" dialog).
  enum class Scope { kAll, kGame, kOptional };
  void StartInstall(Scope scope);
  // The install plan for a scope, with the player's ticks.
  std::vector<InstallItem> Planned(Scope scope, bool ticked_only = true);
  // The ported cars to convert with this install (Optional content): the ticked sources' cars, when the
  // game, its update and the converter are there.
  ConvertPlan PlannedCars(bool ticked_only = true);
  using Gate = StepGate;
  using Overlap = StepOverlap;
  // On the worker thread, after the packages and before any step that installs into the content store: what an
  // earlier run's replace left there when it stopped part way (scripts\data\pack_install.py --sweep, every package's
  // <name>.fm4old / .fm4new). Once, here, because the installs then run side by side and each replace sweeps only
  // its own package's.
  void SweepPackLeftovers();
  // On the worker thread, after the packages: the converter (staging, building, installing), its
  // progress into install_progress_. False + a plain error and the log's tail (details) on a failure.
  bool RunConversion(const ConvertPlan& plan, uint64_t before, uint64_t weight, std::string* error,
                     std::string* details, int* converted, const Overlap& overlap = {});
  // A converter's "career-left-out" line: a pack whose cars aren't among the career races' opponents.
  void NoteCareerLine(const ConvertProgress& p);
  void NoteRestore(const std::vector<const InventorySource*>& rows, const std::string& after);
  // On the worker thread, after FM4 packs went in while ported cars are installed: the shared strings
  // pack rebuilt on them from the names cache (hzbatch.py strings).
  bool RunNamesRefresh(uint64_t before, uint64_t weight, std::string* error, std::string* details);
  // On the worker thread, after the cars: the ported FM3 tracks staged from the player's
  // sources, built one at a time (scripts\tracks\fm3env.py) and installed, then the shared strings pack
  // rebuilt with their names. False + a plain error and the log's tail (details) on a failure.
  // With overlap.budget the tracks build side by side (each installed once built, after overlap.prepared); with
  // overlap.cars_done they run beside the cars' step, in its staging.
  bool RunTrackConversion(const ConvertPlan& plan, uint64_t before, uint64_t weight, std::string* error,
                          std::string* details, int* built, const Overlap& overlap = {});
  // On the worker thread, after Disc 1 and the update: the game code built for this PC (the code
  // generator, Clang + lld), checked against the tested hashes and put next to FM4ever.exe; progress
  // into install_progress_ as one more queue line. False + a plain error and details on a failure.
  // budget: shared with the conversions beside it.
  // DLLs that are not the tested ones are recompiled once more from an empty work folder first.
  bool RunGameCodeBuild(uint64_t before, uint64_t weight, std::string* error, std::string* details,
                        JobBudget* budget = nullptr);
  // One run of it. from_start: the second run, from an emptied work folder (its line says so). *not_tested: the
  // run failed only at the check against the tested hashes.
  bool RunGameCodeBuildOnce(bool from_start, std::string* error, std::string* details, JobBudget* budget,
                            bool* not_tested);
  // The queue's lines that run side by side (under mu_): a line's share done and its words, then the bar's
  // totals and the page's current line (the first line running) from all of them.
  void ReportLineLocked(size_t k, double frac, const std::string& current, const std::string& phase);
  void EndLineLocked(size_t k);
  void SumLinesLocked();
  // Whether setup can build the game code here, and whether the DLLs next to FM4ever.exe are the
  // tested ones (checked on the worker threads, after scans and installs).
  bool GameCodeNeeded();
  void RefreshGameCode();
  // Game code an earlier FM4ever built in the program folder (any version): a new package over an old install.
  bool OldGameCodeHere() const;
  // The installed game's version, setup's own while it isn't known: what an update starts from.
  std::string InstalledVersion() const;
  // FM4ever's own files of mixed versions: a banner over every page with what to do.
  bool VersionBannerShown();
  void VersionBanner();
  // What the banner and the game-sent start say about it: title, text; false when the versions agree.
  bool VersionMixText(std::string* title, std::string* text, bool* release_page);
  // --game-code-for (the game's "Open setup"), after the first scan: the step that lets the game start, or why not.
  void ActOnGameStart();
  // The loading screen's controller pictures put together from the player's game, when
  // they are missing or stale; one at a time (prompts_mu_). At start on a thread of its own
  // (StartPromptPictures), so PLAY FM4EVER doesn't wait for it: each picture is replaced whole, so a game
  // started meanwhile reads the old one or the new one. After an install, on the install's thread.
  void ComposePromptPictures();
  void StartPromptPictures();
  // The arcade cars (fm4setup/arcade.h): once the game and its update are installed, the ROM sets in
  // the arcade folder converted and installed on a thread of their own, silently (no rows, cards or texts;
  // a log beside the saves). Started from Frame when due (at start, after an install); stopped for an
  // install, an uninstall, the game starting or setup closing (a car part-built is dropped; one being
  // installed is finished), and done again on the next start.
  void MaybeStartArcade();
  void StopArcade();
  void RunArcade(ArcadePlan plan, std::vector<std::string> scan_log);
  void JoinWorker();
  void SaveRememberedRoots();
  void LoadRememberedRoots();

  // UI.
  void LoadFonts();
  void Sidebar(float w, float h);
  void PageInstall();
  void PageGame();
  void ShowUpdateHelp();  // the Title Update row's "Where is it?"
  void PageContent();
  void PageSave();
  void PageDlss();  // NVIDIA DLSS: its own sidebar entry, under Saves
  void PageOptions();  // App options: setup's text size and the update check
  // Custom music (fm4setup/music_folder.h): the folder of the player's own songs, which the game's CUSTOM
  // MUSIC plays; its own sidebar entry, optional, under NVIDIA DLSS. Written into fm4.user.toml on a pick.
  void PageMusic();
  void StartMusicCount();                       // the shown folder's songs, counted on a thread of its own
  std::string MusicSidebarText(bool* songs);    // the sidebar's line; *songs: the folder has songs
  struct MusicCount {
    std::mutex mu;
    std::filesystem::path folder;  // the folder counted
    bool done = false;
    SongCount count;               // under mu
    std::atomic<bool> cancel{false};
  };
  std::string music_folder_;                     // the chosen folder (UTF-8); empty = the system's Music folder
  std::string music_error_;                      // the last pick couldn't be written
  std::shared_ptr<MusicCount> music_count_;      // the count of the folder shown
  std::thread music_worker_;
  std::vector<std::filesystem::path> music_picked_;  // under mu_: picks from the folder dialog
  int shot_music_ = -1;                          // --shots: ShotSpec::variant on Custom music; -1 a real count
  std::string DlssSidebarText(bool* added);  // the sidebar's line; *added: a usable file is in place
  void PageProfile();
  // User profile's LANGUAGE (fm4setup/game_language.h): the game's language, as the Xbox 360's own
  // language setting was, outside the game; written into fm4.user.toml on a pick.
  void LanguageSection();
  int game_language_ = int(kDefaultGameLanguage);  // the entry of kGameLanguages the game starts in; -1 another pair
  std::string language_error_;                     // the last pick couldn't be written
  int shot_language_ = 0;                          // --shots: ShotSpec::variant 5 / 6 on User profile
  // Saves' SAVE BACKUPS (fm4setup/save_restore.h): Restore a save... opens a picker of the game's
  // automatic save backups and Setup's before-restore copies, newest first; Restore this save restores the picked one
  // over the content root on worker_ (Job::kRestore), never while the game runs. The list is looked at again every few
  // seconds while it shows (the game makes one at its start); each folder's size counted once.
  void RestoreSection();
  const SaveBackup* BackupRows(float w);  // the picker's rows; the picked one
  void RefreshBackups(bool now);
  void ModalRestoreSave();  // the picker
  void ModalRestored(const SaveBackup& b, const RestoreOutcome& r);
  void StartRestore(const SaveBackup& b);
  std::vector<SaveBackup> backups_;
  std::string backup_pick_;           // the picked one's folder name; empty: none
  uint64_t backups_listed_ = 0;       // SDL ticks of the last look; 0: never
  void ShotBackups();                 // --shots: a made-up list (nothing read)
  void LoadProfile();
  bool ProfileOk() const;
  bool CommitProfile(std::string* error);
  void SaveSetupPrefs();
  void RequireProfile();  // fm4_require_profile = true in fm4.user.toml
  std::vector<std::pair<uint64_t, std::string>> KnownProfiles() const;
  // name: the career's profile name when the save has none of its own (SaveNameField).
  void StartImport(const std::filesystem::path& package, const std::string& member, bool play, const std::string& name);
  std::string SaveNameField(const std::string& save_gamertag);
  void PageProgress();
  // The uninstaller: what goes per folder, the saves kept by default.
  void OpenUninstall();
  void PageUninstall();
  void PageUninstalling();
  void ScreenUninstalled(float w, float h);  // the whole window once it is done
  void StartUninstall();
  void ShotUninstallPlan(bool portable);
  // The packs folder (fm4setup/packs_move.h): Install type's PACKS FOLDER card. A choice is asked first (its
  // size and where), then moved on worker_ (Job::kMovePacks) with its progress in the card; Cancel stops a copy.
  void PacksCard();
  void ReloadLayout();                         // layout_ again from the settings files (after a move)
  void AskPacksMove(const PacksTarget& target);  // the card asks: plan made, shown with its size
  void StartPacksMove();                        // the asked move, on worker_
  struct PacksUi {
    int state = 0;  // 0 the choices, 1 asking, 2 moving, 3 moved, 4 failed or refused
    PacksTarget target;
    PacksMovePlan plan;
    PacksMoveProgress progress;
    PacksMoveResult result;
    DriveKind kind = DriveKind::kLocal;  // the asked folder's drive
  };
  PacksUi packs_;                                   // under mu_ while moving
  std::vector<std::filesystem::path> packs_picked_;  // under mu_: picks from the folder dialog
  std::atomic<bool> packs_cancel_{false};
  DriveKind packs_kind_ = DriveKind::kLocal;        // the packs folder's drive now (ReloadLayout)
  std::vector<std::filesystem::path> packs_drives_;  // removable drives for a one-click choice (Linux; ReloadLayout)
  int shot_packs_ = 0;                              // --shots: ShotSpec::packs
  void ShotPacks(int variant);                      // --shots: a made-up install and move for the card
  std::optional<Layout> shot_base_layout_;          // --shots: the scratch layout, put back after a packs shot
  void Footer();
  void ModalWindow();
  // The dialogs' texts, shared by the real paths and --shots.
  void ModalReadOnly(const std::string& why, const std::filesystem::path& packs_folder = {});
  void ModalPacksMissing();  // the packs folder's drive isn't connected
  void ModalSpace(const SpaceCheck& space, uint64_t need);
  void ModalInstallDone();
  void ModalImported(const SaveInfo& s, bool play);
  void ModalDeleteSaves();
  // Layout helpers: text that fits its box.
  std::string Elide(ImFont* font, float size, const std::string& text, float max_w) const;
  float WrappedHeight(ImFont* font, float size, const std::string& text, float wrap_w) const;
  void PathText(const std::filesystem::path& path, float max_w, ImU32 color);
  void Heading(const char* text);
  void Paragraph(const std::string& text, ImU32 color);
  bool Button(const char* label, bool primary, bool enabled = true, float width = 0);
  void DrawLight(ImDrawList* dl, ImVec2 pos, Light light, bool with_word, const char* word = nullptr);
  ImVec2 LightSize(Light light, const char* word = nullptr);
  void GroupHeader(const std::string& key, const std::string& title, const char* tag, bool required,
                   const std::string& count, int green, int yellow, int red, int total,
                   const std::vector<std::string>& tick_ids = {});
  void DrawTick(ImDrawList* dl, ImVec2 c, int state);  // 0 empty, 1 ticked, 2 some
  void SourceRow(const SourceState& ss, bool port_row, int index);
  bool SummaryRow(const std::string& text, const std::string& sub, const std::string& adds, int count, int index);
  // The arcade set's newer version: how many of its cars an update would convert again (0: none, or not
  // possible here), and its one line on Optional content. Ticked like a row, by kArcadeRow in unticked_.
  int ArcadeUpdateCars();
  void ArcadeUpdateRow();
  // The shared strings pack (inventory "strings_pack") built at an older revision or not installed at
  // all (ContentState::strings_behind / strings_missing): it carries the make logos and builds the
  // career opponents, part of every install, so it is never offered: an install builds it with its other
  // work (the game files' install after them), and an FM4ever update after the game code
  // (QuietStringsStep). False without the converter or the game's own files (installed, or in `queued`).
  bool StringsUpdate(const std::vector<InstallItem>* queued = nullptr);
  // On a worker: the strings pack (and the career opponents) rebuilt when StringsUpdate says so and no game runs, with
  // its one progress line; a failure is only logged (FM4's own logos and fields stay; the next update or install tries
  // again). False only when it ran and failed. `why` names the caller in the log.
  bool QuietStringsStep(const char* why);
  std::string names_line_;  // under mu_: the names line's name in the queue (kNamesLine or kLogosLine)
  static constexpr const char* kArcadeRow = "arcade.update";
  // FM4ever's own homespaces (fm4setup/studio_kit.h: The Photo Studio), one row each on Optional content, ticked by
  // default. The tick is whether the player wants the room: an install puts a ticked one in (or its newer version) and
  // removes an installed one left unticked; the choice is kept in fm4_setup.txt (homespace_off=<key>).
  struct HomespacePlan {
    std::vector<const InventoryHomespace*> install;  // ticked, its kit beside setup, its sources installed; not in, or behind
    std::vector<const InventoryHomespace*> remove;   // installed and unticked
    size_t update = 0;                               // of install, those installed already (a newer version)
    uint64_t install_bytes = 0;
  };
  HomespacePlan PlannedHomespaces(bool ticked_only = true);
  bool HomespaceOffered(const InventoryHomespace& h);  // its kit is beside setup (looked at once a start)
  static std::string HomespaceTick(const InventoryHomespace& h) { return "homespace." + h.key; }
  // "The Photo Studio", or "2 homespaces"
  static std::string HomespacesText(const std::vector<const InventoryHomespace*>& rooms);
  void HomespaceRow(const InventoryHomespace& h, const ContentState& st, int index);
  // On the worker thread, after the packages: the plan's rooms removed, then put together and installed, each recorded;
  // progress on the queue line `line`. False + a plain error and details on a failure.
  bool RunHomespaces(const HomespacePlan& plan, const std::string& line, std::string* error, std::string* details);
  std::map<std::string, bool> homespace_kit_;  // key -> its kit's manifest is there
  std::set<std::string> homespace_off_;        // the rooms the player left out (fm4_setup.txt)
  // The last install's rooms (under mu_): put in, taken out, and why not; its queue line's name.
  std::vector<std::string> homespaces_in_, homespaces_out_;
  std::string homespace_error_, homespace_details_, homespace_line_;
  bool shot_homespace_new_ = false;  // --shots: the rooms as on a new install (not installed yet)
  // A layout size in logical pixels at the base text size: x DPI scale x text size.
  float S(float v) const { return v * scale_ * text_scale_; }
  void ApplyStyle();
  void SetLargeText(bool large);
  bool GameRunning() const;

  SetupOptions options_;
  SDL_Window* window_;
  float scale_;
  float text_scale_ = 1.3f;
  bool large_text_ = false;
  ImGuiStyle base_style_;
  ImFont* body_ = nullptr;
  ImFont* bold_ = nullptr;
  ImFont* head_ = nullptr;
  ImTextureID logo_ = {};
  ImVec2 logo_size_ = {};

  Layout layout_;
  Inventory inv_;
  std::string inventory_error_;
  std::map<std::string, PackNeeds> needs_;
  std::vector<std::filesystem::path> remembered_;
  // An earlier install with the game files, when this folder has none (a new version unzipped into a new folder
  // starts over; Required game files says where the install is). Read at start.
  std::filesystem::path earlier_install_;

  Page StartPage();  // where the window opens, once the first scan is in
  Page page_ = Page::kInstall;
  bool start_page_chosen_ = false;
  size_t queue_scrolled_ = size_t(-1);  // the install list's line last scrolled into view
  std::map<std::string, bool> open_;  // group / fold key -> open
  bool groups_initialised_ = false;
  // Optional content's open tab: "fm4", a ported game ("fm3", "fh1" ...) or "extras"; chosen once, then the
  // player's clicks.
  std::string content_tab_;
  bool content_tab_chosen_ = false;
  bool missing_only_ = false;
  std::set<std::string> unticked_;  // found rows the player left out of the next install
  Modal modal_;
  bool modal_tall_ = false;  // the dialog reached the window's height last frame: it scrolls
  bool show_tech_ = false;   // the dialog's Details are open
  bool shot_tech_ = false;   // --shots: open them

  // Shared with the worker.
  mutable std::mutex mu_;
  ScanResult scan_;
  ContentState state_;
  bool have_state_ = false;
  Job job_ = Job::kNone;
  std::thread worker_;
  std::atomic<bool> worker_done_{true};
  std::atomic<uint64_t> scan_files_{0};
  std::atomic<bool> cancel_{false};
  InstallProgress install_progress_;
  std::vector<InstallItem> install_items_;
  // Beside install_items_: each line's state (0 waiting, 1 running, 2 done), share done and words. The lines
  // (game code, cars, tracks, names) are the items without a source; several can run at once.
  struct LineState {
    int state = 0;
    double frac = 0;
    std::string current, phase;
  };
  std::vector<LineState> line_state_;
  std::mutex record_mu_;  // the record of installed revisions: written by the cars' and tracks' steps at once
  InstallOutcome install_outcome_;
  // The ported cars of the last install: how many, converted, and why not (under mu_).
  size_t convert_cars_ = 0;
  int converted_ = 0;
  std::string convert_error_, convert_details_;
  // After the last install, a third-party pack in the content folder whose string or camera zip would hide FM4ever's
  // (ForeignPacksNotice): said with the install's result; empty when none.
  std::string foreign_notice_;
  // Packages left out of the career races' opponents by the last install (NoteCareerLine), and what the player is
  // told of them (CareerPacksNotice).
  std::set<std::string> career_left_out_;
  std::string career_notice_, career_details_;
  // What of FM4 has files that aren't the original ones (Disc 1, the update, packs), found after something didn't convert,
  // and what to install once they are back (NoteRestore; under mu_).
  std::set<const InventorySource*> restore_rows_;
  std::set<std::string> restore_after_;
  // The ported tracks of the last install, likewise.
  size_t convert_tracks_ = 0;
  int built_tracks_ = 0;
  std::string track_error_, track_details_;
  // The game code: the kit next to setup, the DLLs' state (under mu_), the last build's result.
  GameBuildKit kit_;
  bool code_ready_ = false;
  bool code_checked_ = false;
  bool code_building_ = false;  // this install builds it
  bool code_built_ = false;
  bool code_made_ = false;  // this run made the game code (an install's build or an update's): GameCodeFacts::made_since
  // The game in the program folder against setup and the kit (fm4setup/game_version.h), from the game-code
  // check (under mu_): the stamp is always the game's, and code_ready_ only when the game's own check passes.
  InstalledGame game_;
  std::shared_ptr<GameInFolderCache> game_cache_ = std::make_shared<GameInFolderCache>();
  std::string kit_version_;
  VersionMix version_mix_ = VersionMix::kNone;
  GameCodeFacts code_facts_{.kit_fits = true};
  bool game_sent_done_ = false;  // --game-code-for: acted on, after the first scan
  std::string code_error_, code_details_;
  bool install_finished_ = false;
  std::vector<std::filesystem::path> pending_paths_;  // dialogs / drops, waiting to be scanned
  std::vector<std::filesystem::path> dropped_;
  ScanResult last_added_;
  bool show_found_ = false;
  std::filesystem::path user_config_;  // fm4.user.toml (the save import's "play as")
  // The profile the game signs in with (fm4.user.toml's user_xuid / user_gamertag).
  struct ProfileState {
    uint64_t xuid = 0;              // 0: not set
    std::string gamertag;
    bool default_has_saves = false;  // a career under the default id B13EBABEBABEBABE
  } profile_;
  char name_buf_[16] = {};
  char save_name_buf_[16] = {};  // the name for an imported career whose save has none (older Xenia's)
  // Step 3 with no profile yet (8D): a new profile, a 360 career.
  enum class ProfileMode { kNew, k360, kLater };
  ProfileMode profile_mode_ = ProfileMode::kNew;
  bool profile_later_ = false;  // "later" was chosen (kept in fm4_setup.txt)
  bool import_play_ = false;
  int save_pick_ = 0;
  bool save_play_as_ = true;
  bool import_ok_ = false;
  bool shot_end_ = false;  // --shots: scroll the page to its end
  bool shot_fm3_ = false;  // --shots: the content list at FM3's group (its ported cars and tracks)
  bool shot_fm1_ = false;  // --shots: the same at Forza Motorsport's group (Tokyo Circuit)
  bool shot_fm2023_ = false;  // --shots: the same at Forza Motorsport (2023)'s group (its car packs)
  bool shot_running_ = false;  // --shots: as if the game were running

  // The NVIDIA DLSS page's panel (fm4setup/dlss_import.h): the player's own
  // nvngx_dlss.dll, checked and copied into the data root's dlss\ on a thread of its own.
  // frame_gen: the frame generation files' card under it (NVIDIA's sl.dlss_g.dll and
  // nvngx_dlssg.dll, the player's own too).
  void DlssLine(bool frame_gen = false);
  // Checks the files in the DLSS folder (picked empty), or a picked file and adds it when it passes
  // (frame_gen: the frame generation pair). download: NVIDIA's pinned file(s) downloaded from NVIDIA's
  // GitHub instead of a picked one (fm4setup::DownloadNvidiaDlss / DownloadNvidiaDlssg), then the same.
  void StartDlssCheck(std::filesystem::path picked, bool frame_gen = false, bool download = false);
  struct DlssState {
    bool checked = false;    // the folder looked at
    bool possible = true;    // Windows with an NVIDIA card
    std::string not_possible;
    bool present = false;    // a file in the folder
    DlssFileCheck check;     // that file's checks
    std::string refused;     // the last picked file's problem (it was not added)
    std::string refused_detail;  // its technical side (a tooltip)
    std::string error;       // adding or removing failed
    // The frame generation pair, likewise.
    bool fg_present = false;
    DlssgFilesCheck fg;
    std::string fg_refused, fg_refused_detail, fg_error;
    // As shown (ShownDlss): a download from NVIDIA in progress (0 none, 1 DLSS, 2 frame generation).
    int downloading = 0;
    uint64_t download_done = 0, download_total = 0;
  } dlss_;                   // under mu_
  DlssState ShownDlss(bool* running, bool* checking);  // this PC's state, or --shots' made-up one
  std::thread dlss_worker_;
  std::atomic<bool> dlss_busy_{false};
  std::vector<std::pair<std::filesystem::path, bool>> dlss_picked_;  // under mu_; bool: frame_gen
  int shot_dlss_ = -1;  // --shots: the DLSS line's state (ShotSpec::dlss); -1 the real one
  // "Download from NVIDIA": which card is downloading (0 none, 1 DLSS, 2 frame generation), its bytes,
  // and its Cancel.
  std::atomic<int> dlss_downloading_{0};
  std::atomic<uint64_t> dlss_download_done_{0}, dlss_download_total_{0};
  std::atomic<bool> dlss_download_cancel_{false};

  // The update checker (fm4setup/update_check.h): off until the player says yes (asked once,
  // kept in fm4_setup.txt); at most one check a start, on a thread of its own that nothing waits for.
  using UpdatePref = SetupNotes::UpdateCheck;
  UpdatePref update_pref_ = UpdatePref::kUnasked;
  std::string update_dismissed_;  // the version whose notice the player hid
  struct UpdateShared {
    std::mutex mu;
    bool done = false;
    UpdateCheckResult result;
  };
  std::shared_ptr<UpdateShared> update_;  // this start's check, once started (shared with its thread)
  bool update_logged_ = false;
  void StartUpdateCheck();
  void SetUpdateCheck(bool on);  // the player's answer (the question or the setting)
  UpdateCheckResult UpdateResult();  // kNoAnswer until the check is in
  bool UpdateNoticeShown(UpdateCheckResult* result);  // the sidebar's notice of a newer version
  std::string UpdateNoticeSub(const UpdateCheckResult& r);
  float UpdateNoticeHeight(float w, const UpdateCheckResult& r);
  void UpdateNotice(ImVec2 at, float w, const UpdateCheckResult& r);
  // A window too short for the sidebar's card: the notice as a slim banner over the pages instead.
  void UpdateNoticeBanner(const UpdateCheckResult& r);
  void HideUpdateNotice(const std::string& version);
  bool update_notice_banner_ = false;  // set by Sidebar each frame
  void UpdateQuestion();  // the first-run question, a banner over the pages
  // The game code still to be built for this PC: a banner over the other pages, leading to Required game files.
  bool GameCodeBannerShown();
  void GameCodeBanner();
  bool shots_ = false;              // --shots: the window shows made-up states
  bool shot_code_needed_ = false;   // --shots: ShotSpec::code_needed
  void UpdateSetting();   // Install folder's NEW VERSIONS section
  void OpenReleasePage(const std::string& url);

  // App options' STEAM section (Linux, Windows, fm4setup/steam_shortcuts.h): FM4ever as a non-Steam
  // shortcut, on a thread of its own (closing Steam takes seconds). close_steam: the player said yes to closing it.
  void SteamSection();
  void StartSteamAdd(bool close_steam);
  struct SteamUi {
    int state = 0;        // 0 nothing yet, 1 working, 2 asking to close Steam, 3 done (message)
    std::string phase;    // what it waits for ("Closing Steam…")
    std::string message;  // the outcome
    bool error = false;
  } steam_;  // under mu_
  std::thread steam_worker_;
  bool steam_in_uninstall_ = false;  // Uninstall: Steam has a shortcut into this install (removed with it)

  // The update itself (fm4setup/update_flow.h). One piece of work at a time, on worker_, as an install is:
  // job_ is kUpdate for a run or a start's recovery, kUpdateCheck while a zip from a file is checked.
  enum class UpdateWork { kNone, kSettle, kRun, kFileCheck };
  // What covers the whole window, as the uninstaller's done screen does.
  enum class UpdateScreen { kNone, kDone, kFailed, kPartWay, kDamaged, kAnother, kBuildFailed };
  struct UpdateRequest {
    bool from_file = false;
    std::filesystem::path zip;
    ReleaseAssets assets;
    std::string version;
    std::string page;
    bool allow_not_newer = false;
  };
  // What the progress page shows (under mu_).
  struct UpdateView {
    UpdateStage stage = UpdateStage::kChecks;
    uint64_t done = 0, total = 0;
    bool finishing = false;  // the new files are in: "Finishing the update"
    bool building = false;   // making the game code; its progress is install_progress_
    bool ports = false;      // the game code is done: looking for ported cars with a newer version
    bool strings = false;    // the game code is done: the manufacturer logos and career opponents made
    bool from_file = false;
    uint64_t download_bytes = 0;
    std::string to;
  };
  // The signed list fetched for the confirm box, on its own thread (under mu_).
  struct UpdatePreview {
    bool done = false;
    bool have_list = false;
    ReleaseList list;
    bool too_old = false;
    uint64_t download = 0;  // what the download will be: only the changed files, when that can be told
  };
  void BeginNormalStart();  // what a start does once any earlier update is settled: the first scan and the rest
  bool InstallCanUpdate();  // not a development copy, the folder can be written (asked once a start)
  // Update now: Windows only (a release with both the zip and the AppImage would make can_update true on
  // Linux too).
  bool UpdateOffered(const UpdateCheckResult& r) { return InAppUpdateAvailable() && r.can_update && InstallCanUpdate(); }
  bool UpdateIdle() const;  // nothing is running that an update must wait for, or that would run beside it
  bool IsUpdateZip(const std::filesystem::path& path);
  void RequestUpdate(const UpdateCheckResult& r);  // Update now: the checks, then the confirm box
  void StartUpdateFileCheck(std::filesystem::path zip, bool allow_not_newer);
  void StartUpdateRun();
  void StartUpdateSettle(int wait_ms);
  void JoinPreview();
  UpdateInput MakeUpdateInput(const UpdateRequest& q) const;
  UpdateHooks MakeUpdateHooks();
  void SettleOnWorker(int wait_ms);
  bool StartNewSetup(uint64_t downloaded, std::string* why);
  void OnUpdateWorkDone();
  void AfterRun(const UpdateRunResult& r);
  bool WaitForUpdateWork();  // no window: waits, as Frame would, until no update work is running
  void UpdateLog(const std::string& line);
  void RememberFailure(UpdateProblem problem, const std::string& error);
  void ModalUpdateProblem(UpdateProblem problem, const std::string& why);
  void ModalUpdateSpace(const SpaceCheck& space, uint64_t need);
  void ModalUpdateConfirm();
  void ModalUpdateFile(const UpdateFileCheck& f);
  void ModalUpdateNotNewer(const UpdateFileCheck& f);
  void PageUpdate();
  void ScreenUpdate(float w, float h);
  void StartGame();
  bool PlayReady();
  void ShotUpdate(int updating);
  void ShotPorts(int variant);  // --shots: ShotSpec::ports' made-up state (under mu_)
  UpdateLock update_lock_;
  UpdateWork update_work_ = UpdateWork::kNone;
  UpdateScreen update_screen_ = UpdateScreen::kNone;
  UpdateRequest update_request_;
  UpdateView update_view_;            // under mu_
  UpdateRunResult update_run_;        // under mu_
  UpdateFileCheck update_file_;       // under mu_
  UpdateSettleResult update_settle_;  // under mu_
  bool update_code_done_ = false;     // the settle's game-code step ended well (under mu_)
  int update_code_kind_ = 0;          // 1 made, 2 already right, 3 no game installed (under mu_)
  int update_confirm_built_ = -1;     // the confirm box's text is built: 0 before the signed list, 1 with it
  std::string update_code_time_;      // how long it took, in words (under mu_)
  // The done page's ported rows, as the settle found them (under mu_): installed default ports and tracks,
  // those with a newer version, and the arcade set's cars with one.
  struct UpdatePorts {
    int cars_in = 0, cars_newer = 0;
    int tracks_in = 0, tracks_newer = 0;
    int arcade_newer = 0;
    int rooms_in = 0, rooms_newer = 0;  // FM4ever's own homespaces
  } update_ports_;
  UpdatePorts PortsWithNewerVersion(const ContentState& st);  // and the arcade set's, from the record
  bool update_restart_failed_ = false;
  std::string update_restart_why_;
  std::vector<std::string> restart_args_;  // Linux: the new setup, run in this one's place at exit (under mu_)
  UpdateSummary update_summary_;
  UpdateProblem update_failed_ = UpdateProblem::kNone;  // the failed page's reason
  std::string update_failed_error_;
  std::vector<std::string> update_blocked_;
  uint64_t update_retry_at_ = 0;     // kAnother: when to look at the lock again
  bool update_close_after_ = false;  // the window's close asked for a cancel: close once it has stopped
  bool update_details_open_ = false;
  std::atomic<bool> update_unfinished_{false};  // closed with the game code still to make: the journal stays
  bool update_can_known_ = false;
  bool update_can_ = false;
  bool update_manual_ = false;  // Check now was pressed: its answer shows, whatever the setting
  bool normal_started_ = false;
  bool settle_ran_ = false;
  std::mutex update_log_mu_;
  bool update_log_started_ = false;
  std::thread update_preview_thread_;
  std::atomic<bool> update_preview_cancel_{false};
  UpdatePreview update_preview_;              // under mu_
  std::vector<std::filesystem::path> update_zip_picked_;  // under mu_: from the file dialog
  int shot_updating_ = 0;                     // --shots: ShotSpec::updating

  // The controller pictures at start (StartPromptPictures), and the one-at-a-time lock of ComposePromptPictures.
  std::thread prompts_worker_;
  std::atomic<bool> prompts_busy_{false};
  std::mutex prompts_mu_;
  // When setup started (SDL ticks), for the log's "ready to play after" line (once).
  uint64_t start_ticks_ = 0;
  bool play_ready_logged_ = false;

  // The arcade step (MaybeStartArcade).
  bool arcade_due_ = true;            // look at the arcade folder when the window is next idle
  std::thread arcade_worker_;
  std::atomic<bool> arcade_busy_{false};
  std::atomic<bool> arcade_stop_{false};
  int arcade_installed_ = 0, arcade_failed_ = 0;  // the last run's (under mu_)
  // Installed arcade cars with an older revision than the set's, counted when the set can be made here
  // (under mu_); the player asked to update them (the next arcade step converts them again).
  int arcade_behind_ = 0;
  bool arcade_update_requested_ = false;  // under mu_
  // The toast while cars are built (Sega racing fan, eh?" and has an installing
  // progress bar"): the step's units (the staging, each car, the names), those
  // done and when the current one began (under mu_); its fade and bar (UI thread).
  struct ArcadeToastState {
    bool on = false;
    int total = 0, done = 0;
    uint64_t step_ms = 0;
  } arcade_toast_;
  float arcade_toast_alpha_ = 0.0f, arcade_toast_frac_ = 0.0f;
  int shot_arcade_ = -1;  // --shots: the toast at this percent
  void ArcadeToast();     // drawn over the window's bottom right, never in the way of input
  void ArcadeToastStep(int done);  // on the arcade thread: units done so far

  // The uninstaller.
  UninstallPlan uninstall_plan_;
  bool delete_saves_ = false;
  std::filesystem::path saves_copy_to_;
  UninstallProgress uninstall_progress_;  // under mu_
  UninstallResult uninstall_result_;      // under mu_
  bool uninstalled_ = false;
  bool quit_ = false;
};

}  // namespace fm4setup
