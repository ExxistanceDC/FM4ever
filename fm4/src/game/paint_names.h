// The paint-name table: bin\paint-names.tsv beside FM4ever.exe,
// built from FM4ever's own per-make lists of maker paint names (no game data). Plain C++
// (no SDK), so a unit test can check it without the game; game\paint_name.cpp reads the file and shows the
// line.
//
// The file: UTF-8, '#' lines are comments, every other line is media<TAB>sequence<TAB>name - the car's
// Data_Car.MediaName, the swatch's Combo_Colors.Sequence (1-based) and the name as the maker writes it. An empty name
// is a race livery (the line shows nothing); a swatch with no line is one the lists do not cover yet. A car with a
// single swatch shows nothing either, in the table or not (Decide).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace fm4::paint_names {

// The display case of the line: true = CAPITALS, as FM4's own text on the colour screen (the button bar's BUY / BACK).
// false shows the names as the makers write them ("Nighthawk Black Pearl").
inline constexpr bool kCapitals = true;

struct Table {
  std::unordered_map<std::string, std::string> names;  // Key(media, sequence) -> name ("" = a livery)
  size_t rows = 0, skipped = 0;                        // lines read, lines not understood
};

// The map's key: the media name in lower case (MediaName's case is not relied on), a tab, the sequence.
inline std::string Key(std::string_view media, uint32_t sequence) {
  std::string key;
  key.reserve(media.size() + 12);
  for (char c : media) key += (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
  key += '\t';
  key += std::to_string(sequence);
  return key;
}

// Reads the file's text into `table` (added to what it holds).
inline void Parse(std::string_view text, Table& table) {
  if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);  // a BOM, if an editor added one
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty() || line.front() == '#') continue;
    const size_t tab1 = line.find('\t');
    const size_t tab2 = tab1 == std::string_view::npos ? tab1 : line.find('\t', tab1 + 1);
    if (tab2 == std::string_view::npos || tab1 == 0) {
      ++table.skipped;
      continue;
    }
    const std::string_view number = line.substr(tab1 + 1, tab2 - tab1 - 1);
    uint32_t sequence = 0;
    bool ok = !number.empty() && number.size() <= 6;
    for (char c : number) {
      if (c < '0' || c > '9') ok = false;
      sequence = sequence * 10 + uint32_t(c - '0');
    }
    if (!ok || sequence == 0) {
      ++table.skipped;
      continue;
    }
    table.names[Key(line.substr(0, tab1), sequence)] = std::string(line.substr(tab2 + 1));
    ++table.rows;
  }
}

// A scene element's name as the element tree keeps it at its +0: the full 32-bit hash h = h * 0x1003F + c over the
// name and its NUL, as the path walk sub_82998480 computes it before it asks for a child (+0x5C, sub_82CFC878
// compares +0 with all 32 bits) and as the .bgf stores it. Not sub_82998C58's form, which keeps only the low 27 bits
// (the UIContract's and the attributes' keys). (The 27-bit form here once kept the line off every screen but the
// dealership's)
constexpr uint32_t SceneNameHash(std::string_view name) {
  uint32_t h = 0;
  for (char c : name) h = h * 0x1003Fu + uint32_t(int32_t(static_cast<signed char>(c)));
  return h * 0x1003Fu;  // the NUL
}

// A guest MSVC std::string (big-endian, 32-bit) as a host string: the characters inline at +0 while the capacity
// (+0x14) is under 16, else at the pointer at +0; the size at +0x10. The record set's GetText returns one of these
// (the cell's string, sub_828570F0 returns cell + 0x10), not a char pointer: a name of 16 characters or more is on
// the heap. `base` is guest memory; `limit` caps what is read.
inline std::string GuestString(const uint8_t* base, uint32_t string, uint32_t limit = 256) {
  auto load32 = [base](uint32_t a) {
    return uint32_t(base[a]) << 24 | uint32_t(base[a + 1]) << 16 | uint32_t(base[a + 2]) << 8 | uint32_t(base[a + 3]);
  };
  const uint32_t size = load32(string + 0x10), capacity = load32(string + 0x14);
  if (size > capacity || size > limit) return std::string();
  const uint32_t data = capacity >= 16 ? load32(string) : string;
  if (capacity >= 16 && (data < 0x00010000u || data >= 0xE0000000u)) return std::string();
  return std::string(reinterpret_cast<const char*>(base + data), size);
}

enum class Found { kNone, kName, kLivery, kSingle };

// The swatch's entry: kName with its name, kLivery (no line), or kNone (not in the table).
inline Found Lookup(const Table& table, std::string_view media, uint32_t sequence, std::string* name) {
  const auto it = table.names.find(Key(media, sequence));
  if (it == table.names.end()) return Found::kNone;
  if (it->second.empty()) return Found::kLivery;
  *name = it->second;
  return Found::kName;
}

// What the line shows for the highlighted swatch of a car whose colour list has
// `swatches` entries (its Combo_Colors rows, as the colour screen built them). A car
// with a single swatch gets kSingle, no line, whatever the table says or lacks: with
// fewer than 2 colours the screen hides its picker (HIDE_COLOR_PICKER), so there is no
// colour to name. This covers every car, ported or not; the table's own single-swatch
// entries are all no-name ones, so for them nothing changes. Any other car: Lookup.
inline Found Decide(const Table& table, std::string_view media, uint32_t sequence, uint32_t swatches,
                    std::string* name) {
  if (swatches == 1) return Found::kSingle;
  return Lookup(table, media, sequence, name);
}

// The name as the line shows it: one byte per character in Latin-1 (fm4::guest::Guest::String takes each byte as one
// UTF-16 unit), characters beyond Latin-1 as '?', the text engine's tag braces left out, and capitals when kCapitals.
inline std::string Display(std::string_view utf8, bool capitals = kCapitals) {
  std::string out;
  out.reserve(utf8.size());
  for (size_t i = 0; i < utf8.size();) {
    const uint8_t b = uint8_t(utf8[i]);
    uint32_t c = b;
    size_t n = 1;
    if (b >= 0xC0 && b < 0xE0 && i + 1 < utf8.size()) {
      c = (b & 0x1Fu) << 6 | (uint8_t(utf8[i + 1]) & 0x3Fu), n = 2;
    } else if (b >= 0xE0 && b < 0xF0) {
      c = 0x100, n = 3;  // beyond Latin-1
    } else if (b >= 0xF0) {
      c = 0x100, n = 4;
    } else if (b >= 0x80) {
      c = 0x100;  // a stray continuation byte
    }
    i += n;
    if (c == '{' || c == '}') continue;
    if (c > 0xFF) c = '?';
    if (capitals && ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))) c -= 0x20;
    out += char(uint8_t(c));
  }
  return out;
}

}  // namespace fm4::paint_names
