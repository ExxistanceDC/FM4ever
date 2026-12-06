// HUD > POWER UNITS: the unit every power readout that goes through
// FM4's unit table shows (the in-race telemetry, the upgrade shop, the car stats screens), under every UNITS choice.
// DEFAULT writes nothing; HP and KW rewrite the power record of each of the table's six unit systems.
#pragma once

#include <cstdint>

namespace fm4::power_units {

// Every game loop iteration (game\loop_rate.cpp FM4LoopDt, on the game's thread): once the unit table exists, the
// setting as it is now (fm4_power_units) is written into it when it changed. Nothing is written while it is DEFAULT
// and was never anything else.
void OnGameLoop(uint8_t* base);

}  // namespace fm4::power_units
