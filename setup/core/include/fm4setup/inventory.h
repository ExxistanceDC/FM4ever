// FM4ever Setup: content\inventory.json, every game, title update and package the port can
// use and the source of every ported car (made by a development tool from the
// project's own facts).
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace fm4setup {

inline constexpr uint32_t kTitleFm4 = 0x4D530910;
inline constexpr uint32_t kTitleFm3 = 0x4D53084D;
inline constexpr uint32_t kTitleFh1 = 0x4D5309C9;
inline constexpr uint32_t kTitleFh2 = 0x4D530AA4;
inline constexpr uint32_t kTitleFh2ff = 0x4D530AB5;  // Forza Horizon 2 Presents Fast & Furious
inline constexpr uint32_t kTitleFm1 = 0x4D53006E;    // Forza Motorsport, original Xbox (an .xbe's certificate)

// One file of an FM4 pack (inventory "files"): what an unpacked folder of the pack (a Xenia dump)
// must hold, checked file by file since there is no package SHA-1 to check.
struct PackFile {
  std::string path;  // '/'-separated, the package's own case
  uint64_t size = 0;
  std::string sha1;  // lower case
};

// Another published release of an FM4 pack (inventory "other_releases"): the same pack put out again under
// another content id, with a few of its files changed (the January Jalopnik Pack's second release: CHT / JP / KO
// car-name tables). Either release installs as the row, under its file_name.
struct PackRelease {
  std::string content_id;     // the package's 360 file name (40 hex digits + "4D")
  std::string sha1;           // of the whole package file, lower case
  std::vector<PackFile> files;  // the row's list with the files that differ in place (empty when the row has none)
};

struct InventorySource {
  std::string id;            // e.g. "fm4.pack.34"
  std::string game;          // fm4 | fm3 | fh1 | fh2 | fh2ff | fm1
  std::string kind;          // disc | title_update | dlc | disc2_pack
  std::string form;          // "folder": a game kept as its file tree (found by its default.xex), not an image
  uint32_t media_id = 0;     // a folder's default.xex media id
  std::string display_name;
  std::string content_id;    // the package's file name on the 360 (DLC: 40 hex of the header's
                             // content id + "4D"; Disc 2: "4d53091000000001"...)
  std::string file_name;
  std::string sha1;          // of the whole file, lower case
  std::vector<std::string> image_sha1s;  // disc images: every known dump's whole SHA-1 (FM4ever's, Redump's)
  uint32_t crc32 = 0;        // disc images: CRC-32 of the whole image (0: not known). A zip stores it
                             // per entry, so a zipped image is known without reading it.
  std::string provided_by;   // a disc that holds this package
  std::string same_as;       // another copy of the same pack (FM3 Ultimate Collection)
  std::string note;
  uint32_t title_id = 0;
  uint32_t content_type = 0;
  uint64_t size = 0;
  int offer = -1;
  bool required = false;
  bool free = false;
  int cars = 0;              // FM4 cars the package adds
  int tracks = 0;
  int ports = 0;             // ported cars made from it
  int ports_pending = 0;     // to be ported later
  int packs = 0;             // FM4 Disc 2: the packages it holds
  std::vector<std::string> track_names;    // the ported tracks this row offers (Inventory::tracks)
  std::vector<std::string> scenery_names;  // and the scenery packs (InventoryTrack::scenery(), e.g. the)
  std::map<std::string, std::string> contains;  // title update: file -> SHA-1 (upper case)
  // FM4 packs: their files, and the facts their content header takes (the package's English
  // display name and license mask), so an unpacked folder installs exactly as the package does.
  std::vector<PackFile> files;
  std::string header_display_name;
  uint32_t license_mask = 0;
  bool has_header = false;
  // FM4 packs: the other releases of the same pack setup knows. The header facts above are theirs too.
  std::vector<PackRelease> other_releases;
  // `sha1` (lower case) is this row's package or one of its other releases'.
  bool KnownPackageSha1(std::string_view sha1) const;
  // The content id (40 hex digits, the header's; any case) is one of the other releases'.
  bool IsOtherReleaseId(std::string_view content_id) const;
  // FM4 Disc 1 and its other prints (Inventory::editions). An
  // edition installs as the row it is `edition_of` (fm4.disc1), with its own media id, image hashes
  // and file list.
  std::string edition_of;    // an edition: the row it installs as
  std::string short_name;    // "Japan", "USA, Rev 1", ...: how setup names the disc
  std::string version;       // its default.xex's version ("0.0.0.11")
  bool needs_update = true;  // title update 0.0.4.8 goes on it (false: its executable has it built in)
  bool has_disc2 = true;     // the edition comes with a Disc 2 (false: the Essentials Edition)
  // A PC game's install folder ("form": "marker", Forza Motorsport (2023)): known by these files under it ('/'-separated,
  // by name only), read in place; the scan stops looking inside it.
  std::vector<std::string> markers;
  // A pack of ported cars made from another source's files (newer_cars.json "packs": the Mid-engine Madness Launch Pack
  // from fm2023.steam): found when that source is.
  std::string made_from;
  // Rows whose packages hold this row's cars as well (its ports' other_sources, Forza Horizon's October Car Pack for
  // the LCE: Day1 DLC Pack): setup shows them as one row with this one, found where any of them is, itself first.
  std::vector<std::string> other_rows;
};

struct BankNeed {
  std::string bank;
  std::vector<std::string> any_of;  // FM4 pack ids; any one of them gives the bank
};

struct InventoryPort {
  std::string media;
  std::string name;
  std::string game;
  std::string source;
  // rows whose package holds the same car: any one of them stands in for `source`, which is taken first
  std::vector<std::string> other_sources;
  bool install_default = true;
  std::vector<BankNeed> bank_needs;
  std::string package;   // its content package (4d53091048xxxxxx), as the registry allocated it
  // Its conversion revision (the registry's `rev`, 1 when absent) and the one-line note for the player
  // on what changed (optional). An installed car whose recorded rev is lower is "to update" (fm4setup/ports_record.h).
  int rev = 1;
  std::string rev_note;
  // It gets its own engine sound, made from its source game's sound bank (inventory
  // "own_sound": a newer Forza car). When that can't be made, the conversion builds it
  // with its sound donor's FM4 sound instead (fm4setup/ports_record.h records which).
  bool own_sound = false;
  // The files it is made from under its row's made_from folder (an FM2023 car's zip): the row is found only when they
  // are all there.
  std::vector<std::string> source_files;
};

// Sources of which the build needs any one (inventory "needs_one_of"): Rally di Positano's updated camera files are
// in FM3's title update and in the Ultimate Collection's copy of the Road Racing Track Pack.
struct NeedOneOf {
  std::vector<std::string> ids;
  std::string text;  // what the row says it needs, e.g. "FM3's Title Update"
};

// A ported track (inventory "track_ports"; built by scripts\tracks\fm3env.py; FM1's by fm1env.py).
struct InventoryTrack {
  std::string key;       // fm3env.py's name for it (newyork, positano, ...)
  std::string name;      // its name in the game, e.g. "Rally di Positano"
  std::string package;   // its content package (installed when <store>\00000002\<package> is)
  std::string source;    // the row that offers it
  // what builds it, under convert\scripts\tracks\: "fm3env" (fm3env.py, a ported FM3 track), "fm3cut" (fm3cut.py,
  // FM3's scenery FM4 cut from a track both games share) or "fm1env" (fm1env.py, FM1's Tokyo Circuit)
  std::string builder = "fm3env";
  // scenery, not a track: named after the track
  // counts in setup's texts, never counted as a track
  bool scenery() const { return builder == "fm3cut"; }
  std::string game = "fm3";  // the game its row belongs to (from `source`)
  std::string note;          // a long build says what it takes, on the row and while it builds ("takes about ...")
  // rows that offer it as well: any one of them stands in for `source` (Sidewinder Proving Grounds: the Motorsport
  // Legends pack or the FM3 Ultimate Collection's Forza Ultimate Track Pack)
  std::vector<std::string> other_sources;
  std::vector<std::string> needs;     // every source its build reads
  std::vector<NeedOneOf> needs_one_of;  // and one of each of these
  std::vector<std::string> optional;  // read when found
  uint64_t size = 0;     // the installed package
  int rev = 1;           // its conversion revision and the note on what changed, as InventoryPort's
  std::string rev_note;

  // `source` and `other_sources`, in order of preference
  std::vector<std::string> Rows() const;
  bool IsRow(const std::string& id) const;
};

// A homespace of FM4ever's own (inventory "homespaces", The Photo Studio), released: put together on the player's
// PC from its kit beside setup (convert\bundle\data\mods\homespaces\kit\<key>, fm4setup/studio_kit.h) and the files of
// the sources it needs (Disc 1). Optional content's row, ticked by default.
struct InventoryHomespace {
  std::string key;      // homespaces.json's key ("studio"), also its kit's folder
  std::string name;     // its name in the game, e.g. "The Photo Studio"
  std::string line;     // the row's second line
  std::string package;  // its content package (installed when <store>\00000002\<package> and its header are)
  std::vector<std::string> needs;  // the sources it is made from (installed, not only found)
  uint64_t size = 0;    // the installed package
  int rev = 1;          // as InventoryTrack's
  std::string rev_note;
};

struct Inventory {
  std::vector<InventorySource> sources;
  std::vector<InventoryPort> ports;
  std::vector<InventoryPort> pending;
  std::vector<InventoryTrack> tracks;
  std::vector<InventoryHomespace> homespaces;
  // The shared strings pack (scripts\data\hzstrings.py: the ported content's names, the new makes, the make logos
  // without their white card), inventory "strings_pack": its package and its revision (hzstrings.STRINGS_REV; 0 when
  // absent). An installed pack built at a lower revision is behind (ContentState::strings_behind): setup makes it again
  // with no question.
  std::string strings_package;
  int strings_rev = 0;
  // The other prints of FM4's Disc 1 (inventory "editions"; no rows of their own: each installs as its
  // edition_of row). Their file lists are resolved when loaded (another list, less some folders, with
  // the files that differ). Also the European disc's final title update, edition_of fm4.tu8: its
  // version is the one its default.xexp patches to ("0.0.3.9").
  std::vector<InventorySource> editions;

  const InventorySource* Find(std::string_view id) const;
  // A source or an edition by its id.
  const InventorySource* FindEdition(std::string_view id) const;
  // The Disc 1 of FM4 a default.xex's media id belongs to: the fm4.disc1 row (the NTSC-U original), one of
  // the editions, or nullptr (an edition FM4ever doesn't support).
  const InventorySource* Disc1Edition(uint32_t media_id) const;
  // Another print's update that installs as a title update row (the European disc's final update for fm4.tu8),
  // by the package header's media id, or nullptr.
  const InventorySource* UpdateEdition(std::string_view row, uint32_t media_id) const;
  // Another edition of a source (same_as `id`, e.g. FM3's Ultimate Collection Disc 1 for fm3.disc1) with this
  // default.xex media id, or nullptr.
  const InventorySource* SameAsByMedia(std::string_view id, uint32_t media_id) const;
  // A row's name in setup's list: its own, or with its other_rows "October Car Pack or LCE: Day1 DLC Pack" (the
  // rows in inventory order).
  std::string RowName(const InventorySource& s) const;
};

bool LoadInventory(const std::filesystem::path& path, Inventory& out, std::string* error);

// Engine banks: how many ported cars need an FM4 pack ("hard": the pack is the only source of a
// bank they use) or can use it ("soft": one of several packs that have the bank).
struct PackNeeds {
  int hard = 0;
  int soft = 0;
};
std::map<std::string, PackNeeds> ComputePackNeeds(const Inventory& inv);

// The row's wording: "Needed by 7 ported cars",
// "Used by 6 ported cars", or "Needed by 7 ported cars, used by 6 more".
std::string NeededByText(const PackNeeds& n);

// "Forza Motorsport 3" etc. for a game key.
const char* GameName(std::string_view game);
// The short name on Optional content's tabs: "FM4", "FM3", "FH2 F&F", "FM 2023" ...
const char* GameShortName(std::string_view game);
uint32_t GameTitleId(std::string_view game);

// The disc source every ported car of a donor game is converted with ("fm3.disc1", "fh1.disc"; Forza Motorsport
// (2023)'s install folder, "fm2023.steam", for its car packs): a car from one of that game's packs or downloads needs it
// too. nullptr for a game with only its disc (fh2).
const char* GameDiscSource(std::string_view game);

}  // namespace fm4setup
