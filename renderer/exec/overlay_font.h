// The performance overlay's text (Executor::DrawOverlayText): lines laid out in Inter
// SemiBold (renderer\thirdparty\inter, SIL OFL 1.1) and rasterized on the CPU at the exact size they
// are shown at, so they are sharp at any frame height. Plain C++ (stb_truetype), no Direct3D.
//
// A line's text: words separated by one space, groups of words by two or more (a wider gap).
// Letters are drawn grey (labels), digits and signs white (values); a word starting with '^' is
// drawn white whole ("^DLSS", "^2560X1440"), one starting with '~' grey whole ("~1%"); the marks are
// not drawn. Digits all take the widest digit's advance, so changing numbers keep their place.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace renderer::exec {

struct OverlayText {
  // The backing rectangle in texture pixels (x0, y0, x1, y1; end exclusive), clamped to the frame.
  uint32_t box[4] = {};
  // Per texel of the box, row by row: ink coverage (0-255), then the light it adds (coverage times
  // the glyph's brightness: 1 for values, 0.72 for labels).
  std::vector<uint8_t> texels;
};

// Lays out up to two lines right-aligned in the top-right corner of a `width` x `height` frame
// that the presenter shows `stretch` times wider (glyphs are narrowed by it so they keep their shape
// on screen): the first line larger. Sizes in the frame's 720p units: margin 3 from the top and
// right edges, padding 3.5, a 3 gap between the lines; the backing ends above y = 35, where the
// race HUD's top-right block starts at 42. False when there is nothing to draw or no font.
bool LayoutOverlayText(const std::vector<std::string>& lines, uint32_t width, uint32_t height,
                       float stretch, OverlayText* out);

}  // namespace renderer::exec
