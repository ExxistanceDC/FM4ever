// Garage car limit (game\garage.cpp): what the settings page asks of it.
#pragma once

#include <cstdint>

namespace fm4::garage {

// The cars in the loaded profile's garage (queued ones included), as last counted: at the profile's
// load and at each garage-full check above the Xbox 360's 550. -1 until a profile is loaded. Any
// thread.
int32_t CarsInGarage();

}  // namespace fm4::garage
