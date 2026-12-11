// SELECT on the mode select opens FM4's
// OPTIONS ("actually, for 319 change
// options to the "select" key").
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::mode_select_options {

// CSplash's input on the mode select (game\quit_game.cpp's hook, before the game's own input runs; `input` the
// screen's input, r4): SELECT opens My Profile with its OPTIONS column open. True when it did, and the game's own
// input then does not run in this frame. Guest UI thread.
bool OnModeSelectInput(PPCContext& ctx, uint8_t* base, uint32_t screen, uint32_t input);

// My Profile has built its menu (game\pc_settings_menu.cpp): true once after SELECT on the mode select opened it, for
// the focus to go on OPTIONS' first row. Guest UI thread.
bool TakeOpenOptions();

// The OPTIONS prompt is offered now: the mode select takes input at the top of its list, nothing over it, not
// leaving (app\options_prompt.cpp draws it). Any thread.
bool Offered();

// The mode select's input ran within the last 150 ms: it is the screen up. Any thread.
bool Up();
// The mode select's tile list levels at its last input: 1 the top list, 2 Free Play's sub list; 0 unknown. Any thread.
int OpenLevels();
// The in-game guide's OPTIONS: the mode select opens OPTIONS at its next input, as SELECT does, when it
// comes within 3 s. Any thread.
void RequestOptions();
// The benchmark's way back: a run started from My Profile opened here goes back the same way - the mode
// select opens My Profile at its next input as SELECT does, when it comes within 3 s, with the focus the run put back
// (the game mode's +0x888 / +0x88C) instead of OPTIONS' first row. Any thread.
void RequestProfile();

}  // namespace fm4::mode_select_options
