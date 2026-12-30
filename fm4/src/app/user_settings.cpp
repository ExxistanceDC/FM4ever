// Display modes come from Win32 (see DisplayDevice); first, so no header brings in min/max macros.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "app/user_settings.h"
#include "app/base_resolution_steps.h"
#include "app/dev_tools.h"
#include "app/graphics_presets.h"
#include "app/host_input.h"
#include "app/install_paths.h"
#include "app/keybind_model.h"
#include "app/keyboard_input.h"
#include "app/key_prompts.h"
#include "app/log_cleanup.h"
#include "app/next_start_label.h"
#include "app/pad_glyphs.h"
#include "app/pad_style.h"
#include "app/window_place.h"
#include "game/aspect.h"
#include "game/benchmark.h"
#include "game/garage.h"
#include "game/grid_size_rules.h"
#include "game/pause_standings.h"
#if FM4_HAS_STREAMLINE
#include "gpu/framegen.h"
#endif
#include "gpu/hdr_display.h"
#include "gpu/low_latency.h"
#include "gpu/motion_blur_rules.h"
#include "app/path_text.h"
#if !defined(_WIN32)
#include "app/display_sdl.h"
#endif

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

#include <fm4setup/dlss.h>
#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

REXCVAR_DEFINE_STRING(fm4_user_config, "fm4.user.toml", "FM4",
                      "The player's recomp settings (My Profile > Options > PC DISPLAY, PC GRAPHICS, "
                      "ENHANCEMENTS and DIAGNOSTICS), next to FM4ever.exe and loaded after fm4.toml; "
                      "empty = neither loaded nor saved (test runs)");
FM4_DEV_CVAR_BOOL(fm4_debug_exact_scale, true, "FM4",
                  "The scales follow the screen's shape exactly (fractional: 3/2 at "
                  "1920x1080) - MATCH DISPLAY and any upscaler's output, INTERNAL "
                  "RESOLUTION's sizes, BASE RESOLUTION's steps (ULTRA QUALITY to ULTRA PERFORMANCE, "
                  "fm4_renderer_base_resolution, below 1280x720 too); on by default; false: "
                  "whole-number scales as before (the off switch)")
    .debug_only();
REXCVAR_DEFINE_INT32(fm4_renderer_base_resolution, -1, "FM4",
                     "BASE RESOLUTION with the exact scales: 0 FULL, 1 ULTRA QUALITY, 2 QUALITY, 3 BALANCED, 4 "
                     "PERFORMANCE, 5 ULTRA PERFORMANCE (0.77, 2/3, 0.58, 1/2, 1/3 of the output per side); "
                     "-1 (never chosen) the step nearest what fm4_renderer_fsr_scene_scale drew");
REXCVAR_DEFINE_STRING(fm4_graphics_preset, "", "FM4",
                      "PC GRAPHICS > PRESET as last picked or shown: low, default, ultra, extreme, "
                      "steam_deck (the Linux build's), custom; the row reads it while its rows hold. Empty (a "
                      "file saved before it): the row reads what the rows add up to");
REXCVAR_DECLARE(int32_t, fm4_renderer_fsr_scene_scale);  // gpu\shadow_capture.cpp
FM4_DEV_CVAR_STRING(fm4_debug_keys, "", "FM4",
                    "Test runs: key binds pressed at set times, as from the keyboard: "
                    "'seconds:F3 ...' (F1-F12, or ALT+ENTER), e.g. '70:F3 80:F3' shows the SDK's "
                    "debug overlay from 70 s to 80 s");
FM4_DEV_CVAR_STRING(fm4_debug_pc_settings, "", "FM4",
                    "Test runs: settings rows changed at set times as the menu's spinners "
                    "change them (previewed, not saved): 'seconds:ROW=CHOICE ...', rows "
                    "numbered from 1 per page - D1, D2, ... PC DISPLAY (a bare number too), G1, "
                    "... PC GRAPHICS, E1, ... ENHANCEMENTS, L1, L2 DIAGNOSTICS, C1 (BUTTON "
                    "PROMPTS), C2 (SWAP A / B) CONTROLLER, K1, ... KEYBOARD + MOUSE, H1 "
                    "(COCKPIT FOV), H2 (POWER UNITS) the HUD page, R1, ... GAMEPLAY "
                    "(L2, DELETE LOGS AND REPORTS, deletes as A on it does) - and choices from "
                    "0, e.g. '70:D7=1 100:D7=0' turns the performance overlay on at 70 s and "
                    "off at 100 s");

namespace fm4::settings {

namespace {

enum Row : size_t {
  kDisplayMode,
  kResolution,
  kAspectRatio,
  kHudWidth,
  kPreset,
  kUpscaling,
  kInternalResolution,
  kBaseResolution,
  kSharpness,
  kAntiAliasing,
  kTextureFiltering,
  kCarDetail,
  kMotionBlur,
  kSmoothReflections,
  kSmoothMirror,
  kCockpitFov,
  kPowerUnits,
  kPerfOverlay,
  kVSync,
  kFrameRate,
  kHdr,
  kHdrPeak,
  kHdrPaperWhite,
  kFrameGeneration,
  kFrameGenerationUnavailable,
  kLowLatency,
  kGraphicsApi,  // (the scene is always drawn in one pass now)
  kRunBenchmark,
  kRowCount
};

// The rows of PC DISPLAY and PC GRAPHICS, in their order (Build makes them all). UPSCALING comes
// before the two rows it swaps (HiddenRows), which share the place below it: changing it moves no
// row, so the focus stays put. Likewise HDR's two brightness rows come and go below it, and
// SHARPNESS (FSR only) below BASE RESOLUTION: the rows under it move, the focus on UPSCALING not.
// FRAME GENERATION's two rows share one place too: the setting while it can run (UPSCALING NVIDIA
// DLSS on a card that can), else one value saying why not.
constexpr Row kDisplayRows[] = {kDisplayMode, kResolution, kAspectRatio, kHudWidth,
                                kVSync,       kFrameRate,  kPerfOverlay, kHdr,
                                kHdrPeak,     kHdrPaperWhite};
constexpr Row kGraphicsRows[] = {kPreset,            kUpscaling,          kInternalResolution,
                                 kBaseResolution,    kSharpness,          kFrameGeneration,
                                 kFrameGenerationUnavailable,             kLowLatency,
                                 kAntiAliasing,      kTextureFiltering,   kCarDetail,
                                 kMotionBlur,        kSmoothReflections,  kSmoothMirror,
                                 kGraphicsApi,        kRunBenchmark};
// COCKPIT FOV, added to the game's HUD page (My Profile's too, which took it off
// PC GRAPHICS), and POWER UNITS after it.
constexpr Row kHudRows[] = {kCockpitFov, kPowerUnits};

std::span<const Row> PageRows(Page page) {
  if (page == Page::kDisplay) return kDisplayRows;
  if (page == Page::kGraphics) return kGraphicsRows;
  if (page == Page::kHud) return kHudRows;
  return {};
}

// ENHANCEMENTS rows, in the page's order (the player's grouping): the career, then cameras and
// look, then start-up and notifications. A row's index is its position on the page (fm4_debug_pc_settings
// E1-E13); nothing is saved by index. GRID SIZE joined the career's
// rows. CUSTOM MUSIC was E13 for a day: on FM4's AUDIO page
// (game\audio_music_row.cpp), its key fm4_custom_music still saved here. SOURCE GAME LABELS joined the
// look's rows.
enum EnhancementRow : size_t {
  kInfiniteMoney,
  kGarageLimit,
  kUnlockAllEvents,
  kPortedTrackRaces,
  kGridSize,
  kPhotoCamera,
  kExtremeCamera,
  kVignette,
  kRealWheels,
  kSourceGameLabels,
  kSkipLogosAndTitle,
  kOpeningLogoSound,
  kMuteAchievements,
  kEnhancementCount
};

// DIAGNOSTICS rows.
enum DiagnosticRow : size_t { kDiagnosticLog, kDeleteLogs, kDiagnosticCount };

// GAMEPLAY rows (game\gameplay_rules.h), in the
// page's order: fm4_debug_pc_settings R1, R2, ....
enum GameplayRow : size_t {
  kFuelTanks,
  kTireWear,
  kTireGrip,
  kCountersteer,
  kPrizeMoney,
  kEventLength,
  kWorldTourLength,
  kLevelRewardCars,
  kAiDrivers,  // AI DRIVER BEHAVIOR
  kGameplayCount
};
// AI DRIVERS' choices: fm4_rule_ai_drivers 0 / 1 / 2 / 3 (another value in the config is the game's own: ORIGINAL).
constexpr std::pair<const char*, int> kAiDriverChoices[] = {
    {"ORIGINAL", 0}, {"TO THE END", 1}, {"HARDER", 2}, {"UNBEATABLE", 3}};
// PRIZE MONEY's choices, and EVENT LENGTH's and WORLD TOUR LENGTH's: fm4_rule_prize_money / fm4_rule_event_length /
// fm4_rule_world_tour_length percents (another value in the config is the game's own, so it shows as ORIGINAL).
constexpr std::pair<const char*, int> kPrizeMoneys[] = {{"ORIGINAL", 100}, {"HALF", 50}, {"DOUBLE", 200}};
constexpr std::pair<const char*, int> kEventLengths[] = {
    {"ORIGINAL", 100}, {"+10% LAPS", 110}, {"+25% LAPS", 125}, {"+50% LAPS", 150},
    {"+75% LAPS", 175},  {"+100% LAPS", 200}, {"+150% LAPS", 250}};

// The rows added to the game's CONTROLLER page (the DualSense rows, TRIGGER
// RUMBLE). Rows that come and go are left out of the list by HiddenRows
// (game\controller_options.cpp ShowRows).
enum ControllerRow : size_t {
  kButtonPrompts,
  kDualSenseThrottle,
  kDualSenseThrottleFeel,
  kDualSenseBrake,
  kDualSenseAbs,
  kDualSenseLights,
  kTriggerRumble,  // Shown only with an Xbox pad whose trigger motors the game reaches
  kSwapAB,
  kControllerCount
};
// KEYBOARD + MOUSE rows (app\keyboard_input.cpp).
enum ControlsRow : size_t {
  kKeyBindings,  // Opens the KEY BINDINGS screen (pc_settings_menu.cpp)
  kKeyboardLayout,
  kSpeedSteering,
  kMouseLook,
  kMouseSensitivity,  // shown with MOUSE LOOK on
  kMouseSteering,
  kControlsCount
};
// KEYBOARD LAYOUT's choices: fm4_keyboard_layout 0 / 1.
constexpr const char* kKeyboardLayouts[] = {"WASD + NUMPAD", "WASD, NO NUMPAD"};
// SPEED-SENSITIVE STEERING's choices: fm4_speed_steering 0-3.
constexpr const char* kSpeedSteerings[] = {"OFF", "LOW", "MEDIUM", "HIGH"};
// MOUSE SENSITIVITY's choices (fm4_mouse_sensitivity). Another value in the config is shown as a choice of its
// own.
constexpr double kMouseSensitivities[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 2.5, 3.0};
double g_custom_mouse_sensitivity = 0.0;  // that choice's value (under g_mutex)
// The DualSense trigger rows' strengths: fm4_dualsense_throttle / fm4_dualsense_brake 0-3.
constexpr const char* kTriggerStrengths[] = {"OFF", "WEAK", "MEDIUM", "STRONG"};
// BUTTON PROMPTS' choices: fm4_button_prompts values, in pad_style::Choice's order.
constexpr std::pair<const char*, const char*> kPromptStyles[] = {
    {"AUTO", "auto"}, {"XBOX", "xbox"}, {"PLAYSTATION", "playstation"}, {"NINTENDO", "nintendo"},
    {"KEYBOARD", "keyboard"}};

// DIAGNOSTIC LOG's choices: the SDK's log_level values. OFF writes no log file at all (the SDK's
// file is made by the first line logged); ERRORS ONLY only errors, after the version line; FULL
// everything (the development tree's). Another level in the config (e.g. "warn") is shown as a
// choice of its own.
constexpr std::pair<const char*, const char*> kLogLevels[] = {
    {"OFF", "off"}, {"ERRORS ONLY", "error"}, {"FULL", "info"}};
std::string g_custom_log_level;  // that choice's value (under g_mutex)

// What the last DELETE LOGS AND REPORTS deleted, for its row's description (under g_mutex).
std::string g_deleted_note;

// The cvars these settings own (both pages, and the window's place, which follows the window -
// window_place.h): saved to fm4.user.toml, and their fm4.toml values are the defaults.
constexpr const char* kKeys[] = {"fullscreen",
                                 "fullscreen_exclusive",
                                 "fullscreen_mode",
                                 "window_width",
                                 "window_height",
                                 "fm4_aspect_ratio",
                                 "fm4_hud_width",
                                 "fm4_renderer_resolution_scale",
                                 "fm4_renderer_upscaler",
                                 "fm4_renderer_fsr_version",
                                 "fm4_renderer_fsr_scene_scale",
                                 "fm4_renderer_base_resolution",
                                 "fm4_renderer_fsr_sharpness",
                                 "fm4_graphics_preset",  // PRESET
#if FM4_HAS_STREAMLINE
                                 "fm4_frame_generation",
                                 "fm4_low_latency",
#endif
                                 "fm4_scene_msaa",
                                 "fm4_renderer_anisotropic_filtering",
                                 "fm4_car_detail",
                                 "fm4_motion_blur",
                                 "fm4_fov_cockpit",
                                 "fm4_power_units",
                                 "fm4_perf_overlay",
                                 "d3d12_present_vsync",
#if FM4_RENDERER_HAS_VULKAN
                                 "gpu_backend",  // GRAPHICS API (the SDK plugin's setting)
#endif
                                 "fm4_frame_rate",
                                 "fm4_hdr",
                                 "fm4_hdr_peak",
                                 "fm4_hdr_paper_white",
                                 "fm4_credits_floor",
                                 "fm4_garage_limit",
                                 "fm4_unlock_all_events",
                                 "fm4_photo_free_camera",
                                 "fm4_real_wheels",
                                 "fm4_extreme_camera",
                                 "fm4_mute_intro_movies",
                                 "fm4_skip_opening_screens",
                                 "fm4_mute_achievements",
                                 "fm4_custom_music",  // (the music folder is Setup's line, not a page's)
                                 "fm4_custom_music_shuffle",  // the guide's SHUFFLE: no row, saved here
                                 "fm4_custom_music_repeat",   // the guide's REPEAT: likewise
                                 "fm4_custom_music_volume",
                                 "fm4_ported_track_races",
                                 "fm4_grid_size",
                                 "fm4_rule_fuel_tanks",  // GAMEPLAY
                                 "fm4_rule_tire_wear",
                                 "fm4_rule_tire_grip",
                                 "fm4_rule_countersteer",
                                 "fm4_rule_prize_money",
                                 "fm4_rule_event_length",
                                 "fm4_rule_world_tour_length",
                                 "fm4_rule_level_reward_cars",
                                 "fm4_rule_ai_drivers",
                                 "fm4_prerace_vignette",
                                 "fm4_source_game_labels",
                                 "fm4_smooth_reflections",
                                 "fm4_smooth_mirror",
                                 "log_level",
                                 "fm4_button_prompts",
                                 "fm4_swap_ab",
                                 "fm4_dualsense_throttle",
                                 "fm4_dualsense_throttle_feel",
                                 "fm4_dualsense_brake",
                                 "fm4_dualsense_abs_pulse",
                                 "fm4_dualsense_lights",
                                 "fm4_trigger_rumble",
                                 "fm4_keyboard_layout",
                                 "fm4_speed_steering",
                                 "fm4_mouse_look",
                                 "fm4_mouse_sensitivity",
                                 "fm4_mouse_steering",
                                 "fm4_keys_menu",  // KEY BINDINGS (app\keyboard_input.cpp)
                                 "fm4_keys_race",
                                 "fm4_keys_camera",
                                 "window_position",
                                 "window_maximized",
                                 "fm4_window_monitor",
                                 "fm4_window_monitor_rect"};

// Keys the pages owned once: left out of the file when it is written again. ENHANCEMENTS > 60 FPS
// OUTSIDE RACES became PC DISPLAY > FRAME RATE (moved over at load, LoadUserConfig).
// PC GRAPHICS > MOTION INTERPOLATION, SMOOTH MIRROR and SMOOTH REFLECTIONS went with motion
// interpolation: no cvar takes them any more, so a file's lines are only set aside by
// the SDK's config loader, quietly (a debug log line), until the next save drops them. PC GRAPHICS > FAST SCENE
// (fm4_scene_one_pass) went: the scene is always drawn in one pass, and a saved OFF, mostly the old
// default rather than a choice, is not read; the Xbox 360's bands come back only by a hand-written
// fm4_xbox360_scene_bands = true (game\scene_tiling.cpp), which the file keeps as a line the pages do not own.
constexpr const char* kRetiredKeys[] = {"fm4_dualsense_triggers",  // The first rows
                                        "fm4_60fps_outside_races",
                                        "fm4_renderer_frame_interpolation",
                                        "fm4_renderer_motion_interpolation",
                                        "fm4_renderer_interpolate_mirror",
                                        "fm4_renderer_interpolate_reflections",
                                        "fm4_vignette",  // The first row, a few hours
                                        "fm4_scene_one_pass",  // FAST SCENE
                                        "fm4_road_blur"};      // ROAD BLUR, part of MOTION BLUR before any release

// A row's words naming the A and B buttons, in the controller style in use: "Press A" ->
// "Press Cross" on a PlayStation pad, "PRESS A" -> "PRESS CROSS", "B stops" -> "Circle stops".
std::string PadWord(std::string_view text) {
  std::string out(text);
  auto replace = [&out](std::string_view from, const std::string& to) {
    for (size_t at = out.find(from); at != std::string::npos; at = out.find(from, at + to.size())) {
      out.replace(at, from.size(), to);
    }
  };
  const std::string a = fm4::pad_glyphs::NameOf(fm4::pad_glyphs::Button::kA);
  const std::string b = fm4::pad_glyphs::NameOf(fm4::pad_glyphs::Button::kB);
  std::string a_upper = a;
  for (char& c : a_upper) c = char(std::toupper(static_cast<unsigned char>(c)));
  replace("Press A ", "Press " + a + " ");
  replace("PRESS A", "PRESS " + a_upper);
  replace("B stops", b + " stops");
  return out;
}

// FRAME RATE's choices: fm4_frame_rate values (gpu\render_rate.cpp; game\loop_rate.cpp).
// DEFAULT = 0, UNLIMITED = -1. Another rate in the config is shown as a choice of its own.
constexpr std::pair<const char*, int> kFrameRates[] = {
    {"DEFAULT", 0}, {"60", 60}, {"120", 120}, {"UNLIMITED", -1}};
int g_custom_frame_rate = 0;  // that choice's value (under g_mutex)

// INFINITE MONEY ON: the credits floor at the game's own maximum (game\enhancements.cpp). Another
// floor in the config is shown as a choice of its own: purchases are free only while the balance is
// below it.
constexpr int kInfiniteCredits = 999999999;
int g_custom_credits = 0;  // that choice's value (under g_mutex)

// kRestartRequired (app\next_start_label.h): the line under the description of every row that applies only from the
// next start; the benchmark's results read it to tell what ran from what is saved.
// GARAGE LIMIT: the choices (game\garage.cpp; 550 = the Xbox 360, 2000 the tested maximum). Another
// limit in the config is shown as a choice of its own.
constexpr int kGarageLimits[] = {550, 750, 1000, 1500, 2000};
int g_custom_garage = 0;  // that choice's value (under g_mutex)

// GRID SIZE (game\grid_size.cpp; the design): 12 (DEFAULT: the Xbox 360's, every
// event's own field), 13, 14, 15 and 16 (MAX, the most the game's race code holds), fm4_grid_size's values. A value
// under 13 in the config shows as 12 (DEFAULT), one over 16 as 16 (MAX). "12 (DEFAULT)" measured narrower than
// GARAGE LIMIT's "550 (Xbox 360)" in the same value box in each of the game's fonts.

constexpr uint32_t kAnisotropy[] = {0, 2, 4, 8, 16};

// AA (MSAA)'s choices: fm4_scene_msaa values (game\scene_tiling.cpp).
constexpr const char* kMsaaModes[] = {"off", "default", "2x", "4x"};

// BASE RESOLUTION's choices: fm4_renderer_fsr_scene_scale values - 0 (FULL), then the rasters below
// the display's (FSR's internal resolution), largest first.
std::vector<int> SceneScales() {
  const RenderScale full = RenderScaleFor(0);
  std::vector<int> scales = {0};
  if (ExactScales()) {
    // QUALITY to ULTRA PERFORMANCE at the screen's shape, best first.
    for (int s = 1; s <= kExactSteps; ++s) {
      if (SceneRasterFor(s, full).x) scales.push_back(s);
    }
    return scales;
  }
  for (int s = 3; s >= 1; --s) {
    if (SceneRasterFor(s, full).x) scales.push_back(s);
  }
  return scales;
}

// BASE RESOLUTION's choice names: the upscalers' usual quality modes by their share of
// the output per axis, best first.
constexpr std::pair<const char*, float> kQualityNames[] = {{"ULTRA QUALITY", 0.77f},
                                                          {"QUALITY", 0.667f},
                                                          {"BALANCED", 0.58f},
                                                          {"PERFORMANCE", 0.5f},
                                                          {"ULTRA PERFORMANCE", 0.333f}};

// The name nearest a raster of `share` of the full one's pixels: by the per-axis share it amounts to
// (its square root).
int QualityName(float share) {
  const float axis = std::sqrt(share);
  int best = 0;
  for (int n = 1; n < int(std::size(kQualityNames)); ++n) {
    if (std::abs(kQualityNames[n].second - axis) < std::abs(kQualityNames[best].second - axis)) best = n;
  }
  return best;
}

// COCKPIT FOV: DEFAULT (0, the game's 62) and these vertical degrees (game\fov.cpp). Another value
// in the config is shown as a choice of its own.
constexpr int kCockpitFovs[] = {30, 35, 40, 45, 50, 55, 60, 65, 70, 75, 80, 85, 90};
int g_custom_fov = 0;  // that choice's value (under g_mutex)

// POWER UNITS' choices in the row's order and their fm4_power_units values
// (game\power_units.cpp). Another value in the config shows as DEFAULT.
constexpr std::pair<const char*, int> kPowerUnitValues[] = {{"DEFAULT", 0}, {"HP", 1}, {"PS", 3}, {"KW", 2}};

// PEAK BRIGHTNESS and HDR BRIGHTNESS (gpu\hdr_display.cpp): AUTO (0, the display's own),
// then these nits. Windows' SDR content brightness runs from 80 to 480 nits. Another value in the
// config is shown as a choice of its own.
constexpr int kHdrPeaks[] = {400, 600, 800, 1000, 1500, 2000};
constexpr int kHdrPaperWhites[] = {80, 120, 160, 200, 240, 280, 320, 360, 400};
int g_custom_peak = 0, g_custom_paper_white = 0;  // those choices' values (under g_mutex)

// ASPECT RATIO: the choices and the fm4_aspect_ratio values they set (game\aspect.cpp). Another
// value in the config (e.g. "2.39") is shown as a fifth choice of its own.
constexpr std::pair<const char*, const char*> kAspects[] = {
    {"16:9 (Xbox 360)", "16:9"}, {"MATCH DISPLAY", "display"}, {"21:9", "21:9"}, {"32:9", "32:9"}};

std::string g_custom_aspect;  // that fifth choice's value (under g_mutex)

// HUD WIDTH: the choices and the fm4_hud_width values they set (game\aspect.cpp).
constexpr std::pair<const char*, const char*> kHudWidths[] = {{"16:9 (Xbox 360)", "16:9"},
                                                              {"FULL WIDTH", "full"}};

std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

struct Mode {
  int width = 0, height = 0;  // physical pixels
};

std::mutex g_mutex;
rex::ui::WindowedAppContext* g_context = nullptr;
rex::ui::Window* g_window = nullptr;
std::map<std::string, std::string, std::less<>> g_defaults;  // kKeys as fm4.toml sets them
// kKeys as the game started with them (Initialize's end: fm4.toml, fm4.user.toml and a first run's preset), what the
// rows that apply from the next start run with until the next start (StartSnapshot).
std::map<std::string, std::string, std::less<>> g_started;

using Values = std::function<std::string(std::string_view key)>;

std::string Flag(std::string_view name) { return rex::cvar::GetFlagByName(name); }

// (Below, by RenderScaleFor.)
void WindowFrameRows(uint32_t* frame_rows, uint32_t* display_rows, float* display_factor = nullptr);

int ToInt(std::string_view value) {
  int result = 0;
  std::from_chars(value.data(), value.data() + value.size(), result);
  return result;
}

std::string ModeLabel(const Mode& m) { return fmt::format("{} X {}", m.width, m.height); }

// UPSCALING's FSR choices: the versions this GPU can run as the SDK names them, newest first
// (SetFsrVersions; under g_mutex). Empty: one plain AMD FSR choice (the renderer takes the newest).
std::vector<std::string> g_fsr_versions;

std::vector<std::string> FsrVersionList() {
  std::lock_guard lock(g_mutex);
  return g_fsr_versions;
}

// "AMD FSR 3.1" for 3.1.5 (as AMD names its releases); the full version when two share it.
// UPSCALING's DLSS choice: offered when the renderer found a GPU that can run it
// (SetDlss; under g_mutex), labelled with the runtime's version. It follows the FSR choices.
bool g_dlss_offered = false;
std::string g_dlss_version;

bool DlssOffered() {
  std::lock_guard lock(g_mutex);
  return g_dlss_offered;
}

// The name NVIDIA markets the runtime under, not its
// file version (the table, fm4setup::DlssMarketingName,
// shared with FM4ever Setup's DLSS line).
std::string DlssLabel() {
  std::lock_guard lock(g_mutex);
  return fm4setup::DlssLabel(g_dlss_version);
}

// The FSR choices UPSCALING has: one per version, or one plain when the renderer reported none. The
// DLSS choice, when offered, is the one after them: index 1 + this.
int FsrChoiceCount(const std::vector<std::string>& versions) {
  return versions.empty() ? 1 : int(versions.size());
}

std::string FsrLabel(const std::vector<std::string>& versions, size_t i) {
  auto major_minor = [](const std::string& name) {
    const size_t first = name.find('.');
    return first == std::string::npos ? name : name.substr(0, name.find('.', first + 1));
  };
  const std::string label = major_minor(versions[i]);
  for (size_t k = 0; k < versions.size(); ++k) {
    if (k != i && major_minor(versions[k]) == label) return "AMD FSR " + versions[i];
  }
  return "AMD FSR " + label;
}

bool ParseMode(std::string_view text, Mode* mode) {
  const size_t x = text.find_first_of("xX");
  if (x == std::string_view::npos) return false;
  Mode m;
  std::from_chars(text.data(), text.data() + x, m.width);
  std::from_chars(text.data() + x + 1, text.data() + text.size(), m.height);
  if (m.width <= 0 || m.height <= 0) return false;
  *mode = m;
  return true;
}

// The game's window: this process's largest visible top-level window (the SDK's SDL window). Win32
// directly: SDL is linked into both FM4ever.exe and the SDK's runtime, and only the runtime's copy is
// initialized.
#if defined(_WIN32)
HWND GameWindow() {
  struct Search {
    DWORD pid;
    HWND best = nullptr;
    LONGLONG area = 0;
  } search{GetCurrentProcessId()};
  EnumWindows(
      [](HWND hwnd, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        RECT rect;
        if (pid == s->pid && IsWindowVisible(hwnd) && GetWindowRect(hwnd, &rect)) {
          const LONGLONG area = LONGLONG(rect.right - rect.left) * (rect.bottom - rect.top);
          if (area > s->area) {
            s->area = area;
            s->best = hwnd;
          }
        }
        return TRUE;
      },
      LPARAM(&search));
  return search.best;
}

// The display the game shows on: the one its window is on (dragged there, put back there at start
// - window_place.h - or moved there by the `monitor` cvar), else the remembered one, else the
// `monitor` cvar's (1 = first attached display), else the primary one. The window's display matters
// for MATCH DISPLAY, the mode list and HDR: a borderless window on a 16:9 second monitor showed
// 21:9 views letterboxed while the primary was 21:9.
std::wstring DisplayDevice() {
  if (HWND hwnd = GameWindow()) {
    MONITORINFOEXW info = {};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)) {
      return info.szDevice;
    }
  }
  if (std::wstring remembered = fm4::window_place::RememberedDisplay(); !remembered.empty()) {
    return remembered;
  }
  const int monitor = ToInt(Flag("monitor"));
  DISPLAY_DEVICEW device = {};
  device.cb = sizeof(device);
  int attached = 0;
  std::wstring primary;
  for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &device, 0); ++i) {
    if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
    ++attached;
    if (monitor > 0 && attached == monitor) return device.DeviceName;
    if (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) primary = device.DeviceName;
  }
  return primary;
}

