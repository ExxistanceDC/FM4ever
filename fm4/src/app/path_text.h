// A path as UTF-8 text, for the log, messages, files FM4ever writes and libraries that take UTF-8
// file names (ImGui, stb, SDL). Never throws: on Windows std::filesystem::path::string() converts to
// the ANSI code page and throws std::system_error for a character it lacks (a Japanese or Cyrillic
// folder name on a Western-locale Windows), which ended the game where it was used.
#pragma once

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fm4 {

inline std::string PathText(const std::filesystem::path& p) noexcept {
  try {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
  } catch (...) {
    // (A Windows name with half of a UTF-16 surrogate pair: no UTF-8 form.)
    return "(a path that is not valid text)";
  }
}

// The same with '/' separators (path::generic_string()).
inline std::string GenericPathText(const std::filesystem::path& p) noexcept {
  try {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
  } catch (...) {
    return "(a path that is not valid text)";
  }
}

// A path from UTF-8 text (a setting's value), the counterpart of PathText; path(std::string) reads
// the ANSI code page on Windows.
inline std::filesystem::path PathFromText(const std::string& s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

// A folder's entries, never throwing. A range-for over directory_iterator throws from its ++ when
// the listing fails part-way (a folder removed or made unreadable during the walk); this stops
// there instead and returns what was listed. Empty when the folder can't be opened.
inline std::vector<std::filesystem::directory_entry> FolderEntries(const std::filesystem::path& folder) {
  std::vector<std::filesystem::directory_entry> entries;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    entries.push_back(*it);
  }
  return entries;
}

}  // namespace fm4
