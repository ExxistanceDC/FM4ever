// The pre-race STARTING GRID's scroll marker (the follow-up). The screen's scene
// (923_starting_grid) has no scroll bar of its own, so FM4ever draws the pause menu's
// and the results' one beside its list: the same orange rectangle on its thin grey line,
// where those screens put theirs (game\grid_size_rules.h StartingGridMarker), moving
// down as the list scrolls. game\pause_standings.cpp works out its place in the game's
// frame while the screen has the controller and its list holds more rows than it shows;
// this draws it in the window (app\grid_scroll_bar_layout.h), in a window of its own
// that takes no input, kept for F12's screenshots and faded under the in-game guide.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::grid_scroll_bar {

// ReXApp::OnPostSetup: the app context the marker is drawn on.
void Initialize(rex::ui::WindowedAppContext* context);

// The marker at x0..x1, y0..y1 of the game's 1280 x 720 frame this frame, on its grey track line (track_*) as the
// pause menu's runs on its own (any thread). It stays while this is called; it goes once it has not been for a
// moment, or at Hide.
void Show(float x0, float y0, float x1, float y1, float track_x0, float track_y0, float track_x1, float track_y1);
void Hide();

}  // namespace fm4::grid_scroll_bar
