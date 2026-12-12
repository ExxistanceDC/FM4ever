// Where the one-off re-rate's percentage goes (app\rerate_percent.h): centred in the storage
// screen's spinner ring, from the ring's place in the presented frame (renderer exec\wide_art.h SpinnerAnchor) and the
// window. No system calls: game\rerate_test.cpp tests it.
#pragma once

namespace fm4::rerate_percent {

// The number's capitals' height as a share of the ring's (15.5 px capitals in the 99
// px ring of a 2560x1440 screen; the ring's element is 50 of the screen's 720 units).
inline constexpr float kCapToRing = 15.5f / 100.0f;

struct Place {
  bool ok = false;
  float centre_x = 0.0f, cap_top = 0.0f, cap = 0.0f;  // window pixels
};

// The ring's extent in the presented frame (0-1 both ways, as the renderer publishes it), the frame's shape (width /
// height), the window's size and whether the presenter letterboxes the frame (else it is stretched over the window).
inline Place PlaceOf(float x0, float y0, float x1, float y1, float frame_aspect, float display_w, float display_h,
                     bool letterbox) {
  Place p;
  if (!(x1 > x0 && y1 > y0) || display_w <= 0.0f || display_h <= 0.0f) return p;
  float fw = display_w, fh = display_h;
  if (letterbox && frame_aspect > 0.0f) {
    if (display_w / display_h > frame_aspect) {
      fw = display_h * frame_aspect;
    } else {
      fh = display_w / frame_aspect;
    }
  }
  const float fx = (display_w - fw) * 0.5f, fy = (display_h - fh) * 0.5f;
  const float ring = (y1 - y0) * fh;
  p.centre_x = fx + (x0 + x1) * 0.5f * fw;
  p.cap = kCapToRing * ring;
  p.cap_top = fy + (y0 + y1) * 0.5f * fh - p.cap * 0.5f;
  p.ok = p.cap > 0.0f;
  return p;
}

// The number shown for a share of the pass done (0 to 0.995: 0 to 99; 100 never shows, the pass ends with it).
inline int Percent(double fraction) {
  if (!(fraction > 0.0)) return 0;
  const int p = int(fraction * 100.0);
  return p > 99 ? 99 : p;
}

}  // namespace fm4::rerate_percent
