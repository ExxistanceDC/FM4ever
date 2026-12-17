// Recomp settings the player changes in the game's own options menu (My Profile > Options >
// PC DISPLAY, PC GRAPHICS, ENHANCEMENTS and DIAGNOSTICS, fm4\src\game\pc_settings_menu.cpp). A changed value
// is previewed live; saved ones go to fm4.user.toml next to FM4ever.exe, which is loaded right after
// fm4.toml so its values win. The file holds only the keys these settings own (never the player's
// profile or save), and the window's place (app\window_place.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "exec/scale.h"  // renderer::exec::Ratio

namespace rex::ui {
class Window;
class WindowedAppContext;
}  // namespace rex::ui

namespace fm4::settings {

struct Setting {
  std::string label;                 // row name (upper case: the game's menu fonts)
  std::string description;           // shown for the focused row
  std::vector<std::string> choices;  // the spinner's values
  int current = 0;                   // index into choices
  int default_choice = 0;            // what fm4.toml alone gives (RESET TO DEFAULT)
};

// ReXApp::OnPostInitLogging: remembers fm4.toml's values as the defaults, then loads
// fm4.user.toml (fm4_user_config) over them and checks the window's remembered place against the
// monitors connected now (window_place::Restore). The Linux build on a Steam Deck also notes a first
// run there (fm4.user.toml sets none of these settings yet).
void LoadUserConfig();
// ReXApp::OnPostSetup (UI thread): the app context and window the settings are applied with. A Steam
// Deck's first run starts here on PC GRAPHICS > PRESET STEAM DECK, written to fm4.user.toml once.
void Initialize(rex::ui::WindowedAppContext* context, rex::ui::Window* window);

// The pages of recomp settings in My Profile > Options: PC DISPLAY (window, resolution, aspect,
// HUD, VSync, overlay), PC GRAPHICS (how the game is drawn), ENHANCEMENTS (gameplay options the
// player opts into) and DIAGNOSTICS (the log). PC DISPLAY and PC GRAPHICS were one page,
// PC SETTINGS, earlier.
// kController is not a page of FM4ever's: its two rows (BUTTON PROMPTS, SWAP A / B) are added to
// the game's own CONTROLLER page (game\controller_options.cpp) and saved here like the others.
// kHud neither: COCKPIT FOV, added to the game's HUD page, both My Profile > OPTIONS > HUD and the one the
// race's pause menu opens (a PC GRAPHICS row earlier; game\pause_hud_row.cpp).
// POWER UNITS follows it there (game\power_units.cpp).
// kControls: KEYBOARD + MOUSE (named CONTROLS earlier; app\keyboard_input.h).
// kGameplay: GAMEPLAY, after ENHANCEMENTS (game\gameplay_rules.h): rule changes to the game, every row's first
// value FM4 as it is, all applied from the next start but WORLD TOUR LENGTH (at once).
enum class Page { kDisplay, kGraphics, kEnhancements, kDiagnostics, kController, kHud, kControls, kGameplay };

// The page's settings as they are now, for the menu (any thread).
std::vector<Setting> Snapshot(Page page);
// The page's settings as the game started with them (Initialize's end), row for row as Snapshot's: what a row that
// applies from the next start (app\next_start_label.h) runs with until then (the benchmark's results).
// Any thread. Call it before Snapshot: building rows notes a value of the config's own (FRAME RATE's, say) for its
// extra choice, and the one Snapshot notes after it is the value in use now.
std::vector<Setting> StartSnapshot(Page page);
// Setting `index` of the page becomes choice `choice` at once, not saved yet (any thread; applied
// on the UI thread in call order).
void Preview(Page page, size_t index, int choice);
// Writes the settings of both pages as they are to fm4.user.toml (after the previews queued
// before it).
void Save();
// Writes only these keys' values to fm4.user.toml, leaving its other lines as they are - the
// window's place as it changes (window_place.h), never a page's unsaved previews. UI thread.
void SaveKeys(std::span<const char* const> keys);
// For a new install's first-run INTERNAL RESOLUTION (app\first_run_resolution.h). Whether settings are
// kept in fm4.user.toml at all (fm4_user_config set), and whether the file sets any key these settings own now - a
// saved page, or the window's place, written at every normal quit (setup's own lines do not count; none when the
// file is not there). Any thread.
bool UserConfigInUse();
bool UserConfigHasSettings();
// `key` written to fm4.user.toml as `value`, the file's other lines as they are (as SaveKeys); the setting itself set
// to `value` first when `apply`. On the UI thread, after what was queued before it. Any thread.
void SaveValue(std::string key, std::string value, bool apply);
// The current mode of the display the game shows on (GameDisplayName), 0 x 0 when unknown. Any thread.
void DisplaySize(int* width, int* height);
// A key's value as fm4.toml alone sets it (one of the keys these settings own; any thread).
std::string ConfigDefault(std::string_view key);
// Which of the page's rows are hidden while its rows show `choices` (one per row, in Snapshot's
// order): rows that do not apply then - PC GRAPHICS's INTERNAL RESOLUTION with UPSCALING on FSR
// (it follows the display), its BASE RESOLUTION without. Any thread.
std::vector<bool> HiddenRows(Page page, const std::vector<int>& choices);
// PC GRAPHICS's RUN BENCHMARK row: its index in Snapshot(Page::kGraphics). It sets
// nothing; SAVE on it starts the benchmark (pc_settings_menu.cpp).
size_t BenchmarkRow();
// PC GRAPHICS's PRESET row: its index in Snapshot(Page::kGraphics). No setting of its
// own: its choice is what the other rows add up to, so nothing is stored. Moving it sets those rows
// (pc_settings_menu.cpp, the choices PresetChoices gives); any other mix of them shows CUSTOM.
size_t PresetRow();
// PRESET's last choice, shown while the rows match no preset.
int PresetCustomChoice();
// The rows preset `preset` sets, as {index in Snapshot(Page::kGraphics), choice}. Any thread.
std::vector<std::pair<size_t, int>> PresetChoices(int preset);
// Every row some preset sets, as indices in Snapshot(Page::kGraphics): what a move back onto CUSTOM
// puts back. Any thread.
std::vector<size_t> PresetSetRows();
// The PRESET choice the page's rows add up to (`choices`: one per row, in Snapshot's order). A row
// that does not apply under a preset (hidden there) is not compared. `prefer`: the choice the row shows now, kept
// while its rows hold (DEFAULT and STEAM DECK can both hold on the Linux build). Any thread.
int MatchingPreset(const std::vector<int>& choices, int prefer = -1);
// DIAGNOSTICS's DELETE LOGS AND REPORTS row: its index in Snapshot(Page::kDiagnostics).
// It sets nothing; SAVE on it saves the page and calls DeleteLogsAndReports (pc_settings_menu.cpp).
size_t DeleteLogsRow();
// KEYBOARD + MOUSE's KEY BINDINGS row: its index in Snapshot(Page::kControls). It sets nothing;
// SAVE on it opens the KEY BINDINGS screen over the page, which stays up (pc_settings_menu.cpp). It has one choice,
// KeyBindingsValue of the count of actions off the layout's keys, its text rewritten as the count changes.
size_t KeyBindingsRow();
// The KEY BINDINGS row's value for `changed` actions off the layout's keys: "DEFAULT", or "n CHANGED".
std::string KeyBindingsValue(size_t changed);
// Deletes the logs folder's files FM4ever made and empties the log in use (app\log_cleanup.h), on a
// worker thread after the settings queued before it are saved; the row's description then says
// what went. Any thread.
void DeleteLogsAndReports();
// Rows applied when the page is saved, not on each spinner move: PC GRAPHICS's
// UPSCALING (- browsing past DLSS started and tore down an upscaler each press, a
// second's stall each time DLSS came on, and the menu hides the 3D scene anyway),
// and FRAME GENERATION (the swap chain is made again when it changes); (each step
// froze the game) PC DISPLAY's DISPLAY MODE, DISPLAY RESOLUTION and ASPECT RATIO
// and PC GRAPHICS's INTERNAL RESOLUTION and BASE RESOLUTION, whose every change
// remakes the window, the display mode or the renderer's targets. Any thread.
bool AppliesOnSave(Page page, size_t index);
// SAVE: the rows applied at SAVE that changed, as {index in Snapshot(page), choice}, all applied in
// one UI-thread call (after what was queued before it, before a Save() after it), in an order that
// switches the display once. Any thread.
void ApplyOnSave(Page page, std::vector<std::pair<size_t, int>> changes);
// The FSR versions this GPU can run, newest first as the FidelityFX SDK names them ("3.1.5"):
// PC GRAPHICS > UPSCALING offers each (the native renderer, once initialized; any thread).
void SetFsrVersions(std::vector<std::string> versions);
// The renderer's GPU can run NVIDIA DLSS (a GeForce RTX): UPSCALING then offers it, after
// the FSR versions, labelled with the runtime's version ("310.9.1"). Off until the renderer says so.
void SetDlss(bool offered, std::string version);
// The upscaler's exact version in use, for the log: DLSS's runtime ("310.9.1") or the FSR
// version running ("3.1.5"); empty with UPSCALING OFF or none known. Any thread.
std::string UpscalerVersion();

// The shape of the output (width / height): the window's client area when windowed, else the
// display's current mode (any thread).
float OutputAspect();
// The vertical render scale that matches the output (fm4_renderer_resolution_scale = 0): the one
// whose 720 * scale is nearest the window's or display's height, 1-4 (any thread).
uint32_t DisplayRenderScale();
// Host pixels per Xbox 360 pixel, across and down. The frame stays the guest's 1280x720 grid; a
// wider picture gets more columns per guest column. A rational
// number per axis; the scales below are all whole until the shape rule
// (ExactRenderScale) is switched on in a later stage.
struct RenderScale {
  renderer::exec::Ratio x = renderer::exec::Ratio(1), y = renderer::exec::Ratio(1);
  bool operator==(const RenderScale&) const = default;
};
// What INTERNAL RESOLUTION's setting draws at (fm4_renderer_resolution_scale): 0 MATCH DISPLAY
// follows the output (DisplayRenderScale), 1 DEFAULT is 1x1 as on the Xbox 360 whatever the shape, 2-4
// is that scale down; across, the whole number that covers ASPECT RATIO's width at that height
// (RenderWidthScale; x = y at 16:9). With the exact scales in a window under ASPECT RATIO MATCH DISPLAY,
// 2-6 draw the window's share of their rows, at most their full-screen frame's pixels. What is drawn
// now. Any thread.
RenderScale RenderScaleFor(int setting);
// The size setting 2-6 names (PC GRAPHICS' choices, the first-run pick): in
// a window under MATCH DISPLAY the full screen's, as borderless draws it
// (the display's rows and shape); elsewhere RenderScaleFor's. Any thread.
RenderScale SettingRenderScale(int setting);
// BASE RESOLUTION's setting (fm4_renderer_fsr_scene_scale; 1-3 the scale down, 0 FULL) at a scale:
// the raster the scene is drawn at, {0, 0} for FULL or for one that does not work here. Across, the
// whole number that leaves its pixels nearest to square at ASPECT RATIO's width, below the scale's if
// the height is the scale's: 3x2 at 3440x1440 gives 2x2 (2560 X 1440) and 1x1, 4x2 at 32:9 gives 3x2
// and 2x1, equal scales the square rasters below them. Any thread.
RenderScale SceneRasterFor(int setting, RenderScale scale);
// The whole-number scale across for `y` down at `factor` times 16:9's width, 1-7: at least y, and
// up to 4 % under the exact width before going to the next whole number, so 32:9 is exactly
// 2y and 3440x1440 is 3 for 2 (3840 columns), the frame then resampled to its shape.
uint32_t RenderWidthScale(uint32_t y, float factor);
// What the shape rule picks for the output as it is now (renderer\exec\scale.h
// ExactScaleFor): the frame's size at ASPECT RATIO's shape on the window or display, x = width /
// 1280, y = height / 720 as fractions (the nearest 1/8 in a window, exact in borderless or fullscreen).
// Drawn at with ExactScales() on;
// *frame_width and *frame_height get the size it was worked out for. Any thread.
RenderScale ExactRenderScale(uint32_t* frame_width = nullptr, uint32_t* frame_height = nullptr);
// Whether the scales follow the screen's shape exactly (the dev build's
// fm4_debug_exact_scale until stage E): then MATCH DISPLAY, and any upscaler's output, is
// ExactRenderScale; INTERNAL RESOLUTION's sizes keep the screen's shape (RenderScaleFor); BASE
// RESOLUTION is QUALITY, BALANCED, PERFORMANCE and ULTRA PERFORMANCE of that, down to below the
// Xbox 360's size (SceneRasterFor, settings 1-4). Any thread.
bool ExactScales();
// BASE RESOLUTION's setting for SceneRasterFor now: fm4_renderer_fsr_scene_scale (0-3) without
// ExactScales; with them fm4_renderer_base_resolution's step (0 FULL, 1-4 QUALITY to ULTRA
// PERFORMANCE), or while that was never chosen (-1) the step nearest the share per side the earlier
// setting draws on this display (base_resolution_steps.h StepForShare: 50 % is PERFORMANCE). Any thread.
int SceneSetting();

// The Win32 name of the display the game shows on (e.g. \\.\DISPLAY2): its window's, else the
// remembered one (window_place.h), else the `monitor` cvar's, else the primary one (any thread).
std::wstring GameDisplayName();
// The game's window (an HWND): this process's largest visible top-level window, null before it
// opens (any thread).
void* GameWindowHandle();

}  // namespace fm4::settings
