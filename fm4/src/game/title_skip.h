// ENHANCEMENTS > SKIP LOGOS AND TITLE: the game opens on the mode select, without the opening
// logos and the title screen. See title_skip.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::title_skip {

// CForzaCommandLineParameters' constructor has run (game\guest_memory.cpp's hook; `params` the
// object): the setting is read once for the session here, and when it is on the game's own
// disablesplashintro flag is set.
void OnParams(uint8_t* base, uint32_t params);

// CSplash's input on the title screen (game\quit_game.cpp's hook, every frame, the skip ON or OFF):
// false while the front end's header (ForzaUI::CBackgroundMain, the title's background scene 0xE) is
// not yet the UI's front scene - the title's A, the player's or the skip's, is not taken then (the
// game's handler of the profile's load reads the header without a check). True after at most a few
// seconds whatever the header does, so the title always takes input in the end.
bool TitleReady(PPCContext& ctx, uint8_t* base);

// CSplash's input, before the game's (game\quit_game.cpp's hook), on the title screen (nobody signed
// in, the screen taking input, TitleReady): true when this started the game as the title's A does -
// the game's input is then not run this frame.
bool StartFromTitle(PPCContext& ctx, uint8_t* base, uint32_t screen);

// Guest user 0 follows the controller pressed (SDK patch 96, as on the title): from the skip's start
// until the first press, so whichever controller is used first is the player's. Any thread.
bool PadFollows();

// The UI went to a scene (game\benchmark.cpp's go-to-scene hook): the session's first scenes are
// logged, the evidence of the way to the mode select. Any thread.
void OnScene(uint32_t scene);

}  // namespace fm4::title_skip
