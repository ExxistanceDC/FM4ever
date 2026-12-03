// The CONTROLLER page's callout lines re-aimed at the buttons of the pad picture in use.
#pragma once

#include <cstdint>

namespace fm4::controller_lines {

// The page opened (its rows built). Its 14 line meshes were normally written already, as the scene file
// was read (OnRead); if not, they are looked for in guest memory on a thread of their own (about a
// second; until then the lines stay as the game has them).
void OnPageOpen(uint8_t* base);
// Every frame of the page's basic view: the lines aimed at the renderer's style index (pad_style::
// StyleIndex) when it changed or the meshes were just found. A guest thread.
void Aim(uint8_t* base, int style);
// The page is going: no more writes into its meshes until it opens again.
void OnPageClose();
// A zip member read into [dest, dest + bytes) (any guest thread): the scene's meshes, if it is them.
void OnRead(uint8_t* base, uint32_t dest, uint32_t bytes);

}  // namespace fm4::controller_lines
