// A record of the race's cars, game frame by game frame (development build only): the
// test that two builds of the game code compute the same game, bit for bit (a development script
// compares two records). FM4_DEBUG_STATE_DUMP=<file> turns it on (FM4_DEBUG_STATE_DUMP_RAW=<file>
// adds the bytes themselves); with fm4_debug_fixed_dt_us
// (game\loop_rate.cpp) every game frame advances the same time, so a replay plays the same frames
// however fast the PC runs.
#pragma once

#include <cstdint>

namespace fm4::state_dump {

// The game thread, at the start of each game loop iteration's work (game\loop_rate.cpp FM4LoopDt): the
// state the last iteration left. Writes a record while the race's car list has cars.
void OnIteration(const uint8_t* base);

}  // namespace fm4::state_dump
