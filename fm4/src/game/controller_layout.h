// The driving map the game builds from the CONTROLLER page's layout (app\drive_layout.h): the
// game's own binds kept as it makes them, so the keyboard's RACE keys follow the layout in force, at once, after the
// profile loads and after every SAVE of the CONTROLLER page.
#pragma once

#include <cstdint>
#include <memory>

#include "app/drive_layout.h"

namespace fm4::controller_layout {

// The keyboard's race keys under the layout the game last built for guest user `user` (0-3); null before the
// game's first build for that user (the default layout's controls, as the bindings name them). Any thread.
std::shared_ptr<const keyboard_pad::RaceLayout> RaceLayoutFor(uint32_t user);

}  // namespace fm4::controller_layout
