// Keyboard and mouse as a controller: the SDK's keyboard driver on (mnk_mode) with FM4ever's own
// mapping (app\keyboard_pad.h) given to it (SDK patch 129), which knows what is on the screen - driving, a free
// camera (photo mode, the Extreme Camera, Autovista) or the menus. The KEYBOARD + MOUSE page's rows set it.
#pragma once

namespace fm4::keyboard_input {

// From the input system's factory, before the first read: the keyboard device on (unless a config turned
// mnk_mode off) and the mapping in place.
void Install();

// Which keys the keyboard's prompts show now (stage B): 0 the menus, 1 a race with the numpad layout, 2 a race with
// the no-numpad layout, 3 a free camera (photo mode, the Extreme Camera, Autovista) - what is on the screen, as the
// keys follow it. Any thread; reads no input.
int PromptSet();

}  // namespace fm4::keyboard_input
