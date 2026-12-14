// ENHANCEMENTS > GRID SIZE (a
// number row 12 (DEFAULT) | 13 | 14 | 15 | 16 (MAX)). 12 (the default) races every event with the Xbox 360's
// field; 13-16 races Quick Race with that many cars and adds as many cars to every career Laps Race event (the
// 8-, 10- and 12-car laps races: 8 + (N - 12) and so on), drawn with the game's normal look (its 12-car render
// scenario: crowds, car damage and the live reflection cube stay); the pause menu's standings then scroll
// (game\pause_standings.cpp). Multi-class, 1-on-1, track days, championships, the opening race, split screen,
// Hot Lap and Rivals keep their own fields. Read when a race is set up, so a change applies from the next race.
// See grid_size.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::grid_size {

// The quick-race builder is called (sub_8248DF10, game\quick_race_laps.cpp's hook, before it calls through):
// Quick Race's AI count (r5) raised to the field, or set to `chosen` cars (2-16: the RACE SETTINGS dialog's NUMBER
// OF OPPONENTS plus the player, for this Quick Race; 0 = the setting's). Game thread.
void OnQuickRaceBuild(PPCContext& ctx, uint8_t* base, int chosen);

// The field GRID SIZE gives a Quick Race now: 12 (the Xbox 360's, the setting off) to 16 cars. Any thread.
int SettingCars();

// sub_8235E110 (sprintf into 0x100 bytes) is called (game\offline_achievements.cpp's hook, before it calls
// through): the career race setup's field query (r4) swapped for GRID SIZE's. Game thread.
void OnSetupQueryFormat(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::grid_size
