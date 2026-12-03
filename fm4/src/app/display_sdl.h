// The game's display on Linux (B and C): its name, desktop mode,
// refresh rate and mode list from SDL (the SDK's copy, which the runtime initializes), the Linux counterpart of the
// Win32 display queries in user_settings.cpp and loop_rate.cpp. SDL's video calls belong on the UI thread, so the
// answers are read there (Refresh) and kept; any thread reads the kept copy (Current).
#pragma once

#if defined(_WIN32)
#error "display_sdl.h is for the Linux build"
#endif

#include <cstdint>
#include <string>
#include <vector>

namespace rex::ui {
class WindowedAppContext;
}  // namespace rex::ui

namespace fm4::display_sdl {

struct Mode {
  int width = 0, height = 0;
};

struct Display {
  uint32_t id = 0;        // SDL_DisplayID; 0 = none known
  std::string name;       // SDL's name for it (the monitor's own where the system gives one)
  Mode desktop;           // its current mode
  double refresh_hz = 0;  // the current mode's refresh rate (exact where SDL has the fraction)
  float content_scale = 1.0f;
  int x = 0, y = 0, w = 0, h = 0;              // its place on the desktop
  int usable_x = 0, usable_y = 0, usable_w = 0, usable_h = 0;  // without panels and docks
  std::vector<Mode> modes;  // its fullscreen modes, each size once, largest first
};

// UI thread (fm4::settings::Initialize): where Refresh is sent from other threads.
void Initialize(rex::ui::WindowedAppContext* context);

// UI thread: reads the game's display again - the one its window is on, else the remembered one
// (window_place), else the `monitor` cvar's (1 = the first), else the primary one.
void Refresh();

// Any thread: the display as last read.
Display Current();

// Any thread: Refresh on the UI thread soon, at most once every `seconds`.
void RequestRefresh(double seconds = 2.0);

// Every connected display (UI thread).
std::vector<Display> All();

// UI thread: FM4ever's icon on the game's window (the art FM4ever.exe carries on Windows).
void SetWindowIcon();

}  // namespace fm4::display_sdl
