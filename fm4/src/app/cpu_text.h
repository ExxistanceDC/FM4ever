// Text drawn on the CPU with stb_truetype in the open fonts the Linux package carries (fonts/ beside FM4ever:
// Liberation Sans, metric-compatible with Arial; DejaVu Sans without it), for the pictures that Windows draws with GDI
// in its own fonts: the QUIT GAME? title and the ACHIEVEMENTS page's texts where FM4's own fonts (game_font) do not
// load. The same shape of interface as game_font: em-based metrics, coverage drawn into an image's alpha.
#pragma once

#if defined(_WIN32)
#error "cpu_text.h is for the Linux build (Windows draws these texts with GDI)"
#endif

#include <string_view>

#include "app/game_ui_art.h"

namespace fm4::cpu_text {

enum class Face { kRegular, kBold };

class Font;

// The face, loaded once (any thread); null when no font file reads.
const Font* Get(Face face);

// In em units (an em is the size the text is drawn at, in pixels): the capitals' height (the H), the ascent and
// descent of the font's lines (the descent positive).
float CapHeight(const Font* font);
float Ascent(const Font* font);
float Descent(const Font* font);

// The text's width in em units, with kerning.
float Advance(const Font* font, std::u16string_view text);

// Draws the text's coverage into `image`'s alpha (kept where already higher; colour untouched), its origin at
// (x, baseline) pixels, `em` pixels to the em.
void Draw(const Font* font, std::u16string_view text, float em, float x, float baseline, game_ui_art::Image* image);

}  // namespace fm4::cpu_text
