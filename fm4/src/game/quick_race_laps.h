// The number of laps chosen in Quick Race and Hot Lap (the design, Hot Lap added): on
// the track select, LT LAPS on the button bar opens a small dialog (app\laps_dialog.cpp)
// with a LAPS row changed left and right. The choice holds for the track it was made on:
// moving to another track goes back to that track's own count
// (Tracks.QuickRaceLapCount). Hot Lap works as Quick Race: a circuit's session ends
// after the track's own count or the chosen one, the way a point-to-point Hot Lap ends
// after its run; no unlimited laps. Circuits only; point-to-point, drag and stage tracks
// stay one run. Career and the other modes are untouched. See quick_race_laps.cpp.
#pragma once

namespace fm4::quick_race_laps {

// From the dialog (any thread; carried out by the game's thread at the track select's next frame):
// race `laps` laps on the track the dialog was opened for.
void Keep(int laps);
// The dialog has gone (any thread).
void DialogClosed();

}  // namespace fm4::quick_race_laps
