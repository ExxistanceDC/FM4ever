// Unit test of PC GRAPHICS > PRESET's tables and the Steam Deck's first run (app\graphics_presets.h):
// built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_graphics_presets_test
//   out\fm4\fm4_graphics_presets_test.exe [scratch folder]   (exit code 0 = every case passed)
// The fake DMI folders go in a folder of their own under the scratch folder (default: the system's temporary folder),
// removed at the end.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "app/graphics_presets.h"

using namespace fm4::presets;
namespace fs = std::filesystem;

namespace {

int g_failed = 0;

void Check(bool ok, const std::string& what) {
  if (!ok) {
    ++g_failed;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::map<Row, int> AsMap(const std::vector<Target>& targets) {
  std::map<Row, int> out;
  for (const Target& t : targets) out[t.row] = t.choice;
  return out;
}

// A page whose rows read `rows`; a row not given reads -1 (not on the page).
int MatchOf(const std::map<Row, int>& rows, bool linux_build) {
  return Match(
      [&rows](Row row) {
        const auto it = rows.find(row);
        return it == rows.end() ? -1 : it->second;
      },
      linux_build);
}

// The tables as they were built: the Windows build keeps them exactly.
const std::map<Row, int> kLowRows = {{Row::kAntiAliasing, 0}, {Row::kTextureFiltering, 0}, {Row::kCarDetail, 0},
                                 {Row::kMotionBlur, 0},   {Row::kSmoothReflections, 0}, {Row::kSmoothMirror, 0}};
const std::map<Row, int> kDefaultRows = {{Row::kAntiAliasing, 1}, {Row::kTextureFiltering, 0},
                                         {Row::kCarDetail, 0},    {Row::kMotionBlur, 1},
                                         {Row::kSmoothReflections, 0}, {Row::kSmoothMirror, 0}};
const std::map<Row, int> kUltraRows = {{Row::kAntiAliasing, 1}, {Row::kTextureFiltering, 4}, {Row::kCarDetail, 2},
                                       {Row::kMotionBlur, 1},   {Row::kSmoothReflections, 1}, {Row::kSmoothMirror, 0}};
const std::map<Row, int> kExtremeRows = {{Row::kAntiAliasing, 3}, {Row::kTextureFiltering, 4},
                                         {Row::kCarDetail, 3},    {Row::kMotionBlur, 1},
                                         {Row::kSmoothReflections, 1}, {Row::kSmoothMirror, 1}};

// A fake DMI folder: board_vendor and product_name as the kernel writes them (a line each).
fs::path FakeDmi(const fs::path& root, const char* name, const char* vendor, const char* product) {
  const fs::path dir = root / name;
  fs::create_directories(dir);
  if (vendor) std::ofstream(dir / "board_vendor", std::ios::binary) << vendor << '\n';
  if (product) std::ofstream(dir / "product_name", std::ios::binary) << product << '\n';
  return dir;
}

// The first run's choice as user_settings.cpp makes it: STEAM DECK on a Deck whose fm4.user.toml sets none of the
// pages' keys, else nothing (fm4.toml's defaults, or the player's own settings).
const char* kOwned[] = {"fullscreen", "fullscreen_mode", "fm4_aspect_ratio", "fm4_renderer_resolution_scale",
                        "fm4_scene_one_pass", "fm4_frame_rate", "d3d12_present_vsync", "window_position",
                        "fm4_60fps_outside_races"};
bool StartsOnSteamDeck(const fs::path& dmi, const std::vector<std::string_view>& file_keys) {
  return IsFirstRun(file_keys, kOwned) && IsSteamDeck(dmi);
}

}  // namespace

int main(int argc, char** argv) {
  // The PRESET row's choices.
  {
    const std::vector<std::string_view> win = Names(false), lin = Names(true);
    Check(win == std::vector<std::string_view>{"LOW", "DEFAULT", "ULTRA", "EXTREME", "CUSTOM"},
          "Windows: LOW | DEFAULT | ULTRA | EXTREME | CUSTOM, no STEAM DECK");
    Check(lin == std::vector<std::string_view>{"LOW", "DEFAULT", "ULTRA", "EXTREME", "STEAM DECK", "CUSTOM"},
          "Linux: STEAM DECK before CUSTOM");
    Check(Custom(false) == 4 && Custom(true) == 5, "CUSTOM is the last choice");
    Check(lin[size_t(kSteamDeck)] == "STEAM DECK", "kSteamDeck names STEAM DECK");
    Check(Targets(kSteamDeck, false).empty(), "Windows: STEAM DECK sets nothing");
    Check(Targets(Custom(true), true).empty() && Targets(Custom(false), false).empty(), "CUSTOM sets nothing");
  }
  // Windows: the tables unchanged.
  {
    Check(AsMap(Targets(kLow, false)) == kLowRows, "Windows LOW");
    Check(AsMap(Targets(kDefault, false)) == kDefaultRows, "Windows DEFAULT");
    Check(AsMap(Targets(kUltra, false)) == kUltraRows, "Windows ULTRA");
    Check(AsMap(Targets(kExtreme, false)) == kExtremeRows, "Windows EXTREME");
    Check(SetRows(false) == std::vector<Row>{Row::kAntiAliasing, Row::kTextureFiltering, Row::kCarDetail,
                                             Row::kMotionBlur, Row::kSmoothReflections, Row::kSmoothMirror},
          "Windows: CUSTOM puts back the six detail rows");
    for (int p = 0; p < Custom(false); ++p) {
      Check(MatchOf(AsMap(Targets(p, false)), false) == p, "Windows: preset " + std::to_string(p) + " reads itself");
    }
    // Resolution and upscaling are the player's (no preset compares them).
    std::map<Row, int> rows = kDefaultRows;
    rows[Row::kUpscaling] = 1;
    rows[Row::kInternalResolution] = 3;
    Check(MatchOf(rows, false) == kDefault, "Windows: DEFAULT at any resolution or upscaler");
    rows = kDefaultRows;
    rows[Row::kCarDetail] = 1;
    Check(MatchOf(rows, false) == Custom(false), "Windows: a row changed by hand reads CUSTOM");
  }
  // Linux: ULTRA, EXTREME as on Windows; LOW with FAST SCENE ON; DEFAULT with FAST SCENE OFF; STEAM DECK.
  {
    std::map<Row, int> want = kLowRows;
    want[Row::kFastScene] = 1;
    Check(AsMap(Targets(kLow, true)) == want, "Linux LOW: Windows LOW's rows, FAST SCENE ON");
    Check(AsMap(Targets(kLow, false)).count(Row::kFastScene) == 0, "Windows LOW: no FAST SCENE row");
    Check(AsMap(Targets(kUltra, true)) == kUltraRows, "Linux ULTRA");
    Check(AsMap(Targets(kExtreme, true)) == kExtremeRows, "Linux EXTREME");
    want = kDefaultRows;
    want[Row::kFastScene] = 0;
    Check(AsMap(Targets(kDefault, true)) == want, "Linux DEFAULT: the Xbox 360's rows, FAST SCENE OFF");
    // STEAM DECK: DEFAULT (Xbox 360) but FAST SCENE ON, UPSCALING OFF, INTERNAL RESOLUTION MATCH DISPLAY.
    want = kDefaultRows;
    want[Row::kFastScene] = 1;
    want[Row::kUpscaling] = 0;
    want[Row::kInternalResolution] = 0;
    Check(AsMap(Targets(kSteamDeck, true)) == want,
          "STEAM DECK: AA (MSAA) DEFAULT, ANISOTROPIC DEFAULT, CAR DETAIL DEFAULT, MOTION BLUR ON, SMOOTH REFLECTIONS "
          "and MIRROR OFF, FAST SCENE ON, UPSCALING OFF, INTERNAL RESOLUTION MATCH DISPLAY");
    Check(SetRows(true) == std::vector<Row>{Row::kUpscaling, Row::kInternalResolution, Row::kAntiAliasing,
                                            Row::kTextureFiltering, Row::kCarDetail, Row::kMotionBlur,
                                            Row::kSmoothReflections, Row::kSmoothMirror, Row::kFastScene},
          "Linux: CUSTOM puts back every row a preset sets");
    for (int p = 0; p < Custom(true); ++p) {
      Check(MatchOf(AsMap(Targets(p, true)), true) == p, "Linux: preset " + std::to_string(p) + " reads itself");
    }
    // STEAM DECK's page, then one row changed at a time.
    const std::map<Row, int> deck = AsMap(Targets(kSteamDeck, true));
    std::map<Row, int> rows = deck;
    rows[Row::kFastScene] = 0;
    Check(MatchOf(rows, true) == kDefault, "Linux: STEAM DECK with FAST SCENE OFF reads DEFAULT");
    rows = deck;
    rows[Row::kInternalResolution] = 2;
    Check(MatchOf(rows, true) == Custom(true), "Linux: STEAM DECK at another INTERNAL RESOLUTION reads CUSTOM");
    rows = deck;
    rows[Row::kUpscaling] = 1;
    Check(MatchOf(rows, true) == Custom(true), "Linux: STEAM DECK with FSR reads CUSTOM");
    rows = deck;
    rows[Row::kAntiAliasing] = 0;
    Check(MatchOf(rows, true) == Custom(true), "Linux: STEAM DECK with AA (MSAA) OFF reads CUSTOM");
    // LOW's page with FAST SCENE turned OFF by hand.
    rows = AsMap(Targets(kLow, true));
    rows[Row::kFastScene] = 0;
    Check(MatchOf(rows, true) == Custom(true), "Linux: LOW with FAST SCENE OFF reads CUSTOM");
    // ULTRA and EXTREME read themselves with FAST SCENE either way.
    for (const int p : {kUltra, kExtreme}) {
      for (const int fast : {0, 1}) {
        rows = AsMap(Targets(p, true));
        rows[Row::kFastScene] = fast;
        Check(MatchOf(rows, true) == p,
              "Linux: preset " + std::to_string(p) + " with FAST SCENE " + std::to_string(fast) + " reads itself");
      }
    }
    // DEFAULT keeps its own resolution rule: any INTERNAL RESOLUTION or upscaler with FAST SCENE OFF.
    rows = AsMap(Targets(kDefault, true));
    rows[Row::kInternalResolution] = 3;
    rows[Row::kUpscaling] = 1;
    Check(MatchOf(rows, true) == kDefault, "Linux: DEFAULT at any resolution or upscaler");
  }
  // Config keys.
  {
    Check(std::string(Key(Row::kFastScene)) == "fm4_scene_one_pass", "FAST SCENE's key");
    Check(std::string(Key(Row::kAntiAliasing)) == "fm4_scene_msaa", "AA (MSAA)'s key");
    Check(std::string(Key(Row::kUpscaling)) == "fm4_renderer_upscaler", "UPSCALING's key");
    Check(std::string(Key(Row::kInternalResolution)) == "fm4_renderer_resolution_scale", "INTERNAL RESOLUTION's key");
  }
  // STEAM DECK's PC DISPLAY values at a fake display.
  {
    using Values = std::vector<std::pair<std::string, std::string>>;
    Check(SteamDeckDisplayValues(1280, 800) == Values{{"fullscreen_mode", "1280x800"}, {"fm4_aspect_ratio", "display"},
                                                      {"fm4_frame_rate", "60"}, {"d3d12_present_vsync", "true"}},
          "the Deck's panel: DISPLAY RESOLUTION 1280 X 800, MATCH DISPLAY, FRAME RATE 60, VSYNC ON");
    Check(SteamDeckDisplayValues(1920, 1080).front() == std::pair<std::string, std::string>{"fullscreen_mode", "1920x1080"},
          "DISPLAY RESOLUTION is read from the display, not fixed");
    Check(SteamDeckDisplayValues(0, 0) == Values{{"fm4_aspect_ratio", "display"}, {"fm4_frame_rate", "60"},
                                                 {"d3d12_present_vsync", "true"}},
          "no display mode known: DISPLAY RESOLUTION left to follow the desktop");
  }
  // A Steam Deck by name.
  {
    Check(IsSteamDeck("Valve", "Jupiter"), "LCD Deck");
    Check(IsSteamDeck("Valve\n", "Galileo\n"), "OLED Deck, as the kernel's files read");
    Check(!IsSteamDeck("Valve", "Neptune"), "another Valve board");
    Check(!IsSteamDeck("ASUSTeK COMPUTER INC.", "ROG Ally RC71L_RC71L"), "another handheld");
    Check(!IsSteamDeck("", ""), "nothing read");
  }
  // The first run, with fake DMI folders.
  {
    const fs::path base = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path();
    const fs::path root = base / "fm4_graphics_presets_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path oled = FakeDmi(root, "oled", "Valve", "Galileo");
    const fs::path lcd = FakeDmi(root, "lcd", "Valve", "Jupiter");
    const fs::path pc = FakeDmi(root, "pc", "Micro-Star International Co., Ltd.", "MS-7E12");
    const fs::path none = FakeDmi(root, "none", nullptr, nullptr);  // a system without DMI (an ARM board, a container)
    Check(IsSteamDeck(oled) && IsSteamDeck(lcd), "fake Decks found");
    Check(!IsSteamDeck(pc) && !IsSteamDeck(none), "fake PC and no DMI: not a Deck");
    const std::vector<std::string_view> no_file, setup_only = {"fm4_require_profile", "user_xuid", "user_gamertag"};
    const std::vector<std::string_view> saved = {"user_xuid", "fm4_frame_rate"}, window_only = {"window_position"},
                                        retired = {"fm4_60fps_outside_races"};
    Check(StartsOnSteamDeck(oled, no_file), "a Deck's first run (no fm4.user.toml): STEAM DECK");
    Check(StartsOnSteamDeck(lcd, setup_only), "a Deck's first run after setup wrote the profile: STEAM DECK");
    Check(!StartsOnSteamDeck(pc, no_file), "another Linux PC's first run: the new-install defaults");
    Check(!StartsOnSteamDeck(none, setup_only), "no DMI: the new-install defaults");
    Check(!StartsOnSteamDeck(oled, saved), "a Deck install with saved settings: left as it is");
    Check(!StartsOnSteamDeck(oled, window_only), "a Deck install that has run (the window's place): left as it is");
    Check(!StartsOnSteamDeck(oled, retired), "an old settings file: left as it is");
    fs::remove_all(root, ec);
  }
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
