// Where the game's window is: its windowed rectangle, maximized, and the monitor it is
// on, remembered in fm4.user.toml so dragging, resizing, maximizing and Alt+Enter stick, also
// across restarts. The SDK keeps the window's place in its cvars as the player changes it
// (window_position, window_width / window_height, window_maximized; SDK patch 0064); this adds the
// monitor by name - its own name from its EDID, e.g. DELL U3425WE, not an index, which changes
// when monitors are reordered - with its desktop rectangle (fm4_window_monitor,
// fm4_window_monitor_rect), and saves them when a change ends and at exit. Test runs
// (fm4_user_config = "") neither read nor write them.
#pragma once

#include <span>
#include <string>

namespace rex::ui {
class Window;
class WindowedAppContext;
}  // namespace rex::ui

namespace fm4::window_place {

// The fm4.user.toml keys of the window's place.
std::span<const char* const> Keys();

// fm4::settings::LoadUserConfig, after fm4.user.toml is loaded and before the window opens: puts
// the remembered place on the remembered monitor as it is now (moved with it if the monitors were
// rearranged, kept inside it), or, if that monitor is not connected, forgets the place: the window
// opens centered on the primary monitor at fm4.toml's size.
void Restore();
// fm4::settings::Initialize (UI thread): the window whose place is kept.
void Initialize(rex::ui::WindowedAppContext* context, rex::ui::Window* window);

// Fm4App::OnWindowPlacementChanged (UI thread): the player moved, resized, maximized or restored
// the window; saved once the changes have stopped for a moment.
void Changed();
// The window closes or the game quits (UI thread): saves the place now.
void SaveNow();
// Before fm4.user.toml is written (UI thread): fm4_window_monitor / fm4_window_monitor_rect from
// the monitor the window is on now.
void NoteMonitor();

// The Win32 name (\\.\DISPLAYn) of the remembered monitor if it is connected, else empty (any
// thread).
std::wstring RememberedDisplay();

}  // namespace fm4::window_place
