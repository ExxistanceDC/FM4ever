// A bigger AI field, development build only: a probe
// that raises the game's car cap and Quick Race's AI count, and can keep the normal look above 12 cars.
// See ai_field_probe.cpp.
#pragma once

#include <cstdint>

namespace fm4::ai_field_probe {

// CForzaCommandLineParameters' constructor has run (game\guest_memory.cpp's hook; `params` the object):
// with fm4_debug_ai_field set, its field-size defaults are raised here. Does nothing in the end-user
// build (the setting is a constant 0 there).
void OnParams(uint8_t* base, uint32_t params);

// fm4_debug_ai_field_normal_look: fields over 12 cars keep the 12-car render scenario (applied by
// game\grid_size.cpp's scenario hook, which ENHANCEMENTS > GRID SIZE shares). False in the end-user build.
bool NormalLook();

}  // namespace fm4::ai_field_probe
