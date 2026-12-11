// Unit test of the paint-name table (game\paint_names.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_paint_names_test
//   out\fm4\fm4_paint_names_test.exe [table]     (exit code 0 = every case passed)
// The table defaults to fm4\shipped\paint-names.tsv (the path the build gives it), the file bin\ gets.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "game/paint_names.h"

using namespace fm4::paint_names;

namespace {

int g_failed = 0;

void Expect(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got '%s', want '%s'\n", what, got.c_str(), want.c_str());
}

// What the line shows for a swatch of a car with `swatches` colours: the display name, "<livery>", "<single>" (the
// car's only swatch) or "<none>".
std::string Show(const Table& t, const char* media, uint32_t sequence, uint32_t swatches = 2) {
  std::string name;
  switch (Decide(t, media, sequence, swatches, &name)) {
    case Found::kName: return Display(name);
    case Found::kLivery: return "<livery>";
    case Found::kSingle: return "<single>";
    case Found::kNone: break;
  }
  return "<none>";
}

}  // namespace

int main(int argc, char** argv) {
  // The parser on its own: comments, CRLF, a BOM, bad lines, a livery, case of the media name.
  Table t;
  Parse("\xEF\xBB\xBF# comment\r\nACU_NSX_05\t1\tSilverstone Metallic\r\nACU_66_ARX02a_09\t1\t\nbad line\n"
        "X\tnot a number\tY\nX\t0\tzero\n\nFIA_595_68\t1\tBianco",
        t);
  Expect("rows", std::to_string(t.rows), "3");
  Expect("skipped", std::to_string(t.skipped), "3");
  Expect("name", Show(t, "ACU_NSX_05", 1), "SILVERSTONE METALLIC");
  Expect("media case", Show(t, "acu_nsx_05", 1), "SILVERSTONE METALLIC");
  Expect("livery", Show(t, "ACU_66_ARX02a_09", 1), "<livery>");
  Expect("not in the table", Show(t, "ACU_NSX_05", 2), "<none>");
  Expect("last line without LF", Show(t, "FIA_595_68", 1), "BIANCO");

  // A car with a single swatch shows no line (the screen hides its picker), in the table or not; the table decides
  // for every other car.
  Expect("one swatch, named in the table", Show(t, "ACU_NSX_05", 1, 1), "<single>");
  Expect("one swatch, a livery in the table", Show(t, "ACU_66_ARX02a_09", 1, 1), "<single>");
  Expect("one swatch, not in the table", Show(t, "ZZZ_NoSuchCar_00", 1, 1), "<single>");
  Expect("one swatch, no media name", Show(t, "", 1, 1), "<single>");
  Expect("two swatches, named", Show(t, "ACU_NSX_05", 1, 2), "SILVERSTONE METALLIC");
  Expect("two swatches, not in the table", Show(t, "ZZZ_NoSuchCar_00", 1, 2), "<none>");
  Expect("many swatches, a livery", Show(t, "ACU_66_ARX02a_09", 1, 9), "<livery>");

  // The display: capitals as a switch, Latin-1, braces dropped, beyond Latin-1 as '?'.
  Expect("as written", Display("130R White", false), "130R White");
  Expect("capitals", Display("130R White", true), "130R WHITE");
  Expect("latin-1", Display("Gr\xC3\xBCn", true), "GR\xDCN");
  Expect("braces", Display("{font='B'}x", true), "FONT='B'X");
  Expect("beyond latin-1", Display("a\xE2\x82\xAC" "b", false), "a?b");

  // The scene tree's names: full 32-bit hashes, as the .bgf of 114_c_buy_buycar_color stores them.
  Expect("BUY_CAR_INFO's hash", std::to_string(SceneNameHash("BUY_CAR_INFO")), std::to_string(0xB946148Eu));
  Expect("TEXT_COST_TOKENS's hash", std::to_string(SceneNameHash("TEXT_COST_TOKENS")), std::to_string(0x7C56C9E6u));

  // The media name from the record set: a guest std::string (big-endian), inline under 16 characters, else on the
  // heap - the media strings the game returned on the player's run (the long ones came out garbled when
  // read as a char pointer).
  {
    std::vector<uint8_t> mem(0x11000);
    auto put32 = [&mem](uint32_t a, uint32_t v) {
      for (int i = 0; i < 4; ++i) mem[a + i] = uint8_t(v >> (24 - 8 * i));
    };
    // A string object at `at`; a long one's characters at `heap` (a guest heap address, above 0x10000).
    auto make = [&](uint32_t at, const std::string& s, uint32_t heap) {
      if (s.size() < 16) {
        std::memcpy(mem.data() + at, s.data(), s.size());
        put32(at + 0x14, 15);
      } else {
        std::memcpy(mem.data() + heap, s.c_str(), s.size() + 1);
        put32(at, heap);
        std::memcpy(mem.data() + at + 4, "_i\\l_man_aba", 12);  // stale bytes, as the player's log showed
        put32(at + 0x14, 31);
      }
      put32(at + 0x10, uint32_t(s.size()));
    };
    const char* names[] = {"FIA_500AbarthSS_10", "ACU_66_ARX01b_08", "ACU_26_ARX01b_08", "ACU_NSX_05",
                           "ACU_ForzaNSX_05", "BUG_EB110SS_92", "FIA_131AbarthStradale_80"};
    for (uint32_t i = 0; i < 7; ++i) make(0x20 * i, names[i], 0x10000 + 0x40 * i);
    for (uint32_t i = 0; i < 7; ++i) Expect(names[i], GuestString(mem.data(), 0x20 * i), names[i]);
    // The record set's empty string (no such row): size 0.
    Expect("no row", GuestString(mem.data(), 0x400), "");
  }

  // The shipped table: a few known swatches (media, Combo_Colors.Sequence).
  const std::string path = argc > 1 ? argv[1] : FM4_PAINT_NAMES_TABLE;
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("FAIL cannot read %s\n", path.c_str());
    return 1;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  Table shipped;
  Parse(text, shipped);
  Expect("shipped: lines not understood", std::to_string(shipped.skipped), "0");
  Expect("NSX '05 swatch 1", Show(shipped, "ACU_NSX_05", 1), "SILVERSTONE METALLIC");
  Expect("NSX '05 swatch 7", Show(shipped, "ACU_NSX_05", 7), "LONG BEACH BLUE PEARL");
  Expect("Integra Type R swatch 2", Show(shipped, "ACU_IntegraR_01", 2), "NIGHTHAWK BLACK PEARL");
  Expect("Forza Motorsport NSX (a livery)", Show(shipped, "ACU_ForzaNSX_05", 1), "<livery>");
  Expect("ARX-01b (livery)", Show(shipped, "ACU_26_ARX01b_08", 1), "<livery>");
  Expect("ARX-01b (livery)", Show(shipped, "ACU_66_ARX01b_08", 1), "<livery>");
  Expect("500 esseesse swatch 1", Show(shipped, "FIA_500AbarthSS_10", 1), "BIANCO GARA");
  Expect("2017 NSX swatch 4", Show(shipped, "ACU_NSX_16", 4), "130R WHITE");
  Expect("500 esseesse swatch 10", Show(shipped, "FIA_500AbarthSS_10", 10), "BIANCO IRIDATO");
  Expect("500 esseesse swatch 13", Show(shipped, "FIA_500AbarthSS_10", 13), "GRIGIO CAMPOVOLO");
  Expect("131 Stradale swatch 1", Show(shipped, "FIA_131AbarthStradale_80", 1), "ROSSO ARANCIO");
  Expect("131 Stradale swatch 3 (plain)", Show(shipped, "FIA_131AbarthStradale_80", 3), "BLUE");
  Expect("595 swatch 1 (a livery)", Show(shipped, "FIA_595_68", 1), "<livery>");
  Expect("RSX Type-S swatch 4 (a plain name, the swatch is grey-green)", Show(shipped, "ACU_RSXTypeS_02", 4), "GREY-GREEN");
  Expect("ARX-02a (livery)", Show(shipped, "ACU_66_ARX02a_09", 1), "<livery>");
  Expect("NSX (livery)", Show(shipped, "ACU_42_NSX_02", 1), "<livery>");
  Expect("past the last swatch", Show(shipped, "ACU_NSX_05", 8), "<none>");
  Expect("a car with no list", Show(shipped, "ZZZ_NoSuchCar_00", 1), "<none>");
  Expect("360 Modena swatch 5 (every make has a list now)", Show(shipped, "FER_360_99", 5), "VERDE BRITISH RACING");
  // Single-swatch cars: no line, as their table entries said before (no-name entries) and for ones the table lacks.
  Expect("Platinum Motorsports Continental GT (one swatch)", Show(shipped, "BEN_PMContinental_11", 1, 1), "<single>");
  Expect("Platinum Motorsports Continental GT's entry", Show(shipped, "BEN_PMContinental_11", 1), "<livery>");
  Expect("Veyron Super Sport (one swatch)", Show(shipped, "BUG_VeyronSS_11", 1, 1), "<single>");
  Expect("a one-swatch car the table lacks", Show(shipped, "ZZZ_NoSuchCar_00", 1, 1), "<single>");
  Expect("Veyron 16.4 (eight swatches) swatch 1", Show(shipped, "BUG_Veyron_09", 1, 8), "BLACK");

  std::printf("%s: %zu swatches in %s\n", g_failed ? "FAILED" : "all passed", shipped.rows, path.c_str());
  return g_failed ? 1 : 0;
}
