// FM4ever Setup: sorting the files and folders the player adds ("what setup found").
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fm4setup/inventory.h"
#include "fm4setup/stfs.h"
#include "fm4setup/xiso.h"

namespace fm4setup {

enum class FoundKind {
  kKnownPackage,   // a package of the inventory (FM4, FM3, Forza Horizon)
  kForzaPackage,   // a Forza game's package that is not in the inventory
  kTitleUpdate,    // goes in Game files
  kSave,           // an Xbox 360 save: the save page
  kOtherGame,      // another game's package: ignored
  kDiscImage,      // .iso / .xiso: Game files (first-time setup)
};

struct FoundFile {
  std::filesystem::path path;
  std::string member;     // inside a .zip: the entry (path is the zip)
  bool in_image = false;  // a package inside a disc image (path / member is the image)
  uint64_t offset = 0;    // a package inside a disc image: where it starts (0 inside a zipped image
                          // known by its CRC: found by name when installing)
  std::string note;       // e.g. "Forza Motorsport 4, another edition (media 2A4F1C0B)"
  FoundKind kind = FoundKind::kOtherGame;
  std::string source_id;  // kKnownPackage / kTitleUpdate: the inventory id
  PackageInfo info;
  uint64_t size = 0;
  // kKnownPackage as an unpacked folder (a Xenia dump; pack_folder.h): path is the folder.
  bool unpacked = false;
  // Why a known pack can't be used (an unpacked folder with files missing or different, or a pack
  // setup reads only as its package file); such a file is listed, never installed or converted.
  std::string problem;
  std::string problem_details;  // one line per file, for Details
  std::string label;            // kDiscImage that isn't Disc 1 but is fine: e.g. "Forza Motorsport 4, Disc 2"
  // FM4's Disc 1 of another print: the inventory edition it is (source_id stays "fm4.disc1"); empty
  // for the NTSC-U original. Likewise the European disc's final title update: "fm4.tu8.eu", source_id
  // "fm4.tu8".
  std::string edition;
  // A title update setup can't use for a row of its game (XboxUnity offers every update ever released): the
  // row's id (source_id stays empty: never that row's file), and whether it is an older update for the row's disc (the
  // row's media id, another size) or one for another edition of the game (another media id). An older update of a print
  // whose final update setup takes (the European disc's v1 / v2) is older too; info.media_id says whose.
  std::string update_row;
  bool update_older = false;
  // An FM4 Disc 1 of a print setup doesn't know: its default.xex's execution info (media id, version) and
  // game regions, for the row, the found window and the log. note holds the short form.
  bool unknown_print = false;
  XexInfo print;
  // FM4 in a form that isn't the disc: a Games on Demand (digital) package, or a console's hard drive install of
  // the disc. Never used; named so the player knows what FM4ever needs instead.
  enum class Digital { kNone, kGamesOnDemand, kDiscInstall } digital = Digital::kNone;
};

// Content types of an FM4 copy that isn't the disc: a Games on Demand package (its header file in
// <title>\00007000\), and a console's hard drive install of a disc (<title>\00004000\).
inline constexpr uint32_t kContentTypeGamesOnDemand = 0x00007000;
inline constexpr uint32_t kContentTypeInstalledGame = 0x00004000;

struct ScanResult {
  std::vector<FoundFile> files;
  uint64_t files_seen = 0;
  uint64_t bytes_seen = 0;
  uint64_t not_packages = 0;                   // ignored: not Xbox 360 packages
  std::vector<std::string> not_package_names;  // the first few, for the dialog

  // Adds b's files that are not already in (same path).
  void Merge(const ScanResult& b);
  // The usable file for a source: the last found (the most recently added wins), none with a problem.
  const FoundFile* ForSource(const std::string& id) const;
  // After an install refused it (its SHA-1): the file is kept, marked with the problem, and the next
  // one found for that source is used instead.
  void Reject(const std::filesystem::path& path, const std::string& member, const std::string& source_id,
              const std::string& problem);
};

// The inventory source a package is (content id, else file name, else a title update's header (title, type
// 0x000B0000, media id) at its size, else display name + size).
const InventorySource* MatchPackage(const Inventory& inv, const PackageInfo& info,
                                    const std::filesystem::path& file, uint64_t size);

// The game a found title update is for: its row's ("fm4", "fm3", "fh1"), else "fm4" for an
// FM4 update setup doesn't know; empty for another Forza game's update setup doesn't know, or a file that isn't an update.
std::string FoundUpdateGame(const Inventory& inv, const FoundFile& f);

// The player's texts for FM4 copies setup can't use, shared by the row, the found window and the log:
//   UnknownPrintText
//   SupportedPrintsText "FM4ever takes these Disc 1s: US, European / Australian, ..., Essentials Edition."
//   DigitalCopyText    what a Games on Demand package or a hard drive install is, and what FM4ever needs instead
std::string UnknownPrintText(const XexInfo& x);
std::string SupportedPrintsText(const Inventory& inv);
std::string DigitalCopyText(FoundFile::Digital d);
// The European disc's final title update in the player's texts, from the inventory's update editions:
//   UpdateFileText         "tu00000009_00000000 (about 8.2 MB)"
//   FinalUpdatesText       ", or the European / Australian disc's final update" (empty when the inventory has none)
//   OlderEditionUpdateText "an older European update: FM4ever needs its final update (v3) or the US Title Update 0.0.4.8"
//                          (final_update: the print's final update; its number is its version's third part, XboxUnity's v1..v3
//                          being 0.0.1.9..0.0.3.9)
std::string UpdateFileText(const InventorySource& update);
std::string FinalUpdatesText(const Inventory& inv);
std::string OlderEditionUpdateText(const InventorySource& final_update);
// One line for setup's log about a found FM4 file setup can't use (an unknown print, a digital copy, an update that
// isn't 0.0.4.8, a refused folder); empty for anything else.
std::string FoundProblemLogLine(const Inventory& inv, const FoundFile& f);

// Walks files and folders (recursively). progress(files_seen) now and then; cancel stops it.
void ScanPaths(const std::vector<std::filesystem::path>& roots, const Inventory& inv,
               ScanResult& out, const std::atomic<bool>* cancel,
               const std::function<void(uint64_t)>& progress);

}  // namespace fm4setup
