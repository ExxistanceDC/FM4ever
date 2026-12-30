// Setup's own notes, fm4_setup.txt in the user folder: the text size, the answer to the update question and the like. One
// reader and writer for Setup, which keeps them, and for the game, which reads one thing in them: whether update checks
// are on (update_record.h). The game has no setting of its own for that, so the two can't differ.
#pragma once

#include <filesystem>
#include <set>
#include <string>
#include <string_view>

namespace fm4setup {

inline constexpr const char* kSetupNotesFile = "fm4_setup.txt";

struct SetupNotes {
  enum class UpdateCheck { kUnasked, kOff, kOn };
  bool large_text = false;
  bool profile_later = false;                      // "later" was chosen for the profile
  UpdateCheck update_check = UpdateCheck::kUnasked;  // only a whole, exact "on" line is a yes
  std::string update_dismissed;                    // the version whose notice was closed in Setup
  std::set<std::string> homespace_off;             // the rooms the player left out
};

// One key=value a line; unknown lines are skipped, anything unreadable is as if it weren't there.
SetupNotes ParseSetupNotes(std::string_view text);
std::string FormatSetupNotes(const SetupNotes& notes);
SetupNotes LoadSetupNotes(const std::filesystem::path& user);
// Written whole beside the file and renamed onto it. The user folder is made if it isn't there. False when it couldn't
// be written.
bool SaveSetupNotes(const std::filesystem::path& user, const SetupNotes& notes);

}  // namespace fm4setup
