#include "app/graphics_presets.h"

#include <algorithm>
#include <fstream>

#include "gpu/motion_blur_rules.h"

namespace fm4::presets {

namespace {

constexpr int kOff = 0, kOn = 1;
constexpr int kAaOff = 0, kAaDefault = 1, kAa4x = 3;  // AA (MSAA): OFF, DEFAULT, 2X, 4X
constexpr int kAnisotropyGame = 0, kAnisotropy16 = 4;  // ANISOTROPIC FILTERING: DEFAULT, 2X, 4X, 8X, 16X
// MOTION BLUR: OFF, RACES ONLY, REPLAYS ONLY, ON.
constexpr int kBlurOff = int(motion_blur::Choice::kOff), kBlurOn = int(motion_blur::Choice::kOn);
constexpr int kUpscalingOff = 0;                       // UPSCALING: OFF, then the upscalers
constexpr int kMatchDisplay = 0, kXbox360 = 1;         // INTERNAL RESOLUTION: MATCH DISPLAY, DEFAULT, then sizes

// The detail rows, DEFAULT being the Xbox 360's values.
std::vector<Target> DetailRows(int preset) {
  switch (preset) {
    case kLow:
      return {{Row::kAntiAliasing, kAaOff},    {Row::kTextureFiltering, kAnisotropyGame},
              {Row::kCarDetail, 0},            {Row::kMotionBlur, kBlurOff},
              {Row::kSmoothReflections, kOff}, {Row::kSmoothMirror, kOff}};
    case kDefault:
      return {{Row::kAntiAliasing, kAaDefault}, {Row::kTextureFiltering, kAnisotropyGame},
              {Row::kCarDetail, 0},             {Row::kMotionBlur, kBlurOn},
              {Row::kSmoothReflections, kOff},  {Row::kSmoothMirror, kOff}};
    case kUltra:
      return {{Row::kAntiAliasing, kAaDefault}, {Row::kTextureFiltering, kAnisotropy16},
              {Row::kCarDetail, 2},             {Row::kMotionBlur, kBlurOn},
              {Row::kSmoothReflections, kOn},   {Row::kSmoothMirror, kOff}};
    case kExtreme:
      return {{Row::kAntiAliasing, kAa4x},     {Row::kTextureFiltering, kAnisotropy16},
              {Row::kCarDetail, 3},            {Row::kMotionBlur, kBlurOn},
              {Row::kSmoothReflections, kOn},  {Row::kSmoothMirror, kOn}};
    default:
      return {};
  }
}

std::string_view Trim(std::string_view s) {
  const size_t first = s.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) return {};
  return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

std::string FirstLine(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  std::string line;
  std::getline(file, line);
  return line;
}

}  // namespace

std::vector<std::string_view> Names(bool linux_build) {
  if (linux_build) return {"LOW", "DEFAULT", "ULTRA", "EXTREME", "STEAM DECK", "CUSTOM"};
  return {"LOW", "DEFAULT", "ULTRA", "EXTREME", "CUSTOM"};
}

int Custom(bool linux_build) { return int(Names(linux_build).size()) - 1; }

std::vector<Target> Targets(int preset, bool linux_build, bool exact_scales) {
  if (preset == kSteamDeck) {
    // STEAM DECK (the Linux build only): DEFAULT's detail rows at the
    // screen's own resolution with no upscaler - the settings the Deck's 60
    // frames/s were measured with (-34; the scene in one pass, FAST SCENE ON
    // then, always). With the exact scales MATCH DISPLAY draws the panel's
    // 800 rows; the preset keeps the 720 its 60 frames/s were measured at:
    // DEFAULT. Without them MATCH DISPLAY draws those 720 rows on the Deck.
    if (!linux_build) return {};
    std::vector<Target> rows = {{Row::kUpscaling, kUpscalingOff},
                                {Row::kInternalResolution, exact_scales ? kXbox360 : kMatchDisplay}};
    for (const Target& t : DetailRows(kDefault)) rows.push_back(t);
    return rows;
  }
  // The detail rows only, on both builds (FAST SCENE, which LOW and the Linux build's DEFAULT set earlier,
  // is gone).
  return DetailRows(preset);
}

std::vector<Row> SetRows(bool linux_build) {
  std::vector<Row> rows;
  for (int preset = 0; preset < Custom(linux_build); ++preset) {
    for (const Target& t : Targets(preset, linux_build, false)) {
      if (std::find(rows.begin(), rows.end(), t.row) == rows.end()) rows.push_back(t.row);
    }
  }
  std::sort(rows.begin(), rows.end());
  return rows;
}

int Match(const std::function<int(Row)>& choice_of, bool linux_build, bool exact_scales, int prefer) {
  auto holds = [&](int preset) {
    const std::vector<Target> targets = Targets(preset, linux_build, exact_scales);
    return std::all_of(targets.begin(), targets.end(), [&](const Target& t) { return choice_of(t.row) == t.choice; });
  };
  const int custom = Custom(linux_build);
  if (prefer >= 0 && prefer < custom && holds(prefer)) return prefer;
  // STEAM DECK (the Linux build's) first: DEFAULT's rows and two more.
  if (linux_build && holds(kSteamDeck)) return kSteamDeck;
  for (int preset = 0; preset < custom; ++preset) {
    if (preset != kSteamDeck && holds(preset)) return preset;
  }
  return custom;
}

namespace {
// SavedName's names, in the Linux build's order (the Windows build has no "steam_deck").
constexpr std::string_view kSavedNames[] = {"low", "default", "ultra", "extreme", "steam_deck", "custom"};
}  // namespace

std::string_view SavedName(int preset, bool linux_build) {
  if (preset < 0 || preset > Custom(linux_build)) return {};
  if (preset == Custom(linux_build)) return "custom";
  return kSavedNames[size_t(preset)];
}

int SavedChoice(std::string_view saved, bool linux_build) {
  saved = Trim(saved);
  for (int preset = 0; preset <= Custom(linux_build); ++preset) {
    if (saved == SavedName(preset, linux_build)) return preset;
  }
  return -1;
}

int Shown(const std::function<int(Row)>& choice_of, bool linux_build, bool exact_scales, std::string_view saved) {
  return Match(choice_of, linux_build, exact_scales, SavedChoice(saved, linux_build));
}

bool DeckPresetMovesTo720(const std::function<int(Row)>& choice_of, bool saved_fast_scene_on) {
  return saved_fast_scene_on && Match(choice_of, true, false) == kSteamDeck &&
         choice_of(Row::kInternalResolution) == kMatchDisplay;
}

const char* Key(Row row) {
  switch (row) {
    case Row::kUpscaling:
      return "fm4_renderer_upscaler";
    case Row::kInternalResolution:
      return "fm4_renderer_resolution_scale";
    case Row::kAntiAliasing:
      return "fm4_scene_msaa";
    case Row::kTextureFiltering:
      return "fm4_renderer_anisotropic_filtering";
    case Row::kCarDetail:
      return "fm4_car_detail";
    case Row::kMotionBlur:
      return "fm4_motion_blur";
    case Row::kSmoothReflections:
      return "fm4_smooth_reflections";
    case Row::kSmoothMirror:
      return "fm4_smooth_mirror";
  }
  return "";
}

bool IsSteamDeck(std::string_view board_vendor, std::string_view product_name) {
  const std::string_view product = Trim(product_name);
  return Trim(board_vendor) == "Valve" && (product == "Jupiter" || product == "Galileo");
}

bool IsSteamDeck(const std::filesystem::path& dmi_dir) {
  return IsSteamDeck(FirstLine(dmi_dir / "board_vendor"), FirstLine(dmi_dir / "product_name"));
}

bool IsFirstRun(std::span<const std::string_view> file_keys, std::span<const char* const> owned) {
  return std::none_of(file_keys.begin(), file_keys.end(), [&](std::string_view key) {
    return std::find(owned.begin(), owned.end(), key) != owned.end();
  });
}

std::vector<std::pair<std::string, std::string>> SteamDeckDisplayValues(int desktop_width, int desktop_height) {
  std::vector<std::pair<std::string, std::string>> values;
  if (desktop_width > 0 && desktop_height > 0) {
    values.push_back({"fullscreen_mode", std::to_string(desktop_width) + "x" + std::to_string(desktop_height)});
  }
  values.push_back({"fm4_aspect_ratio", "display"});
  values.push_back({"fm4_frame_rate", "60"});
  values.push_back({"d3d12_present_vsync", "true"});
  return values;
}

}  // namespace fm4::presets
