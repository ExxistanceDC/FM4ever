// HOW TO PLAY with the keyboard: the opening race's controller page laid out for the keyboard.
#pragma once

#include <cstdint>

namespace fm4::howto_keyboard {

// A zip member read into [dest, dest + bytes) (game\controller_lines.cpp's hooks): when it is the HOW TO PLAY
// scene's element file or its meshes, and the keyboard is the style in use, the page is laid out for it.
void OnRead(uint8_t* base, uint32_t dest, uint32_t bytes);

}  // namespace fm4::howto_keyboard
