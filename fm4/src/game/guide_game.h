// The in-game guide's reach into the game: FM4's own MASTER VOLUME (the
// guide's GAME VOLUME) read, set and saved as the game's AUDIO page does; the way to the main menu (MAIN MENU,
// OPTIONS) through the game's own screens; FM4's pause menu closed with the guide where the guide brought it. All of
// it on the game's own thread. The guide itself is app\guide.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::guide_game {

// While on, the game's thread reads MASTER VOLUME at each of its frames (the guide shows). Any thread.
void WatchMasterVolume(bool on);
// MASTER VOLUME as last read, 0..1; negative when no profile is loaded (nothing to set). Any thread.
float MasterVolume();
// Sets MASTER VOLUME (0..1) at the game's next frame: written into the profile and applied, as the AUDIO page's
// slider does. Any thread.
void SetMasterVolume(float volume);
// Saves the profile (with a MASTER VOLUME the guide changed) at the game's next frame with no save under way, as
// the AUDIO page saves on leaving. Any thread.
void SaveProfileSoon();

// Where the guide's walk goes: the main menu (the mode select), then FM4's Options.
enum class Goal : int { kNone, kMainMenu, kOptions };
// The walk can start now: the game takes input on a screen the walk knows (a menu, the race, the pause menu, a
// replay, the replay theater, the mode select), nothing is being saved, no walk is on; not in the paint shop's
// editors (their B saves the livery first), split screen or an online session. Any thread.
bool WalkAvailable();
// Why the walk can't start now (for the log), or null when it can. Any thread.
const char* WalkUnavailable();
// Why OPTIONS can't be reached now (WalkUnavailable's reasons, and the pre-race menu, which the walk to OPTIONS would
// quit for good), or null when it can. Any thread.
const char* OptionsUnavailable();
// A split-screen or online session is on (the game's mode): the guide's MAIN MENU, OPTIONS and ACHIEVEMENTS are
// greyed. Any thread.
bool SplitOrOnline();
// Buttons the walk presses for the active pad (B to leave the replay theater), ORed into the game's pad reads by the
// guide's button filter. Any thread.
uint16_t InjectedButtons();
// A race is on behind the guide (the race's HUD or its pause menu takes input): MAIN MENU asks LEAVE THE RACE? first.
// Any thread.
bool InRace();
// Starts the walk (after the guide has closed). In a race: the pause menu, its QUIT RACE answered yes; in a replay:
// its EXIT, then B on the replay theater; then back through the menus to the mode select; then OPTIONS when asked.
// Any thread. True when the walk is covered: the screen fades to black for it, and
// back in when it has arrived or stopped; not when the mode select is up already.
bool Walk(Goal goal);
// The walk's black cover now: 0 none .. 1 black (the native renderer's backdrop darkens to it; once black, FM4's own
// loading screen, app\benchmark_results.cpp's cover, shows over it until the walk ends).
// Any thread.
float CoverAlpha();
// The cover has faded back in (or never started). Any thread.
bool CoverDone();
// The walk's own sounds are kept quiet: from its start until its cover lifts (game\benchmark.cpp's hook of the UI
// audio's play). Any thread.
bool WalkQuiet();

// The guide opened / closed (UI thread). In a race the game pauses itself as the guide opens and shows its own pause
// menu under it; a close with "resume" (nothing else to do: B, the chord, a screenshot) closes that pause menu again,
// as its RESUME does, so the race goes on. A pause menu that was up before the guide stays.
void GuideOpened();
void GuideClosed(bool resume);

// CPauseMenu's input runs (pause_standings.cpp's hook; game thread): the walk's QUIT RACE.
void OnPauseMenuInput(PPCContext& ctx, uint8_t* base, uint32_t screen);

}  // namespace fm4::guide_game
