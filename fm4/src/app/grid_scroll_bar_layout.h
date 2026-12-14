// The pre-race STARTING GRID's scroll marker's place in the window (the follow-up, app\grid_scroll_bar.cpp).
// Pure, so game\grid_size_test.cpp checks it.
//
// The screen is a menu over the race (its title bar is a panel as tall as the screen), which the
// renderer lays out as the pause menu: the game's 1280 x 720 frame kept together and centred in the
// frame (renderer exec\executor.cpp HudAnchor). The frame is the race view's, `factor` times as wide
// as 16:9 (game\aspect.h Factor; below 1 taller, its 2D layer in the middle band), and the presenter
// fits it to the window with bars (`letterbox`, present_letterbox) or stretches it over the window.
#pragma once

namespace fm4::grid_scroll_bar {

struct Rect {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// `r` in the game's 1280 x 720 frame to window pixels.
inline Rect ToWindow(const Rect& r, float display_w, float display_h, float factor, bool letterbox) {
  if (display_w <= 0.0f || display_h <= 0.0f) return {};
  if (!(factor > 0.0f)) factor = 1.0f;
  const float aspect = 16.0f / 9.0f * factor;
  float fw = display_w, fh = display_h;
  if (letterbox) {
    if (display_w / display_h > aspect) {
      fw = display_h * aspect;
    } else {
      fh = display_w / aspect;
    }
  }
  const float fx = (display_w - fw) * 0.5f, fy = (display_h - fh) * 0.5f;
  auto u = [factor](float x) { return factor >= 1.0f ? 0.5f + (x - 640.0f) / (1280.0f * factor) : x / 1280.0f; };
  auto v = [factor](float y) { return factor >= 1.0f ? y / 720.0f : 0.5f + (y - 360.0f) * factor / 720.0f; };
  return {fx + u(r.x0) * fw, fy + v(r.y0) * fh, fx + u(r.x1) * fw, fy + v(r.y1) * fh};
}

}  // namespace fm4::grid_scroll_bar
