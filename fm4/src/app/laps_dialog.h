// Quick Race and Hot Lap's RACE SETTINGS dialog (the design, the GRID row): LT on the track
// select opens it over the game, in the look of the game's own pop-ups (app\popup_look.h) -
// a title, a LAPS row and in Quick Race a GRID row, shown as NUMBER OF OPPONENTS (the field
// less the player's car, 1 to 15) (up / down between them, each changed left and right), A
// SELECT, B CANCEL and Y DEFAULTS. A keeps both (game\quick_race_laps.cpp carries them out
// on the game's thread), B leaves them as they were, Y puts LAPS at its DEFAULT and GRID at
// GRID SIZE's and stays open. The game's pad is blocked while it shows.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::laps_dialog {

// ReXApp::OnPostSetup: the app context the dialog is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// Opens the dialog for a track whose own count is `own`, showing `current` laps and the GRID field `grid` (2-16
// cars; -1: no GRID row, Hot Lap) (any thread); `laps_fixed`: a point-to-point track, LAPS shown at
// 1, greyed and not selectable; `grid_setting`: ENHANCEMENTS > GRID SIZE's field (12-16), where Y puts GRID;
// `unlimited` (Hot Lap): LAPS offers UNLIMITED (quick_race_laps::kUnlimited, `current` 0) before 1, as its
// DEFAULT. Does nothing while it shows. When it cannot open, game\quick_race_laps is told the dialog has gone.
void Open(int own, int current, int grid, bool laps_fixed, int grid_setting, bool unlimited);

}  // namespace fm4::laps_dialog
