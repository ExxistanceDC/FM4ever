// FM4ever's version in the title screen's bottom-right corner (app\title_version.cpp):
// its place in the window. Pure, so game\mode_select_options_test.cpp checks it.
//
// The title's presented frame is 16:9 times the title's factor k (aspect::TitleFactor once the car panels have wide
// art; at least 1), as large as the window holds, centred - as quit_dialog's B row places itself. Its right third
// keeps to the frame's right edge (the executor's title layout), so the corner is the frame's: the text's ink ends
// kTitleVersionRight units in from the right edge, its baseline kTitleVersionUp units up from the bottom, in the dark
// corner past the car panel's white edge (the design, 16:9: right at 2530 of 2560, capitals' top 1398 of 1440).
// Below 16:9 (the Deck's 16:10: factor 0.9) the title is laid out taller, its car panels zoomed to the window's height
// and cut at the sides, and its bottom-right corner is the panel's grille (F12 at 1280x800): no dark
// corner is left, so the version is not shown there (the mode select's bar has it).
#pragma once

#include <algorithm>

namespace fm4::title_version {

inline constexpr float kTitleVersionRight = 15.0f;
inline constexpr float kTitleVersionUp = 12.0f;
// The widest text the corner takes at full size, in units, and the width a wider one is drawn at: "FM4ever 0.7.9" is
// 81 units, and a hotfix's fourth part (0.7.9.1, 90 units) ran into the car panel's white edge.
inline constexpr float kTitleVersionWidest = 84.0f, kTitleVersionFitted = 81.0f;

// Window pixels: the scale (pixels per unit), the ink's right end and the capitals' top.
struct Corner {
  bool ok = false;
  float s = 0.0f;
  float right = 0.0f, cap_top = 0.0f;
};

// The capitals' height for a text `width` units wide at `cap`: `cap` itself where it fits the corner, else smaller.
inline float FittedCap(float cap, float width) {
  return width > kTitleVersionWidest ? cap * kTitleVersionFitted / width : cap;
}

// `k` the title's factor (1 at 16:9; below 16:9 none), `cap` the face's capitals' height in units.
inline Corner CornerOf(float display_w, float display_h, float k, float cap) {
  Corner c;
  if (display_w <= 0.0f || display_h <= 0.0f || k < 0.999f) return c;
  k = std::max(1.0f, k);
  const float frame_h = std::min(display_h, display_w / (16.0f / 9.0f * k));
  const float frame_w = frame_h * 16.0f / 9.0f * k;
  c.s = frame_h / 720.0f;
  c.right = (display_w + frame_w) * 0.5f - kTitleVersionRight * c.s;
  c.cap_top = (display_h + frame_h) * 0.5f - (kTitleVersionUp + cap) * c.s;
  c.ok = c.s > 0.0f;
  return c;
}

}  // namespace fm4::title_version
