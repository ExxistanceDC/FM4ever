// Scripted controller input for unattended test runs.
#pragma once

#include <memory>

#include <rex/system/interfaces/input.h>

namespace fm4 {

// Wraps the SDK's default input system and, when the `fm4_input_script` cvar is set, adds a
// synthetic controller that presses buttons on a wall-clock timeline, e.g.
//   fm4_input_script = "25:A 33:A 120:START 121.5:DPAD_DOWN+A"
// Entries are `seconds:BUTTON[+BUTTON...]`; each press is held for fm4_input_hold_ms.
std::unique_ptr<rex::system::IInputSystem> CreateInputSystem(bool tool_mode);

}  // namespace fm4
