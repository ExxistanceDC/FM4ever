// My Profile's ACHIEVEMENTS entry: a column of the game's own My Profile menu, after
// AFFINITY, which the game enters and leaves as its own pages; while
// it is in it, the page drawn by app\achievements_page.cpp shows. The menu's build is hooked in
// game\pc_settings_menu.cpp; its events and input here.
#pragma once

#include <cstdint>

#include "game/guest_call.h"

namespace fm4::achievements_menu {

// CMyProfile's menu tree was built (sub_82572478; `menu` = the screen's +0x368): adds the column.
void AddRow(fm4::guest::Guest& g, uint32_t menu);

// CMyProfile's input ran (sub_8255B018, every frame the screen has the input; hooked in
// game\benchmark.cpp): while its menu is in the column, the page shows.
void OnProfileInput(uint32_t screen);

// A CMenuCtrl's input is about to run (sub_8263EA88, hooked in game\page_jump.cpp; r3 `menu`, r4 `input`): in the
// column, from the frame it is entered to the frame it is left, the menu's A, up and down are taken, so the game's
// empty column list makes no end sound under the page's own and A selects nothing.
void OnMenuInput(PPCContext& ctx, uint8_t* base, uint32_t menu, uint32_t input);

// A menu list's activate is about to run (sub_82648E98, hooked in game\benchmark.cpp; `part` its r3, CMenuCtrl
// +0x6C): false when it would activate the column's own empty list (the game read through null there),
// and the caller then skips the game's activate.
bool OnMenuActivate(const uint8_t* base, uint32_t part);

}  // namespace fm4::achievements_menu
