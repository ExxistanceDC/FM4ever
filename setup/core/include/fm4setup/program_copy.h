// FM4ever Setup (Linux): the AppImage. FM4ever-Setup-x86_64.AppImage is the one file a player downloads; it
// is read-only (a squashfs mounted while it runs), so when started it copies FM4ever's program folder out of itself
// into a writable install folder and starts the setup there: everything after that runs as from the tar.gz.
//
//  - Normal install: $XDG_DATA_HOME/FM4ever/program (~/.local/share/FM4ever/program), with game/ and update/ in it;
//    the data (user/, cache/, logs/) stays in the data folder above it (install_layout.h).
//  - Portable install: a folder the player picks, with portable.txt in it: everything there.
//  - A later AppImage finds the install (FindInstalls) and updates it in place: only the files that differ are
//    copied, each to a new name and renamed over the old one (a running setup keeps its open copy), and the files an
//    older copy brought that this one no longer has are removed by its list (bin/program-files.txt, written last).
//    The game code stays; setup's first scan finds it stale and builds it again (OldGameCodeHere).
//
// Portable code on std::filesystem (setup's core tests run the copy on Windows, symbolic links aside).
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fm4setup {

inline constexpr const char* kProgramListName = "program-files.txt";  // in bin/
inline constexpr const char* kNormalProgramFolder = "program";        // under the normal data folder

// The AppImage's own files at its top, which aren't the program's (AppRun, its icon and desktop entry).
bool IsAppImageOnlyFile(const std::string& rel);

// ~/.local/share/FM4ever/program (NormalDataRoot()/program); empty without a home.
std::filesystem::path NormalProgramFolder();

// A folder holding an FM4ever install: FM4ever and FM4ever-Setup in it.
bool LooksLikeInstall(const std::filesystem::path& folder);

// Where installs are, in the order a later AppImage looks: the AppImage's own folder (a portable install on a
// drive, with the AppImage in it), the folder the menu entry points at, the normal program folder, ~/FM4ever (the
// tar.gz's place). Only folders that hold an install; each once.
std::vector<std::filesystem::path> FindInstalls(const std::filesystem::path& appimage_file,
                                                const std::filesystem::path& home,
                                                const std::filesystem::path& data_home);

// A portable install's folder from the folder the player picked: that folder when it is empty or an install,
// else FM4ever inside it.
std::filesystem::path PortableTarget(const std::filesystem::path& picked);

// Whether a folder's drive can hold the program: files there can run, and symbolic links can be made (Python's,
// the converters'). exFAT and FAT can't. Linux only (elsewhere: true). why: for the log.
bool CanHoldProgram(const std::filesystem::path& folder, std::string* why);

struct ProgramCopyPlan {
  std::vector<std::string> all;     // every file and link of the image, relative, '/'-separated, sorted
  std::vector<std::string> copy;    // those new or different in the install
  std::vector<std::string> touch;   // the same bytes with another time or execute bit: only those set
  std::vector<std::string> remove;  // in the install's old list, not in the image
  uint64_t copy_bytes = 0;
  bool UpToDate() const { return copy.empty() && touch.empty() && remove.empty(); }
};

// Compares the image's program folder with the install: size, modification time (whole seconds), the execute bit,
// a link's target. compare_content: a file of the same size with another time is read and compared (each build of
// the AppImage stamps its files anew, and most are the same bytes); without it, it counts as different (the quick
// look at a start: is there anything to do at all).
bool PlanProgramCopy(const std::filesystem::path& image, const std::filesystem::path& install, ProgramCopyPlan* plan,
                     std::string* error, bool compare_content = true);

// Copies the plan's files (each to a new name, then renamed over the old), removes the stale ones, writes the list.
// progress(done, total) in bytes; cancel stops between files (the list isn't written then: the next run finishes it).
bool CopyProgram(const std::filesystem::path& image, const std::filesystem::path& install, const ProgramCopyPlan& plan,
                 const std::function<void(uint64_t, uint64_t)>& progress, const std::atomic<bool>* cancel,
                 std::string* error);

// Why the AppImage of image_version must not copy itself into this install (empty: it may), since setup updates
// itself: the install's game is a newer version (an old AppImage left in Downloads must not undo an update), or
// an update's journal is in it that setup can read (the installed setup puts that right first; a damaged one it
// can't, and the copy is then its way out). The launcher then hands straight over to the installed setup.
std::string ProgramCopyRefusal(const std::filesystem::path& install, std::string_view image_version);

// bin/program-files.txt: one relative path a line, written beside itself and renamed over. CopyProgram writes the
// image's files; an in-app update (release_update.h SettleProgramFiles) the release list's, so a later
// AppImage removes exactly what a release shipped.
bool WriteProgramList(const std::filesystem::path& install, const std::vector<std::string>& files, std::string* error);

}  // namespace fm4setup
