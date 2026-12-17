#include "exec/overlay_font.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

// stb_truetype as Dear ImGui vendors it (imstb_truetype.h, v1.26; MIT or public domain): its
// functions are compiled here, static to this file.
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "imstb_truetype.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace renderer::exec {
namespace {

// Inter SemiBold 4.0 (https://github.com/rsms/inter, SIL Open Font License 1.1; the licence is
// renderer\thirdparty\inter\LICENSE.txt and THIRD-PARTY-NOTICES.txt), unmodified.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
#endif
const unsigned char kInter[] = {
#embed "../thirdparty/inter/Inter-SemiBold.ttf"
};
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

// Layout in the frame's 720p units (scaled by its height; see the header).
constexpr float kEm[2] = {15.0f, 11.0f};  // the lines' font size (em)
constexpr float kMargin = 3.0f, kPadding = 3.5f, kLineGap = 3.0f;
constexpr float kGroupGap = 13.0f;   // between groups of words (two or more spaces)
constexpr float kWordSpace = 0.8f;   // between words: this much of the font's space
constexpr float kLabelLight = 0.72f;

struct Font {
  stbtt_fontinfo info{};
  bool ok = false;
  int units_per_em = 2048;
  int cap_height = 0;   // font units, the top of 'H' above the baseline
  int digit_advance = 0;  // the widest digit's
  int space_advance = 0;
};

const Font& TheFont() {
  static const Font font = [] {
    Font f;
    if (!stbtt_InitFont(&f.info, kInter, stbtt_GetFontOffsetForIndex(kInter, 0))) return f;
    f.ok = true;
    const int head = stbtt__find_table(f.info.data, uint32_t(f.info.fontstart), "head");
    if (head) f.units_per_em = ttUSHORT(f.info.data + head + 18);
    int x0, y0, x1, y1;
    if (stbtt_GetCodepointBox(&f.info, 'H', &x0, &y0, &x1, &y1)) f.cap_height = y1;
    for (int c = '0'; c <= '9'; ++c) {
      int advance, bearing;
      stbtt_GetCodepointHMetrics(&f.info, c, &advance, &bearing);
      f.digit_advance = std::max(f.digit_advance, advance);
    }
    int bearing;
    stbtt_GetCodepointHMetrics(&f.info, ' ', &f.space_advance, &bearing);
    return f;
  }();
  return font;
}

struct Glyph {
  int codepoint;
  float x;      // pen position, texels from the line's start
  bool label;   // drawn grey
};

struct Line {
  std::vector<Glyph> glyphs;
  float width = 0;  // texels
  float sx = 0, sy = 0;  // font units -> texels
};

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

Line Lay(const Font& f, std::string_view text, float sx, float sy, float unit_x) {
  Line line;
  line.sx = sx;
  line.sy = sy;
  float x = 0;
  size_t i = 0;
  bool first = true;
  while (i < text.size()) {
    size_t spaces = 0;
    while (i < text.size() && text[i] == ' ') ++spaces, ++i;
    if (i >= text.size()) break;
    if (!first) {
      x += spaces >= 2 ? kGroupGap * unit_x : kWordSpace * float(f.space_advance) * sx;
    }
    first = false;
    // One word: its colour mark, then its characters.
    char mark = 0;
    if (text[i] == '^' || text[i] == '~') mark = text[i++];
    for (; i < text.size() && text[i] != ' '; ++i) {
      char c = text[i];
      if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
      int advance, bearing;
      stbtt_GetCodepointHMetrics(&f.info, static_cast<unsigned char>(c), &advance, &bearing);
      const bool digit = IsDigit(c);
      const float cell = float(digit ? f.digit_advance : advance) * sx;
      // A digit is centred in the widest digit's cell.
      const float offset = digit ? float(f.digit_advance - advance) * 0.5f * sx : 0.0f;
      const bool letter = c >= 'A' && c <= 'Z';
      const bool label = mark == '~' || (mark != '^' && letter);
      line.glyphs.push_back({static_cast<unsigned char>(c), x + offset, label});
      x += cell;
    }
  }
  line.width = x;
  return line;
}

}  // namespace

