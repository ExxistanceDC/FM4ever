// Wheels drawn centered in their arches on the cars whose bodies FM4 modeled off their axles
// (game\wheel_fix.cpp, the table in game\wheel_fix_rules.h). Draw only: the physics is not touched.
#pragma once

#include <cstdint>

namespace fm4::wheel_fix {

// Called at the start of every car's playback into a view (sub_82312F60, game\car_shadow.cpp's hook), before its
// wheels are drawn: moves the drawn wheel matrices of a listed car's axle along the car.
void BeforePlayback(uint8_t* base, uint32_t presentation);

}  // namespace fm4::wheel_fix
