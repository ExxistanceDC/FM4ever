// DualSense trigger effects and shift light: the player car's live values read as the
// game updates the car, turned into effects (app\dualsense_feel.h) and sent to the pad in use.
#pragma once

namespace fm4::pad_effects {

// After setup: the effects thread starts (also started by the first car update, whichever is
// first), so the dev build's light test can run at the title.
void Start();

// At shutdown, before the input system goes: the thread stops and the pad is put back (free
// triggers, the player colour).
void Stop();

// The player is driving their car (the keyboard's race keys): its update ran within the last
// 250 ms, the race is not paused and it is not a replay. *speed_kmh: the car's speed at that update. Any
// thread; reads no input (the keyboard driver asks it while reading the keys).
bool PlayerDriving(float* speed_kmh);

}  // namespace fm4::pad_effects