// The display's current (desktop) mode: one query, cheap enough for the aspect check.
Mode DesktopMode(const std::wstring& device) {
  DEVMODEW dm = {};
  dm.dmSize = sizeof(dm);
  if (!EnumDisplaySettingsExW(device.empty() ? nullptr : device.c_str(), ENUM_CURRENT_SETTINGS, &dm,
                              0)) {
    return {};
  }
  return {int(dm.dmPelsWidth), int(dm.dmPelsHeight)};
}

// The display's modes of 720 lines or more (the game renders 720p; smaller outputs only lose
// detail), largest first, and its desktop mode.
std::vector<Mode> ListModes(Mode* desktop) {
  const std::wstring device = DisplayDevice();
  const wchar_t* name = device.empty() ? nullptr : device.c_str();
  DEVMODEW dm = {};
  dm.dmSize = sizeof(dm);
  *desktop = DesktopMode(device);
  std::vector<Mode> modes;
  auto add = [&modes](const Mode& m) {
    if (m.height < 720) return;
    if (std::none_of(modes.begin(), modes.end(), [&](const Mode& o) {
          return o.width == m.width && o.height == m.height;
        })) {
      modes.push_back(m);
    }
  };
  for (DWORD i = 0; EnumDisplaySettingsExW(name, i, &dm, 0); ++i) {
    add({int(dm.dmPelsWidth), int(dm.dmPelsHeight)});
  }
  if (desktop->width) add(*desktop);
  std::sort(modes.begin(), modes.end(), [](const Mode& a, const Mode& b) {
    return a.width * a.height != b.width * b.height ? a.width * a.height > b.width * b.height
                                                    : a.width > b.width;
  });
  return modes;
}
#else
// The Linux build: the display from SDL (app\display_sdl.h, read on the UI thread and kept), the same rules as above -
// the window's display, else the remembered one, else the `monitor` cvar's, else the primary one. No native window
// handle: nothing here needs one.
void* GameWindow() { return nullptr; }
std::wstring DisplayDevice() {
  const std::string name = fm4::display_sdl::Current().name;
  return std::wstring(name.begin(), name.end());  // only compared and logged; SDL's names are ASCII in practice
}
Mode DesktopMode(const std::wstring&) {
  const fm4::display_sdl::Mode m = fm4::display_sdl::Current().desktop;
  return {m.width, m.height};
}
std::vector<Mode> ListModes(Mode* desktop) {
  const fm4::display_sdl::Display d = fm4::display_sdl::Current();
  *desktop = {d.desktop.width, d.desktop.height};
  std::vector<Mode> modes;
  for (const fm4::display_sdl::Mode& m : d.modes) {
    if (m.height >= 720) modes.push_back({m.width, m.height});
  }
  return modes;
}
#endif

std::filesystem::path UserConfigPath() {
  const std::string name = Flag("fm4_user_config");
  if (name.empty()) return {};
  const std::filesystem::path path(name);
  return path.is_absolute() ? path : rex::filesystem::GetExecutableFolder() / path;
}

std::string TomlString(std::string_view s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + '"';
}

constexpr const char* kUserConfigHeader =
    "# Your FM4ever settings, saved by the game when you change them in My Profile > Options, and\n"
    "# the window's place when it moves.\n"
    "# They win over fm4.toml's; delete this file to go back to fm4.toml's.\n";

// `key = value` as fm4.user.toml holds it.
std::string KeyLine(std::string_view key, const std::string& value) {
  const bool plain = value == "true" || value == "false" ||
                     (!value.empty() && value.find_first_not_of("-0123456789") == std::string::npos);
  return fmt::format("{} = {}", key, plain ? value : TomlString(value));
}
// The same with the setting's current value.
std::string KeyLine(std::string_view key) { return KeyLine(key, Flag(key)); }

// The key a line of the file sets (empty for comments and blank lines).
std::string_view KeyOf(std::string_view line) {
  const size_t start = line.find_first_not_of(" \t");
  const size_t equals = line.find('=');
  if (start == std::string_view::npos || line[start] == '#' || equals == std::string_view::npos ||
      equals < start) {
    return {};
  }
  std::string_view key = line.substr(start, equals - start);
  return key.substr(0, key.find_last_not_of(" \t") + 1);
}

std::vector<std::string> ReadLines(const std::filesystem::path& path) {
  std::vector<std::string> lines;
  std::ifstream file(path, std::ios::binary);
  for (std::string line; std::getline(file, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
  }
  return lines;
}

// Through a temporary file, so a crash never leaves half a file.
void ReplaceFile(const std::filesystem::path& path, const std::string& text, std::string_view what) {
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    file << text;
    if (!file) {
      REXLOG_ERROR("[settings] cannot write {}", fm4::PathText(temp));
      return;
    }
  }
  std::error_code ec;
  std::filesystem::rename(temp, path, ec);  // replaces an existing file
  if (ec) {
    REXLOG_ERROR("[settings] cannot replace {}: {}", fm4::PathText(path), ec.message());
  } else {
    REXLOG_INFO("[settings] saved {}{}", what, fm4::PathText(path));
  }
}

// UI thread: the keys these settings own, with their current values.
void WriteUserConfig() {
  const std::filesystem::path path = UserConfigPath();
  if (path.empty()) return;
  fm4::window_place::NoteMonitor();
  std::string text = kUserConfigHeader;
  // A key whose setting this build does not have is left out (written as "" it would be refused, and warned about,
  // by a build that has it: the Linux build's four PC GRAPHICS settings).
  for (const char* key : kKeys) {
    if (rex::cvar::GetFlagInfo(key)) text += KeyLine(key) + '\n';
  }
  // Settings put into the file by hand that the pages do not own (e.g. fm4_fov_hood) stay.
  std::string kept;
  for (const std::string& line : ReadLines(path)) {
    const std::string_view key = KeyOf(line);
    const bool owned = std::find(std::begin(kKeys), std::end(kKeys), key) != std::end(kKeys);
    if (key.empty() || (owned && rex::cvar::GetFlagInfo(key)) ||
        std::find(std::begin(kRetiredKeys), std::end(kRetiredKeys), key) != std::end(kRetiredKeys)) {
      continue;
    }
    // A setting this build does not have stays as the file has it, unless the file says nothing ("").
    if (owned && line.find("\"\"") != std::string::npos) continue;
    kept += line + '\n';
  }
  if (!kept.empty()) text += "\n# Not on the settings pages; kept as they were:\n" + kept;
  ReplaceFile(path, text, "");
}

// UI thread: only these keys, with their current values (or the one `values` gives a key); the file's other lines
// stay as they are (settings previewed on a page but not saved are not written). Nothing is written if they have
// not changed.
void WriteUserConfigKeys(std::span<const char* const> keys,
                         const std::map<std::string, std::string, std::less<>>* values = nullptr) {
  const std::filesystem::path path = UserConfigPath();
  if (path.empty()) return;
  const std::vector<std::string> lines = ReadLines(path);
  // Only settings this build has: another's line stays as it is, and none is added as "".
  auto wanted = [&keys](std::string_view key) {
    return !key.empty() && std::find(keys.begin(), keys.end(), key) != keys.end() && rex::cvar::GetFlagInfo(key);
  };
  // Keys not in the file yet go after the last key the pages own (before the hand-written ones).
  size_t insert_at = lines.size();
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string_view key = KeyOf(lines[i]);
    if (!key.empty() && std::find(std::begin(kKeys), std::end(kKeys), key) != std::end(kKeys)) {
      insert_at = i + 1;
    }
  }
  std::vector<const char*> written;
  std::string changed;  // for the log
  auto add = [&](const char* key, const std::string* old_line) {
    std::string line = KeyLine(key);
    if (values) {
      if (const auto given = values->find(std::string_view(key)); given != values->end()) {
        line = KeyLine(key, given->second);
      }
    }
    if (!old_line || *old_line != line) changed += (changed.empty() ? "" : "; ") + line;
    written.push_back(key);
    return line + '\n';
  };
  auto missing = [&] {
    std::string out;
    for (const char* key : keys) {
      if (std::find(written.begin(), written.end(), std::string_view(key)) == written.end() &&
          rex::cvar::GetFlagInfo(key)) {
        out += add(key, nullptr);
      }
    }
    return out;
  };
  std::string text = lines.empty() ? std::string(kUserConfigHeader) : std::string();
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string_view key = KeyOf(lines[i]);
    if (!wanted(key)) {
      text += lines[i] + '\n';
    } else if (std::find(written.begin(), written.end(), key) == written.end()) {
      text += add(*std::find(keys.begin(), keys.end(), key), &lines[i]);
    } else {
      changed += (changed.empty() ? "" : "; ") + std::string("a second ") + std::string(key);
    }
    if (i + 1 == insert_at) text += missing();
  }
  text += missing();
  if (changed.empty()) return;
  ReplaceFile(path, text, changed + " in ");
}

void Set(std::string_view key, std::string_view value) {
  if (Flag(key) == value) return;
  if (!rex::cvar::SetFlagByName(key, value)) {
    REXLOG_ERROR("[settings] {} = {} rejected", key, value);
  } else {
    REXLOG_INFO("[settings] {} = {}", key, value);
  }
}

// PRESET's choices (app\graphics_presets.h): the rows each one sets, DEFAULT being the Xbox
// 360's values. UPSCALING, INTERNAL RESOLUTION and the rows that go with them and LOW LATENCY
// are the player's whatever the preset (resolution is independent of the presets) - but for
// the Linux build's STEAM DECK, the Xbox 360's at the screen's own resolution with no
// upscaler. (COCKPIT FOV, never set by a preset either, left PC GRAPHICS for the HUD page)
#if defined(_WIN32)
constexpr bool kLinuxBuild = false;
#else
constexpr bool kLinuxBuild = true;
#endif

// A preset's row on the pages (kRowCount: none in this build).
Row RowOf(presets::Row row) {
  switch (row) {
    case presets::Row::kUpscaling:
      return kUpscaling;
    case presets::Row::kInternalResolution:
      return kInternalResolution;
    case presets::Row::kAntiAliasing:
      return kAntiAliasing;
    case presets::Row::kTextureFiltering:
      return kTextureFiltering;
    case presets::Row::kCarDetail:
      return kCarDetail;
    case presets::Row::kMotionBlur:
      return kMotionBlur;
    case presets::Row::kSmoothReflections:
      return kSmoothReflections;
    case presets::Row::kSmoothMirror:
      return kSmoothMirror;
    default:
      return kRowCount;
  }
}

std::vector<std::pair<Row, int>> PresetTargets(int preset) {
  std::vector<std::pair<Row, int>> targets;
  for (const presets::Target& t : presets::Targets(preset, kLinuxBuild, ExactScales())) targets.push_back({RowOf(t.row), t.choice});
  return targets;
}

// The preset `choice_of` (a row's choice) adds up to, else CUSTOM; `prefer` when its rows hold (presets::Match).
template <typename ChoiceOf>
int MatchPreset(ChoiceOf choice_of, int prefer = -1) {
  return presets::Match(
      [&](presets::Row row) {
        const Row r = RowOf(row);
        return r == kRowCount ? -1 : choice_of(r);
      },
      kLinuxBuild, ExactScales(), prefer);
}

