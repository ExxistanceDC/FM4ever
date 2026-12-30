// Setup's own notes (setup_notes.h).
#include "fm4setup/setup_notes.h"

#include <system_error>

#include "small_text_file.h"

namespace fm4setup {

SetupNotes ParseSetupNotes(std::string_view text) {
  SetupNotes n;
  EachKeyLine(text, [&](std::string_view key, std::string_view value) {
    if (key == "text_size" && value.substr(0, 5) == "large") n.large_text = true;
    if (key == "profile" && value.substr(0, 5) == "later") n.profile_later = true;
    if (key == "update_check") {
      n.update_check = value == "on"    ? SetupNotes::UpdateCheck::kOn
                       : value == "off" ? SetupNotes::UpdateCheck::kOff
                                        : SetupNotes::UpdateCheck::kUnasked;
    }
    if (key == "update_dismissed") n.update_dismissed = value;
    if (key == "homespace_off" && !value.empty()) n.homespace_off.emplace(value);
  });
  return n;
}

std::string FormatSetupNotes(const SetupNotes& n) {
  std::string text = n.large_text ? "text_size=large\n" : "text_size=normal\n";
  if (n.profile_later) text += "profile=later\n";
  if (n.update_check != SetupNotes::UpdateCheck::kUnasked) {
    text += n.update_check == SetupNotes::UpdateCheck::kOn ? "update_check=on\n" : "update_check=off\n";
  }
  if (!n.update_dismissed.empty()) text += "update_dismissed=" + n.update_dismissed + "\n";
  for (const std::string& key : n.homespace_off) text += "homespace_off=" + key + "\n";
  return text;
}

SetupNotes LoadSetupNotes(const std::filesystem::path& user) { return ParseSetupNotes(ReadSmallFile(user / kSetupNotesFile)); }

bool SaveSetupNotes(const std::filesystem::path& user, const SetupNotes& notes) {
  std::error_code ec;
  std::filesystem::create_directories(user, ec);
  return WriteSmallFile(user / kSetupNotesFile, FormatSetupNotes(notes));
}

}  // namespace fm4setup
