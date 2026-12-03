// PC GRAPHICS > PRESET's tables and the Linux build's STEAM DECK preset, with the choice a first run on a
// Steam Deck makes. Plain data and checks, no SDK: app\user_settings.cpp builds the PRESET row and the
// first run from them, and fm4_graphics_presets_test checks them (fake DMI folders, a fake display).
#pragma once

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fm4::presets {

// The PC GRAPHICS rows a preset sets. FAST SCENE is the Linux build's row only.
enum class Row {
  kUpscaling,
  kInternalResolution,
  kAntiAliasing,
  kTextureFiltering,
  kCarDetail,
  kMotionBlur,
  kSmoothReflections,
  kSmoothMirror,
  kFastScene,
};

// A row's choice under a preset: the index into that row's choices (user_settings.cpp Build).
struct Target {
  Row row;
  int choice;
};

// The PRESET choices. `linux_build`: the Linux build's list, with STEAM DECK before CUSTOM; the Windows
// build has none.
constexpr int kLow = 0, kDefault = 1, kUltra = 2, kExtreme = 3, kSteamDeck = 4;

// The PRESET row's choices in order, CUSTOM last.
std::vector<std::string_view> Names(bool linux_build);
// CUSTOM's index: the last choice.
int Custom(bool linux_build);
// The rows `preset` sets (none for CUSTOM or a choice the build does not have).
std::vector<Target> Targets(int preset, bool linux_build);
// Every row some preset sets, once each in Row order: what a move back onto CUSTOM puts back.
std::vector<Row> SetRows(bool linux_build);
// The first preset whose rows all read its choices (`choice_of` a row's choice now), else CUSTOM.
int Match(const std::function<int(Row)>& choice_of, bool linux_build);

// The config key a row sets.
const char* Key(Row row);

// A Steam Deck by its firmware's names (/sys/class/dmi/id): board_vendor Valve, product_name Jupiter (the LCD
// model) or Galileo (the OLED model). Both have a 1280x800 panel.
bool IsSteamDeck(std::string_view board_vendor, std::string_view product_name);
// The same, read from a DMI folder's board_vendor and product_name files (false when they cannot be read).
bool IsSteamDeck(const std::filesystem::path& dmi_dir);
inline constexpr const char* kDmiDir = "/sys/class/dmi/id";

// A first run: fm4.user.toml (its keys, `file_keys`; none when it does not exist yet) sets none of `owned`, the keys
// the settings pages and the window's place own. Setup's own lines (the profile the game plays as) do not count.
bool IsFirstRun(std::span<const std::string_view> file_keys, std::span<const char* const> owned);

// STEAM DECK's PC DISPLAY values, as config keys and values, at the display's current mode (`desktop_width` x
// `desktop_height`): DISPLAY RESOLUTION that mode (left out when the display gave none), ASPECT RATIO MATCH DISPLAY,
// FRAME RATE 60 and VSYNC ON - the Xbox 360's experience at the panel's own size.
std::vector<std::pair<std::string, std::string>> SteamDeckDisplayValues(int desktop_width, int desktop_height);

}  // namespace fm4::presets
