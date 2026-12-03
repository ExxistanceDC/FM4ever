// Gameplay enhancements the player opts into (ENHANCEMENTS page). See enhancements.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::enhancements {

// INFINITE MONEY was saved on the ENHANCEMENTS page (guest UI thread, CHudOptions' SAVE): pushes the
// active profile's shown balance to the on-screen credits (the career bar keeps the last value it
// was given), so turning the row on or off shows at once.
void RefreshCredits(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::enhancements
