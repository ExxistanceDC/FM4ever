// A car whose factory colors have shader settings of their own takes them on every part when its paint changes on screen
// (game\color_settings.cpp).
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

#include "game/color_settings_rules.h"

namespace fm4::color_settings {

// Around the presentation's paint change for the body (sub_8295AB88, hooked in game\rim_paint.cpp): the settings of its
// model before it, then the change noted.
Settings Before(const uint8_t* base, uint32_t presentation);
void After(const uint8_t* base, uint32_t presentation, const Settings& before);

}  // namespace fm4::color_settings
