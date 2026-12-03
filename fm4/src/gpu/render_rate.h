// The rate the game's render thread draws at. FM4 draws
// every vblank only in live driving; replays, photo mode and the menus' 3D scenes ask its render
// thread for every other vblank (present interval 2), although the game thread steps them at 60.
// PC DISPLAY > FRAME RATE (fm4_frame_rate) above DEFAULT turns that 2 into 1, photo mode excepted:
// every game frame is then drawn. DEFAULT is the Xbox 360's 30 (for above 60).
//
// Stands on its own. The renderer reads the effective interval (frame sequences' records) and the
// requested one (what is a race: frame generation).
#pragma once

#include <cstdint>

namespace fm4::gpu {

// The present interval the game's render thread runs at now (CRenderThread slot 20, sub_82439980:
// rt+0xB4C): 1 = a frame every vblank, 2 = every other one. What the game asked for, unless
// FRAME RATE made a 2 a 1. 1 until the game sets it. Any thread.
uint32_t GamePresentInterval();

// The present interval the game itself asked for, before FRAME RATE: 1 in live driving,
// 2 in replays, photo mode, the pre-race intro and the menus' 3D scenes - so 1 means a race. Any
// thread.
uint32_t GameRequestedPresentInterval();

// The world's mode at its last update (world+0x174): 2 live driving, 4 replay, 5 photo mode, others
// for the scenes around a race; -1 while there is no world. Any thread.
int32_t GameWorldMode();
bool GameIsReplay();
// A race's world exists: a race or replay with the scenes around it (the pre-race scene, photo
// mode, the results) - not the menus' cars (showroom, dealership, paint shop, Autovista, car select,
// the career home), which have no world. Where REAL WHEELS applies. Any thread.
inline bool GameHasRaceWorld() { return GameWorldMode() >= 0; }

// The garage (showroom) photo mode's camera (CUI4PhotoModeCamera's update, sub_824CCBE0, game
// thread) ran within the last `within_ms` milliseconds: the menus' photo mode is up. Any thread.
bool GaragePhotoCameraRan(int64_t within_ms);

// GPU thread, at every swap: applies a change of the setting (or of the benchmark's pin) at once,
// also where the game does not set the interval every frame (the menus).
void RefreshPresentInterval();

}  // namespace fm4::gpu
