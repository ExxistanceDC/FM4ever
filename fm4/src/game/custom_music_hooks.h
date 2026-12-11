// The custom-music player's hooks in the game (game\custom_music_hooks.cpp).
#pragma once

#include <cstdint>

namespace fm4::custom_music_game {

// The audio thread, once per mixed frame (game\mix_frame_hook.cpp): the game's music context, and FM4's own music
// levels kept at zero where the player's music owns the context (put back when it no longer does).
void Frame(uint8_t* base);

}  // namespace fm4::custom_music_game
