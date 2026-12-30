// FM4ever Setup: fixes of FM4's own car models, made on the player's PC from the player's own files. The fix
// table and the model edit are C (setup\native\fm4carfix.c, also in fm4native for its proof); this step reads
// each fixed car's two model files out of its installed FM4 package (the content store's copy) or, for a Disc
// 1 car, the game folder's Media\cars\<media>.zip, refuses a car whose files are not the recorded ones
// (SHA-256), checks each fixed file against the recorded result, and writes the fixed files into one package
// of FM4ever's own whose zip outranks both (priority 140 against the packs' 65 and the disc's car zips' 130:
// the game mounts zipmanifest.xml's zips at their priority + 50, measured with fm4_debug_lookup_watch; below
// the disc's 95 + 50 zips, which hold no car): the game reads the fixed file in place of FM4's. No byte of an
// FM4 file ships: the package is made on the player's PC each time, and the same input always gives the same
// bytes (a second run finds it in place and writes nothing). A row can also change the car's shader settings
// (the F50's seats by its paint): shadersettings.xml, made from the player's own with some numbers set, and
// colorshadersettings<n>.xml, which the game adds for the car's factory color n. They go into the same zip,
// beside the car's models, under the same rules: checked by SHA-256 (a file the car shouldn't have counts as
// a changed one), the car whole or not at all, gone with the package.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "fm4setup/layout.h"

namespace fm4setup {

// The package: 4d53091054 (FM4ever's own content that is not a car port: InstalledPorts reads only 4d53091048
// packages' zips for cars) + fc0001; offer 4010 (no database patch, no ContentOffers row needed); its one zip
// Media\DLCZips\4010_pri_140.zip holds media/cars/<media>/<file> for every fixed file, stored. (Earlier the zip was
// 4010_pri_70.zip, then 4010_pri_90.zip, which still lost to the disc's car zips: the package is rebuilt whole when it
// differs, so the old zip goes with the old package.)
inline constexpr char kCarFixesPackage[] = "4d53091054fc0001";
inline constexpr int kCarFixesOffer = 4010;
inline constexpr int kCarFixesPriority = 140;
inline constexpr char kCarFixesDisplayName[] = "FM4ever: car model fixes";

struct CarFixesResult {
  int fixed = 0;            // cars in the package
  int refused = 0;          // cars whose files are not the recorded ones (left as FM4 has them)
  int not_installed = 0;    // cars whose FM4 package isn't installed (or, a Disc 1 car, whose zip isn't in the game folder)
  bool changed = false;     // the package was written (or removed)
  std::vector<std::string> lines;  // one per car, for the log
};

// Builds the package for the content store of `layout` and puts it in place (or removes it when no car is fixed), only
// when it differs from the installed one. False only when it could not be written (*error); a refused car is a line,
// never a failure.
bool ApplyCarFixes(const Layout& layout, CarFixesResult* result, std::string* error);

// The package folder and its header in the content store.
std::filesystem::path CarFixesFolder(const Layout& layout);
std::filesystem::path CarFixesHeader(const Layout& layout);

// Removes the package (nothing else). False with *error when it couldn't be.
bool RemoveCarFixes(const Layout& layout, std::string* error);

}  // namespace fm4setup