// The rows, with `current` from `value` (the cvars now, or the defaults).
std::vector<Setting> Build(const Values& value, const std::vector<Mode>& modes, const Mode& desktop) {
  std::vector<Setting> rows(kRowCount);

  Setting& display = rows[kDisplayMode];
  display.label = "DISPLAY MODE";
  display.description =
      "Windowed, borderless fullscreen at the desktop resolution, or exclusive fullscreen at the "
      "resolution below. Your choice applies when you save.";
  display.choices = {"WINDOWED", "BORDERLESS", "FULLSCREEN"};
  display.current = value("fullscreen") != "true" ? 0 : value("fullscreen_exclusive") == "true" ? 2 : 1;

  Setting& resolution = rows[kResolution];
  resolution.label = "DISPLAY RESOLUTION";
  resolution.description =
      "The window's size, or the display mode in exclusive fullscreen. Borderless always uses the "
      "desktop resolution. Your choice applies when you save.";
  Mode chosen = desktop;
  ParseMode(value("fullscreen_mode"), &chosen);
  for (size_t i = 0; i < modes.size(); ++i) {
    resolution.choices.push_back(ModeLabel(modes[i]));
    if (modes[i].width == chosen.width && modes[i].height == chosen.height) {
      resolution.current = int(i);
    }
  }
  if (resolution.choices.empty()) resolution.choices.push_back(ModeLabel({1280, 720}));

  Setting& aspect = rows[kAspectRatio];
  aspect.label = "ASPECT RATIO";
  aspect.description =
      "The shape of the races and menus. MATCH DISPLAY fills your screen: more at the sides on a "
      "wider screen, more above and below on a taller one such as 16:10. 16:9 (Xbox 360) is the "
      "original view. Your choice applies when you save.";
  const std::string aspect_value = Lower(value("fm4_aspect_ratio"));
  aspect.current = -1;
  for (size_t i = 0; i < std::size(kAspects); ++i) {
    aspect.choices.push_back(kAspects[i].first);
    if (aspect_value == kAspects[i].second) aspect.current = int(i);
  }
  if (aspect_value.empty() || aspect_value == "off" || aspect_value == "default") {
    aspect.current = 0;
  } else if (aspect_value == "match display") {
    aspect.current = 1;
  } else if (aspect.current < 0) {
    std::string custom = aspect_value;
    for (char& c : custom) c = char(std::toupper(static_cast<unsigned char>(c)));
    aspect.choices.push_back(custom);
    aspect.current = int(std::size(kAspects));
    std::lock_guard lock(g_mutex);
    g_custom_aspect = aspect_value;
  }

  Setting& hud = rows[kHudWidth];
  hud.label = "HUD WIDTH";
  hud.description =
      "Where the race HUD sits on a wide or tall screen. FULL WIDTH moves it out to the screen's edges; "
      "16:9 (Xbox 360 default) keeps it centered.";
  const std::string hud_value = Lower(value("fm4_hud_width"));
  hud.current = 1;  // full width, also for a ratio such as 21:9 set in the config
  for (size_t i = 0; i < std::size(kHudWidths); ++i) {
    hud.choices.push_back(kHudWidths[i].first);
    if (hud_value == kHudWidths[i].second) hud.current = int(i);
  }

  // fm4_renderer_upscaler: AMD FSR or NVIDIA DLSS instead of the game's MSAA. They
  // upscale the 3D scene from BASE RESOLUTION (at FULL they only anti-alias: AMD's "native AA",
  // NVIDIA's DLAA). Choice 0 = OFF, then one per FSR version this GPU can run
  // (fm4_renderer_fsr_version), oldest first: the newest is stored as "" (it follows a newer SDK or
  // GPU), an older one by its name. A version not offered shows as the newest, which is what runs.
  // Then, only on a GeForce RTX with the player's own nvngx_dlss.dll that passed the renderer's
  // startup probe, NVIDIA DLSS (fm4_renderer_upscaler 2) with its version; a 2 in a
  // config from another PC shows as FSR, which is what runs there. The scene's tiling is set up
  // when a race or menu scene loads, so turning it on or off takes effect from the next one; a FSR
  // version change at once.
  Setting& upscaling = rows[kUpscaling];
  upscaling.label = "UPSCALING";
  // DLSS needs the player's own NVIDIA file: the description says where it comes from,
  // as the choice is not listed without it.
#if defined(_WIN32)
  upscaling.description =
      "AMD FSR or NVIDIA DLSS draws the 3D scene at BASE RESOLUTION and scales it up to your "
      "display, with far smoother edges than the Xbox 360's MSAA. The newest FSR version, listed "
      "last, looks best. DLSS needs a GeForce RTX card and NVIDIA's DLSS file, added in FM4ever "
      "Setup. Your choice applies when you save; changing between OFF, FSR and DLSS takes full "
      "effect from the next race.";
#else
  // Linux: one FSR version; DLSS with the player's own NVIDIA file, as on Windows.
  upscaling.description =
      "AMD FSR or NVIDIA DLSS draws the 3D scene at BASE RESOLUTION and scales it up to your "
      "display, with far smoother edges than the Xbox 360's MSAA. DLSS needs a GeForce RTX card and "
      "NVIDIA's DLSS file, added in FM4ever Setup. Your choice applies when you save; changing "
      "between OFF, FSR and DLSS takes full effect from the next race.";
#endif
  // The FSR versions oldest first, so the AMD choices run from worst to best;
  // FsrVersionList() is newest first, so menu position p is version n - p.
  const std::vector<std::string> fsr_versions = FsrVersionList();
  upscaling.choices = {"OFF"};
  for (size_t i = fsr_versions.size(); i-- > 0;) {
    upscaling.choices.push_back(FsrLabel(fsr_versions, i));
  }
  if (fsr_versions.empty()) upscaling.choices.push_back("AMD FSR");
  const bool dlss_offered = DlssOffered();
  if (dlss_offered) upscaling.choices.push_back(DlssLabel());
  upscaling.current = 0;
  if (const int upscaler = ToInt(value("fm4_renderer_upscaler")); upscaler == 2 && dlss_offered) {
    upscaling.current = 1 + FsrChoiceCount(fsr_versions);
  } else if (upscaler != 0) {
    const std::string version = value("fm4_renderer_fsr_version");
    const auto at = std::find(fsr_versions.begin(), fsr_versions.end(), version);
    // Not found (the default "" included) is the newest: the last FSR choice.
    upscaling.current = at == fsr_versions.end()
                            ? FsrChoiceCount(fsr_versions)
                            : int(fsr_versions.size()) - int(at - fsr_versions.begin());
  }

  // fm4_renderer_resolution_scale: the size the whole picture is made at, HUD included, before the
  // presenter fits it to the display. Hidden with FSR, which uses the display's (HiddenRows).
  Setting& render = rows[kInternalResolution];
  render.label = "INTERNAL RESOLUTION";
  render.description =
      "The resolution the game is drawn at. MATCH DISPLAY follows your screen; DEFAULT matches the "
      "Xbox 360. Higher is sharper but needs a faster graphics card.";
  // On a screen wider than 16:9 the sizes are the ones really drawn: whole numbers of columns per
  // guest column, the frame then brought to the screen's shape (RenderScaleFor).
  // (With ExactScales MATCH DISPLAY draws the screen's own size: nothing to add.)
  if (const RenderScale match = RenderScaleFor(0); match.x != match.y && !ExactScales()) {
    int window_width = 0, window_height = 0;
    if (g_window) {
      window_width = int(g_window->GetActualPhysicalWidth());
      window_height = int(g_window->GetActualPhysicalHeight());
    }
    if (window_width && window_height) {
      render.description += fmt::format(
          " On this screen MATCH DISPLAY draws {} and shows it at {}.",
          ModeLabel({int(match.x.Host(1280)), int(match.y.Host(720))}),
          ModeLabel({window_width, window_height}));
    }
  }
  // The size changes at SAVE; the scene's MSAA that goes with it (AA (MSAA) DEFAULT has none from 4K internal up,
  // game\scene_tiling.cpp) is chosen when a race or replay loads, as for AA (MSAA) and UPSCALING (the
  // cars' drawing is recorded with the MSAA of their load, so the scene on screen cannot switch).
  render.description += " Your choice applies when you save; anti-aliasing adjusts to it from the next race.";
  // In a window under ASPECT RATIO MATCH DISPLAY the sizes count for the full screen's height and the
  // window draws its share: the choices keep their names, the help says what the saved one
  // draws here.
  uint32_t frame_rows = 0, display_rows = 0;
  WindowFrameRows(&frame_rows, &display_rows);
  if (ExactScales() && frame_rows && display_rows) {
    const int saved = ToInt(value("fm4_renderer_resolution_scale"));
    const RenderScale named = SettingRenderScale(saved), drawn = RenderScaleFor(saved);
    if (saved >= 2 && saved <= kInternalResolutionMax && !(named == drawn)) {
      render.description += fmt::format(" Sizes are for the full screen; in this window, {} draws {}.",
                                        ModeLabel({int(named.x.Host(1280)), int(named.y.Host(720))}),
                                        ModeLabel({int(drawn.x.Host(1280)), int(drawn.y.Host(720))}));
    } else {
      render.description += " Sizes are for the full screen; a window draws less.";
    }
  }
  // The choices in InternalResolutionOrder's order: MATCH DISPLAY, DEFAULT, then the sizes smallest first
  // (with the exact scales 1080 and 1800 rows among them, saved as 5 and 6).
  for (const int setting : InternalResolutionOrder(ExactScales())) {
    if (setting == 0) {
      render.choices.push_back("MATCH DISPLAY");
    } else if (setting == 1) {
      render.choices.push_back("DEFAULT");  // 1280 X 720, as on the console
    } else {
      const RenderScale scale = SettingRenderScale(setting);
      render.choices.push_back(ModeLabel({int(scale.x.Host(1280)), int(scale.y.Host(720))}));
    }
  }
  render.current = InternalResolutionChoice(ToInt(value("fm4_renderer_resolution_scale")), ExactScales());

  // fm4_renderer_fsr_scene_scale: with FSR (the internal resolution then follows the
  // display, scale N) the 3D scene is drawn at 1280x720 times a scale below N and FSR scales it up;
  // FULL (0) draws it at N. Only the scales that work here are offered (a stored one that does not
  // shows as FULL, which is what it does). Shown with FSR only (HiddenRows). Applied at SAVE
  // (AppliesOnSave).
  Setting& scene = rows[kBaseResolution];
  scene.label = "BASE RESOLUTION";
  scene.description =
      "The resolution FSR or DLSS draws the 3D scene at before scaling it up to your display. DLAA and "
      "NATIVE AA draw it at full size and only smooth edges; lower is faster but softer. The "
      "percentage is the share of the full picture's width and height drawn, as upscalers count it. "
      "The HUD stays sharp. Your choice applies when you save.";
  const RenderScale full_scale = RenderScaleFor(0);
  // With ExactScales the step (fm4_renderer_base_resolution; never chosen: the one the earlier setting
  // maps to, SceneSetting).
  const int exact_step = ExactScales() ? ToInt(value("fm4_renderer_base_resolution")) : -1;
  const int scene_value = !ExactScales() ? std::clamp(ToInt(value("fm4_renderer_fsr_scene_scale")), 0, 3)
                          : exact_step >= 0 ? std::min(exact_step, kExactSteps)
                                            : SceneSetting();
  const std::vector<int> scene_scales = SceneScales();
  if (ExactScales()) {
    // The steps at the screen's shape: their size in pixels.
    scene.description =
        "The resolution FSR or DLSS draws the 3D scene at before scaling it up to your display. DLAA and "
        "NATIVE AA draw it at full size and only smooth edges; lower is faster but softer. The HUD stays "
        "sharp. Your choice applies when you save.";
  }
  int previous_name = -1;
  for (size_t i = 0; i < scene_scales.size(); ++i) {
    const int s = scene_scales[i];
    if (!s) {
      // The full size by the upscaler's own name for it.
      scene.choices.push_back(ToInt(value("fm4_renderer_upscaler")) == 2 ? "DLAA (100%)" : "NATIVE AA (100%)");
    } else if (ExactScales()) {
      constexpr const char* kExactNames[] = {"", "ULTRA QUALITY", "QUALITY", "BALANCED", "PERFORMANCE",
                                                "ULTRA PERFORMANCE"};
      const RenderScale raster = SceneRasterFor(s, full_scale);
      scene.choices.push_back(fmt::format("{} ({})", kExactNames[s],
                                          ModeLabel({int(raster.x.Host(1280)), int(raster.y.Host(720))})));
    } else {
      // A quality name and the share of the full raster per side, as DLSS and FSR count it (the square
      // root of the pixel share): no pixel size, as the rasters are whole multiples of
      // 1280 X 720 per axis and read as 16:9 sizes on a wider display.
      const RenderScale raster = SceneRasterFor(s, full_scale);
      // (The pixel share as an exact fraction: its float is float(part) / float(whole) for whole
      // rasters, the quotient of two exact integers rounded once either way.)
      const renderer::exec::Ratio share = (raster.x * raster.y) / (full_scale.x * full_scale.y);
      int name = QualityName(share.value());
      // Two choices never share a name: a smaller raster that comes out as the same one takes the
      // next name down (the percentages differ in any case).
      name = std::min(std::max(name, previous_name + 1), int(std::size(kQualityNames)) - 1);
      previous_name = name;
      scene.choices.push_back(fmt::format("{} ({}%)", kQualityNames[name].first,
                                          std::lround(100.0 * std::sqrt(share.value_d()))));
    }
    if (s == scene_value) scene.current = int(i);
  }

  // fm4_renderer_fsr_sharpness: FSR's own sharpening; choice i = level i (OFF, then
  // 0.25, 0.5, 0.8 - gpu\shadow_capture.cpp FsrSharpness). Shown with FSR only (HiddenRows).
  // Applies at once.
  Setting& sharpness = rows[kSharpness];
  sharpness.label = "SHARPNESS";
  sharpness.description =
      "FSR's own sharpening, for a crisper 3D scene after upscaling; most useful at the lower base "
      "resolutions. OFF leaves FSR's image as it is. Not shown with DLSS, which has none.";
  sharpness.choices = {"OFF", "LOW", "MEDIUM", "HIGH"};
  sharpness.current = std::clamp(ToInt(value("fm4_renderer_fsr_sharpness")), 0, 3);

  // fm4_scene_msaa (game\scene_tiling.cpp): the game's MSAA with UPSCALING OFF. Choice i
  // = kMsaaModes[i]. Hidden with an upscaler (HiddenRows). From the next race or menu scene.
  Setting& msaa = rows[kAntiAliasing];
  msaa.label = "AA (MSAA)";
  msaa.description =
      "Smooths jagged edges. DEFAULT is the Xbox 360's (2X in races, 4X in replays), left out from "
      "3840 X 2160 up to save speed. 2X and 4X apply at any resolution. OFF runs fastest. From the "
      "next race.";
  msaa.choices = {"OFF", "DEFAULT", "2X", "4X"};
  msaa.current = 1;
  for (size_t i = 0; i < std::size(kMsaaModes); ++i) {
    if (value("fm4_scene_msaa") == kMsaaModes[i]) msaa.current = int(i);
  }

  Setting& filtering = rows[kTextureFiltering];
  filtering.label = "ANISOTROPIC FILTERING";
  filtering.description =
      "Anisotropic filtering keeps roads and terrain sharp at a distance. DEFAULT matches the Xbox "
      "360 presentation.";
  filtering.choices = {"DEFAULT", "2X", "4X", "8X", "16X"};
  const uint32_t anisotropy = uint32_t(std::max(0, ToInt(value("fm4_renderer_anisotropic_filtering"))));
  filtering.current = anisotropy < 2 ? 0 : std::min(4, std::bit_width(anisotropy) - 1);

  // fm4_car_detail (game\car_detail.cpp): choice i = level i.
  Setting& detail = rows[kCarDetail];
  detail.label = "CAR DETAIL";
  detail.description =
      "DEFAULT matches the Xbox 360. PLAYER MAX always shows your car at its best. HIGH and "
      "MAXIMUM also do so for the other cars, from the next race.";
  detail.choices = {"DEFAULT", "PLAYER MAX", "HIGH", "MAXIMUM"};
  detail.current = std::clamp(ToInt(value("fm4_car_detail")), 0, 3);

  // fm4_motion_blur (gpu\shadow_capture.cpp, gpu\motion_blur_rules.h): the game's own motion blurs, the
  // road's by speed and the whole picture's, which only the replay, intro and menu cameras use. Applies at once.
  Setting& blur = rows[kMotionBlur];
  blur.label = "MOTION BLUR";
  blur.description =
      "Blurs the road at speed in races, and the whole picture in replays. Photo mode has its own shutter speed. ON "
      "matches the Xbox 360 presentation.";
  blur.choices = {"OFF", "RACES ONLY", "REPLAYS ONLY", "ON"};
  blur.current = int(motion_blur::ChoiceOf(value("fm4_motion_blur")));

  // fm4_smooth_reflections (game\reflection_rate.cpp): read at each draw of the cars'
  // reflection cube, so it applies at once. ON draws all six faces every rendered
  // frame; OFF is the Xbox 360's three a frame. (The name was motion interpolation's
  // row earlier; it was ENHANCEMENTS row 9 until the player moved it here)
  Setting& reflections = rows[kSmoothReflections];
  reflections.label = "SMOOTH REFLECTIONS";
  reflections.description =
      "The reflections on the cars are redrawn in full every frame. The Xbox 360 redrew half of "
      "them each frame. Costs a little GPU time.";
  reflections.choices = {"OFF", "ON"};
  reflections.current = value("fm4_smooth_reflections") == "true" ? 1 : 0;

  // fm4_smooth_mirror (game\reflection_rate.cpp): read every frame. ON draws the
  // rear-view mirror every frame in the races whose scenario sets HalfRateMirror (12 and 16 cars),
  // as in the other races; OFF leaves the game's own rule there. Other races draw it every frame
  // either way. (ENHANCEMENTS row 10 earlier.)
  Setting& mirror = rows[kSmoothMirror];
  mirror.label = "SMOOTH MIRROR";
  mirror.description =
      "In races of 12 or more cars, the rear-view mirror is redrawn every frame, as in smaller "
      "races. Costs some frame rate.";
  mirror.choices = {"OFF", "ON"};
  mirror.current = value("fm4_smooth_mirror") == "true" ? 1 : 0;

  // COCKPIT FOV: the HUD page's row (Page::kHud; PC GRAPHICS's earlier).
  Setting& fov = rows[kCockpitFov];
  fov.label = "COCKPIT FOV";
  fov.description =
      "Vertical field of view of the cockpit camera, in degrees. DEFAULT is the game's 62. Higher "
      "shows more of the cabin and the road.";
  // Choice 0 = DEFAULT, choice i = kCockpitFovs[i - 1].
  const int fov_value = std::clamp(ToInt(value("fm4_fov_cockpit")), 0, 120);
  fov.choices.push_back("DEFAULT");
  fov.current = 0;
  for (size_t i = 0; i < std::size(kCockpitFovs); ++i) {
    fov.choices.push_back(std::to_string(kCockpitFovs[i]));
    if (fov_value == kCockpitFovs[i]) fov.current = int(i + 1);
  }
  if (fov_value > 0 && fov.current == 0) {
    fov.choices.push_back(std::to_string(std::max(fov_value, 20)));
    fov.current = int(std::size(kCockpitFovs) + 1);
    std::lock_guard lock(g_mutex);
    g_custom_fov = fov_value;
  }

  // POWER UNITS (game\power_units.cpp): fm4_power_units 0 DEFAULT (the game's own), 1 HP, 2 KW, 3 PS (metric
  // hp, added after KW, so a saved KW stays 2), under every UNITS choice; shown in kPowerUnitValues' order. The HUD
  // page's second row; applies at once. "ENGLISH" and "METRIC" are the game's own UNITS values.
  Setting& power = rows[kPowerUnits];
  power.label = "POWER UNITS";
  power.description =
      "Unit for engine power. DEFAULT follows UNITS: KW in METRIC, HP in ENGLISH. PS is metric horsepower. Torque "
      "and weight still follow UNITS.";
  const int power_value = ToInt(value("fm4_power_units"));
  power.current = 0;
  for (size_t i = 0; i < std::size(kPowerUnitValues); ++i) {
    power.choices.push_back(kPowerUnitValues[i].first);
    if (power_value == kPowerUnitValues[i].second) power.current = int(i);
  }

  // fm4_perf_overlay (gpu\frame_timing.cpp); PRESENT is the host's present rate.
  Setting& perf = rows[kPerfOverlay];
  perf.label = "PERFORMANCE OVERLAY";
  perf.description =
      "Shows the frame rate, frame times, render resolution and frame rate cap in the top-right "
      "corner.";
  perf.choices = {"OFF", "ON"};
  perf.current = value("fm4_perf_overlay") == "true" ? 1 : 0;

  // d3d12_present_vsync (SDK patches 41 and 43): ON (true, the default) shows each game frame from
  // the display's next refresh - with G-SYNC / FreeSync the display follows the game's frames (FRAME
  // RATE; UNLIMITED stops at the refresh with it ON); OFF presents at once with tearing allowed.
  // Applies at the next present. (Was "VARIABLE REFRESH RATE", ON meaning VSync off)
  Setting& vsync = rows[kVSync];
  vsync.label = "VSYNC";
  vsync.description =
      "Keep ON for G-SYNC and FreeSync displays too: they follow the game's frames either way. OFF "
      "shows each frame at once, for the lowest latency on other displays, with tearing.";
  vsync.choices = {"OFF", "ON"};
  vsync.current = value("d3d12_present_vsync") == "false" ? 0 : 1;

  // fm4_frame_rate: the render thread's interval (gpu\render_rate.cpp) and the
  // game loop's rate (game\loop_rate.cpp). DEFAULT is the Xbox 360 (races 60, the rest 30); 60
  // draws every game frame; 120 and UNLIMITED run the game itself faster in menus and races
  // (replays 60, photo mode on the vblank). Applies at once.
  Setting& rate = rows[kFrameRate];
  rate.label = "FRAME RATE";
  rate.description =
      "DEFAULT is the Xbox 360: races 60, menus and replays 30. 60 runs everything at 60. 120 and "
      "UNLIMITED run menus and races faster; UNLIMITED stops at your display's rate with VSYNC ON.";
  {
    const int frame_rate = ToInt(value("fm4_frame_rate"));
    rate.current = -1;
    for (size_t i = 0; i < std::size(kFrameRates); ++i) {
      rate.choices.push_back(kFrameRates[i].first);
      if (frame_rate == kFrameRates[i].second) rate.current = int(i);
    }
    if (rate.current < 0) {
      rate.choices.push_back(std::to_string(frame_rate));
      rate.current = int(std::size(kFrameRates));
      std::lock_guard lock(g_mutex);
      g_custom_frame_rate = frame_rate;
    }
  }

  // fm4_hdr (gpu\hdr_display.cpp): HDR10 output, only on an HDR display with HDR on -
  // Windows HDR, with Direct3D 12 or with Vulkan where its surface offers HDR10; on Linux
  // where the Vulkan surface offers HDR10 (gamescope with its HDR output on: a Steam Deck OLED in Game
  // Mode with HDR on). Elsewhere the row has one value saying so, and the setting stays as it is for
  // when it can apply. Applies at once.
  Setting& hdr = rows[kHdr];
  hdr.label = "HDR";
  if (fm4::gpu::HdrAvailable()) {
#if defined(_WIN32)
    hdr.description =
        "Brighter highlights on your HDR display: the sun, lights and reflections. The HUD and "
        "menus keep Windows' SDR content brightness.";
#else
    hdr.description =
        "Brighter highlights on your HDR screen: the sun, lights and reflections. The HUD and menus "
        "keep the HDR BRIGHTNESS below.";
#endif
    hdr.choices = {"OFF", "ON"};
    hdr.current = value("fm4_hdr") == "true" ? 1 : 0;
  } else {
#if defined(_WIN32)
    // On an HDR display with Windows HDR on whose Vulkan surface offers no HDR10 swap chain (a driver
    // that does not): the way to HDR is the other API.
    hdr.description =
        fm4::gpu::HdrPresenterVulkan() && fm4::gpu::CurrentHdrDisplay().hdr_on
            ? "Needs DIRECT3D 12 on this display: choose it in PC GRAPHICS, GRAPHICS API, then restart "
              "the game."
            : "Needs an HDR display with Use HDR turned on in Windows' display settings (this "
              "display has it off, or cannot do HDR).";
#else
    // The Vulkan surface offers no HDR10: an SDR screen (the Steam Deck LCD), HDR off, or a desktop
    // (X11 and XWayland offer none). Gamescope decides when the game's window is made: a restart.
    hdr.description =
        "Needs an HDR screen with HDR on. On a Steam Deck OLED: in Game Mode, turn on Enable HDR in "
        "Settings, Display, then restart the game.";
#endif
    hdr.choices = {"UNAVAILABLE"};
    hdr.current = 0;
  }

  // fm4_hdr_peak / fm4_hdr_paper_white: right under HDR, shown while it is ON (HiddenRows). Choice
  // 0 = AUTO, with what it is on this display now; choice i = the list's value i - 1; a value of
  // the config's own last. Apply at once.
  auto nits_row = [&value](Setting& row, const char* key, std::span<const int> steps, float automatic,
                           int* custom) {
    const int stored = std::max(0, ToInt(value(key)));
    row.choices.push_back(fmt::format("AUTO ({:.0f} NITS)", automatic));
    row.current = 0;
    for (size_t i = 0; i < steps.size(); ++i) {
      row.choices.push_back(fmt::format("{} NITS", steps[i]));
      if (stored == steps[i]) row.current = int(i + 1);
    }
    if (stored > 0 && row.current == 0) {
      row.choices.push_back(fmt::format("{} NITS", stored));
      row.current = int(steps.size() + 1);
      std::lock_guard lock(g_mutex);
      *custom = stored;
    }
  };
  Setting& peak = rows[kHdrPeak];
  peak.label = "PEAK BRIGHTNESS";
#if defined(_WIN32)
  peak.description =
      "How bright the highlights get: the sun, lights and reflections. AUTO is the peak your "
      "display reports.";
#else
  // Linux reports no peak: AUTO is 1000 nits, a Steam Deck OLED's HDR peak.
  peak.description =
      "How bright the highlights get: the sun, lights and reflections. AUTO suits a Steam Deck "
      "OLED's screen.";
#endif
  nits_row(peak, "fm4_hdr_peak", kHdrPeaks, fm4::gpu::HdrAutoPeakNits(), &g_custom_peak);

  Setting& paper_white = rows[kHdrPaperWhite];
  paper_white.label = "HDR BRIGHTNESS";
#if defined(_WIN32)
  paper_white.description =
      "How bright the menus, the HUD and the picture's mid-tones are. AUTO is Windows' SDR content "
      "brightness.";
#else
  paper_white.description = "How bright the menus, the HUD and the picture's mid-tones are.";
#endif
  nits_row(paper_white, "fm4_hdr_paper_white", kHdrPaperWhites, fm4::gpu::HdrAutoPaperWhiteNits(),
           &g_custom_paper_white);

  // fm4_frame_generation (gpu\framegen.cpp): frame generation in races and replays -
  // NVIDIA DLSS's while UPSCALING is NVIDIA DLSS on a card and driver that can run it, with the
  // player's NVIDIA files; AMD FSR's while UPSCALING is AMD FSR (any GPU). Where it cannot, its place shows FRAME GENERATION with one value and the reason
  // (HiddenRows picks the row as UPSCALING changes); the setting is kept for when it can. Applies at
  // once (the swap chain is made again; generation itself only in races and replays).
  // The UNAVAILABLE row's reason follows the saved upscaler: none, FSR's or DLSS's own.
  // (Linux: neither row is shown, HiddenRows)
  std::string framegen_why = "Frame generation runs with upscaling: choose AMD FSR or NVIDIA DLSS in UPSCALING above.";
#if FM4_HAS_STREAMLINE
  {
    const int upscaler = std::clamp(ToInt(value("fm4_renderer_upscaler")), 0, 2);
    std::string why;
    if (upscaler == 1 &&
        !fm4::framegen::FrameGenerationOffered(fm4::framegen::Upscaler::kFsr, &why)) {
      framegen_why = why;
    } else if (upscaler == 2 &&
               !fm4::framegen::FrameGenerationOffered(fm4::framegen::Upscaler::kDlss, &why)) {
      framegen_why = why;
    }
  }
#endif
  Setting& framegen = rows[kFrameGeneration];
  framegen.label = "FRAME GENERATION";
  framegen.description =
      "In races and replays, a generated frame between each two the game draws (NVIDIA DLSS or AMD FSR, "
      "the one UPSCALING uses), for smoother motion on a high refresh rate display. Adds a little "
      "input latency.";
  framegen.choices = {"OFF", "ON"};
  framegen.current = value("fm4_frame_generation") == "true" ? 1 : 0;
#if FM4_HAS_STREAMLINE
  // ON, but it could not start (gpu\framegen.cpp: not asked for again until the setting changes).
  if (framegen.current == 1 && fm4::framegen::StartFailed()) {
    framegen.description =
        "Frame generation couldn't start on this PC, so the game runs without it. To try again, turn it "
        "OFF and save, then turn it ON.";
  }
#endif
  Setting& framegen_unavailable = rows[kFrameGenerationUnavailable];
  framegen_unavailable.label = "FRAME GENERATION";
  framegen_unavailable.description = framegen_why;
  framegen_unavailable.choices = {"UNAVAILABLE"};
  framegen_unavailable.current = 0;

  // fm4_low_latency (gpu\low_latency.h): NVIDIA's low latency mode on a GeForce -
  // Reflex through Streamline on Direct3D 12, the driver's VK_NV_low_latency2 on Vulkan (Windows and
  // Linux); hidden elsewhere (HiddenRows). ON keeps the game from queueing frames ahead of the
  // graphics card; BOOST also keeps the card's clocks up. Frame generation turns it on while it runs
  // in any case (Windows' Direct3D 12 only: the Linux text leaves it out). Applies at once on
  // Direct3D 12; on Vulkan the swap chain is made again (a frame not shown).
  Setting& latency = rows[kLowLatency];
  latency.label = "LOW LATENCY";
  latency.description =
      kLinuxBuild ? "Lowers the delay between your input and the screen on a GeForce card. BOOST also "
                    "keeps the card's clocks up, using more power."
                  : "Lowers the delay between your input and the screen on a GeForce card. BOOST also "
                    "keeps the card's clocks up, using more power. Frame generation turns it on while "
                    "it runs.";
  latency.choices = {"OFF", "ON", "ON + BOOST"};
  latency.current = std::clamp(ToInt(value("fm4_low_latency")), 0, 2);

  // GRAPHICS API: the SDK plugin's gpu_backend, read when the game starts -
  // Direct3D 12 ("any" or "d3d12", the default) or Vulkan (the native renderer on its Vulkan
  // backend, presenting through the SDK's). Shown only in a build with both (HiddenRows). On
  // Vulkan frame generation is not there yet (its row says unavailable), and FSR 3.1 is the one
  // upscaler; HDR is.
  Setting& api = rows[kGraphicsApi];
  api.label = "GRAPHICS API";
  api.description =
      std::string("DIRECT3D 12 suits most PCs. VULKAN is for testing: no frame generation, and AMD FSR is its "
                  "only upscaling.") +
      kRestartRequired;
  api.choices = {"DIRECT3D 12", "VULKAN"};
  api.current = value("gpu_backend") == "vulkan" ? 1 : 0;

  // RUN BENCHMARK (game\benchmark.cpp): no setting; A (SAVE) on it saves the page and
  // starts the benchmark replay (pc_settings_menu.cpp). One value: the spinner has nothing to move.
  Setting& benchmark = rows[kRunBenchmark];
  benchmark.label = "RUN BENCHMARK";
  benchmark.description =
      PadWord("Press A to save and play a 70 second replay with a full grid, then see your frame rate. "
              "B stops it. Your career and replays are not changed.");
  benchmark.choices = {PadWord("PRESS A")};

  // PRESET: what the rows above add up to, the choice last picked (fm4_graphics_preset) while
  // its rows hold: a Linux page whose rows both STEAM DECK and DEFAULT hold reads the one picked.
  Setting& preset = rows[kPreset];
  preset.label = "PRESET";
#if defined(_WIN32)
  preset.description =
      "Sets the detail rows in one go; resolution and upscaling stay as you set them. DEFAULT is the "
      "Xbox 360's, LOW is for weaker PCs, ULTRA and EXTREME for stronger graphics cards. Changing a detail "
      "row yourself shows CUSTOM.";
#else
  preset.description =
      "Sets the detail rows in one go. DEFAULT is the Xbox 360's, LOW is for weaker PCs, ULTRA and EXTREME for "
      "stronger graphics cards; these keep your resolution and upscaling. STEAM DECK is the Xbox 360's at the Deck's "
      "full screen resolution. Changing a detail row yourself shows CUSTOM.";
#endif
  for (std::string_view name : presets::Names(kLinuxBuild)) preset.choices.emplace_back(name);
  preset.current = MatchPreset([&rows](Row row) { return rows[row].current; },
                               presets::SavedChoice(value(presets::kSavedKey), kLinuxBuild));
  return rows;
}

