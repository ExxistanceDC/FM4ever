// The mode select's OPTIONS prompt's place (app\options_prompt.cpp): from the game's A icon's quad in the
// presented frame to window pixels. Pure, so game\mode_select_options_test.cpp checks it.
//
// The bar's measures in its units (720 to the frame's height; the icons' quads 32 tall), measured on the mode select's
// own A SELECT / B BACK (F12s at 2560x1440, 3440x1440 and 5160x2160): from a label's ink end to the next
// icon's quad, from an icon's quad to its label's ink, the label's capitals' top below the quad's top. The keyboard's
// long key (the bar's A with the keyboard) stands a unit higher and half a unit further right than the icons' quads:
// the bar's ESC and ENTER are drawn a unit lower than a key drawn at its quad's top.
#pragma once

namespace fm4::options_prompt {

inline constexpr float kQuad = 32.0f;
inline constexpr float kLabelToQuad = 13.5f;
inline constexpr float kQuadToLabel = 6.5f;
inline constexpr float kLabelCapDown = 10.25f;
inline constexpr float kLongKeyLeft = 0.5f, kLongKeyTop = 1.0f;

// FM4ever's version at the bar's left end: its ink starts under the FORZA
// MOTORSPORT logo's left edge, guest x 88 of the screen's left third (the logo's ink at 176 of 2560 on the 16:9 F12s;
// on a wide screen the left third as the title layout moves it, the logo and the version together: 616 / 617 of 3440
// in a test run, 435 / 436 of 4183 at the player's settings), on the labels' line in their grey. It
// keeps at least kVersionGap clear of OPTIONS' button picture; else the shorter text, else none.
inline constexpr float kVersionLeft = 88.0f;
inline constexpr float kVersionGap = 40.0f;

// The A icon's quad in the presented frame (0-1 across and down), the frame's shape, whether it is the keyboard's
// long key, and the frame's left part's map (guest x -> left_a x + left_b of the frame's 1280; renderer
// exec\wide_art.h PromptAnchor).
struct Anchor {
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  float frame_aspect = 16.0f / 9.0f;
  bool long_key = false;
  float left_a = 1.0f, left_b = 0.0f;
};

// Window pixels: the scale (pixels per unit), OPTIONS' ink end and capitals' top, SELECT's picture's top and height,
// and where the version's ink starts (its capitals' top is OPTIONS').
struct Layout {
  bool ok = false;  // false: no prompt (an anchor not in the frame's lower half, or of no size)
  float s = 0.0f;
  float label_right = 0.0f, label_cap_top = 0.0f;
  float picture_top = 0.0f, picture_height = 0.0f;
  float version_left = 0.0f;
};

// `letterbox`: the presenter fits the frame to the window with bars (present_letterbox); else it fills the window.
inline Layout LayOut(const Anchor& a, float display_w, float display_h, bool letterbox) {
  Layout l;
  if (!(a.y0 > 0.5f && a.y1 > a.y0 && a.x1 > a.x0) || display_w <= 0.0f || display_h <= 0.0f) return l;
  float fw = display_w, fh = display_h;
  if (letterbox && a.frame_aspect > 0.0f) {
    if (display_w / display_h > a.frame_aspect) {
      fw = display_h * a.frame_aspect;
    } else {
      fh = display_w / a.frame_aspect;
    }
  }
  const float fx = (display_w - fw) * 0.5f, fy = (display_h - fh) * 0.5f;
  float qx0 = fx + a.x0 * fw;
  const float qy0 = fy + a.y0 * fh;
  const float quad = fy + a.y1 * fh - qy0;
  l.s = quad / kQuad;
  if (l.s <= 0.0f) return l;
  l.picture_top = qy0;
  if (a.long_key) {
    qx0 -= kLongKeyLeft * l.s;
    l.picture_top += kLongKeyTop * l.s;
  }
  l.label_right = qx0 - kLabelToQuad * l.s;
  l.label_cap_top = qy0 + kLabelCapDown * l.s;
  l.picture_height = quad;
  l.version_left = fx + (a.left_a * kVersionLeft + a.left_b) / 1280.0f * fw;
  l.ok = true;
  return l;
}

// SELECT's picture's left edge for OPTIONS' ink starting at `label_left`, the picture `aspect` (width / height) wide.
inline float PictureLeft(const Layout& l, float label_left, float aspect) {
  return label_left - kQuadToLabel * l.s - l.picture_height * aspect;
}

// Which version text goes at the bar's left end: the full one when its ink (`full_width` pixels) ends kVersionGap
// before `limit` (OPTIONS' picture's left edge), else the short one when it does, else none.
enum class VersionText { kNone, kShort, kFull };
inline VersionText ChooseVersion(const Layout& l, float full_width, float short_width, float limit) {
  const float room = limit - kVersionGap * l.s - l.version_left;
  if (!l.ok || room <= 0.0f) return VersionText::kNone;
  if (full_width <= room) return VersionText::kFull;
  return short_width <= room ? VersionText::kShort : VersionText::kNone;
}

}  // namespace fm4::options_prompt
