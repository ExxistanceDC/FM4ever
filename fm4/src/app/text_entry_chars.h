// The characters FM4ever's text entry takes (app\text_entry.cpp), typed or pasted. Header-only for its
// unit test (text_entry_chars_test.cpp).
#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace fm4::text_entry_chars {

// A character the field takes: one UTF-16 unit the game can hold, not a control character. Emoji and
// the rest beyond the Basic Multilingual Plane (two UTF-16 units, a surrogate pair) are left out: a
// lone half of a pair ends every later UTF-8 conversion of the text with an exception, and the game's
// names have no use for them. U+FFFE / U+FFFF are not characters.
inline bool Typeable(unsigned c) {
  return c >= 0x20 && !(c >= 0x7F && c <= 0x9F) && c < 0xFFFE && (c < 0xD800 || c > 0xDFFF);
}

// The code points of UTF-8 text; a malformed byte is skipped (never an exception).
inline std::vector<unsigned> CodePoints(std::string_view text) {
  std::vector<unsigned> out;
  for (size_t i = 0; i < text.size();) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    const size_t length = lead < 0x80              ? 1
                          : (lead >> 5) == 0x6     ? 2
                          : (lead >> 4) == 0xE     ? 3
                          : (lead >> 3) == 0x1E    ? 4
                                                   : 0;
    if (!length || i + length > text.size()) {
      ++i;
      continue;
    }
    unsigned c = length == 1 ? lead : lead & (0x7Fu >> length);
    bool ok = true;
    for (size_t k = 1; k < length; ++k) {
      const unsigned char next = static_cast<unsigned char>(text[i + k]);
      ok = ok && (next & 0xC0) == 0x80;
      c = (c << 6) | (next & 0x3Fu);
    }
    if (!ok) {
      ++i;
      continue;
    }
    out.push_back(c);
    i += length;
  }
  return out;
}

}  // namespace fm4::text_entry_chars