// A nits row's choice as its cvar's value (see Build): 0 = AUTO; -1 = none.
int NitsChoice(int choice, std::span<const int> steps, int custom) {
  if (choice == 0) return 0;
  if (choice > 0 && size_t(choice) <= steps.size()) return steps[size_t(choice) - 1];
  if (size_t(choice) == steps.size() + 1 && custom > 0) return custom;
  return -1;
}

// UI thread.
void Apply(size_t row, int choice) {
  switch (row) {
    case kDisplayMode:
      if (choice == 0) {
        Set("fullscreen", "false");
      } else {
        // Exclusive first: it also picks the display mode of a window that is already fullscreen.
        Set("fullscreen_exclusive", choice == 2 ? "true" : "false");
        Set("fullscreen", "true");
      }
      break;
    case kResolution: {
      Mode desktop;
      const std::vector<Mode> modes = ListModes(&desktop);
      if (choice < 0 || size_t(choice) >= modes.size()) return;
      const Mode mode = modes[size_t(choice)];
      // Windowed: the window's size (in logical pixels; applied when it next is windowed).
      // Exclusive fullscreen: the display mode. Borderless always shows the desktop mode.
      if (g_window) {
        Set("window_width", std::to_string(g_window->SizeToLogical(uint32_t(mode.width))));
        Set("window_height", std::to_string(g_window->SizeToLogical(uint32_t(mode.height))));
      }
      Set("fullscreen_mode", fmt::format("{}x{}", mode.width, mode.height));
      break;
    }
    case kAspectRatio:
      if (choice >= 0 && size_t(choice) < std::size(kAspects)) {
        Set("fm4_aspect_ratio", kAspects[size_t(choice)].second);
      } else if (size_t(choice) == std::size(kAspects)) {
        std::string custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_aspect;
        }
        if (!custom.empty()) Set("fm4_aspect_ratio", custom);
      }
      break;
    case kPreset:
      // The row's own rows are set by the menu (pc_settings_menu.cpp FollowPreset); only the choice is kept here.
      if (const std::string_view name = presets::SavedName(choice, kLinuxBuild); !name.empty()) {
        Set(presets::kSavedKey, name);
      }
      break;
    case kHudWidth:
      if (choice >= 0 && size_t(choice) < std::size(kHudWidths)) {
        Set("fm4_hud_width", kHudWidths[size_t(choice)].second);
      }
      break;
    case kInternalResolution:
      if (const std::vector<int> order = InternalResolutionOrder(ExactScales());
          choice >= 0 && size_t(choice) < order.size()) {
        Set("fm4_renderer_resolution_scale", std::to_string(order[size_t(choice)]));
      }
      break;
    case kUpscaling:
      if (choice >= 1) {
        const std::vector<std::string> versions = FsrVersionList();
        if (choice > FsrChoiceCount(versions)) {
          Set("fm4_renderer_upscaler", "2");  // DLSS (the last choice, when offered)
          break;
        }
        // The version first: turning FSR on then starts the one chosen. The choices are oldest
        // first (Build), so choice c is versions[n - c]; the newest is stored as "".
        const int at = int(versions.size()) - choice;
        Set("fm4_renderer_fsr_version",
            at >= 1 && at < int(versions.size()) ? versions[size_t(at)] : "");
      }
      Set("fm4_renderer_upscaler", choice >= 1 ? "1" : "0");
      break;
    case kBaseResolution:
      if (const std::vector<int> scales = SceneScales();
          choice >= 0 && size_t(choice) < scales.size()) {
        Set(ExactScales() ? "fm4_renderer_base_resolution" : "fm4_renderer_fsr_scene_scale",
            std::to_string(scales[size_t(choice)]));
      }
      break;
    case kSharpness:
      Set("fm4_renderer_fsr_sharpness", std::to_string(std::clamp(choice, 0, 3)));
      break;
    case kAntiAliasing:
      Set("fm4_scene_msaa", kMsaaModes[std::clamp(choice, 0, int(std::size(kMsaaModes)) - 1)]);
      break;
    case kTextureFiltering:
      Set("fm4_renderer_anisotropic_filtering",
          std::to_string(kAnisotropy[std::clamp(choice, 0, int(std::size(kAnisotropy)) - 1)]));
      break;
    case kCarDetail:
      Set("fm4_car_detail", std::to_string(std::clamp(choice, 0, 3)));
      break;
    case kMotionBlur:
      Set("fm4_motion_blur", motion_blur::ValueOf(motion_blur::Choice(std::clamp(choice, 0, motion_blur::kChoices - 1))));
      break;
    case kSmoothReflections:
      Set("fm4_smooth_reflections", choice == 1 ? "true" : "false");
      break;
    case kSmoothMirror:
      Set("fm4_smooth_mirror", choice == 1 ? "true" : "false");
      break;
    case kCockpitFov:
      if (choice == 0) {
        Set("fm4_fov_cockpit", "0");
      } else if (choice > 0 && size_t(choice) <= std::size(kCockpitFovs)) {
        Set("fm4_fov_cockpit", std::to_string(kCockpitFovs[size_t(choice) - 1]));
      } else if (size_t(choice) == std::size(kCockpitFovs) + 1) {
        int custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_fov;
        }
        if (custom > 0) Set("fm4_fov_cockpit", std::to_string(custom));
      }
      break;
    case kPowerUnits:
      if (choice >= 0 && size_t(choice) < std::size(kPowerUnitValues)) {
        Set("fm4_power_units", std::to_string(kPowerUnitValues[size_t(choice)].second));
      }
      break;
    case kPerfOverlay:
      Set("fm4_perf_overlay", choice == 1 ? "true" : "false");
      break;
    case kVSync:
      Set("d3d12_present_vsync", choice == 1 ? "true" : "false");
      break;
    case kFrameRate:
      if (choice >= 0 && size_t(choice) < std::size(kFrameRates)) {
        Set("fm4_frame_rate", std::to_string(kFrameRates[size_t(choice)].second));
      } else if (size_t(choice) == std::size(kFrameRates)) {
        int custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_frame_rate;
        }
        if (custom > 0) Set("fm4_frame_rate", std::to_string(custom));
      }
      break;
    case kHdr:
      // UNAVAILABLE (one value) leaves the setting alone.
      if (fm4::gpu::HdrAvailable()) Set("fm4_hdr", choice == 1 ? "true" : "false");
      break;
    case kFrameGeneration:
      Set("fm4_frame_generation", choice == 1 ? "true" : "false");
      break;
    case kFrameGenerationUnavailable:
      break;  // UNAVAILABLE (one value) leaves the setting alone
    case kLowLatency:
      Set("fm4_low_latency", std::to_string(std::clamp(choice, 0, 2)));
      break;
    case kGraphicsApi:
      Set("gpu_backend", choice == 1 ? "vulkan" : "d3d12");
      break;
    case kHdrPeak:
    case kHdrPaperWhite: {
      const bool is_peak = row == kHdrPeak;
      int custom;
      {
        std::lock_guard lock(g_mutex);
        custom = is_peak ? g_custom_peak : g_custom_paper_white;
      }
      const int nits = is_peak ? NitsChoice(choice, kHdrPeaks, custom)
                               : NitsChoice(choice, kHdrPaperWhites, custom);
      if (nits >= 0) Set(is_peak ? "fm4_hdr_peak" : "fm4_hdr_paper_white", std::to_string(nits));
      break;
    }
    default:
      break;
  }
}

