// My Profile's MY STATS and OPPONENTS pages: one A press, one action and one sound (GitHub issue 181).
// An original-game fault fixed in the base port.
#pragma once

#include <cstdint>

#include "game/guest_call.h"

namespace fm4::my_profile_stats {

// A CMenuCtrl's input is about to run (sub_8263EA88, hooked in game\page_jump.cpp; `caller` its return address, r4
// `input`): for My Profile's menu, whether A is down is noted before the menu reads it.
void BeforeMenuInput(PPCContext& ctx, uint8_t* base, uint32_t caller, uint32_t input);

// That input has run: `handled` is the menu's result (false when the original did not run).
void AfterMenuInput(uint32_t caller, uint32_t input, bool handled);

// A list control's input is about to run (sub_82638DE0, hooked in game\page_jump.cpp): on MY STATS and OPPONENTS,
// when it is My Profile handing its stats list the press the menu has just acted on with A, A is taken first, so
// the list does not activate (and sound "Accept") a second time.
void BeforeListInput(PPCContext& ctx, uint8_t* base, uint32_t caller, uint32_t input);

}  // namespace fm4::my_profile_stats
