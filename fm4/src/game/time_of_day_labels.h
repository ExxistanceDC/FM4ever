// The pre-race loading screen's "Conditions" label per layout (track id), from a track pack's sidecar
// (TimeOfDayLabels.xml; game\time_of_day_labels.cpp). The parsing below is plain C++ (no SDK), so
// game\time_of_day_labels_test.cpp checks it without the game.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::time_of_day_labels {

// At start: where the content packages are (<user data>\0000000000000000\<title>\00000002) and the
// game data root (the disc's files); the sidecar files are looked for under both.
void Initialize(const std::filesystem::path& content_packages, const std::filesystem::path& game_data);

// A string table name's 16-bit key, and a table name's hash, as the game computes them (h = 0xFFFF;
// per lower-cased character h ^= c, h = rol16(h, 7); game\prompt_strings.cpp).
constexpr uint16_t KeyHash(std::string_view name) {
  uint32_t h = 0xFFFF;
  for (char c : name) {
    const char lower = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    h ^= uint8_t(lower);
    h = ((h << 7) | (h >> 9)) & 0xFFFF;
  }
  return uint16_t(h);
}

// The table the label's string is in: the Description column of EnvironmentTimeOfDay is a string id
// of this table.
constexpr uint16_t kTableHash = KeyHash("EnvironmentTimeOfDay");
static_assert(kTableHash == 0x94B7);

// One sidecar entry: the layout (Tracks.id) and its label's key in EnvironmentTimeOfDay.str.
struct Label {
  uint32_t track = 0;
  uint16_t key = 0;
};

// The value of attribute `name` in one element's tag text (from after its name to its '>'); empty
// when absent.
inline std::string TagAttribute(std::string_view tag, std::string_view name) {
  const std::string key = std::string(name) + "=\"";
  size_t at = 0;
  while ((at = tag.find(key, at)) != std::string_view::npos) {
    if (at == 0 || std::isspace(static_cast<unsigned char>(tag[at - 1]))) {
      const size_t start = at + key.size(), end = tag.find('"', start);
      return end == std::string_view::npos ? std::string() : std::string(tag.substr(start, end - start));
    }
    at += key.size();
  }
  return {};
}

// A sidecar's entries:
//   <TimeOfDayLabels>
//     <Track Id="<track id>" Description="<string name in EnvironmentTimeOfDay.str>"/>
//   </TimeOfDayLabels>
// An entry without a numeric Id above 0 or without a Description is left out; a text without the
// root element gives none.
inline std::vector<Label> ParseLabels(std::string_view text) {
  std::vector<Label> out;
  if (text.find("<TimeOfDayLabels") == std::string_view::npos) return out;
  for (size_t at = text.find("<Track"); at != std::string_view::npos; at = text.find("<Track", at + 1)) {
    const size_t end = text.find('>', at);
    if (end == std::string_view::npos) break;
    const std::string_view tag = text.substr(at + 6, end - at - 6);
    if (tag.empty() || !std::isspace(static_cast<unsigned char>(tag[0]))) continue;  // <Tracks...> etc.
    const std::string id = TagAttribute(tag, "Id"), name = TagAttribute(tag, "Description");
    if (id.empty() || name.empty() || id.find_first_not_of("0123456789") != std::string::npos) continue;
    const unsigned long track = std::strtoul(id.c_str(), nullptr, 10);
    if (track == 0 || track > 0xFFFFFFFFul) continue;
    out.push_back({uint32_t(track), KeyHash(name)});
  }
  return out;
}

// The key for a track in the sidecars' entries (in scan order: a later entry wins), or -1 for none.
inline int KeyFor(const std::vector<Label>& labels, uint32_t track) {
  int key = -1;
  for (const Label& l : labels) {
    if (l.track == track) key = l.key;
  }
  return key;
}

// The string id the game's string-id constructor takes for a key of the label's table.
constexpr uint32_t LabelId(uint16_t key) { return (uint32_t(kTableHash) << 16) | key; }

}  // namespace fm4::time_of_day_labels
