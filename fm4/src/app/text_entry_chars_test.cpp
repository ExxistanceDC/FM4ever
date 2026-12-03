// Unit test of the characters the text entry takes (app\text_entry_chars.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_text_entry_chars_test
//   out\fm4\fm4_text_entry_chars_test.exe        (exit code 0 = every case passed)
//
// A paste is decoded with CodePoints and filtered with Typeable, as the keyboard does: what is left must
// be UTF-16 without a surrogate, whatever the clipboard held.
#include <cstdio>
#include <string>
#include <string_view>

#include "app/text_entry_chars.h"

using namespace fm4::text_entry_chars;

namespace {

int g_failed = 0;

// The text a paste of `utf8` leaves in the field.
std::u16string Paste(std::string_view utf8) {
  std::u16string out;
  for (const unsigned c : CodePoints(utf8)) {
    if (Typeable(c)) out.push_back(char16_t(c));
  }
  return out;
}

void Expect(const char* what, const std::u16string& got, const std::u16string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %zu units:", what, got.size());
  for (char16_t c : got) std::printf(" %04X", unsigned(c));
  std::printf("; want %zu units:", want.size());
  for (char16_t c : want) std::printf(" %04X", unsigned(c));
  std::printf("\n");
}

void ExpectBool(const char* what, bool got, bool want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %d, want %d\n", what, int(got), int(want));
}

}  // namespace

int main() {
  Expect("plain ASCII", Paste("M3 replay"), u"M3 replay");
  Expect("accented letters", Paste("Citro\xC3\xABn \xC3\x89tape"), u"Citroën Étape");
  Expect("CJK (3-byte UTF-8)", Paste("\xE6\x97\xA5\xE6\x9C\xAC"), u"日本");
  // An emoji is a surrogate pair in UTF-16: left out whole, the text around it kept.
  Expect("emoji dropped", Paste("GT \xF0\x9F\x8F\x81 run"), u"GT  run");
  Expect("only emoji", Paste("\xF0\x9F\x98\x80\xF0\x9F\x9A\x97"), u"");
  // Encoded surrogates (CESU-8, invalid UTF-8) and stray bytes: never a lone surrogate.
  Expect("encoded surrogate", Paste("a\xED\xA0\xBD" "b"), u"ab");
  Expect("stray continuation", Paste("a\x80\xBF" "b"), u"ab");
  Expect("truncated sequence", Paste("ab\xE6\x97"), u"ab");
  Expect("bad lead byte", Paste("a\xFF\xFE" "b"), u"ab");
  Expect("controls", Paste("a\tb\r\nc\x7F" "d\xC2\x85" "e"), u"abcde");
  Expect("noncharacters", Paste("a\xEF\xBF\xBE\xEF\xBF\xBF" "b"), u"ab");
  ExpectBool("space", Typeable(0x20), true);
  ExpectBool("last BMP character", Typeable(0xFFFD), true);
  ExpectBool("high surrogate", Typeable(0xD83D), false);
  ExpectBool("low surrogate", Typeable(0xDE00), false);
  ExpectBool("beyond the BMP", Typeable(0x1F600), false);
  // Every unit of every result is outside the surrogate range (the property the drawing relies on).
  for (unsigned c = 0; c < 0x110000; ++c) {
    if (Typeable(c) && ((c >= 0xD800 && c <= 0xDFFF) || c > 0xFFFF)) {
      ++g_failed;
      std::printf("FAIL Typeable(%X) is true\n", c);
      break;
    }
  }
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("text entry characters: all cases passed\n");
  return 0;
}
