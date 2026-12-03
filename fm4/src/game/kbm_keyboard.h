// The KEYBOARD + MOUSE page's keyboard picture: every race key of the layout in force, under the page's
// rows.
#pragma once

#include <cstdint>

namespace fm4::kbm_keyboard {

// A zip member read into [dest, dest + bytes) (game\controller_lines.cpp's hooks): when it is the page's scene's
// element file or its meshes, and KEYBOARD + MOUSE is the page opening, the picture's quad is made in it.
void OnRead(uint8_t* base, uint32_t dest, uint32_t bytes);

// The renderer's keyboard picture source (renderer::exec::SetKeyboardPictureSource): the KEYBOARD LAYOUT in force
// (0 numpad, 1 no numpad) while the page is up, else -1. Any thread.
int RendererLayout();

}  // namespace fm4::kbm_keyboard

namespace fm4::pc_settings_menu {

// game\pc_settings_menu.cpp. KEYBOARD + MOUSE is opening (its row activated, its screen not made yet) or open.
bool KeyboardPageOpening();
// Its screen exists (created, not yet gone).
bool KeyboardPageShown();

}  // namespace fm4::pc_settings_menu
