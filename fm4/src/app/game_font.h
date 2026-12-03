// FM4's own UI fonts for the port's pages: the game's vector fonts, read from the
// player's media\UI\Fonts.zip at run time (nothing of the game ships) and drawn on the CPU the way
// the game draws them. fontmap.xml: A = Swiss 721 Bold Condensed (titles, menu rows, numbers),
// B = Swiss 721 Medium (descriptions, labels); D = the pop-ups' titles (fontmap "D bold"; fitted to the game's
// SETUP MANAGER and BUY CAR? titles).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "app/game_ui_art.h"

namespace fm4::game_font {

enum class Face { kA, kB, kD };

class Font;

// The face, loaded once (any thread); null when it cannot be read (the caller keeps its own font).
// (game_font_files.cpp; the rest of this is game_font.cpp, which needs nothing else.)
const Font* Get(Face face);

// A font from a *_vector_aa.dt file's bytes; null when they are not one this reader knows.
std::unique_ptr<Font, void (*)(Font*)> Load(const std::vector<uint8_t>& bytes);
size_t GlyphCount(const Font* font);

// Metrics in em units (an em is the size the text is drawn at, in pixels): the capitals' height
// (the H), the highest and lowest ink of any glyph.
float CapHeight(const Font* font);
float Ascent(const Font* font);
float Descent(const Font* font);  // below the baseline, positive

// The text's width (the glyphs' advances) in em units.
float Advance(const Font* font, std::u16string_view text);

// Draws the text's coverage into `image`'s alpha (kept where already higher; colour untouched), its
// origin at (x, baseline) pixels, `em` pixels to the em.
void Draw(const Font* font, std::u16string_view text, float em, float x, float baseline,
          game_ui_art::Image* image);

}  // namespace fm4::game_font
