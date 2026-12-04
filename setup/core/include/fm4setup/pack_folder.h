// FM4ever Setup: content packs as unpacked folders (Xenia keeps installed content that way:
// <content>\4D530910\00000002\<package name>\, with Headers\00000002\<name>.header beside it). There
// is no package to check by its SHA-1, so a folder is checked file by file against the inventory's
// list and installed exactly as the package would be.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fm4setup/inventory.h"
#include "fm4setup/stfs.h"

namespace fm4setup {

// The inventory pack an unpacked folder is, or nullptr: its name (the package's file name / content
// id, or another release's), else the file name in a Xenia header beside it (<parent's parent>\Headers\
// <parent>\<name>.header), else (FM4 packs) its Media\<offer>.puboffer.
const InventorySource* MatchPackFolder(const Inventory& inv, const std::filesystem::path& dir);

// What a folder holds against the pack's list. Quick (names and sizes) or full (SHA-1 too).
struct PackFolderCheck {
  std::vector<std::string> missing;    // listed, not there
  std::vector<std::string> different;  // there, another size or (full check) another SHA-1
  std::vector<std::string> extra;      // there, not listed: harmless, not installed
  uint64_t bytes = 0;                  // the listed files' sizes
  bool ok() const { return missing.empty() && different.empty(); }
  // "2 files missing, 1 different" (empty when ok)
  std::string Summary() const;
  // One line per file, for Details.
  std::string Details() const;
  // For a disc or update folder: "Media\X.xml differs from the original disc" /
  // "4 files differ from the original disc, e.g. Media\X.xml; 1 file is missing: ..." (original:
  // "the original disc" / "the original update"). Empty when ok.
  std::string Describe(const std::string& original) const;
};
// A pack with other releases is whole when it is all one release: checked against each one's list,
// and when none fits, against the closest (the row's own on a tie).
PackFolderCheck QuickCheckPackFolder(const InventorySource& src, const std::filesystem::path& dir);

// Copies the pack's listed files from dir to dst (the package's own names), each checked against its
// SHA-1 as it is copied (against every release it fits by sizes; a folder mixing two releases' files
// is not whole). False when the folder isn't whole: *check says which files.
bool CopyPackFolder(const InventorySource& src, const std::filesystem::path& dir, const std::filesystem::path& dst,
                    const std::function<void(uint64_t)>& progress, PackFolderCheck* check, std::string* error);

// The package facts the content header takes, from the inventory (as the package's own header has them).
PackageInfo PackInfoOf(const InventorySource& src);

}  // namespace fm4setup
