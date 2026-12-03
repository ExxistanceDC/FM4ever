// FM4ever Setup (Linux, Windows): FM4ever as a non-Steam shortcut, so it starts from Steam (the Steam
// Deck's Game Mode, Big Picture, the library).
//
// Steam keeps a user's non-Steam shortcuts in <Steam>/userdata/<account id>/config/shortcuts.vdf, a binary KeyValues
// file: a map "shortcuts" of maps "0", "1", ..., each a shortcut (appid, AppName, Exe, StartDir, icon, ...). Steam
// reads it at its start and writes it back when it exits, so the file is only changed while Steam is closed: setup
// closes Steam (steam -shutdown), waits for it to exit, backs the file up, writes it and starts Steam again. The
// library artwork sits beside it in config/grid/, named by the shortcut's appid.
//
// The reader keeps every value's bytes as they were, so a file written back without changes is the same file, and a
// shortcut added changes nothing else. The whole step runs on Linux and Windows (the Steam folder: under the home on
// Linux; from the registry, read only, on Windows); the format, the matching and the plans are portable.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fm4setup {

// ---- binary KeyValues

enum class VdfType : uint8_t {
  kMap = 0x00,
  kString = 0x01,
  kInt32 = 0x02,
  kFloat32 = 0x03,
  kPointer = 0x04,
  kWideString = 0x05,
  kColor = 0x06,
  kUint64 = 0x07,
  kEnd = 0x08,
  kInt64 = 0x0A,
};

struct VdfNode {
  VdfType type = VdfType::kMap;
  std::string key;
  // The value's bytes as in the file: a string without its terminating zero, a wide string without its two, a
  // number's little-endian bytes. Unused for a map.
  std::string raw;
  std::vector<VdfNode> children;  // a map's entries, in the file's order

  // A map's entry by key (Steam's keys are matched without case: "exe" and "Exe" are both found).
  const VdfNode* Child(std::string_view k) const;
  VdfNode* Child(std::string_view k);
  std::string Str(std::string_view k) const;  // a string entry's text, or empty
  uint32_t U32(std::string_view k) const;     // an int32 entry's value, or 0

  static VdfNode String(std::string k, std::string value);
  static VdfNode Int32(std::string k, uint32_t value);
  static VdfNode Map(std::string k);
};

// The file as a root map (its entries, ended by 0x08). Empty bytes: an empty root. False + error on anything it can't
// read exactly (an unknown type, a missing end): such a file is never written over.
bool ParseBinaryVdf(const std::vector<uint8_t>& bytes, VdfNode* root, std::string* error);
std::vector<uint8_t> WriteBinaryVdf(const VdfNode& root);

// ---- shortcuts

uint32_t Crc32(const void* data, size_t size);
// The appid a shortcut gets from its quoted Exe and its name (Steam's own rule for shortcuts it made before it
// stored the appid): CRC-32 of exe + name, its top bit set. Game Mode's artwork is named by it.
uint32_t ShortcutAppId(const std::string& exe_quoted, const std::string& name);

struct ShortcutSpec {
  std::string name = "FM4ever";
  std::filesystem::path exe;        // the game, FM4ever
  std::filesystem::path start_dir;  // its folder
  std::filesystem::path icon;       // a PNG (Linux) or the exe, whose own icon Steam shows (Windows); empty: none
};

// FM4ever's shortcut for this program folder: its game exe and folder; the icon art/linux/fm4ever.png when there
// (Linux), the exe itself (Windows).
ShortcutSpec FM4everShortcut(const std::filesystem::path& program_dir);
// The library artwork's folder in the program folder: art/linux/steam (Linux), art\steam (Windows).
std::filesystem::path SteamArtFolder(const std::filesystem::path& program_dir);

// What a shortcuts.vdf holds of FM4ever, and what adding it would do.
struct ShortcutMatch {
  std::vector<size_t> into_install;  // entries (indices into "shortcuts") whose Exe is in the install folder
  std::vector<size_t> dead_named;    // entries named like the spec whose Exe no longer exists (an old install)
};
// exists: whether a file exists (the tests pass their own).
ShortcutMatch MatchShortcuts(const VdfNode& root, const std::filesystem::path& install_dir, const std::string& name,
                             const std::function<bool(const std::filesystem::path&)>& exists);

// Adds the shortcut under "shortcuts" (made if missing) with the next free index; returns its appid.
uint32_t AddShortcut(VdfNode& root, const ShortcutSpec& spec);
// Points an existing entry at the spec's program (its appid, play time and collections stay); returns its appid.
uint32_t RetargetShortcut(VdfNode& root, size_t index, const ShortcutSpec& spec);
// Removes these entries; returns how many. The others keep their keys (Steam reads the entries in order, whatever
// their keys).
size_t RemoveShortcuts(VdfNode& root, std::vector<size_t> indices);
// An entry's appid (as Steam names its artwork); computed from Exe and AppName when the entry has none.
uint32_t ShortcutEntryAppId(const VdfNode& entry);
const VdfNode* ShortcutEntry(const VdfNode& root, size_t index);
size_t ShortcutCount(const VdfNode& root);

