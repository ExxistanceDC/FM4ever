// The number of laps chosen in Quick Race and Hot Lap (the design, Hot
// Lap added): on the track select, LT RACE SETTINGS on the button bar opens a small dialog
// (app\laps_dialog.cpp) with a LAPS row changed left and right. The choice holds for the track it was made
// on: moving to another track goes back to that track's own count (Tracks.QuickRaceLapCount). Hot Lap
// (GitHub issue 52) opens on UNLIMITED, its DEFAULT, as on the Xbox 360 (no count passed: the game's own
// endless session); a number chosen ends a circuit's session after it, the way a point-to-point Hot Lap ends after
// its run. Moving to another track goes back to UNLIMITED there. Circuits only; point-to-point,
// drag and stage tracks stay one run. Career and the other modes are untouched. In Quick Race the same dialog has
// a GRID row (2 to 16 cars and named NUMBER OF OPPONENTS since the follow-up): 1 to 15 opponents
// (11 the DEFAULT, the Xbox 360's 12 cars; 15 MAX), opening on ENHANCEMENTS > GRID SIZE's field; another number is
// that track's Quick Race alone, held and dropped with the laps; on a point-to-point track (Quick Race only) the dialog has GRID alone, LAPS
// shown at 1 and greyed. See quick_race_laps.cpp.
#pragma once

namespace fm4::quick_race_laps {

// From the dialog (any thread; carried out by the game's thread at the track select's next frame):
// race `laps` laps (in Hot Lap 0: UNLIMITED) on the track the dialog was opened for, and in Quick Race with the GRID field `grid` (2-16
// cars; the setting's own number keeps no override; -1: no GRID row). The field holds as the laps do.
void Keep(int laps, int grid);
// The dialog has gone (any thread).
void DialogClosed();

}  // namespace fm4::quick_race_laps
