// The 3D scene's tiling scenario (game\scene_tiling.cpp): the game's MSAA rows or the single-sample
// row (an upscaler on, or 4K internal resolution).
#pragma once

#include <cstdint>

namespace fm4::game {

// Whether the scene set up last draws single-sample (the menus' 1x row in place of the game's
// MSAA rows); before the first scene, whether it will with the settings now. Any thread.
bool SceneSingleSample();

// The sample counts the next scene set up draws its 3D scene at with the settings now (bit n:
// 1 << n samples): 1x only (an upscaler, AA OFF, or 4K internal), 1x and 2x (AA 2X), 1x and 4x
// (AA 4X), or the game's own 2x races and 4x replays. Bit 0 is always set (the menus' row and the
// passes outside the scene). The garage thumbnail keeps the game's 4x row in every setting, so
// this is what a scene is likely to draw, not a bound. Any thread.
uint32_t SceneSampleCounts();

}  // namespace fm4::game
