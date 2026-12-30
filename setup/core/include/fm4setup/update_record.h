// What the version check found, kept for the game: the newest released version, in the user folder beside Setup's own
// notes. Setup writes it after each of its checks, the game after the one at its start (fm4setup/launch_check.h); the
// game's notice on the mode select reads it. A second file says which version the notice has already shown, so each
// version is told once. Both are plain text, one key=value a line; anything unexpected in them means no notice.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace fm4setup {

inline constexpr const char* kUpdateRecordFile = "fm4_update.txt";       // the newest version found
inline constexpr const char* kUpdateShownFile = "fm4_update_shown.txt";  // the newest version told

struct UpdateRecord {
  std::string version;  // "1.0.6"
  int64_t checked = 0;  // when it was found, seconds since 1970
};

// The record as text, and read back. False for anything but a record of this form with a version that reads as one
// (ParseVersion, no leading "v") and a time no more than a day ahead of `now`.
std::string FormatUpdateRecord(const UpdateRecord& record);
bool ParseUpdateRecord(std::string_view text, int64_t now, UpdateRecord* out);

// Both files are written whole beside their name and renamed onto it, so a stop half way leaves the old one. False when
// that didn't work; nothing is thrown.
bool SaveUpdateRecord(const std::filesystem::path& user, const UpdateRecord& record);
bool LoadUpdateRecord(const std::filesystem::path& user, int64_t now, UpdateRecord* out);
bool SaveShownVersion(const std::filesystem::path& user, std::string_view version);
std::string LoadShownVersion(const std::filesystem::path& user);  // empty: none, or not a version

// The player's answer to Setup's question, from Setup's own notes (setup_notes.h): `yes` only for a yes; no answer and
// a file that is missing or can't be read are a no. `hidden`: the version whose card they closed in Setup ("Hide until
// the next version").
struct UpdateChoice {
  bool yes = false;
  std::string hidden;
};
UpdateChoice LoadUpdateChoice(const std::filesystem::path& user);

// The version to tell the player about, empty for none: the record's, when they said yes, it is newer than
// `current`, and neither the notice nor Setup's closed card has had it (or a newer one) yet.
std::string VersionToTell(const UpdateChoice& choice, const UpdateRecord& record, std::string_view current,
                          std::string_view shown);

int64_t SecondsNow();  // the system clock, seconds since 1970

}  // namespace fm4setup