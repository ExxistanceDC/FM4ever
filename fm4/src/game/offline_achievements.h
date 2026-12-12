// The online achievements made earnable offline; see offline_achievements.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include <rex/ppc/context.h>

namespace fm4::guest {
class Guest;
}

namespace fm4::offline_achievements {

// The game's thread, once a frame after the main loop's step (game\ui_sound.cpp's per-frame hook): the
// achievement work a Hot Lap line crossing left, one step a frame; a race end's rule pushes once the
// screen the race ended on has gone; fm4_debug_hot_lap_test's laps.
void OnFrame(PPCContext& ctx, uint8_t* base);

// At the start of a profile save (game\save_timing.cpp's hooks; the game's thread): a race end's rule pushes not run
// yet run first, so the save holds them.
void BeforeProfileSave(PPCContext& ctx, uint8_t* base);

// At the window's close: FM4ever-achievements.txt written out (its
// writes run on a thread of their own). Waits up to 2 s; any thread.
void FlushFiles();

// The signed-in profile's saves folder (<user data>\<xuid>\<title>): FM4ever-achievements.txt (the days
// the game was started on, the Hot Lap environments done) and setup's import marker FM4ever-imported.txt
// are there. Before the module launches.
void SetProfileFolder(const std::filesystem::path& folder);

// The unicorn cars' unlock keeps the former unicorns in a table of the game's database
// (FM4ever_Unicorns), so Unicorn Hunter can still count them: the statements that fill it, one per line,
// run by the unicorn package before its UPDATE. `not_arcade` = arcade_cars::NotArcadeCars().
std::string FormerUnicornsSql(const std::string& not_arcade);

// One integer column of track `track`'s Tracks row (as sub_82486FB0 reads RibbonConfiguration), -1 when there is no
// row; the game's thread, `g` reset by the caller. Also Quick Race's settings dialog's (game\quick_race_laps.cpp).
int TrackColumnOf(guest::Guest& g, uint32_t track, const char* column);

}  // namespace fm4::offline_achievements