// Exe and StartDir as Steam writes them: the path in double quotes (Windows: backslashes, no \\?\ prefix).
std::string SteamQuoted(const std::filesystem::path& p);
std::filesystem::path SteamUnquoted(const std::string& s);

// ---- Steam's folders

// loginusers.vdf (text KeyValues): the Steam user who signed in last ("MostRecent" "1", else the newest
// "Timestamp"), as the 32-bit account id of userdata/<id>/; 0 when there is none.
uint32_t MostRecentSteamAccount(const std::string& loginusers_text);

// The library artwork from the program folder (SteamArtFolder: portrait.png, wide.png, hero.png, logo.png, whichever
// exist) as copies into config/grid/ named by appid; a file already there is kept (the player's own art).
struct GridCopy {
  std::filesystem::path from, to;
};
std::vector<GridCopy> GridArtPlan(const std::filesystem::path& art_dir, const std::filesystem::path& grid_dir,
                                  uint32_t appid);
// The grid files an appid can have (to remove with the shortcut setup made).
std::vector<std::filesystem::path> GridArtFiles(const std::filesystem::path& grid_dir, uint32_t appid);

// ---- the whole step (Linux and Windows)

struct SteamResult {
  enum class Kind {
    kAdded,      // the shortcut was written (Steam closed and started again if it ran)
    kAlready,    // FM4ever is in Steam already (only missing artwork added)
    kRemoved,    // (removal) the shortcuts into the install are gone
    kNothing,    // (removal) there was none
    kNeedsClose, // a write is needed and Steam is running: ask the player first
    kGameMode,   // Steam is the session (Game Mode): it can't be closed from here
    kFromSteam,  // setup was started by Steam: closing it would close setup
    kNoSteam,    // no Steam install found
    kNoUser,     // Steam is installed but nobody has signed in
    kNotClosed,  // Steam didn't exit in time: nothing written
    kFailed,     // the file couldn't be read or written (detail says why)
  } kind = Kind::kFailed;
  std::string detail;  // for the log and "Copy details"
};

// Whether Steam runs as the session (Steam Deck Game Mode, gamescope; never on Windows), and whether this process was
// started by Steam.
bool SteamGameMode();
bool StartedBySteam();

// In every call below, home says where Steam is:
//   Linux    the user's home; Steam's folder is ~/.steam/steam, ~/.local/share/Steam or ~/.steam/root.
//   Windows  empty: Steam's own folder, from HKCU\Software\Valve\Steam SteamPath (only read), else
//            HKLM\SOFTWARE\WOW6432Node\Valve\Steam InstallPath, else C:\Program Files (x86)\Steam;
//            a folder: that folder as Steam's (the tests' made-up one).
std::filesystem::path FindSteamRoot(const std::filesystem::path& home);

// Adds FM4ever for the Steam user who signed in last. close_steam: may close Steam (the player said yes); without it a
// needed write while Steam runs returns kNeedsClose. phase: "Closing Steam…" and the like, as they happen.
// art_dir: SteamArtFolder of the program folder.
SteamResult AddToSteam(const ShortcutSpec& spec, const std::filesystem::path& art_dir, const std::filesystem::path& home,
                       bool close_steam, const std::function<void(const std::string&)>& phase);
// Removes the shortcuts into the install folder (the uninstall), and the artwork of the one setup made.
SteamResult RemoveFromSteam(const std::filesystem::path& install_dir, const std::filesystem::path& home, bool close_steam,
                            const std::function<void(const std::string&)>& phase);
// Whether Steam has a shortcut into the install folder (read only; Steam may run).
bool SteamHasShortcut(const std::filesystem::path& install_dir, const std::filesystem::path& home);

// The shortcuts.vdf of the user who signed in last, under the Steam folder FindSteamRoot finds; empty when none.
std::filesystem::path SteamShortcutsFile(const std::filesystem::path& home, SteamResult::Kind* why = nullptr);

// Tests only: stand-ins for Steam's program (whether it runs, closing it, starting it), so a test never sees or
// touches a real Steam. An empty member: the real one. Set back to {} after the test.
struct SteamProcessHooks {
  std::function<bool()> running;
  std::function<bool(const std::filesystem::path& root, std::string* detail)> close;
  std::function<void(const std::filesystem::path& root)> start;
};
void SetSteamProcessHooksForTests(SteamProcessHooks hooks);

}  // namespace fm4setup