// 1234567 -> "1,234,567" (the game's own credit figures).
std::string Thousands(int value) {
  std::string digits = std::to_string(value), out;
  for (size_t i = 0; i < digits.size(); ++i) {
    if (i && (digits.size() - i) % 3 == 0) out += ',';
    out += digits[i];
  }
  return out;
}

// The ENHANCEMENTS rows, with `current` from `value` (the cvars now, or the defaults). The wording
// is the recomp's own until the player's. Built in the order the rows were
// added; the page shows them in EnhancementRow's order.
std::vector<Setting> BuildEnhancements(const Values& value) {
  std::vector<Setting> rows(kEnhancementCount);

  // fm4_credits_floor (game\enhancements.cpp): the game is shown at least the floor and
  // purchases below it are free; the profile and its save keep the real balance plus winnings, so
  // OFF shows that balance again.
  Setting& money = rows[kInfiniteMoney];
  money.label = "INFINITE MONEY";
  money.description =
      "Cars and upgrades are free and your credits show 999,999,999. Race winnings still count, "
      "and turning this OFF shows your own balance again.";
  money.choices = {"OFF", "ON"};
  const int floor = std::clamp(ToInt(value("fm4_credits_floor")), 0, kInfiniteCredits);
  money.current = floor >= kInfiniteCredits ? 1 : 0;
  if (floor > 0 && floor < kInfiniteCredits) {
    money.choices.push_back(Thousands(floor) + " CR");
    money.current = 2;
    std::lock_guard lock(g_mutex);
    g_custom_credits = floor;
  }

  // fm4_garage_limit (game\garage.cpp): read at every garage check; the parts budget
  // follows at 100 parts per car. Lowering it keeps the cars and their bought parts (the
  // budget is never taken below what the save holds), and a garage above the limit counts
  // as full: buying is refused and reward cars are paid as credits. With more cars than the
  // lowest choice, the description says how many, before the limit is lowered under them.
  Setting& garage = rows[kGarageLimit];
  garage.label = "GARAGE LIMIT";
  garage.description =
      "The most cars your garage holds (550 on the Xbox 360). Lowering it later keeps your cars and "
      "parts, but a garage over the limit can't take more cars.";
  if (const int32_t cars = fm4::garage::CarsInGarage(); cars > kGarageLimits[0]) {
    garage.description = "The most cars your garage holds (550 on the Xbox 360). Your garage has " +
                         Thousands(cars) +
                         " cars: below that you keep them all, but can't buy cars, and prize cars are paid "
                         "in credits.";
  }
  const int limit = ToInt(value("fm4_garage_limit"));
  garage.current = -1;
  for (size_t i = 0; i < std::size(kGarageLimits); ++i) {
    garage.choices.push_back(i == 0 ? "550 (Xbox 360)" : std::to_string(kGarageLimits[i]));
    if (limit == kGarageLimits[i]) garage.current = int(i);
  }
  if (garage.current < 0) {
    if (limit > kGarageLimits[0]) {
      garage.choices.push_back(std::to_string(limit));
      garage.current = int(std::size(kGarageLimits));
      std::lock_guard lock(g_mutex);
      g_custom_garage = limit;
    } else {
      garage.current = 0;
    }
  }

  // fm4_unlock_all_events (game\event_unlock.cpp): applied when the Event List is built.
  Setting& events = rows[kUnlockAllEvents];
  events.label = "UNLOCK ALL EVENTS";
  events.description =
      "Every career event can be entered, whatever your driver level. Rewards and career progress "
      "work as usual.";
  events.choices = {"OFF", "ON"};
  events.current = value("fm4_unlock_all_events") == "true" ? 1 : 0;

  // fm4_photo_free_camera (game\photo_camera.cpp): read every frame of photo mode.
  Setting& photo = rows[kPhotoCamera];
  photo.label = "PHOTO CAMERA";
  photo.description =
      "FREE lets the photo camera go anywhere, through cars and walls and into the cockpit, which "
      "is drawn in full. STANDARD keeps the Xbox 360's limits.";
  photo.choices = {"STANDARD", "FREE"};
  photo.current = value("fm4_photo_free_camera") == "true" ? 1 : 0;

  // fm4_real_wheels (game\wheel_blur.cpp, gpu\shadow_capture.cpp): the game keeps the 3D
  // rim at every speed, and the renderer draws a spinning one as a motion blur - in races and
  // replays only. A rendering enhancement; its OFF is the Xbox 360's flat rim pictures,
  // the original code path.
  Setting& wheels = rows[kRealWheels];
  wheels.label = "REAL WHEELS";
  wheels.description =
      "In races and replays, wheels keep their 3D rims at speed, motion-blurred as they spin, in "
      "place of the Xbox 360's flat rim pictures. Costs a little GPU time.";
  wheels.choices = {"OFF", "ON"};
  wheels.current = value("fm4_real_wheels") == "true" ? 1 : 0;

  // fm4_extreme_camera (game\extreme_camera.cpp): read at every press of Y. ON by the
  // choice (a camera next to the game's own); OFF is the Xbox 360: no Y binding, no legend.
  Setting& extreme = rows[kExtremeCamera];
  extreme.label = "EXTREME CAMERA";
  extreme.description =
      "Y flies a free camera in the car views of the dealership and garage and in the career "
      "home. Y or B gives the game's camera back.";
  extreme.choices = {"OFF", "ON"};
  extreme.current = value("fm4_extreme_camera") == "false" ? 0 : 1;

  // fm4_mute_intro_movies (game\movie_skip.cpp): read when each movie starts, so it
  // applies from the next start (the logos play before the menus can be reached). ON = the Xbox
  // 360's logo sound. (The old row 7, 60 FPS OUTSIDE RACES, is PC DISPLAY > FRAME RATE.)
  Setting& logo_sound = rows[kOpeningLogoSound];
  logo_sound.label = "OPENING LOGO SOUND";
  logo_sound.description =
      std::string("OFF silences the Turn 10, Microsoft and Dolby logos at start. They still play, and the title "
                  "screen has sound.") +
      kRestartRequired;
  logo_sound.choices = {"ON", "OFF"};
  logo_sound.current = value("fm4_mute_intro_movies") == "true" ? 1 : 0;

  // fm4_skip_opening_screens (game\title_skip.cpp): read once as the game starts, so it
  // applies from the next start. OFF = the Xbox 360's warning, logos and title screen.
  Setting& skip = rows[kSkipLogosAndTitle];
  skip.label = "SKIP LOGOS AND TITLE";
  skip.description =
      std::string("ON starts on the mode select, with no logos or title screen. A new profile still gets its "
                  "opening race.") +
      kRestartRequired;
  skip.choices = {"OFF", "ON"};
  skip.current = value("fm4_skip_opening_screens") == "true" ? 1 : 0;

  // fm4_mute_achievements (app\achievement_toast.cpp): read at each unlock. ON shows no
  // pop-up and plays no sound; the unlock is recorded as ever (My Profile > ACHIEVEMENTS lists it).
  Setting& mute = rows[kMuteAchievements];
  mute.label = "MUTE ACHIEVEMENTS";
  mute.description =
      "ON hides the pop-up and its sound when you earn an achievement. Achievements still unlock and "
      "show on My Profile's ACHIEVEMENTS page.";
  mute.choices = {"OFF", "ON"};
  mute.current = value("fm4_mute_achievements") == "true" ? 1 : 0;

  // fm4_ported_track_races (fm4_app.cpp InstallBuiltinContent): read once as the game
  // starts, so it applies from the next start. ON by the choice; OFF is the
  // Xbox 360's Event List. The save's results are never touched either way.
  Setting& ported = rows[kPortedTrackRaces];
  ported.label = "PORTED TRACKS IN EVENT LIST";  // (was PORTED TRACK RACES)
  ported.description =
      std::string("ON adds races on the ported tracks to some career events. Your results are kept when it is "
                  "OFF.") +
      kRestartRequired;
  ported.choices = {"OFF", "ON"};
  ported.current = value("fm4_ported_track_races") == "false" ? 0 : 1;

  // fm4_grid_size (game\grid_size.cpp): read when a race is set up,
  // so a change applies from the next race. Above 12: Quick Race races that many cars and every career Laps Race
  // as many more than its own as Quick Race gains (the rule), at the game's 12-car look
  // (crowds, damage, live reflections), which costs frame rate where the pack and crowds are in view (Le Mans'
  // grid with 16: 117 -> 96 frames/s on the player's PC, research 8.4). 12 = the Xbox 360's fields.
  Setting& grid = rows[kGridSize];
  grid.label = "GRID SIZE";
  grid.description =
      "Cars in Quick Race (12 on the Xbox 360). Career lap races get the same number of extra cars. More cars "
      "lower frame rate on crowded tracks.";
  grid.choices = {"12 (DEFAULT)", "13", "14", "15", "16 (MAX)"};
  const int grid_cars = fm4::grid_size::FieldCars(ToInt(value("fm4_grid_size")));
  grid.current = grid_cars == 0 ? 0 : grid_cars - 12;

  // fm4_prerace_vignette (gpu\shadow_capture.cpp, Executor::set_vignette): the heavy
  // darkened screen edges of the camera shots before a race starts (behind the PRE-RACE menu and the
  // intro after START RACE, world modes 0 and 1). OFF draws those frames' composite without it,
  // nothing else changed; replays, races, photo mode and the menus keep theirs. Applies at once. ON
  // = the Xbox 360.
  Setting& vignette = rows[kVignette];
  vignette.label = "PRE-RACE VIGNETTE";
  vignette.description =
      "Darkens the corners of the camera shots before a race starts. ON matches the Xbox 360.";
  vignette.choices = {"OFF", "ON"};
  vignette.current = value("fm4_prerace_vignette") == "false" ? 0 : 1;

  // fm4_source_game_labels (game\port_labels.cpp): read as each car tile is filled, so a car list opened
  // after SAVE shows it. ON by the choice; OFF is the Xbox 360's tiles.
  Setting& labels = rows[kSourceGameLabels];
  labels.label = "SOURCE GAME LABELS";
  labels.description =
      "Ported cars show the game they come from (FM3, FH, FH2, F&F, FM2023) at the top of their picture in the "
      "car lists.";
  labels.choices = {"OFF", "ON"};
  labels.current = value("fm4_source_game_labels") == "false" ? 0 : 1;

  return rows;
}

// UI thread.
void ApplyEnhancement(size_t row, int choice) {
  switch (row) {
    case kInfiniteMoney:
      if (choice == 0) {
        Set("fm4_credits_floor", "0");
      } else if (choice == 1) {
        Set("fm4_credits_floor", std::to_string(kInfiniteCredits));
      } else if (choice == 2) {
        int custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_credits;
        }
        if (custom > 0) Set("fm4_credits_floor", std::to_string(custom));
      }
      break;
    case kGarageLimit:
      if (choice >= 0 && size_t(choice) < std::size(kGarageLimits)) {
        Set("fm4_garage_limit", std::to_string(kGarageLimits[size_t(choice)]));
      } else if (size_t(choice) == std::size(kGarageLimits)) {
        int custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_garage;
        }
        if (custom > 0) Set("fm4_garage_limit", std::to_string(custom));
      }
      break;
    case kUnlockAllEvents:
      Set("fm4_unlock_all_events", choice == 1 ? "true" : "false");
      break;
    case kPhotoCamera:
      Set("fm4_photo_free_camera", choice == 1 ? "true" : "false");
      break;
    case kRealWheels:
      Set("fm4_real_wheels", choice == 1 ? "true" : "false");
      break;
    case kExtremeCamera:
      Set("fm4_extreme_camera", choice == 1 ? "true" : "false");
      break;
    case kOpeningLogoSound:
      Set("fm4_mute_intro_movies", choice == 1 ? "true" : "false");
      break;
    case kSkipLogosAndTitle:
      Set("fm4_skip_opening_screens", choice == 1 ? "true" : "false");
      break;
    case kMuteAchievements:
      Set("fm4_mute_achievements", choice == 1 ? "true" : "false");
      break;
    case kPortedTrackRaces:
      Set("fm4_ported_track_races", choice == 1 ? "true" : "false");
      break;
    case kGridSize:
      if (choice >= 0 && choice <= 4) Set("fm4_grid_size", std::to_string(12 + choice));
      break;
    case kVignette:
      Set("fm4_prerace_vignette", choice == 1 ? "true" : "false");
      break;
    case kSourceGameLabels:
      Set("fm4_source_game_labels", choice == 1 ? "true" : "false");
      break;
    default:
      break;
  }
}

// The GAMEPLAY rows, with `current` from `value` (the cvars now, or
// the defaults). Every row but WORLD TOUR LENGTH is read once as the game starts (fm4_app.cpp InstallBuiltinContent
// writes the rules' package then), so each applies from the next start and its description ends in kRestartRequired;
// WORLD TOUR LENGTH is read by its hooks at every World Tour lap read (game\gameplay_rules.cpp), so it applies at once
// and has no such line. The first value of each is FM4 as it is.
std::vector<Setting> BuildGameplay(const Values& value) {
  std::vector<Setting> rows(kGameplayCount);
  auto on_off = [&value](Setting& row, const char* label, const char* description, const char* other,
                         const char* key) {
    row.label = label;
    row.description = std::string(description) + kRestartRequired;
    row.choices = {"ORIGINAL", other};
    row.current = value(key) == "true" ? 1 : 0;
  };
  auto percent = [&value](Setting& row, const char* label, const char* description,
                          std::span<const std::pair<const char*, int>> choices, const char* key,
                          bool restart = true) {
    row.label = label;
    row.description = restart ? std::string(description) + kRestartRequired : std::string(description);
    const int setting = ToInt(value(key));
    row.current = 0;
    for (size_t i = 0; i < choices.size(); ++i) {
      row.choices.push_back(choices[i].first);
      if (setting == choices[i].second) row.current = int(i);
    }
  };
  on_off(rows[kFuelTanks], "FUEL TANKS",
         "REALISTIC gives cars real-size fuel tanks, about a quarter of the original, so fuel runs low sooner.",
         "REALISTIC", "fm4_rule_fuel_tanks");
  on_off(rows[kTireWear], "TIRE WEAR",
         "REALISTIC makes tires wear about eight times faster, closer to real tires. Drag tires are unchanged.",
         "REALISTIC", "fm4_rule_tire_wear");
  on_off(rows[kTireGrip], "TIRE GRIP",
         "MORE gives every tire 10% more grip and drag tires much more launch grip. AI cars get it too.", "MORE",
         "fm4_rule_tire_grip");
  on_off(rows[kCountersteer], "COUNTERSTEER",
         "QUICK steers against a slide faster and turns in slightly slower, so slides are easier to catch.", "QUICK",
         "fm4_rule_countersteer");
  percent(rows[kPrizeMoney], "PRIZE MONEY", "HALF or DOUBLE changes the credits and XP every race pays.",
          kPrizeMoneys, "fm4_rule_prize_money");
  percent(rows[kEventLength], "EVENT LENGTH",
          "Adds laps to Event List races. One-lap races stay one lap. World Tour has its own row.", kEventLengths,
          "fm4_rule_event_length");
  percent(rows[kWorldTourLength], "WORLD TOUR LENGTH",
          "Adds laps to World Tour races. One-lap races stay one lap.",
          kEventLengths, "fm4_rule_world_tour_length", false);
  Setting& rewards = rows[kLevelRewardCars];
  rewards.label = "LEVEL REWARD CARS";
  rewards.description =
      std::string("OFF gives no car when you reach a new driver level. Cars you already have stay.") + kRestartRequired;
  rewards.choices = {"ON", "OFF"};
  rewards.current = value("fm4_rule_level_reward_cars") == "false" ? 1 : 0;
  percent(rows[kAiDrivers], "AI DRIVER BEHAVIOR",
          "Works in career and Quick Race. TO THE END: no AI driver is held back below your difficulty, and World Tour "
          "rivals never get easier after a race. HARDER also makes every AI driver faster and "
          "their cars stronger. UNBEATABLE also makes every AI driver race at Pro level and more aggressively, and they "
          "no longer slow down when far ahead of you.",
          kAiDriverChoices, "fm4_rule_ai_drivers");
  return rows;
}

// UI thread.
void ApplyGameplay(size_t row, int choice) {
  auto pick = [choice](std::span<const std::pair<const char*, int>> choices, const char* key) {
    if (choice >= 0 && size_t(choice) < choices.size()) Set(key, std::to_string(choices[size_t(choice)].second));
  };
  switch (row) {
    case kFuelTanks:
      Set("fm4_rule_fuel_tanks", choice == 1 ? "true" : "false");
      break;
    case kTireWear:
      Set("fm4_rule_tire_wear", choice == 1 ? "true" : "false");
      break;
    case kTireGrip:
      Set("fm4_rule_tire_grip", choice == 1 ? "true" : "false");
      break;
    case kCountersteer:
      Set("fm4_rule_countersteer", choice == 1 ? "true" : "false");
      break;
    case kPrizeMoney:
      pick(kPrizeMoneys, "fm4_rule_prize_money");
      break;
    case kEventLength:
      pick(kEventLengths, "fm4_rule_event_length");
      break;
    case kWorldTourLength:
      pick(kEventLengths, "fm4_rule_world_tour_length");
      break;
    case kLevelRewardCars:
      Set("fm4_rule_level_reward_cars", choice == 1 ? "false" : "true");
      break;
    case kAiDrivers:
      pick(kAiDriverChoices, "fm4_rule_ai_drivers");
      break;
    default:
      break;
  }
}

// The DIAGNOSTICS rows, with `current` from
// `value` (the cvars now, or the defaults).
std::vector<Setting> BuildDiagnostics(const Values& value) {
  std::vector<Setting> rows(kDiagnosticCount);

  // log_level (the SDK's; its change callback re-levels every logger at once, so it applies live).
  Setting& log = rows[kDiagnosticLog];
  log.label = "DIAGNOSTIC LOG";
  log.description =
      "A log file on this PC; nothing is sent. Turn it on to report a bug. FULL names your graphics "
      "card and displays; OFF writes no file.";
  const std::string level = Lower(value("log_level"));
  log.current = -1;
  for (size_t i = 0; i < std::size(kLogLevels); ++i) {
    log.choices.push_back(kLogLevels[i].first);
    if (level == kLogLevels[i].second) log.current = int(i);
  }
  if (level == "err") log.current = 1;
  if (log.current < 0) {
    std::string custom = level.empty() ? std::string("INFO") : level;
    for (char& c : custom) c = char(std::toupper(static_cast<unsigned char>(c)));
    log.choices.push_back(custom);
    log.current = int(std::size(kLogLevels));
    std::lock_guard lock(g_mutex);
    g_custom_log_level = level;
  }

  // DELETE LOGS AND REPORTS: no setting; A (SAVE) on it saves the page and deletes
  // (pc_settings_menu.cpp, DeleteLogsAndReports). One value: the spinner has nothing to move.
  Setting& erase = rows[kDeleteLogs];
#if FM4EVER_DEV_TOOLS
  erase.label = "DELETE LOGS AND REPORTS";
  erase.description =
      PadWord("Press A to save and delete the logs, crash reports and F10 / Shift+F10 captures in the "
              "logs folder. Screenshots and saves stay.");
#else
  // No separate reports in the end-user build: a crash's report goes into the log.
  erase.label = "DELETE LOGS";
  erase.description =
      PadWord("Press A to save and delete FM4ever's log files from the logs folder. Screenshots, saves "
              "and benchmark results stay.");
#endif
  {
    std::lock_guard lock(g_mutex);
    if (!g_deleted_note.empty()) erase.description += " " + g_deleted_note;
  }
  erase.choices = {PadWord("PRESS A")};
  return rows;
}

