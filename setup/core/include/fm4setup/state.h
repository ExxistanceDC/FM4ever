// FM4ever Setup: the lights. Read from the install itself (the content store and the
// game's fm4_installed markers) every time, so they are right after installs made anywhere.
#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "fm4setup/inventory.h"
#include "fm4setup/layout.h"
#include "fm4setup/scan.h"

namespace fm4setup {

// Green Installed, yellow Found (waiting to install), red Not found, grey Not
// provided (optional sources only). A source of ported cars and tracks also
// has: yellow Update (installed ports with a newer version, the source found)
// and grey Update waiting (the same, the source not found: nothing is offered).
enum class Light { kInstalled, kFound, kNotFound, kNotProvided, kUpdate, kUpdateWaiting };

struct SourceState {
  const InventorySource* src = nullptr;
  Light light = Light::kNotFound;
  std::filesystem::path found;  // the file setup found for it (a Found light)
  uint64_t found_offset = 0;    // a package inside a disc image: where it starts
  std::string found_member;     // inside a .zip: the entry
  bool found_in_image = false;  // a package inside a disc image
  // The file found above is one of the row's other_rows' (the October Car Pack found for the LCE: Day1 DLC Pack's
  // row): that row's id. Its own row hands it to the converter; this one shows and plans the cars.
  std::string found_as;
  std::string problem;         // not found, but an unusable copy was: why (e.g. an incomplete unpacked folder)
  std::string problem_details;  // its files, one per line (Details)
  std::filesystem::path problem_path;  // that copy
  bool problem_unpacked = false;       // that copy is an unpacked folder (else a package file)
  // Sources of ported cars:
  int ports_default = 0;    // installed by default
  int ports_installed = 0;
  int ports_waiting = 0;    // not installed because an FM4 pack they need is not installed
  int ports_off = 0;        // off by default
  std::string waiting_for;  // the FM4 pack they wait for (the first one)
  // Ported FM3 tracks this row offers:
  int tracks_total = 0;     // with the scenery packs (InventoryTrack::scenery()): the lights and the plan count them
  int tracks_installed = 0;
  int scenery_total = 0;    // of tracks_total, the scenery packs (setup's texts count tracks without them)
  int tracks_waiting = 0;         // another source their build reads isn't found
  std::string tracks_waiting_for;  // that source (the first one), or what a NeedOneOf says it needs
  bool tracks_waiting_needs = false;  // tracks_waiting_for is a NeedOneOf's text ("needs <text>")
  // Installed ports with a newer version (the recorded rev is lower than the inventory's): to update (what
  // their conversion reads is found) or waiting (it isn't: the old one stays installed and playable).
  int ports_update = 0, ports_update_waiting = 0;
  int tracks_update = 0, tracks_update_waiting = 0;
  // FM4's Disc 1: the print installed (the game folder's default.xex), else the one found; and the
  // found file's own (nullptr: none found). FM4's Title Update row: the European disc's final update when
  // that is the one installed (edition) or found (found_edition); nullptr for the US update.
  const InventorySource* edition = nullptr;
  const InventorySource* found_edition = nullptr;
  // Disc 1 installed and a Disc 1 of another print found: that print's inventory entry. It is not used
  // (setup never mixes two prints' files).
  const InventorySource* other_edition = nullptr;
  // The title update or Disc 2 that the print of Disc 1 does without (Rev 1 and the Essentials Edition have
  // the update built in; the Essentials Edition has no Disc 2): shown as done (Light::kInstalled), never
  // installed.
  bool not_needed = false;
  // Another game's title update, found after its game's installed cars were converted without it and with none
  // to convert now: it applies when they are next converted (its light Found, never Installed).
  bool applies_later = false;
  // A title update row not found, with an update of its game the scan found that setup can't use (FoundFile::
  // update_row): an older one for the row's disc, or one for another edition (that update's media id; the first).
  bool older_update = false;
  uint32_t other_edition_update = 0;
  // ... an older update of a print whose final update setup takes (the European disc's v1 / v2): that final
  // update's inventory edition (the row then names both files FM4ever takes).
  const InventorySource* older_edition_update = nullptr;
};

struct ContentState {
  std::vector<SourceState> sources;  // inventory order
  int fm4_total = 0, fm4_installed = 0, fm4_found = 0;  // FM4 game + Disc 2 packs + downloads
  int ports_default = 0, ports_installed = 0, ports_waiting = 0, ports_off = 0;
  int ports_total = 0;
  int tracks_total = 0, tracks_installed = 0;     // with the scenery packs
  int scenery_total = 0, scenery_installed = 0;   // of those, the scenery packs
  std::set<std::string> installed_port_media;  // lower case
  std::set<std::string> installed_tracks;      // InventoryTrack::key
  std::set<std::string> waiting_tracks;        // InventoryTrack::key: a source its build needs isn't found
  // Installed with a newer version: behind (the recorded rev is lower than the inventory's) and, of those,
  // to update now (what the conversion reads is found). Each track once, though two rows may offer it.
  std::set<std::string> behind_ports, update_ports;    // lower-case media names
  std::set<std::string> behind_tracks, update_tracks;  // InventoryTrack::key
  int ports_update = 0, ports_update_waiting = 0;
  int tracks_update = 0, tracks_update_waiting = 0;
  // FM4ever's own homespaces (InventoryHomespace::key): installed (the package and its header in the store), and of
  // those, the ones whose recorded rev is lower than the inventory's.
  std::set<std::string> installed_homespaces, behind_homespaces;
  // The shared strings pack is installed and was built at a lower revision than the inventory's strings_pack rev
  // (StringsPackBuiltRev): its update is offered (setup rebuilds it, hzbatch.py strings --if-changed).
  bool strings_behind = false;
  // ... or it isn't installed at all (it carries the make logos without their white card, part of every install: an
  // install with none of the ported content builds it too).
  bool strings_missing = false;
  // FM4's Disc 1 print the install is (or will be) made from: the installed one, else the one found;
  // nullptr when neither (taken as the NTSC-U original's needs: the title update and Disc 2).
  const InventorySource* disc1_edition = nullptr;

