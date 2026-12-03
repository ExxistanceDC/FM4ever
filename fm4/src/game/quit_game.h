// Quitting with a controller: B on the title screen and QUIT GAME at the bottom
// of the career menu ask "QUIT GAME?" (app\quit_dialog.cpp); a yes closes the window as the
// player's close does, once the game is not saving.
#pragma once

namespace fm4::quit_game {

// True while the game is writing its saves: a file of a content package (the profile's saves,
// replays, liveries) is open for writing, or one closed less than a moment ago. Any thread.
bool Saving();

// The title screen ("Press A to start the game") is up - its input ran within the last 150 ms -
// and *seconds since it came up (any thread).
bool TitleUp(double* seconds);

// The warning and title screens (Enter is START there as well as A): from the start until
// A on the title starts the game, and the title whenever it is up again. Any thread.
bool StartScreens();

}  // namespace fm4::quit_game
