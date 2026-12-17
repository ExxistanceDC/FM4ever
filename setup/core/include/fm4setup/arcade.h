// FM4ever Setup: the arcade cars from the player's own Sega ROM sets. Setup never asks for
// them: it looks only in the `arcade` folder inside FM4ever's own folder (the exe's, portable
// or not), never anywhere else, and converts what it finds there silently on its next run
// (scripts\data\model3car.py, cars hidden until the title-screen codes). A set is known by its
// chips' names and CRC-32s as the zip lists them (model3car.py / model2car.py check the same),
// whatever the zip is called. Nothing of Sega's is in setup: only chip names and CRC-32s.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "fm4setup/layout.h"

namespace fm4setup {

struct ArcadeChip {
  const char* name;  // the zip member, as MAME / Supermodel name it
  uint32_t crc32;
};

// A ROM set the converter reads: its registry name (arcade_cars.json "rom", model3car.py's set name), the
// game, and every chip the converter reads of it (models, textures, voices).
struct ArcadeSet {
  const char* key;   // "scuda.zip", "daytona.zip", "daytona2.zip"
  const char* game;  // "Scud Race", ...
  std::vector<ArcadeChip> chips;
};
const std::vector<ArcadeSet>& ArcadeSets();

// <exe folder>\arcade (Layout::exe_dir: FM4ever's own folder, for a portable and a normal install alike).
std::filesystem::path ArcadeFolder(const Layout& layout);

struct ArcadeScan {
  bool folder = false;                              // the arcade folder is there
  std::map<std::string, std::filesystem::path> sets;  // set key -> the first zip (by name) holding all of it
  std::vector<std::string> log;                     // plain lines: what was found, sets present but wrong
};

// The .zip files directly in `folder` (not its subfolders), read by their central directories only.
// A zip holding some of a set's chips but not all of them right (missing, another CRC-32) is logged.
ArcadeScan ScanArcadeFolder(const std::filesystem::path& folder);

// A car of the arcade registry (convert\scripts\data\arcade_cars.json).
struct ArcadeCar {
  std::string media;    // MediaName
  std::string rom;      // its ROM set's key
  std::string unlock;   // its unlock code's group: scud | daytona
  std::string package;  // its content package (installed when <store>\00000002\<package> is)
  std::string donor;      // the FM4 car it drives as (physics, sound)
  std::string templates;  // the FM4 car whose files it is modelled on (normally the donor)
  std::string short_name; // "911 GT2": its DisplayName without the game, for the log
};
// set_rev: the set's conversion revision (the registry's top-level `rev`, 1 when absent), one for all six.
bool LoadArcadeRegistry(const std::filesystem::path& path, std::vector<ArcadeCar>& out, std::string* error,
                        int* set_rev = nullptr);

// The arcade folder made, empty, for the player's ROM zips, when it isn't there. Not when the
// cars' list wasn't read (`cars` nullptr) or an arcade car is installed: PlanArcade takes an
// empty folder as the set gone and removes the cars, and an install whose player removed the
// folder keeps its cars as before. True when it was made; `note` (may be nullptr) gets a line
// for the log when it was made or was left unmade for a reason, else "".
bool CreateArcadeFolder(const Layout& layout, const std::vector<ArcadeCar>* cars, std::string* note);

// The ROM set an unlock group's voice (the code's confirmation, unlock.wav) comes from (model3car.py
// GAME_VOICE): "scuda.zip" for scud, "daytona.zip" for daytona; empty for another group.
std::string ArcadeUnlockVoiceSet(const std::string& unlock);

// One car to convert: its own set's zip and every found set for the voices.
struct ArcadeJob {
  ArcadeCar car;
  std::filesystem::path rom;
  std::map<std::string, std::filesystem::path> voice_roms;  // set key -> zip
};

// Where an FM4 car is: empty when it is here (FM4's disc 1, or an installed FM4 pack), else what to install
// for it ("FM4's Porsche Expansion Pack").
using ArcadeDonorCheck = std::function<std::string(const std::string& media)>;

// The FM4 pack index the converter ships (convert\bundle\data\horizon\fm4packs.json: lower-case MediaName ->
// its package and display name) as an ArcadeDonorCheck for this install (disc 1's media\cars\<car>.zip, else
// the pack installed in the content store). A car in neither and not in the index: "FM4's <MediaName>".
ArcadeDonorCheck ArcadeDonorsOf(const std::filesystem::path& fm4packs_json, const Layout& layout);

struct ArcadePlan {
  std::vector<ArcadeJob> jobs;      // the cars to convert
  std::vector<ArcadeCar> remove;    // installed cars of a game whose donors are incomplete: to uninstall
  std::vector<std::string> log;     // plain lines: a game not installed and what it needs
  // Installed cars whose recorded revision is lower than the set's, counted when the set is complete
  // here (every ROM set and donor): they are jobs only when ArcadeRevision::update asks, never on their own.
  int behind = 0;
  int set_rev = 1;  // the revision a job's car is recorded at once installed
};

// The set's revision against what setup recorded (fm4setup/ports_record.h). update: the player pressed the update
// button, so the cars behind are converted again (all of the set's cars that are behind).
struct ArcadeRevision {
  int set_rev = 1;
  std::map<std::string, int> recorded;  // package (lower case) -> rev; absent: 1
  bool update = false;
};

// The six cars as one set, all or none (then on one package for all of
// them): converted only when every ROM set is found (Scud Race, Daytona USA,
// Daytona USA 2) and every donor and template car is here; then each car not
// installed (or installed without its unlock voice, from before: replaced)
// is a job. Otherwise nothing is built, every installed arcade car is to be
// removed, and the log lists everything missing in one line (only when a set
// is found or something is removed). rev: the set's revision and the record
// (nullptr: no revisions, every installed car is current).
ArcadePlan PlanArcade(const std::vector<ArcadeCar>& cars, const ArcadeScan& scan, const Layout& layout,
                      const ArcadeDonorCheck& donor_missing, const ArcadeRevision* rev = nullptr);

// The game an unlock group names in the log ("Scud Race", "Daytona USA").
std::string ArcadeGameName(const std::string& unlock);

// model3car.py build's arguments after the script.
std::vector<std::string> ArcadeBuildArgs(const ArcadeJob& job, const std::filesystem::path& out,
                                         const std::filesystem::path& fm4_store);

}  // namespace fm4setup
