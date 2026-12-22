// FM4's MULTISCREEN (three Xbox 360 consoles over system link, one screen each): off,
// whatever is saved. My Profile > OPTIONS leaves its row out (pc_settings_menu.cpp).
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::multiscreen {

// The game may read its MULTISCREEN setting, and OPTIONS shows the row. False: FM4ever has no system link.
bool Available();

// The title screen takes its input (quit_game.cpp; the game's UI thread): the development build's test aids.
void OnTitle(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::multiscreen
