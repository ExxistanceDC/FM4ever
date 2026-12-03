// Quick Race and Hot Lap's RACE OPTIONS dialog (the design): LT on the track
// select opens it over the game, in the look of the game's own pop-ups (app\popup_look.h) - a title, one LAPS
// row changed left and right, A SELECT and B CANCEL. A keeps the count (game\quick_race_laps.cpp carries it out
// on the game's thread), B leaves it as it was. The game's pad is blocked while it shows.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::laps_dialog {

// ReXApp::OnPostSetup: the app context the dialog is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// Opens the dialog for a track whose own count is `own`, showing `current` (any thread); does nothing
// while it shows. When it cannot open, game\quick_race_laps is told the dialog has gone.
void Open(int own, int current);

}  // namespace fm4::laps_dialog
