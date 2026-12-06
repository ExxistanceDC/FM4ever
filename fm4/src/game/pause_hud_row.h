// COCKPIT FOV on the game's HUD page: one row after the game's, on the page the race's
// pause menu opens, so the view can be changed in a race, and on My Profile > OPTIONS > HUD
// (which took the row off PC GRAPHICS). The page's hooks are in game\pc_settings_menu.cpp;
// they call these for every HUD options screen that is not one of the PC pages. The page
// has every row of fm4::settings::Page::kHud there: COCKPIT FOV at the end, POWER UNITS
// right under the game's UNITS (at the end too while UNITS is not shown).
#pragma once

#include <cstdint>

#include "game/guest_call.h"

namespace fm4::pause_hud {

// The page shows (sub_82523A00): adds the row, on the HUD page of My Profile (scene 0x3A) or of the race's
// menus (0x3B).
void OnShown(fm4::guest::Guest& g, uint32_t screen);
// The page's input ran (sub_8253D878, every frame): a changed value is previewed.
void OnInput(const uint8_t* base, uint32_t screen);
// SAVE, before the game's (sub_82523DA0): a changed value goes to fm4.user.toml, and our rows move to the
// list's end (the game's SAVE finds its rows by position). After it: back in place if the page is still up.
void OnSave(uint8_t* base, uint32_t screen);
void AfterSave(uint8_t* base, uint32_t screen);
// RESET TO DEFAULT (sub_8253CF10), around the game's: it reads every row in the list through tables
// of its own rows, so the row is out of the list while it runs, then takes its own default.
void BeforeReset(uint8_t* base, uint32_t screen);
void AfterReset(fm4::guest::Guest& g, uint32_t screen);
// The page goes, before the game frees its rows (sub_82523CF0): unless saved, the value goes back.
void OnGone(uint32_t screen);

}  // namespace fm4::pause_hud