  const SourceState* Find(const std::string& id) const;
  // Whether the install needs title update 0.0.4.8 / Disc 2's packs, by disc1_edition.
  bool NeedsUpdate() const { return !disc1_edition || disc1_edition->needs_update; }
  bool NeedsDisc2() const { return !disc1_edition || disc1_edition->has_disc2; }
  // A source found by the scan: itself, or another edition's copy of it (same_as: FM3's Ultimate Collection).
  bool Found(const std::string& id) const;
};

// The installed form of an FM4 package as ContentManager::InstallContent writes it: the folder
// <store>\00000002\<name>\ and <store>\Headers\00000002\<name>.header.
bool IsPackageInstalled(const Layout& layout, const std::string& file_name);

// Media names (lower case) of the ported cars in the content store: the packages 4d53091048xxxxxx
// written by scripts\data\hzbatch.py hold Media\DLCZips\<offer>_pri_65.zip, whose directory names
// media/cars/<MEDIA>/... (zip directories are stored uncompressed, also in Forza's LZX zips).
std::set<std::string> InstalledPortMedia(const Layout& layout);

// The same with each car's package (its folder's name, lower case) and the revision setup recorded for it
// (fm4setup/ports_record.h; 1 with no record): lower-case media name -> both.
struct InstalledPort {
  std::string package;
  int rev = 1;
  int own_sound = -1;                  // PortsRecord::OwnSound: 1 its own engine sound, 0 its donor's, -1 none
  int title_update = -1;               // PortsRecord::TitleUpdate: 1 converted with its game's update, 0 without, -1 none
  std::filesystem::path folder;        // its package's folder in the content store
};

// Whether an installed package holds a car's own engine sound banks: loose .fsb files under a DLCZips folder's
// Media/audio/cars/Engines/Soundbanks/LOD1 (fm23car.py fm2023_engine_sound; a car built with its sound donor's FM4
// sound has none there).
bool HasOwnEngineBanks(const std::filesystem::path& package_folder);
// With the inventory: when two packages hold the same car (a copy of one of FM4ever's under another name), the
// one the inventory names for that car (InventoryPort::package) is the car's; without it, or when neither is, the last
// in directory order (as before).
std::map<std::string, InstalledPort> InstalledPorts(const Layout& layout, const Inventory* inv = nullptr);

// What is in the content store's 00000002 folder besides the packages setup put there. The game
// lists every folder there as a pack; setup's builders read only FM4's packs (Disc 2's and the
// download packs: the inventory's fm4 rows of content type 2, by file name) and FM4ever's own
// (4d53091048xxxxxx, 4d53091054xxxxxx; scripts\data\store_packs.py has the same rule).
inline constexpr int kStringsPackPriority = 25999;  // the shared strings pack's StringTables / cameras zips
                                                    // (scripts\data\horizon_ports.json strings_pack.priority)
struct StorePackage {
  std::string name;              // the folder's name
  std::string display;           // its .header's display name ("" with no header, or unreadable)
  std::vector<int> strings;      // its Media\DLCZips\StringTables_pri_<n>.zip, ascending
  std::vector<int> cameras;      // ... cameras_pri_<n>.zip
  bool leftover = false;         // <one of FM4ever's>.fm4old / .fm4new: an install that stopped part way
  // the cars (lower-case media names) it holds that one of FM4ever's own packages, named so by the inventory, holds too
  std::vector<std::string> copies_of;
  // a string or camera zip numbered at or above the strings pack's: in the game its tables hide FM4ever's names / cameras
  bool HidesNames() const { return !strings.empty() && strings.back() >= kStringsPackPriority; }
  bool HidesCameras() const { return !cameras.empty() && cameras.back() >= kStringsPackPriority; }
};
bool IsFm4Package(const Inventory& inv, const std::string& name);
bool IsOwnPackageName(const std::string& name);
// The packages that are neither FM4's nor FM4ever's, the leftovers, and FM4ever-named packages the inventory doesn't
// name for the cars they hold (a renamed copy), in name order (without case).
std::vector<StorePackage> ForeignPackages(const Inventory& inv, const Layout& layout);
// One line each for the log (without a prefix): folder, display name, string / camera zips, what it means.
std::vector<std::string> ForeignPackageLogLines(const std::vector<StorePackage>& foreign);
// The player's text after an install while a foreign package's string or camera zip would hide FM4ever's in the game
// ("" when none does): what is installed, what won't show, and what to do.
std::string ForeignPacksNotice(const std::vector<StorePackage>& foreign);

ContentState ComputeState(const Inventory& inv, const Layout& layout, const ScanResult& scan);

// The ported content's names between conversions, in the saves' folder (hzstrings.py --names-cache): <user>\ + this.
inline constexpr const char* kNamesCacheName = "fm4_ported_names.json";
// The revision the installed shared strings pack was built at: the names cache's "strings_rev" (each build writes it;
// 0 for a cache from before it), or -1 with no names cache (nothing setup could rebuild it from).
int StringsPackBuiltRev(const Layout& layout);

// The print of FM4's Disc 1 installed in layout.paths.game (its default.xex's media id): the fm4.disc1
// row, an edition, or nullptr (none installed, or one setup doesn't know).
const InventorySource* InstalledDisc1Edition(const Inventory& inv, const Layout& layout);
// The ported tracks' part of it (each row's track counts, installed_tracks, waiting_tracks), from the rows' found
// files and the content store; adds to st's counts.
void ComputeTrackState(const Inventory& inv, const Layout& layout, ContentState& st);

// Rows shown in the ported-cars groups (sources with ports or ported tracks; not the copies or the
// discs that only hold other packages).
bool IsPortSourceRow(const InventorySource& s);

// Another game's title update: the ported tracks that read it (optional, or one of a needs_one_of set: FM3's,
// Rally di Positano's cameras); none for one that feeds its game's car conversion instead (Forza Horizon's database).
std::vector<const InventoryTrack*> TracksUsingUpdate(const Inventory& inv, const std::string& id);
// That game's title update row whose files go into its cars' conversion (no track reads it), or nullptr.
const InventorySource* CarsTitleUpdate(const Inventory& inv, const std::string& game);

// An earlier install's game files (a Discord "when Exxistance updates the launcher everything breaks and
// have to reinstall EVERYTHING"). Setup's own update keeps game\, update\ and the game code's work in place; a new
// version unzipped into a new folder (Windows' Extract All offers Downloads\FM4ever-<version>\) has none of them, and a
// normal install shares its data folder (user\: saves, packs, ported cars) with every program folder. So setup records
// the program folder that holds the game files in the data folder (<user>\fm4_program_folder.txt), and a setup in a
// folder without them can name the install that has them. Portable installs keep everything in their own folder and
// share nothing: neither is done for them, nor for a layout a path setting moved (the dev tree, layout.from_config).
inline constexpr const char* kProgramFolderRecord = "fm4_program_folder.txt";
// Writes the record when this folder holds Disc 1 (game\default.xex) and the record names another folder or none.
// False only when writing failed.
bool RecordProgramFolder(const Layout& layout);
// The recorded folder, when this folder has no Disc 1, the install isn't portable, and that folder is another one that
// still holds an install (FM4ever-Setup) with Disc 1; else empty.
std::filesystem::path EarlierInstallWithGame(const Layout& layout);

}  // namespace fm4setup