bool LayoutOverlayText(const std::vector<std::string>& lines, uint32_t width, uint32_t height,
                       float stretch, OverlayText* out) {
  const Font& f = TheFont();
  if (!f.ok || !width || !height || lines.empty()) return false;
  const float unit = float(height) / 720.0f;  // texels per 720p unit, down
  const float k = stretch > 0.0f ? stretch : 1.0f;  // below 1: a taller frame, shown narrower
  const float unit_x = unit / k;  // across: the presenter widens the frame by k
  const size_t count = std::min<size_t>(lines.size(), 2);
  Line laid[2];
  float text_width = 0;
  for (size_t i = 0; i < count; ++i) {
    const float sy = kEm[i] * unit / float(f.units_per_em);
    laid[i] = Lay(f, lines[i], sy / k, sy, unit_x);
    text_width = std::max(text_width, laid[i].width);
  }
  if (text_width <= 0) return false;
  // The backing: right-aligned kMargin from the frame's right edge, from kMargin down.
  const float right = float(width) - kMargin * unit_x;
  float box_height = 2.0f * kPadding * unit;
  for (size_t i = 0; i < count; ++i) {
    box_height += float(f.cap_height) * laid[i].sy + (i ? kLineGap * unit : 0.0f);
  }
  const float box_x0 = right - text_width - 2.0f * kPadding * unit_x;
  const float box_y0 = kMargin * unit;
  const int x0 = std::clamp(int(std::floor(box_x0)), 0, int(width));
  const int y0 = std::clamp(int(std::floor(box_y0)), 0, int(height));
  const int x1 = std::clamp(int(std::ceil(right)), 0, int(width));
  const int y1 = std::clamp(int(std::ceil(box_y0 + box_height)), 0, int(height));
  if (x1 <= x0 || y1 <= y0) return false;
  const int w = x1 - x0, h = y1 - y0;
  std::vector<float> ink(size_t(w) * h, 0.0f), light(size_t(w) * h, 0.0f);
  std::vector<uint8_t> glyph;
  float top = box_y0 + kPadding * unit;  // the line's cap top
  for (size_t i = 0; i < count; ++i) {
    const Line& line = laid[i];
    // Whole-texel baseline (crisp horizontal strokes); the pen keeps its fraction across.
    const int baseline = int(std::lround(top + float(f.cap_height) * line.sy));
    const float start = right - kPadding * unit_x - line.width;
    for (const Glyph& g : line.glyphs) {
      if (g.codepoint == ' ') continue;
      const float pen = start + g.x;
      const float whole = std::floor(pen);
      int gx0, gy0, gx1, gy1;
      stbtt_GetCodepointBitmapBoxSubpixel(&f.info, g.codepoint, line.sx, line.sy, pen - whole, 0.0f,
                                          &gx0, &gy0, &gx1, &gy1);
      const int gw = gx1 - gx0, gh = gy1 - gy0;
      if (gw <= 0 || gh <= 0) continue;
      glyph.assign(size_t(gw) * gh, 0);
      stbtt_MakeCodepointBitmapSubpixel(&f.info, glyph.data(), gw, gh, gw, line.sx, line.sy,
                                        pen - whole, 0.0f, g.codepoint);
      const float brightness = g.label ? kLabelLight : 1.0f;
      for (int y = 0; y < gh; ++y) {
        const int ty = baseline + gy0 + y - y0;
        if (ty < 0 || ty >= h) continue;
        for (int x = 0; x < gw; ++x) {
          const int tx = int(whole) + gx0 + x - x0;
          if (tx < 0 || tx >= w) continue;
          const float a = float(glyph[size_t(y) * gw + x]) / 255.0f;
          if (a <= 0) continue;
          const size_t t = size_t(ty) * w + tx;
          ink[t] += a;
          light[t] += a * brightness;
        }
      }
    }
    top += float(f.cap_height) * line.sy + kLineGap * unit;
  }
  out->box[0] = uint32_t(x0);
  out->box[1] = uint32_t(y0);
  out->box[2] = uint32_t(x1);
  out->box[3] = uint32_t(y1);
  out->texels.resize(size_t(w) * h * 2);
  for (size_t t = 0; t < ink.size(); ++t) {
    const float a = std::min(ink[t], 1.0f);
    const float l = ink[t] > 1.0f ? light[t] / ink[t] : light[t];
    out->texels[t * 2] = uint8_t(std::lround(a * 255.0f));
    out->texels[t * 2 + 1] = uint8_t(std::lround(std::min(l, 1.0f) * 255.0f));
  }
  return true;
}

