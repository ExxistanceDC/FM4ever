// GAMEPLAY's credit line: INSPIRED BY PROJECT FORZA PLUS 4, small and grey, centred
// under the page's table, just above its bottom rule. FM4ever draws it over the page
// (the scene has no free text there), placed from the frame as the renderer laid it out
// (renderer exec\wide_art.h PromptAnchor, the mode select's OPTIONS prompt's anchor,
// app\options_prompt_layout.h): across, between the table's edges (PlaceOf); its height
// and size from the game's own A icon of the page's button bar. Shown while the page is.
#pragma once

#include <cstdint>

#include "app/options_prompt_layout.h"

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::gameplay_credit {

inline constexpr const char* kText = "INSPIRED BY PROJECT FORZA PLUS 4";

// Measured on the F10 of the page (16:9 units): the bar's A icon's quad from
// x 820.5, y 657.75 (SAVE's ink from x 859, its capitals' top at y 668: options_prompt_layout.h's kQuadToLabel and
// kLabelCapDown); the middle column's centre x 566 (its header's divider between CATEGORY and ADJUSTABLE OPTION, the
// column's rules running x 185-950); the bottom rule the button bar sits under at y 653. The line: centred on the
// column, just above that rule:
// its capitals' top at y 636, so about 8 units clear of the rule under its 8.9-unit capitals.
inline constexpr float kCentreFromQuadLeft = 566.0f - 820.5f;
inline constexpr float kCapTopFromQuadTop = 636.0f - 657.75f;

// The line's place in window pixels: its centre x and capitals' top, and the scale (pixels per unit).
struct Place {
  bool ok = false;
  float s = 0.0f, centre_x = 0.0f, cap_top = 0.0f;
};

// The presented frame's left edge and width in the window, as the presenter fits it (options_prompt::LayOut's rule:
// letterboxed by present_letterbox, else stretched over the window).
inline void FrameFit(float frame_aspect, float display_w, float display_h, bool letterbox, float* fx, float* fw) {
  *fw = display_w;
  if (letterbox && frame_aspect > 0.0f && display_w / display_h > frame_aspect) *fw = display_h * frame_aspect;
  *fx = (display_w - *fw) * 0.5f;
}

// From the bar's A icon (options_prompt::Anchor) in a window `display_w` x `display_h`, and the
// table's edges (`table_left`, `table_right`: renderer exec\wide_art.h PromptAnchor, the presented
// frame's 0-1; 0 / 0 none). Below 16:9 (the Steam Deck's 16:10) the page's rows are spread k as
// tall about their places (renderer HudAnchorRows), so the line's height above the bar is k times
// its units. Across: centred between the table's left edge (where the rule under CATEGORY /
// ADJUSTABLE OPTION starts) and the divider before the description panel, as the frame's layout
// put them. Not from the A icon: the game lays the page out anew for a wide frame and its parts do
// not move together (the player's seq-9889 at 2.04:1, in its own units: the rule from x 117, the
// divider at 995.5, the A at 853.7, against 185 / 950 / 820.5 at 16:9), so a fixed offset from the
// A put the line right of the span's centre. Without the table in the frame: the A's offset.
inline Place PlaceOf(const options_prompt::Anchor& a, float table_left, float table_right, float display_w,
                     float display_h, bool letterbox) {
  Place p;
  const options_prompt::Layout l = options_prompt::LayOut(a, display_w, display_h, letterbox);
  if (!l.ok) return p;
  // The A icon's quad (LayOut moves the keyboard's long key's to where the icon's would be).
  const float qx0 = l.label_right + options_prompt::kLabelToQuad * l.s;
  const float qy0 = l.picture_top;
  const float k = a.frame_aspect > 0.0f && a.frame_aspect < 16.0f / 9.0f ? (16.0f / 9.0f) / a.frame_aspect : 1.0f;
  p.s = l.s;
  if (table_left > 0.0f && table_right > table_left) {
    float fx, fw;
    FrameFit(a.frame_aspect, display_w, display_h, letterbox, &fx, &fw);
    p.centre_x = fx + (table_left + table_right) * 0.5f * fw;
  } else {
    p.centre_x = qx0 + kCentreFromQuadLeft * l.s;
  }
  p.cap_top = qy0 + kCapTopFromQuadTop * k * l.s;
  p.ok = true;
  return p;
}

// ReXApp::OnPostSetup: the app context the line is drawn on.
void Initialize(rex::ui::WindowedAppContext* context);
// The GAMEPLAY page is up (game thread, from the page's input, once a game frame while it is): the line
// shows. It goes with the page: once kFramesKept game loop iterations pass without a Show, or at Hide.
// (Earlier it stayed 0.5 s after the last Show, drawn over My Profile's list; the page leaves in a cut, frame
// 9960 the last with it, 9961 My Profile's list, so the line must leave in the same frame. The page has no
// fade either way: it slides in with its button bar, which the line already follows, and is cut on leaving.)
void Show();
// The GAMEPLAY screen is gone (game thread, the page's screen freed): the line goes now.
void Hide();
// Iterations counted since the last Show while the line still draws. The loop counts an iteration as it ends, after
// the page's input, so while the page is up the count since a Show is 0 or 1; 2 lets one iteration without the input
// pass, so the line never blinks. On leaving it goes as the second iteration without the page ends: the game thread is
// ahead of the picture shown by about the renderer's frames in flight, so on screen that is within a frame or two
// of the cut, against 0.5 s (60 frames at 120 fps) before.
inline constexpr uint64_t kFramesKept = 2;

}  // namespace fm4::gameplay_credit
