// The career home's LB / RB page jump (game\page_jump.cpp): its input is hooked in
// game\thumbnail_render.cpp, which hands it over here.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

namespace fm4::page_jump {

// ForzaUI::CMainMenu's input (sub_82554410; r3 the screen, r4 the input): runs `original` (the game's input, as
// it was), then moves its menu's focus to the last row on RB and the first on LB where nothing else reads them.
void CareerHomeInput(PPCContext& ctx, uint8_t* base, PPCFunc* original);

}  // namespace fm4::page_jump
