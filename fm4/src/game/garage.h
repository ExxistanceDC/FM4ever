// Garage car limit (game\garage.cpp): what the settings page asks of it.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::garage {

// The cars in the loaded profile's garage (queued ones included), as last counted: at the profile's
// load and at each garage-full check above the Xbox 360's 550. -1 until a profile is loaded. Any
// thread.
int32_t CarsInGarage();

// The profile's garage rows, purchased parts and change-log rows (-1 each when
// a count fails), counted through the game's connection from a hook (ctx: the
// hook's, after the guest call it wraps; profile: a loaded profile). Read-only
// SQL (SELECT COUNT). For the profile save's line (game\save_timing.h).
void CountRows(PPCContext& ctx, uint8_t* base, uint32_t profile, int64_t* cars, int64_t* parts,
               int64_t* changes);

// Development test aid fm4_debug_race_save_test, once a frame on the game's thread (ctx: the
// frame hook's, after its original): that many seconds after a race load packs the database, saves the
// loaded profile's database once, on the frame hook's own registers as the game's tuning screen does
// (test profiles only). Nothing in the end-user build.
void RaceSaveTest(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::garage