// UI thread.
void ApplyDiagnostic(size_t row, int choice) {
  switch (row) {
    case kDiagnosticLog:
      if (choice >= 0 && size_t(choice) < std::size(kLogLevels)) {
        Set("log_level", kLogLevels[size_t(choice)].second);
      } else if (size_t(choice) == std::size(kLogLevels)) {
        std::string custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_log_level;
        }
        if (!custom.empty()) Set("log_level", custom);
      }
      break;
    default:
      break;  // DELETE LOGS AND REPORTS acts at SAVE, not as a value
  }
}

// The CONTROLLER page's added rows (app\pad_style.h), with `current` from `value`.
std::vector<Setting> BuildController(const Values& value) {
  std::vector<Setting> rows(kControllerCount);
  // fm4_button_prompts: read by the renderer's prompt swap and the port's own prompts at once.
  Setting& prompts = rows[kButtonPrompts];
  prompts.label = "BUTTON PROMPTS";
  prompts.description =
      "Which buttons the game shows. AUTO follows the controller or keyboard you used last; XBOX, "
      "PLAYSTATION, NINTENDO or KEYBOARD always shows that style.";
  const std::string chosen = Lower(value("fm4_button_prompts"));
  prompts.current = 0;
  for (size_t i = 0; i < std::size(kPromptStyles); ++i) {
    prompts.choices.push_back(kPromptStyles[i].first);
    if (chosen == kPromptStyles[i].second) prompts.current = int(i);
  }
  // fm4_swap_ab: the SDK's input layer swaps the two buttons of Nintendo-style pads before the game
  // reads them (pad_style.cpp).
  Setting& swap = rows[kSwapAB];
  swap.label = "SWAP A / B";
  swap.description =
      "ON makes the right-hand face button confirm and the bottom one go back, as on a Nintendo "
      "Switch.";
  swap.choices = {"OFF", "ON"};
  swap.current = value("fm4_swap_ab") == "true" ? 1 : 0;
  // The DualSense rows (game\pad_effects.cpp): OFF is the Xbox 360's (no such controller
  // there); they act only on a DualSense, only while driving, and show only while one is in use
  // (HiddenRows).
  const auto choice_of = [&value](std::string_view key, int count) {
    const int v = ToInt(value(key));
    return v >= 0 && v < count ? v : 0;
  };
  Setting& throttle = rows[kDualSenseThrottle];
  throttle.label = "DUALSENSE THROTTLE";
  throttle.description =
      "With a DualSense: a light, steady weight on the throttle trigger. The settings make it "
      "lighter or heavier.";
  throttle.choices.assign(std::begin(kTriggerStrengths), std::end(kTriggerStrengths));
  throttle.current = choice_of("fm4_dualsense_throttle", 4);
  Setting& feel = rows[kDualSenseThrottleFeel];
  feel.label = "DUALSENSE THROTTLE FEEL";
  feel.description =
      "STEADY keeps the throttle's weight the same. ROAD FEEL adds a light buzz under your finger "
      "when a wheel runs over a kerb, grass, gravel or cobbles.";
  feel.choices = {"STEADY", "ROAD FEEL"};
  feel.current = choice_of("fm4_dualsense_throttle_feel", 2);
  Setting& brake = rows[kDualSenseBrake];
  brake.label = "DUALSENSE BRAKE";
  brake.description =
      "With a DualSense: the brake trigger moves freely for most of its pull, then firms up at the "
      "end. The settings make that lighter or heavier.";
  brake.choices.assign(std::begin(kTriggerStrengths), std::end(kTriggerStrengths));
  brake.current = choice_of("fm4_dualsense_brake", 4);
  Setting& abs = rows[kDualSenseAbs];
  abs.label = "DUALSENSE ABS PULSE";
  abs.description =
      "With a DualSense: the brake trigger pulses while ABS works. With ABS off, it buzzes when a "
      "wheel locks.";
  abs.choices = {"OFF", "LOW", "MEDIUM"};
  abs.current = choice_of("fm4_dualsense_abs_pulse", 3);
  Setting& lights = rows[kDualSenseLights];
  lights.label = "DUALSENSE LIGHT EFFECTS";
  lights.description =
      "With a DualSense: while you drive, the light bar is a shift light: green, orange as the revs "
      "near the redline, flashing red at it.";
  lights.choices = {"OFF", "ON"};
  lights.current = value("fm4_dualsense_lights") == "true" ? 1 : 0;
  // TRIGGER RUMBLE (game\pad_effects.cpp): OFF is the Xbox 360's (its pad had no trigger
  // motors); shown only while the controller in use has them (HiddenRows).
  Setting& trigger = rows[kTriggerRumble];
  trigger.label = "TRIGGER RUMBLE";
  trigger.description =
      "With an Xbox One or Series controller: the brake trigger pulses when ABS works and buzzes when "
      "a wheel locks; the throttle trigger buzzes when the wheels spin. The settings make it lighter "
      "or stronger.";
  trigger.choices.assign(std::begin(kTriggerStrengths), std::end(kTriggerStrengths));
  trigger.current = choice_of("fm4_trigger_rumble", 4);
  return rows;
}

// UI thread.
void ApplyController(size_t row, int choice) {
  switch (row) {
    case kButtonPrompts:
      if (choice >= 0 && size_t(choice) < std::size(kPromptStyles)) {
        Set("fm4_button_prompts", kPromptStyles[size_t(choice)].second);
      }
      break;
    case kSwapAB:
      Set("fm4_swap_ab", choice == 1 ? "true" : "false");
      break;
    case kDualSenseThrottle:
      if (choice >= 0 && choice < 4) Set("fm4_dualsense_throttle", std::to_string(choice));
      break;
    case kDualSenseThrottleFeel:
      if (choice >= 0 && choice < 2) Set("fm4_dualsense_throttle_feel", std::to_string(choice));
      break;
    case kDualSenseBrake:
      if (choice >= 0 && choice < 4) Set("fm4_dualsense_brake", std::to_string(choice));
      break;
    case kDualSenseAbs:
      if (choice >= 0 && choice < 3) Set("fm4_dualsense_abs_pulse", std::to_string(choice));
      break;
    case kDualSenseLights:
      Set("fm4_dualsense_lights", choice == 1 ? "true" : "false");
      break;
    case kTriggerRumble:
      if (choice >= 0 && choice < 4) Set("fm4_trigger_rumble", std::to_string(choice));
      break;
    default:
      break;
  }
}

// The KEYBOARD + MOUSE page (app\keyboard_input.cpp), with `current` from `value`.
std::vector<Setting> BuildControls(const Values& value) {
  std::vector<Setting> rows(kControlsCount);
  // KEY BINDINGS: A opens the bindings screen over the page (app\keybind_dialog.h).
  // No setting of its own: its value says how many actions are off the layout's keys, read from the bindings as
  // they are (the screen saves them itself); pc_settings_menu.cpp keeps the shown text on it while the page is up.
  Setting& bindings = rows[kKeyBindings];
  bindings.label = "KEY BINDINGS";
  bindings.description = "Choose the key for every action: driving, menus and cameras. Up to three keys each.";
  // MOUSE LOOK's description names the race's mouse camera key: the right mouse button unless rebound.
  std::string camera_key;
  // One value, so the spinner has nothing to step to (and the page's scene hides its arrows, game\kbm_keyboard.cpp);
  // pc_settings_menu.cpp rewrites its text as the count changes.
  {
    namespace kp = fm4::keyboard_pad;
    kp::Overrides overrides;
    for (kp::Group g : {kp::Group::kMenus, kp::Group::kRace, kp::Group::kCameras}) {
      kp::ParseOverrides(g, value(kp::CvarName(g)), &overrides);
    }
    const kp::Layout key_layout = ToInt(value("fm4_keyboard_layout")) == 1 ? kp::Layout::kNoNumpad : kp::Layout::kNumpad;
    const kp::BindingSet set(std::move(overrides));
    bindings.choices = {KeyBindingsValue(kp::ChangedCount(set, key_layout))};
    const kp::KeyList& keys = set.Keys(kp::Group::kRace, key_layout, kp::kRaceMouseCamera);
    if (keys.count) {
      switch (keys.keys[0]) {
        case kp::key::kLeftMouse: camera_key = "the left mouse button"; break;
        case kp::key::kRightMouse: camera_key = "the right mouse button"; break;
        case kp::key::kMiddleMouse: camera_key = "the middle mouse button"; break;
        default: camera_key = fm4::key_prompts::WordOf(keys.keys[0], false); break;
      }
    }
  }
  Setting& layout = rows[kKeyboardLayout];
  layout.label = "KEYBOARD LAYOUT";
  layout.description =
      "Keys for driving. WASD + NUMPAD: the numpad has the handbrake, gears, clutch and look keys. NO NUMPAD: "
      "Space handbrake, Page Down / Page Up gears, Shift clutch, the arrows look around.";
  layout.choices.assign(std::begin(kKeyboardLayouts), std::end(kKeyboardLayouts));
  layout.current = ToInt(value("fm4_keyboard_layout")) == 1 ? 1 : 0;
  Setting& speed = rows[kSpeedSteering];
  speed.label = "SPEED-SENSITIVE STEERING";
  speed.description =
      "With the keys or the mouse, the car steers less at high speed, so a tap doesn't throw it off the road.";
  speed.choices.assign(std::begin(kSpeedSteerings), std::end(kSpeedSteerings));
  speed.current = std::clamp(ToInt(value("fm4_speed_steering")), 0, 3);
  Setting& look = rows[kMouseLook];
  look.label = "MOUSE LOOK";
  look.description =
      camera_key.empty()
          ? "The mouse turns the camera in photo mode, the Extreme Camera and Autovista. In a race too, once MOUSE "
            "CAMERA has a key in KEY BINDINGS."
          : "The mouse turns the camera in photo mode, the Extreme Camera and Autovista. In a race, hold " + camera_key +
                " and move the mouse to look around the car.";
  look.choices = {"OFF", "ON"};
  look.current = value("fm4_mouse_look") == "false" ? 0 : 1;
  Setting& sensitivity = rows[kMouseSensitivity];
  sensitivity.label = "MOUSE SENSITIVITY";
  sensitivity.description = "How fast the mouse turns the camera.";
  const double chosen = std::strtod(std::string(value("fm4_mouse_sensitivity")).c_str(), nullptr);
  sensitivity.current = -1;
  for (size_t i = 0; i < std::size(kMouseSensitivities); ++i) {
    sensitivity.choices.push_back(fmt::format("{:.2f}", kMouseSensitivities[i]));
    if (std::abs(chosen - kMouseSensitivities[i]) < 1e-6) sensitivity.current = int(i);
  }
  if (sensitivity.current < 0) {
    sensitivity.choices.push_back(fmt::format("{:.2f}", chosen));
    sensitivity.current = int(std::size(kMouseSensitivities));
    std::lock_guard lock(g_mutex);
    g_custom_mouse_sensitivity = chosen;
  }
  Setting& steering = rows[kMouseSteering];
  steering.label = "MOUSE STEERING";
  steering.description =
      "The mouse steers in a race and springs back to the middle. The steering keys win while you hold them.";
  steering.choices = {"OFF", "ON"};
  steering.current = value("fm4_mouse_steering") == "true" ? 1 : 0;
  return rows;
}

// UI thread.
void ApplyControls(size_t row, int choice) {
  switch (row) {
    case kKeyboardLayout:
      Set("fm4_keyboard_layout", choice == 1 ? "1" : "0");
      break;
    case kSpeedSteering:
      if (choice >= 0 && choice < 4) Set("fm4_speed_steering", std::to_string(choice));
      break;
    case kMouseLook:
      Set("fm4_mouse_look", choice == 1 ? "true" : "false");
      break;
    case kMouseSensitivity:
      if (choice >= 0 && size_t(choice) < std::size(kMouseSensitivities)) {
        Set("fm4_mouse_sensitivity", fmt::format("{}", kMouseSensitivities[size_t(choice)]));
      } else if (size_t(choice) == std::size(kMouseSensitivities)) {
        double custom;
        {
          std::lock_guard lock(g_mutex);
          custom = g_custom_mouse_sensitivity;
        }
        if (custom > 0.0) Set("fm4_mouse_sensitivity", fmt::format("{}", custom));
      }
      break;
    case kMouseSteering:
      Set("fm4_mouse_steering", choice == 1 ? "true" : "false");
      break;
    default:
      break;
  }
}

std::vector<Setting> BuildPage(Page page, const Values& value, const std::vector<Mode>& modes,
                               const Mode& desktop) {
  if (page == Page::kControls) return BuildControls(value);
  if (page == Page::kEnhancements) return BuildEnhancements(value);
  if (page == Page::kGameplay) return BuildGameplay(value);
  if (page == Page::kDiagnostics) return BuildDiagnostics(value);
  if (page == Page::kController) return BuildController(value);
  const std::vector<Setting> all = Build(value, modes, desktop);
  std::vector<Setting> rows;
  for (Row row : PageRows(page)) rows.push_back(all[row]);
  return rows;
}

// Row `row` of the page (its position on the page).
void ApplyPage(Page page, size_t row, int choice) {
  if (page == Page::kControls) {
    ApplyControls(row, choice);
  } else if (page == Page::kEnhancements) {
    ApplyEnhancement(row, choice);
  } else if (page == Page::kGameplay) {
    ApplyGameplay(row, choice);
  } else if (page == Page::kDiagnostics) {
    ApplyDiagnostic(row, choice);
  } else if (page == Page::kController) {
    ApplyController(row, choice);
  } else if (const std::span<const Row> rows = PageRows(page); row < rows.size()) {
    Apply(rows[row], choice);
  }
}

size_t PageRowCount(Page page) {
  if (page == Page::kControls) return kControlsCount;
  if (page == Page::kEnhancements) return kEnhancementCount;
  if (page == Page::kGameplay) return kGameplayCount;
  if (page == Page::kDiagnostics) return kDiagnosticCount;
  if (page == Page::kController) return kControllerCount;
  return PageRows(page).size();
}

// fm4_debug_pc_settings: a thread previews each change at its time, as a spinner move does
// (pc_settings_menu.cpp PollRows), so a scripted run exercises the rows' Apply path.
void StartDebugScript() {
  const std::string script = REXCVAR_GET(fm4_debug_pc_settings);
  if (script.empty()) return;
  struct Change {
    double seconds;
    int row, choice;  // row from 1
    Page page = Page::kDisplay;
  };
  static constexpr const char* kPrefix[] = {"D", "G", "E", "L", "C", "H", "K", "R"};  // by Page
  std::vector<Change> changes;
  for (size_t pos = 0; pos < script.size();) {
    size_t end = script.find_first_of(" ,;", pos);
    if (end == std::string::npos) end = script.size();
    const std::string token = script.substr(pos, end - pos);
    pos = end + 1;
    const size_t colon = token.find(':'), equals = token.find('=');
    if (token.empty()) continue;
    Change change{std::strtod(token.c_str(), nullptr), 0, 0};
    if (colon != std::string::npos && equals != std::string::npos && equals > colon) {
      std::string_view row = std::string_view(token).substr(colon + 1, equals - colon - 1);
      const char prefix = row.empty() ? '\0' : char(std::toupper(static_cast<unsigned char>(row[0])));
      if (prefix == 'D' || prefix == 'G' || prefix == 'E' || prefix == 'L' || prefix == 'C' || prefix == 'K' ||
          prefix == 'H' || prefix == 'R') {
        change.page = prefix == 'D'   ? Page::kDisplay
                      : prefix == 'G' ? Page::kGraphics
                      : prefix == 'E' ? Page::kEnhancements
                      : prefix == 'L' ? Page::kDiagnostics
                      : prefix == 'K' ? Page::kControls
                      : prefix == 'H' ? Page::kHud
                      : prefix == 'R' ? Page::kGameplay
                                      : Page::kController;
        row.remove_prefix(1);
      }
      change.row = ToInt(row);
      change.choice = ToInt(std::string_view(token).substr(equals + 1));
    }
    if (change.row < 1 || size_t(change.row) > PageRowCount(change.page)) {
      REXLOG_WARN("[settings] fm4_debug_pc_settings: ignoring '{}' (seconds:ROW=CHOICE, PC DISPLAY "
                  "rows D1-D{}, PC GRAPHICS rows G1-G{}, ENHANCEMENTS rows E1-E{}, DIAGNOSTICS "
                  "rows L1-L{}, CONTROLLER rows C1-C{}, KEYBOARD + MOUSE rows K1-K{}, HUD rows H1-H{}, GAMEPLAY "
                  "rows R1-R{})",
                  token, PageRowCount(Page::kDisplay), PageRowCount(Page::kGraphics),
                  PageRowCount(Page::kEnhancements), PageRowCount(Page::kDiagnostics),
                  PageRowCount(Page::kController), PageRowCount(Page::kControls), PageRowCount(Page::kHud),
                  PageRowCount(Page::kGameplay));
      continue;
    }
    changes.push_back(change);
  }
  std::sort(changes.begin(), changes.end(),
            [](const Change& a, const Change& b) { return a.seconds < b.seconds; });
  REXLOG_INFO("[settings] fm4_debug_pc_settings: {} changes scheduled", changes.size());
  std::thread([changes, start = std::chrono::steady_clock::now()] {
    for (const Change& change : changes) {
      std::this_thread::sleep_until(start + std::chrono::duration<double>(change.seconds));
      REXLOG_INFO("[settings] fm4_debug_pc_settings at {:.0f} s: row {}{} -> choice {}",
                  change.seconds, kPrefix[size_t(change.page)], change.row, change.choice);
      if (change.page == Page::kDiagnostics && size_t(change.row - 1) == DeleteLogsRow()) {
        DeleteLogsAndReports();  // as SAVE on the row (pc_settings_menu.cpp)
        continue;
      }
      Preview(change.page, size_t(change.row - 1), change.choice);
      // Then the page as it would show now: its rows with their values, hidden ones left out
      // (HiddenRows, as pc_settings_menu.cpp ShowRows).
      if (g_context) {
        g_context->CallInUIThread([page = change.page] {
          const std::vector<Setting> rows = Snapshot(page);
          std::vector<int> choices;
          for (const Setting& row : rows) choices.push_back(row.current);
          const std::vector<bool> hidden = HiddenRows(page, choices);
          std::string shown;
          for (size_t k = 0; k < rows.size(); ++k) {
            if (k < hidden.size() && hidden[k]) continue;
            const Setting& row = rows[k];
            shown += fmt::format("{}{}{} {} = {}", shown.empty() ? "" : "; ", kPrefix[size_t(page)],
                                 k + 1, row.label,
                                 row.current >= 0 && size_t(row.current) < row.choices.size()
                                     ? row.choices[size_t(row.current)]
                                     : std::string("?"));
          }
          REXLOG_INFO("[settings] fm4_debug_pc_settings: the page shows {} of {} rows: {}",
                      rows.size() - size_t(std::count(hidden.begin(), hidden.end(), true)),
                      rows.size(), shown);
        });
      }
    }
  }).detach();
}

// Alt+Enter: borderless fullscreen <-> window, saved like a PC DISPLAY change (UI thread). From
// exclusive fullscreen it goes to a window - the SDK puts it back where it was (window_place.h).
// Fullscreen goes to the monitor the window is on. Only the display mode and the window's place are
// written: a settings page's unsaved previews stay unsaved. The listener sits above the SDK's own
// (its key binds and the keyboard-to-pad driver listen at 0), so the game never sees that Enter;
// DXGI's own Alt+Enter is off (the presenter's swap chain allows tearing).
void ToggleBorderless() {
  if (Flag("fullscreen") == "true") {
    Set("fullscreen", "false");
  } else {
    Set("fullscreen_exclusive", "false");
    Set("fullscreen", "true");
  }
  REXLOG_INFO("[settings] Alt+Enter: {}",
              Flag("fullscreen") == "true" ? "borderless fullscreen" : "windowed");
  fm4::window_place::NoteMonitor();
  std::vector<const char*> keys = {"fullscreen", "fullscreen_exclusive"};
  for (const char* key : fm4::window_place::Keys()) keys.push_back(key);
  WriteUserConfigKeys(keys);
}

