// FM4ever Setup: installing FM4 packages into the content store, in exactly the form the game
// writes itself (Fm4App::InstallPackageOnce -> ContentManager::InstallContent), so FM4ever.exe
// sees them as installed and does not install them again.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fm4setup/layout.h"
#include "fm4setup/pack_folder.h"
#include "fm4setup/state.h"
#include "fm4setup/stfs.h"

namespace fm4setup {

struct InstallItem {
  // A content package (Disc 2 pack, download); Disc 1 into the game folder (a disc image or an
  // extracted folder); the title update into the update folder (its package or a folder).
  enum class Kind { kPackage, kDisc1, kTitleUpdate };
  Kind kind = Kind::kPackage;
  uint64_t offset = 0;       // kPackage inside a disc image: where it starts
  std::string member;        // inside a .zip: the entry (package is the zip)
  bool in_image = false;     // kPackage inside a disc image (in a zip: found there by install_name)
  uint64_t size = 0;         // the inventory's size of the file
  std::string sha1;          // the inventory's SHA-1 of the image / package file (checked first)
  std::string source_id;
  std::string display_name;
  std::filesystem::path package;
  std::string install_name;  // folder / header / marker name: the inventory's file name
  uint64_t bytes = 0;        // bytes read and written, for the progress (filled by PrepareInstall)
  // kPackage whose `package` is an unpacked folder (a Xenia dump): checked and installed with the
  // inventory's file list and header facts (pack_folder.h).
  const InventorySource* src = nullptr;
};

struct InstallProgress {
  size_t index = 0;  // the current package, 0-based
  size_t count = 0;
  std::string current;
  std::string phase;  // "checking", "copying and checking", "copying"
  uint64_t current_done = 0, current_total = 0;
  uint64_t overall_done = 0, overall_total = 0;
};

enum class InstallStatus { kDone, kCancelled, kFailed };

struct InstallOutcome {
  InstallStatus status = InstallStatus::kDone;
  size_t installed = 0;
  std::string failed;  // the package that failed
  std::filesystem::path failed_path;  // the file (or folder) it was installed from
  std::string failed_member;          // inside a .zip: the entry
  size_t failed_index = 0;            // its place in the queue
  std::string failed_source_id;       // its inventory id (an optional pack's refusal says it can be unticked)
  std::string error;   // technical (Details)
  std::string reason;  // for the player, when known: what is wrong and what to do
};

// Everything of FM4 with a Found light, in the order it must go in: Disc 1, the title update (its
// .xexp files go next to Disc 1's executables), then the Disc 2 packs and the downloads.
std::vector<InstallItem> PlanInstall(const ContentState& state);

// Opens each package (header, file table) and fills its bytes. False + error if one is unreadable.
bool PrepareInstall(std::vector<InstallItem>& items, std::string* error);

// XCONTENT_AGGREGATE_DATA (0x148 bytes, big-endian) + the license mask (little-endian, only when
// not 0), as ContentManager::WriteContentHeaderFile writes it (the bytes it leaves unset are 0 here).
std::vector<uint8_t> MakeContentHeader(const PackageInfo& info, const std::string& file_name,
                                       uint32_t title_id);

// One package: extract to <user>\fm4_setup_staging\<name> (every block's SHA-1 checked, and the whole file's
// against item.sha1 when it has one), move it to <store>\00000002\<name>, write the header, then the fm4_installed
// marker. A failure leaves no installed state; an earlier copy of the pack stays as it was until the new one is
// in place.
bool InstallPackage(const InstallItem& item, const Layout& layout,
                    const std::function<void(uint64_t)>& progress, std::string* error);

// The same for a pack that is an unpacked folder (item.src: its inventory entry with the file list):
// every listed file checked by its SHA-1 as it is copied (files that aren't the pack's are left out),
// the header made from the inventory's facts, byte for byte what installing the package writes.
// On a folder that isn't whole, *check says which files.
bool InstallPackFolder(const InstallItem& item, const Layout& layout, const std::function<void(uint64_t)>& progress,
                       PackFolderCheck* check, std::string* error);

// Disc 1 into layout.paths.game: an image is checked against the inventory's SHA-1 first, a folder by
// its default.xex (the media id of item.src: the NTSC-U original's 26FF1101 or another print's);
// copied to a staging folder beside it, then renamed.
// A folder is checked file by file against the original disc's list (item.src->files): any file
// changed, missing or of another size refuses it (*check says which); files that aren't
// the disc's are left out. A print with the title update built in removes an update installed before;
// one that takes the update gets the installed update's .xexp files next to its executables.
bool InstallDisc1(const InstallItem& item, const Layout& layout,
                  const std::function<void(uint64_t, const char*)>& progress, std::string* error,
                  PackFolderCheck* check = nullptr);
// The title update into layout.paths.update (its disc001\ files) and its three .xexp files next to
// Disc 1's executables, as the dev tree keeps them (data\extracted\disc1).
// A folder: its files checked like Disc 1's, against the original update's list.
bool InstallTitleUpdate(const InstallItem& item, const Layout& layout,
                        const std::function<void(uint64_t, const char*)>& progress, std::string* error,
                        PackFolderCheck* check = nullptr);

// The queue. cancel is checked between packages only: a package is never left half installed.
InstallOutcome InstallPackages(const std::vector<InstallItem>& items, const Layout& layout,
                               const std::atomic<bool>& cancel,
                               const std::function<void(const InstallProgress&)>& progress);

// The queue, going on past a file refused by its SHA-1 (another edition or dump, a damaged copy) when
// another file was found for the same item: alternative(bad, replacement) marks the bad one and fills
// replacement's package / member / offset with the next candidate, or returns false when there is none
// (a different Disc 1 remembered from an earlier session was checked
// instead of the one just picked). The outcome counts every item installed; a final failure names the
// last file checked.
InstallOutcome InstallPackagesWithAlternatives(
    std::vector<InstallItem> items, const Layout& layout, const std::atomic<bool>& cancel,
    const std::function<void(const InstallProgress&)>& progress,
    const std::function<bool(const InstallItem& bad, InstallItem& replacement)>& alternative);

// The usual `alternative`: marks bad's file in scan as refused (naming it by its full path) and fills
// next from the next file found for that source; false when there is none.
bool RejectAndNext(ScanResult& scan, const InstallItem& bad, InstallItem& next);

// Free space where `target` lives (its nearest existing folder). ok = free - reserve >= needed.
struct SpaceCheck {
  std::filesystem::path probe;
  uint64_t needed = 0;
  uint64_t free = 0;
  bool ok = true;
};
inline constexpr uint64_t kSpaceReserve = 1ull << 30;  // 1 GB kept free on each drive
SpaceCheck CheckSpace(const std::filesystem::path& target, uint64_t needed);
// Whether two folders (made or not yet) are on one drive: Windows by the drive letter, Linux by the file system
// (the device of their nearest existing folders).
bool SameDrive(const std::filesystem::path& a, const std::filesystem::path& b);

// Whether a file can be created in folder (made if missing). error says why not.
bool CanWriteTo(const std::filesystem::path& folder, std::string* error);

}  // namespace fm4setup
