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

#include "app/base_resolution_steps.h"
#include "app/graphics_presets.h"
#include "gpu/motion_blur_rules.h"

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

// A page whose rows read `rows`; a row not given reads -1 (not on the page). `prefer`: the PRESET row's choice now.
int MatchOf(const std::map<Row, int>& rows, bool linux_build, int prefer = -1) {
  return Match(
      [&rows](Row row) {
        const auto it = rows.find(row);
        return it == rows.end() ? -1 : it->second;
      },
      linux_build, false, prefer);
}

// The tables as they were built: the Windows build keeps them exactly. MOTION BLUR's ON is its last
// choice (OFF, RACES ONLY, REPLAYS ONLY, ON).
constexpr int kBlurOn = int(fm4::motion_blur::Choice::kOn);
const std::map<Row, int> kLowRows = {{Row::kAntiAliasing, 0}, {Row::kTextureFiltering, 0}, {Row::kCarDetail, 0},
                                 {Row::kMotionBlur, 0},   {Row::kSmoothReflections, 0}, {Row::kSmoothMirror, 0}};
const std::map<Row, int> kDefaultRows = {{Row::kAntiAliasing, 1}, {Row::kTextureFiltering, 0},
                                         {Row::kCarDetail, 0},    {Row::kMotionBlur, kBlurOn},
                                         {Row::kSmoothReflections, 0}, {Row::kSmoothMirror, 0}};
const std::map<Row, int> kUltraRows = {{Row::kAntiAliasing, 1}, {Row::kTextureFiltering, 4}, {Row::kCarDetail, 2},
                                       {Row::kMotionBlur, kBlurOn}, {Row::kSmoothReflections, 1}, {Row::kSmoothMirror, 0}};