class AltEnterListener final : public rex::ui::WindowInputListener {
 public:
  void OnKeyDown(rex::ui::KeyEvent& e) override {
    if (e.virtual_key() != rex::ui::VirtualKey::kReturn || !e.is_alt_pressed()) return;
    // The auto-repeat of an Enter pressed before Alt is not an Alt+Enter.
    if (e.prev_state() && !swallowed_) return;
    e.set_handled(true);
    if (!e.prev_state()) ToggleBorderless();  // not the auto-repeat of a held key
    swallowed_ = true;
  }
  // Only the release of an Enter it took: an Enter pressed alone (the keyboard's A) and let go
  // with Alt held must still reach the keyboard driver, or Enter would stay held for it.
  void OnKeyUp(rex::ui::KeyEvent& e) override {
    if (e.virtual_key() != rex::ui::VirtualKey::kReturn || !swallowed_) return;
    e.set_handled(true);
    swallowed_ = false;
  }

 private:
  bool swallowed_ = false;
};
AltEnterListener g_alt_enter;
constexpr size_t kAltEnterZOrder = 1;

// fm4_debug_keys: a thread presses each key (F1-F12) at its time through the key binds, on the UI
// thread as a keyboard press would (the SDK's overlays in a scripted run); ALT+ENTER goes to the
// Alt+Enter listener (key 0 below).
void StartDebugKeys() {
  const std::string script = REXCVAR_GET(fm4_debug_keys);
  if (script.empty() || !g_context || !g_window) return;
  std::vector<std::pair<double, int>> presses;
  for (size_t pos = 0; pos < script.size();) {
    size_t end = script.find_first_of(" ,;", pos);
    if (end == std::string::npos) end = script.size();
    const std::string token = script.substr(pos, end - pos);
    pos = end + 1;
    const size_t colon = token.find(':');
    if (colon == std::string::npos || colon + 2 > token.size()) continue;
    const std::string key = Lower(std::string_view(token).substr(colon + 1));
    const double seconds = std::strtod(token.c_str(), nullptr);
    if (key == "alt+enter") {
      presses.push_back({seconds, 0});
      continue;
    }
    if (key[0] != 'f') continue;
    const int n = ToInt(std::string_view(key).substr(1));
    if (n >= 1 && n <= 12) presses.push_back({seconds, n});
  }
  std::sort(presses.begin(), presses.end());
  REXLOG_INFO("[settings] fm4_debug_keys: {} presses scheduled", presses.size());
  std::thread([presses, start = std::chrono::steady_clock::now()] {
    for (const auto& [seconds, n] : presses) {
      std::this_thread::sleep_until(start + std::chrono::duration<double>(seconds));
      g_context->CallInUIThread([n = n] {
        if (n == 0) {
          rex::ui::KeyEvent e(g_window, rex::ui::VirtualKey::kReturn, 1, false, false, false, true,
                              false);
          REXLOG_INFO("[settings] fm4_debug_keys: Alt+Enter pressed");
          g_alt_enter.OnKeyDown(e);
          return;
        }
        rex::ui::KeyEvent e(g_window, rex::ui::VirtualKey(int(rex::ui::VirtualKey::kF1) + n - 1), 1,
                            false, false, false, false, false);
        const bool handled = rex::ui::ProcessKeyEvent(e);
        REXLOG_INFO("[settings] fm4_debug_keys: F{} pressed{}", n, handled ? "" : " (no bind)");
      });
    }
  }).detach();
}

#if !defined(_WIN32)
// A new install on a Steam Deck starts on PC GRAPHICS > PRESET STEAM DECK, with its
// PC DISPLAY values. A first run is one whose fm4.user.toml (none yet, or setup's lines only) sets none of the pages'
// keys; once they are written there the player's own choices win, and an install that already has any is never
// changed. Other Linux PCs keep the new-install defaults (fm4.toml's).
bool g_deck_first_run = false;
std::string g_deck_model;  // "Valve Galileo", for the log

void NoteSteamDeckFirstRun(const std::filesystem::path& path) {
  const std::vector<std::string> lines = ReadLines(path);  // none when the file is not there
  std::vector<std::string_view> keys;
  for (const std::string& line : lines) {
    if (const std::string_view key = KeyOf(line); !key.empty()) keys.push_back(key);
  }
  std::vector<const char*> owned(std::begin(kKeys), std::end(kKeys));
  owned.insert(owned.end(), std::begin(kRetiredKeys), std::end(kRetiredKeys));
  if (!presets::IsFirstRun(keys, owned)) return;
  const std::filesystem::path dmi(presets::kDmiDir);
  if (!presets::IsSteamDeck(dmi)) return;
  g_deck_first_run = true;
  auto first_line = [&dmi](const char* name) {
    std::ifstream file(dmi / name, std::ios::binary);
    std::string line;
    std::getline(file, line);
    return line;
  };
  g_deck_model = first_line("board_vendor") + " " + first_line("product_name");
  REXLOG_INFO("[settings] first run on a Steam Deck ({}): PRESET STEAM DECK once the display is known", g_deck_model);
}

// UI thread (Initialize), the display read: STEAM DECK's rows applied as the menu applies them, its PC DISPLAY values
// at the display's mode (`desktop`), and all of them written to fm4.user.toml. A value given on the command line or
// in the environment (a test run's) stays, and is not written.
void StartOnSteamDeckPreset(const Mode& desktop) {
  g_deck_first_run = false;
  auto from_run = [](std::string_view key) {
    const rex::cvar::Source source = rex::cvar::GetFlagSource(key);
    return source == rex::cvar::Source::kCommandLine || source == rex::cvar::Source::kEnvironment;
  };
  std::vector<std::string> keys, kept;
  for (const presets::Target& t : presets::Targets(presets::kSteamDeck, kLinuxBuild, ExactScales())) {
    const char* key = presets::Key(t.row);
    if (from_run(key)) {
      kept.push_back(key);
      continue;
    }
    Apply(RowOf(t.row), t.choice);
    keys.push_back(key);
  }
  for (const auto& [key, value] : presets::SteamDeckDisplayValues(desktop.width, desktop.height)) {
    if (from_run(key)) {
      kept.push_back(key);
      continue;
    }
    Set(key, value);
    keys.push_back(key);
  }
  // The choice itself, so the row reads STEAM DECK by it.
  if (!from_run(presets::kSavedKey)) {
    Set(presets::kSavedKey, presets::SavedName(presets::kSteamDeck, kLinuxBuild));
    keys.push_back(presets::kSavedKey);
  }
  std::vector<const char*> write;
  for (const std::string& key : keys) write.push_back(key.c_str());
  WriteUserConfigKeys(write);
  const std::vector<Setting> rows = Snapshot(Page::kGraphics);
  const Setting& preset = rows[PresetRow()];
  std::string kept_list;
  for (const std::string& key : kept) kept_list += (kept_list.empty() ? "" : ", ") + key;
  REXLOG_INFO("[settings] first run on a Steam Deck ({}): {} settings of PRESET STEAM DECK written at {}x{}{}; PC "
              "GRAPHICS > PRESET reads {}",
              g_deck_model, keys.size(), desktop.width, desktop.height,
              kept.empty() ? std::string() : fmt::format(" (kept as the run sets them: {})", kept_list),
              preset.choices[size_t(preset.current)]);
}

// UI thread (Initialize), the display read: with the exact scales MATCH DISPLAY draws a Deck's 800 rows;
// a Deck saved on PRESET STEAM DECK before them (MATCH DISPLAY, 720 rows there then) moves to INTERNAL
// RESOLUTION DEFAULT, the preset's 720 rows now, written to fm4.user.toml once - PRESET still reads STEAM
// DECK. The page alone cannot tell that from DEFAULT at MATCH DISPLAY: only a file that still holds STEAM
// DECK's FAST SCENE ON (fm4_scene_one_pass = true, retired, dropped at the next full save) moves.
void MoveSteamDeckPresetTo720() {
  if (!ExactScales() || !UserConfigInUse()) return;
  if (!presets::IsSteamDeck(std::filesystem::path(presets::kDmiDir))) return;
  bool saved_fast_scene_on = false;
  for (const std::string& line : ReadLines(UserConfigPath())) {
    if (KeyOf(line) != "fm4_scene_one_pass") continue;
    const size_t at = line.find_first_not_of(" \t", line.find('=') + 1);
    saved_fast_scene_on = at != std::string::npos && line.compare(at, 4, "true") == 0;
  }
  const std::vector<Setting> rows = Snapshot(Page::kGraphics);
  auto choice_of = [&rows](presets::Row row) {
    const auto at = std::find(std::begin(kGraphicsRows), std::end(kGraphicsRows), RowOf(row));
    const size_t index = size_t(at - std::begin(kGraphicsRows));
    return index < rows.size() ? rows[index].current : -1;
  };
  if (!presets::DeckPresetMovesTo720(choice_of, saved_fast_scene_on)) return;
  Set("fm4_renderer_resolution_scale", "1");
  static constexpr const char* kMoved[] = {"fm4_renderer_resolution_scale"};
  WriteUserConfigKeys(kMoved);
  REXLOG_INFO("[settings] a Steam Deck on PRESET STEAM DECK: INTERNAL RESOLUTION MATCH DISPLAY is DEFAULT now (720 rows, "
              "as the preset draws them with the exact scales)");
}
#endif

}  // namespace

void LoadUserConfig() {
  {
    std::lock_guard lock(g_mutex);
    for (const char* key : kKeys) g_defaults[key] = Flag(key);
  }
  const std::filesystem::path path = UserConfigPath();
  if (path.empty()) {
    REXLOG_INFO("[settings] fm4_user_config is empty: player settings neither loaded nor saved");
    return;
  }
#if !defined(_WIN32)
  NoteSteamDeckFirstRun(path);
#endif
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return;
  rex::cvar::LoadConfig(path);
  REXLOG_INFO("[settings] loaded {}", fm4::PathText(path));
  // An older file's ENHANCEMENTS > 60 FPS OUTSIDE RACES is PC DISPLAY > FRAME RATE
  // now: ON -> 60, OFF -> DEFAULT, unless the file already has a FRAME RATE. Written
  // into the file at once (the old line goes at the next full save, kRetiredKeys).
  bool has_rate = false, has_sixty = false;
  // A number or switch saved as "" (by a build without that setting: the Linux build's first PC GRAPHICS settings,
  // and HDR's) is refused at every start: written again now with the value in use, so the warning goes.
  std::vector<const char*> emptied;
  for (const std::string& line : ReadLines(path)) {
    const std::string_view key = KeyOf(line);
    has_rate |= key == "fm4_frame_rate";
    has_sixty |= key == "fm4_60fps_outside_races";
    const auto owned = std::find(std::begin(kKeys), std::end(kKeys), key);
    if (owned == std::end(kKeys) || line.find("\"\"") == std::string::npos) continue;
    const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(key);
    if (info && info->type != rex::cvar::FlagType::String) emptied.push_back(*owned);
  }
  if (!emptied.empty()) {
    REXLOG_INFO("[settings] {} setting(s) saved empty by another build: written again", emptied.size());
    WriteUserConfigKeys(emptied);
  }
  if (has_sixty && !has_rate) {
    const bool sixty = Flag("fm4_60fps_outside_races") != "false";
    Set("fm4_frame_rate", sixty ? "60" : "0");
    REXLOG_INFO("[settings] 60 FPS OUTSIDE RACES {} is now FRAME RATE {}", sixty ? "ON" : "OFF",
                sixty ? "60" : "DEFAULT");
    static constexpr const char* kMoved[] = {"fm4_frame_rate"};
    WriteUserConfigKeys(kMoved);
  }
  fm4::window_place::Restore();
}

void Initialize(rex::ui::WindowedAppContext* context, rex::ui::Window* window) {
  g_context = context;
  g_window = window;
  fm4::window_place::Initialize(context, window);
#if !defined(_WIN32)
  fm4::display_sdl::Initialize(context);
  fm4::display_sdl::SetWindowIcon();
#endif
  Mode desktop;
  const std::vector<Mode> modes = ListModes(&desktop);
  REXLOG_INFO("[settings] display: desktop {}x{}, {} modes of 720 lines or more", desktop.width,
              desktop.height, modes.size());
#if !defined(_WIN32)
  if (g_deck_first_run) StartOnSteamDeckPreset(desktop);
  MoveSteamDeckPresetTo720();
#endif
  if (window) window->AddInputListener(&g_alt_enter, kAltEnterZOrder);
  fm4::pause_standings::Install(window);  // the pause standings' mouse wheel
  {
    std::lock_guard lock(g_mutex);
    for (const char* key : kKeys) g_started[key] = Flag(key);
  }
  StartDebugScript();
  StartDebugKeys();
}

std::vector<Setting> Snapshot(Page page) {
  Mode desktop;
  std::vector<Mode> modes;
  if (page == Page::kDisplay) modes = ListModes(&desktop);  // DISPLAY RESOLUTION
  std::vector<Setting> rows =
      BuildPage(page, [](std::string_view key) { return Flag(key); }, modes, desktop);
  std::map<std::string, std::string, std::less<>> defaults;
  {
    std::lock_guard lock(g_mutex);
    defaults = g_defaults;
  }
  const std::vector<Setting> reset = BuildPage(
      page,
      [&defaults](std::string_view key) {
        // RESET TO DEFAULT's PRESET: DEFAULT while its rows hold, not STEAM DECK, whose rows are DEFAULT's too on a
        // Deck at fm4.toml's resolution.
        if (key == presets::kSavedKey) return std::string(presets::SavedName(presets::kDefault, kLinuxBuild));
        auto it = defaults.find(key);
        return it != defaults.end() ? it->second : Flag(key);
      },
      modes, desktop);
  for (size_t i = 0; i < rows.size(); ++i) rows[i].default_choice = reset[i].current;
  return rows;
}

std::vector<Setting> StartSnapshot(Page page) {
  Mode desktop;
  std::vector<Mode> modes;
  if (page == Page::kDisplay) modes = ListModes(&desktop);
  std::map<std::string, std::string, std::less<>> started;
  {
    std::lock_guard lock(g_mutex);
    started = g_started;
  }
  return BuildPage(
      page,
      [&started](std::string_view key) {
        auto it = started.find(key);
        return it != started.end() ? it->second : Flag(key);
      },
      modes, desktop);
}

void Preview(Page page, size_t index, int choice) {
  if (!g_context) return;
  g_context->CallInUIThread([page, index, choice] { ApplyPage(page, index, choice); });
}

void Save() {
  if (!g_context) return;
  g_context->CallInUIThread(WriteUserConfig);
}

void SaveKeys(std::span<const char* const> keys) { WriteUserConfigKeys(keys); }

bool UserConfigInUse() { return !UserConfigPath().empty(); }

bool UserConfigHasSettings() {
  const std::filesystem::path path = UserConfigPath();
  if (path.empty()) return false;
  const std::vector<std::string> lines = ReadLines(path);  // none when the file is not there
  std::vector<std::string_view> keys;
  for (const std::string& line : lines) {
    if (const std::string_view key = KeyOf(line); !key.empty()) keys.push_back(key);
  }
  std::vector<const char*> owned(std::begin(kKeys), std::end(kKeys));
  owned.insert(owned.end(), std::begin(kRetiredKeys), std::end(kRetiredKeys));
  return !presets::IsFirstRun(keys, owned);
}

void SaveValue(std::string key, std::string value, bool apply) {
  if (!g_context) return;
  g_context->CallInUIThread([key = std::move(key), value = std::move(value), apply] {
    if (apply) Set(key, value);
    const std::map<std::string, std::string, std::less<>> values = {{key, value}};
    const char* keys[] = {key.c_str()};
    WriteUserConfigKeys(keys, &values);
  });
}

void DisplaySize(int* width, int* height) {
  const Mode desktop = DesktopMode(DisplayDevice());
  *width = std::max(0, desktop.width);
  *height = std::max(0, desktop.height);
}

std::string ConfigDefault(std::string_view key) {
  {
    std::lock_guard lock(g_mutex);
    if (const auto it = g_defaults.find(key); it != g_defaults.end()) return it->second;
  }
  return Flag(key);
}

std::vector<bool> HiddenRows(Page page, const std::vector<int>& choices) {
  std::vector<bool> hidden(choices.size(), false);
  // KEYBOARD + MOUSE's MOUSE SENSITIVITY shows with MOUSE LOOK on; hidden, it keeps its value.
  if (page == Page::kControls) {
    if (choices.size() > kMouseSensitivity) hidden[kMouseSensitivity] = choices[kMouseLook] == 0;
    return hidden;
  }
  // CONTROLLER's SWAP A / B shows with the Nintendo style only: BUTTON PROMPTS NINTENDO, or AUTO with a
  // Nintendo-style pad in use.
  if (page == Page::kController) {
    if (choices.size() > kSwapAB) {
      const int prompts = choices[kButtonPrompts];
      const bool nintendo =
          prompts == int(fm4::pad_style::Choice::kNintendo) ||
          (prompts == int(fm4::pad_style::Choice::kAuto) &&
           fm4::pad_style::OfControllerInUse() == fm4::pad_style::Style::kNintendo);
      hidden[kSwapAB] = !nintendo;
    }
    // DUALSENSE THROTTLE FEEL only matters with DUALSENSE
    // THROTTLE on; hidden, it keeps its value. The DUALSENSE
    // rows only while the controller in use is a DualSense;
    // asked every frame, so they follow a change of pad.
    // Hidden, they keep their values and their effects (which
    // act on a DualSense in use only, game\pad_effects.cpp).
    const bool dualsense = fm4::host_input::ActivePadIsDualSense();
    for (const ControllerRow row : {kDualSenseThrottle, kDualSenseThrottleFeel, kDualSenseBrake,
                                    kDualSenseAbs, kDualSenseLights}) {
      if (choices.size() > row) hidden[row] = !dualsense;
    }
    if (choices.size() > kDualSenseThrottleFeel) {
      hidden[kDualSenseThrottleFeel] = !dualsense || choices[kDualSenseThrottle] == 0;
    }
    // TRIGGER RUMBLE only while the controller in use has
    // trigger motors the game reaches; asked every frame
    // the page shows, so it follows a change of pad.
    if (choices.size() > kTriggerRumble) {
      hidden[kTriggerRumble] = !fm4::host_input::ActivePadHasTriggerRumble();
    }
    return hidden;
  }
  // Only PC DISPLAY and PC GRAPHICS have rows that come and go.
  // (ENHANCEMENTS has its own rows, no PageRows: a row "not found" there
  // was position 0, so INFINITE MONEY OFF read as UPSCALING OFF and hid
  // itself, its choice -1, and only the page's own rows are hidden.)
  if (page != Page::kDisplay && page != Page::kGraphics) return hidden;
  const std::span<const Row> rows = PageRows(page);
  auto position = [&rows](Row row) {
    const auto at = std::find(rows.begin(), rows.end(), row);
    return at == rows.end() ? SIZE_MAX : size_t(at - rows.begin());
  };
  auto choice = [&choices](size_t at) { return at < choices.size() ? choices[at] : -1; };
  auto hide = [&hidden, &position](Row row, bool hide_it) {
    if (const size_t at = position(row); at < hidden.size()) hidden[at] = hide_it;
  };
  // RUN BENCHMARK: only when its replay is there (game\benchmark.cpp).
  hide(kRunBenchmark, !fm4::benchmark::Available());
  // GRAPHICS API: only where the game is built with the native renderer's Vulkan backend beside
  // Direct3D 12 (Windows; the Linux build has Vulkan alone). UPSCALING in the Linux build: shown once the
  // renderer reports an upscaler this GPU runs (SetFsrVersions / SetDlss; none yet on Vulkan), so the row
  // comes with the backend rather than a platform check. (Windows always offers AMD FSR.)
#if FM4_RENDERER_HAS_VULKAN && defined(_WIN32)
  hide(kGraphicsApi, false);
#else
  hide(kGraphicsApi, true);
#endif
#if !defined(_WIN32)
  const bool upscaler_here = !FsrVersionList().empty() || DlssOffered();
  hide(kUpscaling, !upscaler_here);
#endif
  if (page == Page::kDisplay) {
    // PEAK BRIGHTNESS and HDR BRIGHTNESS only with HDR ON (UNAVAILABLE is choice 0 of one).
    const bool hdr = choice(position(kHdr)) == 1;
    hide(kHdrPeak, !hdr);
    hide(kHdrPaperWhite, !hdr);
    return hidden;
  }
  // With FSR the internal resolution follows the display (gpu\shadow_capture.cpp ScaleSetting) and
  // BASE RESOLUTION sets the scene's; without it, the other way round. SHARPNESS is FSR's (DLSS
  // 3.1 and later has no sharpening: its choice is the one after the FSR ones).
  const bool fsr = choice(position(kUpscaling)) >= 1;
  const bool dlss = fsr && choice(position(kUpscaling)) > FsrChoiceCount(FsrVersionList());
  hide(kInternalResolution, fsr);
  hide(kBaseResolution, !fsr);
  hide(kSharpness, !fsr || dlss);
  // AA (MSAA): an upscaler draws the scene single-sample whatever it says (game\scene_tiling.cpp).
  hide(kAntiAliasing, fsr);
  // FRAME GENERATION: the setting with DLSS or FSR where its frame
  // generation can run, else the row saying why not; LOW LATENCY
  // on a GeForce only (Windows and Linux, either graphics API).
  std::string why;
#if FM4_HAS_STREAMLINE
  const bool framegen =
      dlss ? fm4::framegen::FrameGenerationOffered(fm4::framegen::Upscaler::kDlss, &why)
           : fsr && fm4::framegen::FrameGenerationOffered(fm4::framegen::Upscaler::kFsr, &why);
#else
  const bool framegen = false;
#endif
  // (On either graphics API: Reflex on Direct3D 12, the Vulkan driver's own on Vulkan)
  const bool low_latency = fm4::low_latency::Offered();
  hide(kFrameGeneration, !framegen);
  hide(kFrameGenerationUnavailable, framegen);
#if !defined(_WIN32)
  // Linux: no frame generation there at all (NVIDIA's runs through Streamline, Windows
  // only; AMD's Vulkan one is Windows-only code), so neither row is on the page.
  hide(kFrameGenerationUnavailable, true);
#endif
  hide(kLowLatency, !low_latency);
  return hidden;
}