bool InterHas(std::u32string_view text) {
  const Font& f = TheFont();
  if (!f.ok) return false;
  for (char32_t c : text) {
    if (c != U' ' && !stbtt_FindGlyphIndex(&f.info, int(c))) return false;
  }
  return true;
}

float InterCapHeight() {
  const Font& f = TheFont();
  return f.ok ? float(f.cap_height) / float(f.units_per_em) : 0.727f;
}

bool InterInk(std::u32string_view text, float* left, float* right) {
  const Font& f = TheFont();
  if (!f.ok) return false;
  float pen = 0.0f, lo = 0.0f, hi = 0.0f;
  bool any = false;
  for (char32_t c : text) {
    int advance, bearing;
    stbtt_GetCodepointHMetrics(&f.info, int(c), &advance, &bearing);
    int x0, y0, x1, y1;
    if (c != U' ' && stbtt_GetCodepointBox(&f.info, int(c), &x0, &y0, &x1, &y1)) {
      const float a = pen + float(x0), b = pen + float(x1);
      lo = any ? std::min(lo, a) : a;
      hi = any ? std::max(hi, b) : b;
      any = true;
    }
    pen += float(advance);
  }
  if (!any) return false;
  *left = lo / float(f.units_per_em);
  *right = hi / float(f.units_per_em);
  return true;
}

void InterDraw(std::u32string_view text, float em, float x, float baseline, uint8_t* alpha, int width, int height) {
  const Font& f = TheFont();
  if (!f.ok || em <= 0.0f) return;
  const float scale = em / float(f.units_per_em);
  std::vector<uint8_t> glyph;
  float pen = x;
  const float base_whole = std::floor(baseline);
  const float base_frac = baseline - base_whole;
  for (char32_t c : text) {
    int advance, bearing;
    stbtt_GetCodepointHMetrics(&f.info, int(c), &advance, &bearing);
    if (c != U' ') {
      const float whole = std::floor(pen);
      int gx0, gy0, gx1, gy1;
      stbtt_GetCodepointBitmapBoxSubpixel(&f.info, int(c), scale, scale, pen - whole, base_frac, &gx0, &gy0, &gx1,
                                          &gy1);
      const int gw = gx1 - gx0, gh = gy1 - gy0;
      if (gw > 0 && gh > 0) {
        glyph.assign(size_t(gw) * gh, 0);
        stbtt_MakeCodepointBitmapSubpixel(&f.info, glyph.data(), gw, gh, gw, scale, scale, pen - whole, base_frac,
                                          int(c));
        for (int y = 0; y < gh; ++y) {
          const int ty = int(base_whole) + gy0 + y;
          if (ty < 0 || ty >= height) continue;
          for (int gx = 0; gx < gw; ++gx) {
            const int tx = int(whole) + gx0 + gx;
            if (tx < 0 || tx >= width) continue;
            uint8_t& p = alpha[size_t(ty) * width + tx];
            p = std::max(p, glyph[size_t(y) * gw + gx]);
          }
        }
      }
    }
    pen += float(advance) * scale;
  }
}

}  // namespace renderer::exec
