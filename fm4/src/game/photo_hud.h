// Photo mode's START cycle (GitHub issue 134; game\photo_hud.cpp):
// FM4's own full-screen view (the reticle still shown), then a clean view (the reticle gone too), then the HUD
// back; the help bar names START.
#pragma once

#include <cstdint>

struct PPCContext;

namespace fm4::photo_hud {

// Game thread, from the UI's input hand-over (sub_82985620's hook, game\extreme_camera.cpp): `root` is
// the screen the input is handed to, `screen` the one at the end of its active child chain that takes
// it (0 when none does), `input` the input handed over. Before: before the game handles the input (START's
// cycle, the help bar's START); After: after it (a kept START's state put back; the reticle back the moment
// the game leaves its full-screen view).
void BeforeInput(PPCContext& ctx, uint8_t* base, uint32_t root, uint32_t screen, uint32_t input);
void AfterInput(uint8_t* base, uint32_t screen);

}  // namespace fm4::photo_hud