size_t BenchmarkRow() {
  const auto at = std::find(std::begin(kGraphicsRows), std::end(kGraphicsRows), kRunBenchmark);
  return size_t(at - std::begin(kGraphicsRows));
}

size_t PresetRow() {
  const auto at = std::find(std::begin(kGraphicsRows), std::end(kGraphicsRows), kPreset);
  return size_t(at - std::begin(kGraphicsRows));
}

int PresetCustomChoice() { return presets::Custom(kLinuxBuild); }

std::vector<std::pair<size_t, int>> PresetChoices(int preset) {
  std::vector<std::pair<size_t, int>> out;
  for (const auto& [row, choice] : PresetTargets(preset)) {
    const auto at = std::find(std::begin(kGraphicsRows), std::end(kGraphicsRows), row);
    out.push_back({size_t(at - std::begin(kGraphicsRows)), choice});
  }
  return out;
}

std::vector<size_t> PresetSetRows() {
  std::vector<size_t> out;
  for (const presets::Row row : presets::SetRows(kLinuxBuild)) {
    const auto at = std::find(std::begin(kGraphicsRows), std::end(kGraphicsRows), RowOf(row));
    if (at != std::end(kGraphicsRows)) out.push_back(size_t(at - std::begin(kGraphicsRows)));
  }
  return out;
}

int MatchingPreset(const std::vector<int>& choices, int prefer) {
  return MatchPreset(
      [&choices](Row row) {
        const auto at = std::find(std::begin(kGraphicsRows), std::end(kGraphicsRows), row);
        const size_t index = size_t(at - std::begin(kGraphicsRows));
        return index < choices.size() ? choices[index] : -1;
      },
      prefer);
}

size_t DeleteLogsRow() { return kDeleteLogs; }

size_t KeyBindingsRow() { return kKeyBindings; }

std::string KeyBindingsValue(size_t changed) { return changed ? fmt::format("{} CHANGED", changed) : "DEFAULT"; }

void DeleteLogsAndReports() {
  // On the UI thread, after the saves queued before it (the page's own SAVE), then a worker thread:
  // a Shift+F10 sequence folder can hold gigabytes.
  auto start = [] {
    std::thread([] {
      const std::filesystem::path dir = fm4::install_paths::LogsDir(Flag("log_file"), false);
      const fm4::log_cleanup::Result result = fm4::log_cleanup::DeleteLogsAndReports(dir);
      const double mb = double(result.bytes) / (1024.0 * 1024.0);
      const std::string size = result.bytes < (1u << 20)
                                   ? fmt::format("{} KB", (result.bytes + 1023) / 1024)
                                   : fmt::format("{:.1f} MB", mb);
      std::string note = result.files == 0 && result.failed == 0
                             ? std::string("Last time there was nothing to delete.")
                             : fmt::format("Last time: {} deleted ({}).",
                                           result.files == 1 ? std::string("1 file")
                                                             : fmt::format("{} files", result.files),
                                           size);
      if (result.failed) note += fmt::format(" {} in use by another program stayed.", result.failed);
      {
        std::lock_guard lock(g_mutex);
        g_deleted_note = std::move(note);
      }
      REXLOG_INFO("[settings] DELETE LOGS AND REPORTS in {}: {} files or folders deleted ({}), {} "
                  "could not be",
                  fm4::PathText(dir), result.files, size, result.failed);
    }).detach();
  };
  if (g_context) {
    g_context->CallInUIThread(start);
  } else {
    start();
  }
}

bool AppliesOnSave(Page page, size_t index) {
  if (page != Page::kDisplay && page != Page::kGraphics) return false;
  const std::span<const Row> rows = PageRows(page);
  if (index >= rows.size()) return false;
  switch (rows[index]) {
    // Each change of these makes the window, the display mode or the renderer's targets and
    // pipelines again - a stall on every spinner move: DISPLAY MODE and DISPLAY
    // RESOLUTION resize the window or switch the display mode; ASPECT RATIO, INTERNAL RESOLUTION
    // and BASE RESOLUTION change the size the frame or the 3D scene is drawn at (ASPECT RATIO on a
    // screen wider than 16:9, through RenderWidthScale).
    case kDisplayMode:
    case kResolution:
    case kAspectRatio:
    case kInternalResolution:
    case kBaseResolution:
    // FRAME GENERATION too: turning it on or off makes the swap chain again.
    case kUpscaling:
    case kFrameGeneration:
      return true;
    default:
      return false;
  }
}

void ApplyOnSave(Page page, std::vector<std::pair<size_t, int>> changes) {
  if (!g_context || changes.empty()) return;
  // Into exclusive fullscreen at a new DISPLAY RESOLUTION: the resolution first, so the display
  // switches once (the mode first would switch to the old resolution, then to the new one). Any
  // other way the page's order: out of fullscreen first, then the window's size.
  if (page == Page::kDisplay) {
    const std::span<const Row> rows = PageRows(page);
    auto find = [&](Row row) {
      return std::find_if(changes.begin(), changes.end(),
                          [&](const auto& c) { return c.first < rows.size() && rows[c.first] == row; });
    };
    const auto mode = find(kDisplayMode), resolution = find(kResolution);
    if (mode != changes.end() && resolution != changes.end() && mode->second == 2 && mode < resolution) {
      std::iter_swap(mode, resolution);
    }
  }
  // Back to back in one UI-thread call: the renderer's requests keep the last, so it takes the new
  // sizes in one go rather than one by one.
  g_context->CallInUIThread([page, changes = std::move(changes)] {
    for (const auto& [row, choice] : changes) ApplyPage(page, row, choice);
  });
}

void SetFsrVersions(std::vector<std::string> versions) {
  std::lock_guard lock(g_mutex);
  g_fsr_versions = std::move(versions);
}

void SetDlss(bool offered, std::string version) {
  std::lock_guard lock(g_mutex);
  g_dlss_offered = offered;
  g_dlss_version = std::move(version);
}

std::string UpscalerVersion() {
  const int upscaler = ToInt(Flag("fm4_renderer_upscaler"));
  const std::string fsr = Flag("fm4_renderer_fsr_version");
  if (upscaler == 0) return {};
  std::lock_guard lock(g_mutex);
  if (upscaler == 2 && g_dlss_offered) return g_dlss_version;
  // FSR: the version chosen when this GPU runs it, else the newest (the list is newest first).
  if (g_fsr_versions.empty()) return {};
  const auto at = std::find(g_fsr_versions.begin(), g_fsr_versions.end(), fsr);
  return at != g_fsr_versions.end() ? *at : g_fsr_versions.front();
}

uint32_t DisplayRenderScale() {
  uint32_t height = 0;
  if (g_window) height = g_window->GetActualPhysicalHeight();
  if (!height) height = uint32_t(std::max(0, DesktopMode(DisplayDevice()).height));
  // The scale whose 720 * scale is nearest the output's height: 1080 and 1440 -> 2, 2160 -> 3.
  return height ? std::clamp((height + 360) / 720, 1u, 4u) : 1u;
}

uint32_t RenderWidthScale(uint32_t y, float factor) {
  // At least the ultrawide squeeze too: the HUD and menus are drawn 1 / k as wide into the frame
  // (game\aspect.cpp), so below that scale a guest pixel covers less than a host pixel and a 1-pixel
  // line can miss every pixel centre - at 1x in a 2.26:1 window the mode select tiles' outer borders
  // were gone (draws 110-111). The rule gives that at
  // y >= 1.
  const uint32_t x = uint32_t(std::ceil(float(y) * factor * 0.96f));
  return std::clamp(std::max(x, y), 1u, 7u);
}

bool ExactScales() { return REXCVAR_GET(fm4_debug_exact_scale); }

namespace {
// A share of a scale, to the nearest 1/16 (at least 1/16): the exact ladders' steps.
renderer::exec::Ratio Sixteenths(double value) {
  return renderer::exec::Ratio(uint32_t(std::max(1L, std::lround(value * 16.0))), 16);
}

// BASE RESOLUTION's whole rasters below a whole scale (fm4_renderer_fsr_scene_scale 1-3: that many
// times 720 rows, the columns nearest square), as drawn without ExactScales.
RenderScale WholeSceneRaster(int setting, RenderScale full);
}  // namespace

int SceneSetting() {
  if (!ExactScales()) return std::clamp(REXCVAR_GET(fm4_renderer_fsr_scene_scale), 0, 3);
  if (const int step = REXCVAR_GET(fm4_renderer_base_resolution); step >= 0) return std::min(step, kExactSteps);
  // Never chosen since the steps came: the step nearest the share per side the
  // earlier setting drew here - the percentage its menu showed (50 % is PERFORMANCE).
  const int old_setting = std::clamp(REXCVAR_GET(fm4_renderer_fsr_scene_scale), 0, 3);
  if (!old_setting) return 0;
  const uint32_t y = DisplayRenderScale();
  const RenderScale old_full = {RenderWidthScale(y, fm4::aspect::Factor()), y};
  const RenderScale raster = WholeSceneRaster(old_setting, old_full);
  if (!raster.x) return 0;  // it drew FULL here
  return StepForShare(std::sqrt((raster.x * raster.y).value_d() / (old_full.x * old_full.y).value_d()));
}

RenderScale SceneRasterFor(int setting, RenderScale full) {
  if (ExactScales()) {
    // The screen's shape kept: the same share per side, as a sixteenth of a guest pixel each
    // (E); below the full scale only.
    if (setting < 1 || setting > kExactSteps) return {0u, 0u};
    // A 1x1 frame keeps whole rasters (renderer\exec\edram.cpp: no rational one at 1x1): FULL only.
    if (full.x == renderer::exec::Ratio(1) && full.y == renderer::exec::Ratio(1)) return {0u, 0u};
    const double share = kExactSceneShares[setting];
    const RenderScale raster = {Sixteenths(full.x.value_d() * share), Sixteenths(full.y.value_d() * share)};
    if (raster.x > full.x || raster.y > full.y || (raster.x == full.x && raster.y == full.y)) return {0u, 0u};
    return raster;
  }
  return WholeSceneRaster(setting, full);
}

namespace {
RenderScale WholeSceneRaster(int setting, RenderScale full) {
  // Whole rasters below a whole scale (a rational scale gets none without ExactScales).
  if (!full.x.whole() || !full.y.whole()) return {0u, 0u};
  const uint32_t scale_x = full.x.WholeOnly(), scale_y = full.y.WholeOnly();
  const uint32_t y = uint32_t(std::clamp(setting, 0, 3));
  if (!y || y > scale_y || (y == scale_y && scale_x == scale_y)) return {0u, 0u};
  const float factor = fm4::aspect::Factor();
  // How far from square a raster's pixels are: at its scale each is factor * y / x as wide as tall.
  auto off_square = [&](uint32_t x) { return std::abs(std::log(factor * float(y) / float(x))); };
  const uint32_t last = y == scale_y ? scale_x - 1 : scale_x;
  uint32_t best = 0;
  for (uint32_t x = 1; x <= last; ++x) {
    if (!best || off_square(x) < off_square(best)) best = x;
  }
  if (!best) return {0u, 0u};
  // Far from square (a 2560 X 720 window's 1280 X 720 at 32:9): not worth offering.
  const float shape = factor * float(y) / float(best);
  if (shape < 0.6f || shape > 1.7f) return {0u, 0u};
  return {best, y};
}
}  // namespace

namespace {
// The rows INTERNAL RESOLUTION's sizes are counted against: in a window under ASPECT RATIO
// MATCH DISPLAY the frame's rows in the window and the display's, and the display's shape as
// game\aspect.cpp Factor gives it in borderless (*display_factor); else (fullscreen, borderless, a
// fixed ASPECT RATIO, no window yet) 0 and 0, the setting's own size.
void WindowFrameRows(uint32_t* frame_rows, uint32_t* display_rows, float* display_factor) {
  *frame_rows = *display_rows = 0;
  if (display_factor) *display_factor = 1.0f;
  if (!g_window || Flag("fullscreen") == "true") return;
  const std::string aspect = Lower(Flag("fm4_aspect_ratio"));
  if (aspect != "display" && aspect != "match display") return;
  const uint32_t width = g_window->GetActualPhysicalWidth(), height = g_window->GetActualPhysicalHeight();
  const Mode desktop = DesktopMode(DisplayDevice());
  const int display = desktop.height;
  if (!width || !height || display <= 0 || desktop.width <= 0) return;
  if (display_factor) {
    // (game\aspect.cpp Factor's arithmetic on the display's own shape: 4:3 to 32:9 x 1.5, 16:9 within 1 %.)
    float factor = std::clamp(float(desktop.width) / float(desktop.height) / (16.0f / 9.0f), 0.75f, 3.0f);
    if (factor < 1.0f && factor > 0.99f) factor = 1.0f;
    *display_factor = factor;
  }
  // The frame at ASPECT RATIO's shape in the window, as ExactRenderScale fits it: the window's rows,
  // fewer only past the shape's limits (32:9 x 1.5 wide).
  const double shape = 16.0 / 9.0 * double(fm4::aspect::Factor());
  uint32_t rows = height;
  if (shape > 0.0 && std::lround(double(height) * shape) > long(width)) {
    rows = uint32_t(std::max(1L, std::lround(double(width) / shape)));
  }
  *frame_rows = rows;
  *display_rows = uint32_t(display);
}

RenderScale RenderScaleAt(int setting, bool in_window) {
  if (setting == 1) return {1, 1};  // DEFAULT: as on the Xbox 360
  if (ExactScales()) {
    // MATCH DISPLAY the screen's own size; 2-6 their rows (2-4 that many times 720, 5 and 6 1.5 and
    // 2.5 times: InternalResolutionRows) at ASPECT RATIO's shape, across to the nearest sixteenth
    // (E); in a window under MATCH DISPLAY those rows count for the display's
    // height, the window's share of them drawn (renderer\exec\scale.h SettingScaleFor).
    if (setting == 0) {
      const RenderScale exact = ExactRenderScale();
      if (exact.x && exact.y) return exact;
    } else {
      const Rows rows = InternalResolutionRows(std::clamp(setting, 2, kInternalResolutionMax), true);
      uint32_t frame_rows = 0, display_rows = 0;
      float display_factor = 1.0f;
      WindowFrameRows(&frame_rows, &display_rows, &display_factor);
      // The size the setting names in a window: the full screen's, at the display's shape (as borderless
      // draws it), not the window's.
      const bool window = frame_rows && display_rows;
      const double factor = double(window && !in_window ? display_factor : fm4::aspect::Factor());
      if (!in_window) frame_rows = display_rows = 0;
      const renderer::exec::ScalePair s = renderer::exec::SettingScaleFor(
          renderer::exec::Ratio(rows.p, rows.q), factor, frame_rows, display_rows, double(display_factor));
      return {s.x, s.y};
    }
  }
  // (Without the exact scales a 5 or 6 saved with them draws the next whole step up: 2, 3.)
  const uint32_t y = setting == 0 ? DisplayRenderScale()
                                  : InternalResolutionRows(std::clamp(setting, 2, kInternalResolutionMax), false).p;
  return {RenderWidthScale(y, fm4::aspect::Factor()), y};
}
}  // namespace

RenderScale RenderScaleFor(int setting) { return RenderScaleAt(setting, true); }

RenderScale SettingRenderScale(int setting) { return RenderScaleAt(setting, false); }

RenderScale ExactRenderScale(uint32_t* frame_width, uint32_t* frame_height) {
  uint32_t width = 0, height = 0;
  if (g_window) {
    width = g_window->GetActualPhysicalWidth();
    height = g_window->GetActualPhysicalHeight();
  }
  if (!width || !height) {
    const Mode desktop = DesktopMode(DisplayDevice());
    width = uint32_t(std::max(0, desktop.width));
    height = uint32_t(std::max(0, desktop.height));
  }
  if (!width || !height) return {};
  // The frame at ASPECT RATIO's shape (16:9 times the factor), as large as fits: the whole window
  // when the shape is the window's (MATCH DISPLAY), else bars on two sides.
  const double shape = 16.0 / 9.0 * double(fm4::aspect::Factor());
  uint32_t w = width, h = height;
  if (shape > 0.0) {
    const long fit_width = std::lround(double(height) * shape);
    if (fit_width <= long(width)) {
      w = uint32_t(std::max(1L, fit_width));
    } else {
      h = uint32_t(std::max(1L, std::lround(double(width) / shape)));
    }
  }
  if (frame_width) *frame_width = w;
  if (frame_height) *frame_height = h;
  // A window being sized: a 1/8 grid; borderless and fullscreen
  // exact.
  const bool windowed = Flag("fullscreen") != "true";
  const renderer::exec::ScalePair s = renderer::exec::ExactScaleFor(w, h, windowed ? 8 : 0);
  return {s.x, s.y};
}

float OutputAspect() {
  // The window's shape: in borderless or exclusive fullscreen it is the mode of the display the
  // window is on, so a second monitor gets its own shape. Asked twice a second from game threads
  // (aspect::Factor): only cheap queries here, never the full mode list.
  if (g_window) {
    const uint32_t w = g_window->GetActualPhysicalWidth(), h = g_window->GetActualPhysicalHeight();
    if (w && h) return float(w) / float(h);
  }
  const Mode desktop = DesktopMode(DisplayDevice());
  return desktop.width && desktop.height ? float(desktop.width) / float(desktop.height)
                                         : 16.0f / 9.0f;
}

std::wstring GameDisplayName() { return DisplayDevice(); }

void* GameWindowHandle() { return GameWindow(); }

}  // namespace fm4::settings
