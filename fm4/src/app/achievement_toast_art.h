// The achievement pop-up's pictures and its animation, apart from ImGui so the offline
// preview (src\tools\achievement_toast_preview.cpp) draws it with the same code as the game.
//
// The look is the Xbox 360 dashboard's toast (the design), drawn here from
// shapes and a system font: a dark grey pill with fully rounded ends and a
// thin lighter edge, at its left a round badge (a ring in four segments, the
// top-left one red, #FB0101, around a dark centre whose picture alternates
// between two glyphs), "ACHIEVEMENT UNLOCKED" over "15G - <name>".
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fm4::achievement_toast {

struct Image {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba;  // 8-bit R, G, B, A rows, straight alpha
};

// kLogo: the player's picture (Render's `logo`, the art folder's achievement\badge-logo.png), fitted
// into the badge's dark centre; without one, the drawn X.
enum class Glyph { kX, kTrophy, kStar, kLogo };

// The badge's centre alternates between these two. The one place to change the badge: e.g.
// {kTrophy, kStar} for a release without the X or a logo.
inline constexpr Glyph kBadgeGlyphs[2] = {Glyph::kLogo, Glyph::kTrophy};

// The toast's pictures for a pill `height` pixels tall.
struct Layers {
  int height = 0;   // H, even
  Image pill;       // the pill with the two lines of text, W x H
  Image badge;      // the ringed badge without its centre's glyph, H x H
  Image glyph[2];   // kBadgeGlyphs' pictures, the size of the badge's dark centre
};

// "15G - <name>" (only the name without a gamerscore).
std::string SecondLine(const std::string& name, uint32_t gamerscore);

// Draws the layers (`line2` is shortened with an ellipsis when the pill would grow too wide).
// `logo`: kLogo's picture (any size; square with a clear background suits it), or null / empty for
// the drawn X. False when the text could not be drawn (the shapes are then drawn without it).
bool Render(const std::string& line1, const std::string& line2, int height, Layers* out,
            const Image* logo = nullptr);

// The pill's height for a display: a fixed share of its height, whatever its shape.
int HeightFor(float display_width, float display_height);

// How long one toast shows, in seconds.
inline constexpr float kSeconds = 6.4f;

enum class Layer { kPill, kBadge, kGlyph0, kGlyph1 };

// A layer's picture (or a part of it, u / v from 0 to 1) drawn into a rectangle of the display,
// faded by `alpha`.
struct Quad {
  Layer layer;
  float x0, y0, x1, y1;
  float u0, v0, u1, v1;
  float alpha;
};
inline constexpr int kMaxQuads = 6;

// The toast `t` seconds after it appeared (0 to kSeconds), at the bottom centre of a display: the
// quads to draw, back to front. Returns how many.
int Frame(const Layers& layers, float t, float display_width, float display_height, Quad* out);

}  // namespace fm4::achievement_toast
