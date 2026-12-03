// The game code's CPU level: FM4ever Setup builds fm4_game.dll for x86-64-v3 where the PC
// runs it (fm4setup/cpu_level.h). FM4ever.exe itself is x86-64-v2, so it can still start on an older PC
// and check before anything of the game code runs.
#pragma once

namespace fm4::game_code_cpu {

// An x86-64-v3 fm4_game.dll on a CPU without x86-64-v3 (an install copied from a newer PC): tells the
// player to run setup again and ends the process, before any guest code. All that has run of the DLL
// by then is its hook-table accessor (hook_slots.py's Connect(), a static initialiser), which uses no
// AVX; it has no entry point, so loading it ran none of its code. Otherwise returns.
void CheckBeforeGameCode();

}  // namespace fm4::game_code_cpu