const std::map<Row, int> kExtremeRows = {{Row::kAntiAliasing, 3}, {Row::kTextureFiltering, 4},
                                         {Row::kCarDetail, 3},    {Row::kMotionBlur, kBlurOn},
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
                        "fm4_frame_rate", "d3d12_present_vsync", "window_position", "fm4_60fps_outside_races",
                        "fm4_scene_one_pass"};  // the last two retired (FAST SCENE)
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
  // Windows: the tables, the detail rows only (LOW's FAST SCENE ON, went with the row).
  {
    Check(AsMap(Targets(kLow, false)) == kLowRows, "Windows LOW: the detail rows");
    Check(AsMap(Targets(kDefault, false)) == kDefaultRows, "Windows DEFAULT: the detail rows");
    Check(AsMap(Targets(kUltra, false)) == kUltraRows, "Windows ULTRA: the detail rows");
    Check(AsMap(Targets(kExtreme, false)) == kExtremeRows, "Windows EXTREME: the detail rows");
    Check(SetRows(false) == std::vector<Row>{Row::kAntiAliasing, Row::kTextureFiltering, Row::kCarDetail,
                                             Row::kMotionBlur, Row::kSmoothReflections, Row::kSmoothMirror},
          "Windows: CUSTOM puts back the six detail rows");
    for (int p = 0; p < Custom(false); ++p) {
      Check(MatchOf(AsMap(Targets(p, false)), false, p) == p, "Windows: preset " + std::to_string(p) + " preferred");
      Check(MatchOf(AsMap(Targets(p, false)), false, Custom(false)) == p,
            "Windows: CUSTOM preferred, preset " + std::to_string(p) + " reads itself");
    }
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
    for (int blur = 0; blur < kBlurOn; ++blur) {
      rows = kDefaultRows;
      rows[Row::kMotionBlur] = blur;
      Check(MatchOf(rows, false) == Custom(false), "Windows: DEFAULT with MOTION BLUR not ON reads CUSTOM");
    }
  }
  // Linux: LOW, DEFAULT, ULTRA, EXTREME as on Windows (no FAST SCENE); STEAM DECK.
  {
    Check(AsMap(Targets(kLow, true)) == kLowRows, "Linux LOW: Windows LOW's rows");
    Check(AsMap(Targets(kDefault, true)) == kDefaultRows, "Linux DEFAULT: the Xbox 360's rows");
    Check(AsMap(Targets(kUltra, true)) == kUltraRows, "Linux ULTRA");
    Check(AsMap(Targets(kExtreme, true)) == kExtremeRows, "Linux EXTREME");
    // STEAM DECK: DEFAULT (Xbox 360) with UPSCALING OFF and INTERNAL RESOLUTION MATCH DISPLAY.
    std::map<Row, int> want = kDefaultRows;
    want[Row::kUpscaling] = 0;
    want[Row::kInternalResolution] = 0;
    Check(AsMap(Targets(kSteamDeck, true)) == want,
          "STEAM DECK: AA (MSAA) DEFAULT, ANISOTROPIC DEFAULT, CAR DETAIL DEFAULT, MOTION BLUR ON, SMOOTH REFLECTIONS "
          "and MIRROR OFF, UPSCALING OFF, INTERNAL RESOLUTION MATCH DISPLAY");
    Check(SetRows(true) == std::vector<Row>{Row::kUpscaling, Row::kInternalResolution, Row::kAntiAliasing,
                                            Row::kTextureFiltering, Row::kCarDetail, Row::kMotionBlur,
                                            Row::kSmoothReflections, Row::kSmoothMirror},
          "Linux: CUSTOM puts back every row a preset sets");
    // Every preset reads itself; DEFAULT's own rows (no resolution or upscaler on the page) read DEFAULT.
    for (int p = 0; p < Custom(true); ++p) {
      Check(MatchOf(AsMap(Targets(p, true)), true) == p, "Linux: preset " + std::to_string(p) + " reads itself");
    }
    // STEAM DECK's page: DEFAULT's rows hold too. With nothing preferred (the page opened) it reads STEAM DECK; with
    // DEFAULT picked on the row it stays DEFAULT; STEAM DECK picked stays STEAM DECK.
    const std::map<Row, int> deck = AsMap(Targets(kSteamDeck, true));
    Check(MatchOf(deck, true) == kSteamDeck, "Linux: STEAM DECK's page reads STEAM DECK");
    Check(MatchOf(deck, true, kDefault) == kDefault, "Linux: DEFAULT picked on STEAM DECK's page reads DEFAULT");
    Check(MatchOf(deck, true, kSteamDeck) == kSteamDeck, "Linux: STEAM DECK picked reads STEAM DECK");
    Check(MatchOf(deck, true, Custom(true)) == kSteamDeck, "Linux: CUSTOM shown, STEAM DECK's page reads STEAM DECK");
    Check(MatchOf(deck, true, kUltra) == kSteamDeck, "Linux: a preset whose rows do not hold is not kept");
    // Then one row changed at a time.
    std::map<Row, int> rows = deck;
    rows[Row::kInternalResolution] = 2;
    Check(MatchOf(rows, true) == kDefault, "Linux: STEAM DECK at another INTERNAL RESOLUTION reads DEFAULT");
    Check(MatchOf(rows, true, kSteamDeck) == kDefault, "Linux: ... also while STEAM DECK was shown");
    rows = deck;
    rows[Row::kUpscaling] = 1;
    Check(MatchOf(rows, true) == kDefault, "Linux: STEAM DECK with FSR reads DEFAULT");
    rows = deck;
    rows[Row::kAntiAliasing] = 0;
    Check(MatchOf(rows, true) == Custom(true), "Linux: STEAM DECK with AA (MSAA) OFF reads CUSTOM");
    Check(MatchOf(rows, true, kSteamDeck) == Custom(true), "Linux: ... also while STEAM DECK was shown");
    // DEFAULT keeps its own resolution rule: any INTERNAL RESOLUTION or upscaler.
    rows = AsMap(Targets(kDefault, true));
    rows[Row::kInternalResolution] = 3;
    rows[Row::kUpscaling] = 1;
    Check(MatchOf(rows, true) == kDefault, "Linux: DEFAULT at any resolution or upscaler");
  }
  // The exact scales: STEAM DECK keeps 720 rows by INTERNAL RESOLUTION DEFAULT, where MATCH
  // DISPLAY would draw the panel's 800; every other preset as without them.
  {
    std::map<Row, int> want = AsMap(Targets(kSteamDeck, true));
    want[Row::kInternalResolution] = 1;
    Check(AsMap(Targets(kSteamDeck, true, true)) == want, "exact scales: STEAM DECK sets INTERNAL RESOLUTION DEFAULT");
    for (int p = 0; p < Custom(true); ++p) {
      if (p != kSteamDeck) Check(Targets(p, true, true).size() == Targets(p, true).size(), "exact: preset unchanged");
      std::map<Row, int> rows = AsMap(Targets(p, true, true));
      const int found = Match([&](Row r) { return rows.count(r) ? rows[r] : -1; }, true, true);
      Check(found == p, "exact scales: preset " + std::to_string(p) + " reads itself");
    }
    std::map<Row, int> old_deck = AsMap(Targets(kSteamDeck, true));
    Check(Match([&](Row r) { return old_deck.count(r) ? old_deck[r] : -1; }, true, true) == kDefault,
          "exact scales: a Deck page at MATCH DISPLAY (800 rows) reads DEFAULT, the resolution being the player's");
  }
  // The saved choice (fm4_graphics_preset): a name per choice, the same in both builds.
  {
    Check(std::string(kSavedKey) == "fm4_graphics_preset", "the saved choice's key");
    const std::vector<std::string_view> lin = {"low", "default", "ultra", "extreme", "steam_deck", "custom"};
    const std::vector<std::string_view> win = {"low", "default", "ultra", "extreme", "custom"};
    for (int p = 0; p <= Custom(true); ++p) {
      Check(SavedName(p, true) == lin[size_t(p)], "Linux: choice " + std::to_string(p) + "'s saved name");
      Check(SavedChoice(lin[size_t(p)], true) == p, "Linux: saved name " + std::string(lin[size_t(p)]) + " read back");
    }
    for (int p = 0; p <= Custom(false); ++p) {
      Check(SavedName(p, false) == win[size_t(p)], "Windows: choice " + std::to_string(p) + "'s saved name");
      Check(SavedChoice(win[size_t(p)], false) == p, "Windows: saved name " + std::string(win[size_t(p)]) + " read back");
    }
    Check(SavedName(-1, true).empty() && SavedName(Custom(true) + 1, true).empty() &&
              SavedName(Custom(false) + 1, false).empty(),
          "no name for a choice the build does not have");
    Check(SavedChoice("steam_deck", false) == -1, "Windows: a saved STEAM DECK is not a choice there");
    Check(SavedChoice("custom", false) == Custom(false) && SavedChoice("custom", true) == Custom(true),
          "CUSTOM by name in both builds (its index differs)");
    Check(SavedChoice("", true) == -1 && SavedChoice("", false) == -1, "an older file (no key, or empty): none");
    Check(SavedChoice("DEFAULT", true) == -1 && SavedChoice("medium", true) == -1, "an unknown name: none");
    Check(SavedChoice(" default ", true) == kDefault, "spaces around the name are ignored");
  }
  // The row as the page opens with a saved choice. A Deck that picked DEFAULT and
  // saved read STEAM DECK on coming back. A Deck page holds both STEAM DECK's rows and DEFAULT's.
  {
    auto shown = [](std::map<Row, int> rows, bool linux_build, bool exact, std::string_view saved) {
      return Shown([&rows](Row r) { return rows.count(r) ? rows[r] : -1; }, linux_build, exact, saved);
    };
    const std::map<Row, int> deck = AsMap(Targets(kSteamDeck, true, true));  // exact scales: INTERNAL RESOLUTION DEFAULT
    Check(shown(deck, true, true, "default") == kDefault, "a Deck that picked DEFAULT reads DEFAULT");
    Check(shown(deck, true, true, "steam_deck") == kSteamDeck, "a Deck that picked STEAM DECK reads STEAM DECK");
    Check(shown(deck, true, true, "") == kSteamDeck, "an older file on STEAM DECK's rows: STEAM DECK, as before");
    Check(shown(deck, true, true, "ultra") == kSteamDeck,
          "a saved choice whose rows no longer hold (the file changed by hand): what the rows add up to");
    Check(shown(deck, true, true, "custom") == kSteamDeck, "a saved CUSTOM whose rows add up to a preset: the preset");
    Check(shown(deck, true, false, "default") == kDefault, "the same without the exact scales");
    // STEAM DECK saved, then a row changed by hand and saved: the rows win.
    std::map<Row, int> rows = deck;
    rows[Row::kInternalResolution] = 0;  // MATCH DISPLAY: the panel's 800 rows
    Check(shown(rows, true, true, "steam_deck") == kDefault, "STEAM DECK saved, INTERNAL RESOLUTION changed: DEFAULT");
    rows = deck;
    rows[Row::kMotionBlur] = 0;
    Check(shown(rows, true, true, "steam_deck") == Custom(true), "STEAM DECK saved, a detail row changed: CUSTOM");
    Check(shown(rows, true, true, "custom") == Custom(true), "CUSTOM saved: CUSTOM");
    // RESET TO DEFAULT (user_settings.cpp Snapshot: its row is built with DEFAULT saved) on a Deck: DEFAULT.
    Check(shown(deck, true, true, std::string(SavedName(kDefault, true))) == kDefault, "RESET TO DEFAULT reads DEFAULT");
    // Other presets read themselves whatever is saved; another preset saved does not take them over.
    for (int p = 0; p < Custom(true); ++p) {
      for (int s = 0; s <= Custom(true); ++s) {
        if (p == kSteamDeck && s == kDefault) continue;  // the case above: both hold
        Check(shown(AsMap(Targets(p, true, true)), true, true, SavedName(s, true)) == p,
              "Linux: preset " + std::to_string(p) + " with " + std::string(SavedName(s, true)) + " saved");
      }
    }
    // Windows: no two presets hold at once, so the saved choice never changes what the row reads.
    for (int p = 0; p < Custom(false); ++p) {
      for (std::string_view s : {"", "low", "default", "ultra", "extreme", "custom", "steam_deck"}) {
        Check(shown(AsMap(Targets(p, false, true)), false, true, s) == MatchOf(AsMap(Targets(p, false)), false),
              "Windows: preset " + std::to_string(p) + " with " + std::string(s) + " saved reads as before");
      }
    }
    std::map<Row, int> win_custom = kDefaultRows;
    win_custom[Row::kCarDetail] = 1;
    Check(shown(win_custom, false, true, "default") == Custom(false), "Windows: DEFAULT saved, a row changed: CUSTOM");
  }
  // BASE RESOLUTION's steps for a value saved before them (base_resolution_steps.h): the share per side its menu
  // showed, to the nearest step below FULL.
  {
    using fm4::settings::StepForShare;
    Check(StepForShare(0.0) == 0, "FULL stays FULL");
    Check(StepForShare(0.5) == 4, "50 % (1440p and 1080p screens' setting 1): PERFORMANCE");
    Check(StepForShare(2.0 / 3.0) == 2, "67 % (4K's setting 2): QUALITY");
    Check(StepForShare(1.0 / 3.0) == 5, "33 % (4K's setting 1): ULTRA PERFORMANCE");
    Check(StepForShare(0.75) == 1, "75 % (2880 rows' setting 3, ULTRA QUALITY): ULTRA QUALITY");
    Check(StepForShare(0.82) == 1, "82 % (3440 x 1440's setting 2, ULTRA QUALITY): ULTRA QUALITY");
    Check(StepForShare(0.87) == 1, "87 % (5120 x 1440's setting 2, ULTRA QUALITY): ULTRA QUALITY");
    Check(StepForShare(0.25) == 5, "25 % (2880 rows' setting 1): ULTRA PERFORMANCE");
    Check(StepForShare(0.7071) == 2, "71 % (half the pixels, the player's window): QUALITY");
    Check(StepForShare(0.58) == 3, "58 %: BALANCED");
    Check(StepForShare(0.41) == 5, "41 % (3440 x 1440's setting 1): ULTRA PERFORMANCE");
    Check(StepForShare(0.95) == 1, "a share near FULL stays below it: ULTRA QUALITY");
  }
  // INTERNAL RESOLUTION's 1080 and 1800 rows: saved as 5 and 6, so 0-4 keep their meaning.
  {
    using namespace fm4::settings;
    Check(InternalResolutionOrder(true) == std::vector<int>{0, 1, 5, 2, 6, 3, 4},
          "exact: MATCH DISPLAY, DEFAULT, 1080, 1440, 1800, 2160, 2880 rows");
    Check(InternalResolutionOrder(false) == std::vector<int>{0, 1, 2, 3, 4}, "whole: as before");
    Check(InternalResolutionRows(5, true).p == 3 && InternalResolutionRows(5, true).q == 2, "5: 1.5 times (1080 rows)");
    Check(InternalResolutionRows(6, true).p == 5 && InternalResolutionRows(6, true).q == 2, "6: 2.5 times (1800 rows)");
    Check(InternalResolutionRows(5, false).p == 2 && InternalResolutionRows(6, false).p == 3,
          "whole: 5 draws 1440 rows, 6 2160");
    for (int v = 0; v <= 4; ++v) {
      Check(InternalResolutionRows(v, true).p == InternalResolutionRows(v, false).p && (v < 2 || InternalResolutionRows(v, true).p == uint32_t(v)),
            "saved " + std::to_string(v) + " keeps its rows");
    }
    Check(InternalResolutionChoice(2, true) == 3 && InternalResolutionChoice(5, true) == 2 &&
              InternalResolutionChoice(6, true) == 4 && InternalResolutionChoice(4, true) == 6,
          "exact: the saved values' places in the list");
    Check(InternalResolutionChoice(0, true) == 0 && InternalResolutionChoice(1, true) == 1 &&
              InternalResolutionChoice(0, false) == 0 && InternalResolutionChoice(1, false) == 1,
          "MATCH DISPLAY and DEFAULT at places 0 and 1 in both lists (what the presets set)");
    Check(InternalResolutionChoice(5, false) == 2 && InternalResolutionChoice(6, false) == 3,
          "whole: a saved 5 / 6 shows as 1440 / 2160, what it draws");
  }
  // A Deck saved on STEAM DECK before the exact scales (its file holding FAST SCENE ON, which
  // STEAM DECK set earlier) moves to INTERNAL RESOLUTION DEFAULT and still reads STEAM DECK.
  {
    std::map<Row, int> saved = AsMap(Targets(kSteamDeck, true));  // MATCH DISPLAY
    auto of = [](std::map<Row, int>& rows) {
      return [&rows](Row r) { return rows.count(r) ? rows[r] : -1; };
    };
    Check(DeckPresetMovesTo720(of(saved), true), "a Deck on STEAM DECK at MATCH DISPLAY, FAST SCENE ON saved: moves");
    Check(!DeckPresetMovesTo720(of(saved), false),
          "the same page without FAST SCENE ON saved (DEFAULT at MATCH DISPLAY, or moved and saved since): left as it is");
    std::map<Row, int> moved = saved;
    moved[Row::kInternalResolution] = 1;
    Check(Match(of(moved), true, true) == kSteamDeck, "moved to DEFAULT: PRESET reads STEAM DECK with the exact scales");
    Check(!DeckPresetMovesTo720(of(moved), true), "moved once: not again");
    std::map<Row, int> custom = saved;
    custom[Row::kAntiAliasing] = 0;
    Check(!DeckPresetMovesTo720(of(custom), true),
          "a Deck on CUSTOM at MATCH DISPLAY: left as it is");
    std::map<Row, int> fsr = saved;
    fsr[Row::kUpscaling] = 1;
    Check(!DeckPresetMovesTo720(of(fsr), true), "a Deck with FSR: left as it is");
  }
  // Config keys.
  {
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
    Check(!StartsOnSteamDeck(oled, {"fm4_scene_one_pass"}), "a file with FAST SCENE's retired key: left as it is");
    fs::remove_all(root, ec);
  }
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
