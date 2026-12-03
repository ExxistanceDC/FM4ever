// FM4ever Setup: importing an Xbox 360 FM4 profile save. A C++ port of a development
// script's import: the save package's files go, block
// checked, under its own profile in the content root, and the game signs in with that profile
// (user_xuid / user_gamertag, SDK patch 65). Nothing in the save depends on the console.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "fm4setup/layout.h"

namespace fm4setup {

inline constexpr uint64_t kDefaultXuid = 0xB13EBABEBABEBABEull;  // the runtime's own profile

struct SaveInfo {
  std::filesystem::path package;  // the package file, or (unpacked) the save's folder
  std::string name;      // the package's file name (ForzaProfile)
  uint64_t xuid = 0;     // the profile that owns it (header 0x371)
  std::string gamertag;  // its display name (a Xenia save: empty when it has none)
  uint64_t bytes = 0;
  bool unpacked = false;  // a Xenia save folder
};

// An FM4 saved game (title 4D530910, content type 1) holding ForzaProfile and PlayerDatabase: an
// Xbox 360 save package, or a Xenia save folder (or a pick XeniaSaveFolder resolves to one).
bool InspectSave(const std::filesystem::path& package, SaveInfo& out, std::string* error);

// Xenia's saves are the package's files unpacked:
//   older Xenia (no profiles):  <content>\4D530910\00000001\ForzaProfile\ and
//                               <content>\4D530910\Headers\00000001\ForzaProfile.header
//   newer Xenia (profiles):     the same under <content>\<XUID>\4D530910\ (FM4ever's own layout)
// The folder holds ForzaProfile and PlayerDatabase (cmss files). The save's keys follow the XUID it
// was written under, so it is imported under that one: the XUID in the path, else a non-zero one in
// the header, else B13EBABEBABEBABE (older Xenia's only profile, which every save of it is keyed to).
// The gamertag is the header's display name when it is a valid one (older Xenia's "User" is not).
// The save folder a pick names: the folder itself, its .header, or the ForzaProfile / PlayerDatabase
// file inside it; empty when it is none of these. (A scan finds the folder below any folder above it.)
std::filesystem::path XeniaSaveFolder(const std::filesystem::path& pick);

// Where it goes: <user>\<XUID>\4D530910\00000001\<name>\ and its .header.
std::filesystem::path SaveFolder(const Layout& layout, const SaveInfo& save);
bool SaveExists(const Layout& layout, const SaveInfo& save);

// Extracts (every block's SHA-1 checked; a Xenia folder: copied, every size checked) to a staging
// folder, moves it in place, writes the content header. Never overwrites a save that is already there.
bool ImportSave(const SaveInfo& save, const Layout& layout, std::string* error);

// The profiles with an FM4 save in the content root: (XUID, gamertag from the save's header).
std::vector<std::pair<uint64_t, std::string>> SavedProfiles(const Layout& layout);

// fm4.user.toml's user_xuid / user_gamertag (the profile the game signs in with): read, and set
// (other lines kept; the file copied to <name>.bak first). xuid 0 = back to the default profile.
uint64_t ReadPlayProfile(const std::filesystem::path& user_toml);
std::string ReadPlayGamertag(const std::filesystem::path& user_toml);  // empty when not set

// One `key = value` line in fm4.user.toml (value as TOML text, e.g. true or "x"); other lines kept.
bool SetUserSetting(const std::filesystem::path& user_toml, const std::string& key, const std::string& value,
                    std::string* error);
// Set on an install setup made (game files installed, a profile saved, or "import later" chosen):
// FM4ever.exe then refuses to start without a profile instead of playing as the default "User".
inline constexpr const char* kRequireProfileKey = "fm4_require_profile";

// The Profile page (wireframes 8A-8C): an Xbox 360 gamertag's rules: 1-15 characters
// (the SDK's user_gamertag limit), letters, digits and single spaces, starting with a letter. false +
// why (for the page) when it breaks one.
bool ValidGamertag(const std::string& name, std::string* why);
// A new offline-style XUID, made once per profile: E000 followed by 48 random bits, so the bits of
// 0x00C0000000000000 (which FM4 refuses: sdk user_profile.cpp:48) are clear.
uint64_t NewXuid();
bool SetPlayProfile(const std::filesystem::path& user_toml, uint64_t xuid, const std::string& gamertag,
                    std::string* error);

}  // namespace fm4setup
