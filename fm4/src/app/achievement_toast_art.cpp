// The achievement pop-up's pictures and animation; see achievement_toast_art.h.
//
// Every shape is a signed distance (in pixels) turned into coverage, so the pictures are drawn
// sharp at the display's own size, never scaled. The proportions, in units of the pill's height H
// (after the 360 dashboard's toast, the player's references ref-achievement.webp / ref-trophy.webp):
//   - pill: H tall, ends fully rounded, a light edge about 0.028 H; at least 6 H wide, wider for
//     a long line, at most 12 H;
//   - badge: concentric with the pill's left end; plate radius 0.44, ring 0.285 to 0.392 split by a
//     cross of gaps 0.068 wide, its top-left quarter red (#FB0101, as the glyphs); dark centre radius
//     0.245; a logo fitted into a 0.40 square there, clipped to a circle of 0.235;
//   - text from 1.14: capitals 0.165 tall, baselines at 0.42 and 0.76.
#include "app/achievement_toast_art.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>  // GDI: the text in Segoe UI
#else
// Linux: the text with stb_truetype (ImGui's copy) in the open fonts beside FM4ever (fonts/).
#include <filesystem>
#include <fstream>
#include <vector>
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>

namespace fm4::achievement_toast {
namespace {

struct Rgb {
  float r, g, b;
};

// Colours (sRGB 0-255).
constexpr Rgb kPillTop = {62, 63, 66}, kPillBottom = {40, 41, 44}, kPillEdge = {122, 124, 128};
constexpr Rgb kPlate = {27, 28, 30}, kPlateEdge = {98, 100, 104};
// The accent (the ring's lit segment and the drawn glyphs): the player's red, #FB0101.
constexpr Rgb kAccent = {251, 1, 1};
constexpr Rgb kGreyIn = {98, 100, 104}, kGreyOut = {150, 152, 156};
constexpr Rgb kCentreTop = {44, 45, 48}, kCentreBottom = {16, 16, 18};
#if defined(_WIN32)
using Ink = COLORREF;
constexpr Ink kLine1 = RGB(240, 240, 240), kLine2 = RGB(200, 202, 205);
#else
using Ink = Rgb;
constexpr Ink kLine1 = {240, 240, 240}, kLine2 = {200, 202, 205};
#endif

// Layout, in H.
constexpr float kMaxWidth = 12.0f, kEdge = 0.028f;
constexpr float kTextX = 1.14f, kTextRight = 0.62f, kCap = 0.165f;
constexpr float kBaseline1 = 0.42f, kBaseline2 = 0.76f;
constexpr float kPlateR = 0.44f, kPlateEdgeWidth = 0.022f, kRingIn = 0.285f, kRingOut = 0.392f;
constexpr float kRingGap = 0.034f, kCentreR = 0.245f, kGlyphBox = 0.5f;
constexpr float kLogoBox = 0.40f, kLogoClip = 0.235f;
// Style::mark: the picture's height, the space at its left and between it and the text, and right of the text.
constexpr float kMarkHeight = 0.56f, kMarkSpace = 0.27f, kMarkRight = 0.36f;

// The display: the pill's height a share of the display's, its bottom this far above the bottom.
constexpr float kHeightShare = 0.07f, kBottomGap = 0.075f;

// The animation (seconds): the badge pops up in a small round pill, the pill opens to the right
// (the text uncovered as it goes), holds, closes back to the badge, which shrinks away.
constexpr float kPop = 0.30f, kOpen = 0.45f, kClose = 0.40f, kShrink = 0.25f;
// The badge's centre turns over (a flip about its vertical axis, kFlip long) at these times,
// changing glyph halfway: kBadgeGlyphs[0] first, then [1], [0], [1].
constexpr float kFlips[] = {1.7f, 3.3f, 4.9f};
constexpr float kFlip = 0.5f;

float Clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float Len(float x, float y) { return std::sqrt(x * x + y * y); }
Rgb Mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
// A signed distance in pixels to coverage (a one-pixel ramp).
float Cover(float d) { return Clamp01(0.5f - d); }

void Put(Image& image, uint32_t x, uint32_t y, Rgb c, float a) {
  uint8_t* p = &image.rgba[(size_t(y) * image.width + x) * 4];
  p[0] = uint8_t(std::lround(std::clamp(c.r, 0.0f, 255.0f)));
  p[1] = uint8_t(std::lround(std::clamp(c.g, 0.0f, 255.0f)));
  p[2] = uint8_t(std::lround(std::clamp(c.b, 0.0f, 255.0f)));
  p[3] = uint8_t(std::lround(Clamp01(a) * 255.0f));
}

void Allocate(Image& image, uint32_t width, uint32_t height) {
  image.width = width;
  image.height = height;
  image.rgba.assign(size_t(width) * height * 4, 0);
}

// Signed distances (units of the caller's choice; y down).
float Box(float px, float py, float cx, float cy, float hx, float hy, float r = 0.0f) {
  const float dx = std::abs(px - cx) - (hx - r), dy = std::abs(py - cy) - (hy - r);
  return Len(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r;
}
float Circle(float px, float py, float cx, float cy, float r) { return Len(px - cx, py - cy) - r; }
float Capsule(float px, float py, float ax, float ay, float bx, float by, float r) {
  const float ex = bx - ax, ey = by - ay, wx = px - ax, wy = py - ay;
  const float t = Clamp01((wx * ex + wy * ey) / (ex * ex + ey * ey));
  return Len(wx - ex * t, wy - ey * t) - r;
}
// An ellipse's distance, close enough near its outline (where the edge's coverage is decided).
float Ellipse(float px, float py, float cx, float cy, float a, float b) {
  const float x = px - cx, y = py - cy;
  const float k0 = Len(x / a, y / b), k1 = Len(x / (a * a), y / (b * b));
  return k1 > 0.0f ? k0 * (k0 - 1.0f) / k1 : -std::min(a, b);
}
float Polygon(const float (*v)[2], int n, float px, float py) {
  float d = (px - v[0][0]) * (px - v[0][0]) + (py - v[0][1]) * (py - v[0][1]);
  float s = 1.0f;
  for (int i = 0, j = n - 1; i < n; j = i, ++i) {
    const float ex = v[j][0] - v[i][0], ey = v[j][1] - v[i][1];
    const float wx = px - v[i][0], wy = py - v[i][1];
    const float t = Clamp01((wx * ex + wy * ey) / (ex * ex + ey * ey));
    const float bx = wx - ex * t, by = wy - ey * t;
    d = std::min(d, bx * bx + by * by);
    const bool c1 = py >= v[i][1], c2 = py < v[j][1], c3 = ex * wy > ey * wx;
    if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) s = -s;
  }
  return s * std::sqrt(d);
}

// The glyphs, in units of H around the badge's centre.
float GlyphDistance(Glyph glyph, float x, float y) {
  switch (glyph) {
    case Glyph::kLogo:  // no picture: the X
    case Glyph::kX: {
      // A plain X: two rounded strokes.
      constexpr float a = 0.112f, r = 0.040f;
      return std::min(Capsule(x, y, -a, -a, a, a, r), Capsule(x, y, -a, a, a, -a, r));
    }
    case Glyph::kTrophy: {
      y -= 0.006f;  // its ink centred
      // The cup: half an ellipse under a lip.
      float d = std::max(Ellipse(x, y, 0.0f, -0.135f, 0.118f, 0.145f), -(y + 0.135f));
      d = std::min(d, Box(x, y, 0.0f, -0.143f, 0.132f, 0.017f, 0.008f));
      // The handles: the outer halves of two rings.
      for (float side : {-1.0f, 1.0f}) {
        const float ring = std::abs(Circle(x, y, side * 0.112f, -0.085f, 0.052f)) - 0.017f;
        d = std::min(d, std::max(ring, 0.09f - side * x));
      }
      // The stem and the two-step base.
      d = std::min(d, Box(x, y, 0.0f, 0.045f, 0.022f, 0.045f));
      d = std::min(d, Box(x, y, 0.0f, 0.095f, 0.062f, 0.014f, 0.005f));
      d = std::min(d, Box(x, y, 0.0f, 0.128f, 0.092f, 0.020f, 0.006f));
      return d;
    }
    case Glyph::kStar: {
      float v[10][2];
      for (int i = 0; i < 10; ++i) {
        const float r = (i % 2) ? 0.072f : 0.175f;
        const float angle = -1.5707964f + float(i) * 0.62831855f;
        v[i][0] = r * std::cos(angle);
        v[i][1] = r * std::sin(angle) + 0.012f;
      }
      return Polygon(v, 10, x, y);
    }
  }
  return 1.0f;
}

void DrawPill(Image& image, int width, int height, float corner) {
  Allocate(image, uint32_t(width), uint32_t(height));
  const float h = float(height), w = float(width), r = h * std::clamp(corner, 0.0f, 0.5f);
  const float edge = std::max(1.0f, std::round(kEdge * h));
  for (int y = 0; y < height; ++y) {
    const float py = float(y) + 0.5f;
    const Rgb fill = Mix(kPillTop, kPillBottom, py / h);
    for (int x = 0; x < width; ++x) {
      const float px = float(x) + 0.5f;
      const float d = Box(px, py, w * 0.5f, h * 0.5f, w * 0.5f, h * 0.5f, r);
      // Outside the outline the colour is the edge's, so a scaled picture has no dark fringe.
      Put(image, uint32_t(x), uint32_t(y), Mix(fill, kPillEdge, Clamp01(d + edge + 0.5f)), Cover(d));
    }
  }
}

void DrawBadge(Image& image, int height) {
  Allocate(image, uint32_t(height), uint32_t(height));
  const float h = float(height), c = h * 0.5f;
  const float edge = std::max(1.0f, std::round(kPlateEdgeWidth * h));
  const float r_in = kRingIn * h, r_out = kRingOut * h, gap = kRingGap * h, r_centre = kCentreR * h;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < height; ++x) {
      const float dx = float(x) + 0.5f - c, dy = float(y) + 0.5f - c, rr = Len(dx, dy);
      const float d_plate = rr - kPlateR * h;
      Rgb colour = Mix(kPlateEdge, kPlate, Cover(d_plate + edge));
      // The ring's four segments.
      float d_ring = std::max(rr - r_out, r_in - rr);
      d_ring = std::max(d_ring, std::max(gap - std::abs(dx), gap - std::abs(dy)));
      const float t = Clamp01((rr - r_in) / (r_out - r_in));
      const Rgb segment = (dx < 0.0f && dy < 0.0f) ? kAccent : Mix(kGreyIn, kGreyOut, t);
      colour = Mix(colour, segment, Cover(d_ring));
      // The dark centre, lighter at the top.
      const Rgb centre = Mix(kCentreTop, kCentreBottom, Clamp01((dy + r_centre) / (2.0f * r_centre)));
      colour = Mix(colour, centre, Cover(rr - r_centre));
      Put(image, uint32_t(x), uint32_t(y), colour, Cover(d_plate));
    }
  }
}

void DrawGlyph(Image& image, Glyph glyph, int size, int height) {
  Allocate(image, uint32_t(size), uint32_t(size));
  const float h = float(height), c = float(size) * 0.5f;
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      const float d = GlyphDistance(glyph, (float(x) + 0.5f - c) / h, (float(y) + 0.5f - c) / h) * h;
      Put(image, uint32_t(x), uint32_t(y), kAccent, Cover(d));
    }
  }
}

// The logo fitted (its proportions kept) into a kLogoBox square at the centre of a `size` square,
// clipped to a circle of kLogoClip: each pixel the average of up to 8x8 bilinear samples of the
// logo, premultiplied (a large picture shrunk without shimmer or dark edges).
void DrawLogo(Image& image, const Image& logo, int size, int height) {
  Allocate(image, uint32_t(size), uint32_t(size));
  const float h = float(height), c = float(size) * 0.5f, box = kLogoBox * h;
  const float scale = box / float(std::max(logo.width, logo.height));  // logo pixels to the box's
  const float w = float(logo.width) * scale, lh = float(logo.height) * scale;
  const float x0 = c - w * 0.5f, y0 = c - lh * 0.5f;
  const int n = std::clamp(int(std::ceil(1.0f / scale)), 1, 8);
  auto texel = [&](int x, int y, int ch) {
    x = std::clamp(x, 0, int(logo.width) - 1);
    y = std::clamp(y, 0, int(logo.height) - 1);
    return float(logo.rgba[(size_t(y) * logo.width + x) * 4 + ch]);
  };
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      float sum[4] = {};
      for (int sy = 0; sy < n; ++sy) {
        for (int sx = 0; sx < n; ++sx) {
          const float px = float(x) + (float(sx) + 0.5f) / float(n), py = float(y) + (float(sy) + 0.5f) / float(n);
          const float u = (px - x0) / scale - 0.5f, v = (py - y0) / scale - 0.5f;
          if (u < -0.5f || v < -0.5f || u > float(logo.width) - 0.5f || v > float(logo.height) - 0.5f) continue;
          const int iu = int(std::floor(u)), iv = int(std::floor(v));
          const float fu = u - float(iu), fv = v - float(iv);
          const float wts[4] = {(1 - fu) * (1 - fv), fu * (1 - fv), (1 - fu) * fv, fu * fv};
          const int xs[4] = {iu, iu + 1, iu, iu + 1}, ys[4] = {iv, iv, iv + 1, iv + 1};
          for (int k = 0; k < 4; ++k) {
            const float a = texel(xs[k], ys[k], 3) / 255.0f * wts[k];
            sum[0] += texel(xs[k], ys[k], 0) * a;
            sum[1] += texel(xs[k], ys[k], 1) * a;
            sum[2] += texel(xs[k], ys[k], 2) * a;
            sum[3] += a;
          }
        }
      }
      const float alpha = sum[3] / float(n * n);
      const Rgb colour = sum[3] > 0.0f ? Rgb{sum[0] / sum[3], sum[1] / sum[3], sum[2] / sum[3]} : Rgb{0, 0, 0};
      const float clip = Cover(Len(float(x) + 0.5f - c, float(y) + 0.5f - c) - kLogoClip * h);
      Put(image, uint32_t(x), uint32_t(y), colour, alpha * clip);
    }
  }
}

// A picture of flat shapes at another size with its edges sharp, larger or smaller: each pixel counts, of 8x8 points,
// those inside the shape - where the picture's own coverage, read between its pixels (Catmull-Rom), is over a half.
// Its colour is the opaque pixels' own.
void DrawMark(Image& image, const Image& mark, int width, int height) {
  Allocate(image, uint32_t(width), uint32_t(height));
  const int mw = int(mark.width), mh = int(mark.height);
  Rgb sum = {0, 0, 0};
  float opaque = 0.0f;
  for (size_t i = 0; i < size_t(mw) * mh; ++i) {
    const uint8_t* p = &mark.rgba[i * 4];
    if (p[3] < 255) continue;
    sum = {sum.r + float(p[0]), sum.g + float(p[1]), sum.b + float(p[2])};
    opaque += 1.0f;
  }
  const Rgb colour = opaque > 0.0f ? Rgb{sum.r / opaque, sum.g / opaque, sum.b / opaque} : kAccent;
  auto coverage = [&](int x, int y) {
    return x < 0 || y < 0 || x >= mw || y >= mh ? 0.0f : float(mark.rgba[(size_t(y) * mw + x) * 4 + 3]) / 255.0f;
  };
  auto weights = [](float f, float w[4]) {
    w[0] = ((-0.5f * f + 1.0f) * f - 0.5f) * f;
    w[1] = (1.5f * f - 2.5f) * f * f + 1.0f;
    w[2] = ((-1.5f * f + 2.0f) * f + 0.5f) * f;
    w[3] = (0.5f * f - 0.5f) * f * f;
  };
  constexpr int kPoints = 8;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      int inside = 0;
      for (int sy = 0; sy < kPoints; ++sy) {
        const float v = (float(y) + (float(sy) + 0.5f) / kPoints) * float(mh) / float(height) - 0.5f;
        const int iv = int(std::floor(v));
        float wy[4];
        weights(v - float(iv), wy);
        for (int sx = 0; sx < kPoints; ++sx) {
          const float u = (float(x) + (float(sx) + 0.5f) / kPoints) * float(mw) / float(width) - 0.5f;
          const int iu = int(std::floor(u));
          float wx[4];
          weights(u - float(iu), wx);
          float a = 0.0f;
          for (int j = 0; j < 4; ++j) {
            for (int i = 0; i < 4; ++i) a += wx[i] * wy[j] * coverage(iu + i - 1, iv + j - 1);
          }
          if (a > 0.5f) ++inside;
        }
      }
      Put(image, uint32_t(x), uint32_t(y), colour, float(inside) / float(kPoints * kPoints));
    }
  }
}

#if defined(_WIN32)
std::wstring Wide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0);
  std::wstring out(size_t(std::max(n, 0)), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), out.data(), n);
  return out;
}

// GDI text in the pill: Segoe UI (Windows' interface face; Arial without it), capitals `cap`
// pixels tall, grey-scale antialiased.
class TextDrawer {
 public:
  explicit TextDrawer(float cap) {
    dc_ = CreateCompatibleDC(nullptr);
    if (!dc_) return;
    const wchar_t* face = L"Segoe UI";
    float cap_ratio = 0.70f;
    // The capitals' share of the em: the H's ink height at a 1000-pixel em.
    for (int attempt = 0; attempt < 2; ++attempt) {
      HFONT probe = Make(face, 1000);
      HGDIOBJ old = SelectObject(dc_, probe);
      wchar_t got[LF_FACESIZE] = {};
      GetTextFaceW(dc_, LF_FACESIZE, got);
      GLYPHMETRICS gm{};
      const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
      const bool metrics = GetGlyphOutlineW(dc_, L'H', GGO_METRICS, &gm, 0, nullptr, &identity) != GDI_ERROR;
      SelectObject(dc_, old);
      DeleteObject(probe);
      if (_wcsicmp(got, face) != 0 && attempt == 0) {
        face = L"Arial";
        continue;
      }
      if (metrics && gm.gmBlackBoxY > 0) cap_ratio = float(gm.gmBlackBoxY) / 1000.0f;
      break;
    }
    font_ = Make(face, std::max(4, int(std::lround(cap / cap_ratio))));
    old_font_ = SelectObject(dc_, font_);
    GetTextMetricsW(dc_, &metrics_);
  }
  ~TextDrawer() {
    if (dc_ && old_font_) SelectObject(dc_, old_font_);
    if (font_) DeleteObject(font_);
    if (dc_) DeleteDC(dc_);
  }
  bool ok() const { return dc_ && font_; }

  int Width(const std::wstring& text) const {
    SIZE extent{};
    if (!text.empty()) GetTextExtentPoint32W(dc_, text.c_str(), int(text.size()), &extent);
    return int(extent.cx);
  }

  // The longest start of `text` that fits `width` with an ellipsis after it.
  std::wstring Fit(const std::wstring& text, int width) const {
    if (Width(text) <= width) return text;
    size_t lo = 0, hi = text.size();
    while (lo < hi) {
      const size_t mid = (lo + hi + 1) / 2;
      if (Width(text.substr(0, mid) + L"…") <= width) lo = mid; else hi = mid - 1;
    }
    std::wstring cut = text.substr(0, lo);
    while (!cut.empty() && cut.back() == L' ') cut.pop_back();
    return cut + L"…";
  }

  // Blends `text` into `image` in `colour`, its origin (left end of the baseline) at x, baseline.
  bool Draw(Image& image, const std::wstring& text, int x, int baseline, Ink colour) const {
    if (text.empty()) return true;
    const int pad = 4;
    const int width = Width(text) + int(metrics_.tmOverhang) + pad * 2;
    const int height = int(metrics_.tmAscent + metrics_.tmDescent) + pad * 2;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap || !bits) {
      if (bitmap) DeleteObject(bitmap);
      return false;
    }
    HGDIOBJ old = SelectObject(dc_, bitmap);
    std::memset(bits, 0, size_t(width) * height * 4);
    SetBkMode(dc_, TRANSPARENT);
    SetTextColor(dc_, RGB(255, 255, 255));
    SetTextAlign(dc_, TA_BASELINE | TA_LEFT);
    TextOutW(dc_, pad, pad + int(metrics_.tmAscent), text.c_str(), int(text.size()));
    GdiFlush();
    const Rgb ink = {float(GetRValue(colour)), float(GetGValue(colour)), float(GetBValue(colour))};
    const uint8_t* src = static_cast<const uint8_t*>(bits);
    const int ox = x - pad, oy = baseline - pad - int(metrics_.tmAscent);
    for (int y = 0; y < height; ++y) {
      const int ty = oy + y;
      if (ty < 0 || ty >= int(image.height)) continue;
      for (int i = 0; i < width; ++i) {
        const int tx = ox + i;
        if (tx < 0 || tx >= int(image.width)) continue;
        const uint8_t* s = src + (size_t(y) * width + i) * 4;
        const float coverage = float(std::max({s[0], s[1], s[2]})) / 255.0f;
        if (coverage <= 0.0f) continue;
        uint8_t* p = &image.rgba[(size_t(ty) * image.width + tx) * 4];
        const Rgb under = {float(p[0]), float(p[1]), float(p[2])};
        const Rgb c = Mix(under, ink, coverage);
        p[0] = uint8_t(std::lround(c.r));
        p[1] = uint8_t(std::lround(c.g));
        p[2] = uint8_t(std::lround(c.b));
      }
    }
    SelectObject(dc_, old);
    DeleteObject(bitmap);
    return true;
  }

 private:
  static HFONT Make(const wchar_t* face, int em) {
    return CreateFontW(-em, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
  }

  HDC dc_ = nullptr;
  HFONT font_ = nullptr;
  HGDIOBJ old_font_ = nullptr;
  TEXTMETRICW metrics_{};
};
#else
// UTF-8 to code points (wchar_t is 32 bits on Linux); a malformed byte becomes U+FFFD.
std::wstring Wide(const std::string& utf8) {
  std::wstring out;
  for (size_t i = 0; i < utf8.size();) {
    const unsigned char c = static_cast<unsigned char>(utf8[i]);
    const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (n == 0 || i + size_t(n) > utf8.size()) {
      out.push_back(L'\xFFFD');
      ++i;
      continue;
    }
    uint32_t cp = n == 1 ? c : c & (0x7F >> n);
    for (int k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + size_t(k)]) & 0x3F);
    out.push_back(static_cast<wchar_t>(cp));
    i += size_t(n);
  }
  return out;
}

// stb_truetype text in the pill: Selawik (the open face with Segoe UI's metrics; Liberation Sans or DejaVu
// Sans without it) from fonts/ beside FM4ever, its capitals `cap` pixels tall as GDI sizes them, grey-scale
// antialiased. A cut line ends in three full stops: Selawik's ellipsis glyph box covers only its first dot.
class TextDrawer {
 public:
  explicit TextDrawer(float cap) {
    std::error_code ec;
    const std::filesystem::path fonts =
        std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "fonts";
    for (const char* name : {"selawk.ttf", "LiberationSans-Regular.ttf", "DejaVuSans.ttf"}) {
      std::ifstream in(fonts / name, std::ios::binary);
      if (!in) continue;
      data_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      if (!data_.empty() && stbtt_InitFont(&font_, data_.data(), stbtt_GetFontOffsetForIndex(data_.data(), 0))) {
        ok_ = true;
        break;
      }
      data_.clear();
    }
    if (!ok_) return;
    // The capitals' share of the em: the H's ink height.
    float cap_ratio = 0.70f;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (stbtt_GetCodepointBox(&font_, 'H', &x0, &y0, &x1, &y1) && y1 > y0) {
      cap_ratio = float(y1 - y0) * stbtt_ScaleForMappingEmToPixels(&font_, 1.0f);
    }
    scale_ = stbtt_ScaleForMappingEmToPixels(&font_, float(std::max(4, int(std::lround(cap / cap_ratio)))));
  }
  bool ok() const { return ok_; }

  int Width(const std::wstring& text) const {
    float width = 0.0f;
    Layout(text, nullptr, &width);
    return int(std::ceil(width));
  }

  // The longest start of `text` that fits `width` with an ellipsis after it.
  std::wstring Fit(const std::wstring& text, int width) const {
    if (Width(text) <= width) return text;
    size_t lo = 0, hi = text.size();
    while (lo < hi) {
      const size_t mid = (lo + hi + 1) / 2;
      if (Width(text.substr(0, mid) + L"...") <= width) lo = mid; else hi = mid - 1;
    }
    std::wstring cut = text.substr(0, lo);
    while (!cut.empty() && cut.back() == L' ') cut.pop_back();
    return cut + L"...";
  }

  // Blends `text` into `image` in `colour`, its origin (left end of the baseline) at x, baseline.
  bool Draw(Image& image, const std::wstring& text, int x, int baseline, Ink colour) const {
    std::vector<Pen> pens;
    Layout(text, &pens, nullptr);
    std::vector<unsigned char> bitmap;
    for (const Pen& pen : pens) {
      const float whole = std::floor(pen.x), shift = pen.x - whole;
      int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
      stbtt_GetCodepointBitmapBoxSubpixel(&font_, pen.cp, scale_, scale_, shift, 0.0f, &ix0, &iy0, &ix1, &iy1);
      const int w = ix1 - ix0, h = iy1 - iy0;
      if (w <= 0 || h <= 0) continue;
      bitmap.assign(size_t(w) * h, 0);
      stbtt_MakeCodepointBitmapSubpixel(&font_, bitmap.data(), w, h, w, scale_, scale_, shift, 0.0f, pen.cp);
      const int ox = x + int(whole) + ix0, oy = baseline + iy0;
      for (int y = 0; y < h; ++y) {
        const int ty = oy + y;
        if (ty < 0 || ty >= int(image.height)) continue;
        for (int i = 0; i < w; ++i) {
          const int tx = ox + i;
          if (tx < 0 || tx >= int(image.width)) continue;
          const float coverage = float(bitmap[size_t(y) * w + i]) / 255.0f;
          if (coverage <= 0.0f) continue;
          uint8_t* p = &image.rgba[(size_t(ty) * image.width + tx) * 4];
          const Rgb c = Mix({float(p[0]), float(p[1]), float(p[2])}, colour, coverage);
          p[0] = uint8_t(std::lround(c.r));
          p[1] = uint8_t(std::lround(c.g));
          p[2] = uint8_t(std::lround(c.b));
        }
      }
    }
    return true;
  }

 private:
  struct Pen {
    int cp;
    float x;  // the glyph's origin from the text's
  };

  void Layout(const std::wstring& text, std::vector<Pen>* pens, float* width) const {
    float x = 0.0f;
    int prev = 0;
    for (const wchar_t wc : text) {
      const int cp = int(wc);
      if (prev) x += scale_ * float(stbtt_GetCodepointKernAdvance(&font_, prev, cp));
      if (pens) pens->push_back({cp, x});
      int advance = 0, bearing = 0;
      stbtt_GetCodepointHMetrics(&font_, cp, &advance, &bearing);
      x += scale_ * float(advance);
      prev = cp;
    }
    if (width) *width = x;
  }

  std::vector<unsigned char> data_;  // the font file, which font_ points into
  stbtt_fontinfo font_{};
  bool ok_ = false;
  float scale_ = 1.0f;
};
#endif

float EaseInOut(float p) {
  p = Clamp01(p);
  return p < 0.5f ? 4.0f * p * p * p : 1.0f - std::pow(-2.0f * p + 2.0f, 3.0f) * 0.5f;
}
float EaseOutBack(float p) {
  p = Clamp01(p);
  constexpr float c1 = 1.70158f, c3 = c1 + 1.0f;
  return 1.0f + c3 * std::pow(p - 1.0f, 3.0f) + c1 * std::pow(p - 1.0f, 2.0f);
}

}  // namespace

std::string SecondLine(const std::string& name, uint32_t gamerscore) {
  if (gamerscore == 0) return name;
  return std::to_string(gamerscore) + "G - " + name;
}

int HeightFor(float display_width, float display_height) {
  (void)display_width;  // the same height on any shape: the pill keeps to the bottom centre
  return std::max(24, 2 * int(std::lround(display_height * kHeightShare * 0.5f)));
}

bool Render(const std::string& line1, const std::string& line2, int height, Layers* out,
            const Image* logo, const Style& style) {
  height = std::max(8, height & ~1);
  const float h = float(height);
  out->height = height;
  TextDrawer text(kCap * h);
  const std::wstring first = Wide(line1);
  std::wstring second = Wide(line2);
  const bool has_logo = logo && logo->width && logo->height &&
                        logo->rgba.size() >= size_t(logo->width) * logo->height * 4;
  int text_x = int(std::lround(kTextX * h));
  int right = int(std::lround(kTextRight * h));
  int mark_w = 0, mark_h = 0;
  out->closed = height;
  out->badge_x = out->badge_y = 0;
  if (style.mark) {
    const int space = int(std::lround(kMarkSpace * h));
    text_x = space;
    right = int(std::lround(kMarkRight * h));
    if (has_logo) {
      mark_h = std::max(2, 2 * int(std::lround(kMarkHeight * h * 0.5f)));
      mark_w = std::max(1, int(std::lround(float(mark_h) * float(logo->width) / float(logo->height))));
      out->badge_x = space;
      out->badge_y = (height - mark_h) / 2;
      out->closed = space + mark_w + space;
      text_x = out->closed;
    }
  }
  const int max_width = int(std::lround(kMaxWidth * h));
  int width = int(std::lround(style.min_width * h));
  if (text.ok()) {
    second = text.Fit(second, max_width - text_x - right);
    const int longest = std::max(text.Width(first), text.Width(second));
    width = std::clamp(text_x + longest + right, width, max_width);
  }
  DrawPill(out->pill, width, height, style.corner);
  const int glyph = std::max(2, 2 * int(std::lround(kGlyphBox * h * 0.5f)));
  if (style.mark) {
    if (mark_w) {
      DrawMark(out->badge, *logo, mark_w, mark_h);
    } else {
      Allocate(out->badge, 1, 1);
    }
    for (Image& none : out->glyph) Allocate(none, 1, 1);
  } else {
    DrawBadge(out->badge, height);
    for (int i = 0; i < 2; ++i) {
      if (kBadgeGlyphs[i] == Glyph::kLogo && has_logo) {
        DrawLogo(out->glyph[i], *logo, glyph, height);
      } else {
        DrawGlyph(out->glyph[i], kBadgeGlyphs[i] == Glyph::kLogo ? Glyph::kX : kBadgeGlyphs[i], glyph, height);
      }
    }
  }
  if (!text.ok()) return false;
  const bool a = text.Draw(out->pill, first, text_x, int(std::lround(kBaseline1 * h)), kLine1);
  const bool b = text.Draw(out->pill, second, text_x, int(std::lround(kBaseline2 * h)), kLine2);
  return a && b;
}

// The layers side by side, each in a 1-texel apron of its border's colours, clear (so a layer
// drawn scaled blends into nothing darker at its edges): the pill on top, below it the badge and
// the two glyphs.
Atlas Pack(const Layers& l) {
  Atlas packed;
  const Image* images[4] = {&l.pill, &l.badge, &l.glyph[0], &l.glyph[1]};
  const uint32_t row = l.pill.height + 3;
  const uint32_t at[4][2] = {{1, 1}, {1, row}, {l.badge.width + 3, row},
                             {l.badge.width + 3 + l.glyph[0].width + 2, row}};
  Image& atlas = packed.image;
  atlas.width = std::max(l.pill.width + 2, at[3][0] + l.glyph[1].width + 1);
  atlas.height = row + std::max(l.badge.height, l.glyph[0].height) + 1;
  atlas.rgba.assign(size_t(atlas.width) * atlas.height * 4, 0);
  for (int i = 0; i < 4; ++i) {
    const Image& image = *images[i];
    const int w = int(image.width), h = int(image.height);
    for (int y = -1; y <= h; ++y) {
      for (int x = -1; x <= w; ++x) {
        const int sx = std::clamp(x, 0, w - 1), sy = std::clamp(y, 0, h - 1);
        const uint8_t* s = &image.rgba[(size_t(sy) * w + sx) * 4];
        uint8_t* d = &atlas.rgba[(size_t(int(at[i][1]) + y) * atlas.width + size_t(int(at[i][0]) + x)) * 4];
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = (x == sx && y == sy) ? s[3] : 0;
      }
    }
    packed.places[i] = {float(at[i][0]) / float(atlas.width), float(at[i][1]) / float(atlas.height),
                        float(at[i][0] + image.width) / float(atlas.width),
                        float(at[i][1] + image.height) / float(atlas.height)};
  }
  return packed;
}

int Frame(const Layers& layers, float t, float display_width, float display_height, Quad* out,
          const Style& style) {
  const float h = float(layers.height), w_full = float(layers.pill.width);
  if (h <= 0.0f || w_full <= 0.0f || t < 0.0f || t >= kSeconds) return 0;
  const float left = std::round((display_width - w_full) * 0.5f);
  const float top = std::round(style.top >= 0.0f ? style.top : display_height * (1.0f - kBottomGap) - h);
  const float half = h * 0.5f, closed = float(layers.closed);

  // The badge's pop and shrink (scale and fade about its centre), the pill's opening.
  const float open_at = kPop, opened_at = kPop + kOpen;
  const float close_at = kSeconds - kShrink - kClose, closed_at = kSeconds - kShrink;
  float scale = 1.0f, alpha = 1.0f, open = 1.0f;
  if (t < open_at) {
    const float p = t / kPop;
    scale = 0.55f + 0.45f * EaseOutBack(p);
    alpha = Clamp01(p * 1.6f);
    open = 0.0f;
  } else if (t < opened_at) {
    open = EaseInOut((t - open_at) / kOpen);
  } else if (t >= closed_at) {
    const float p = (t - closed_at) / kShrink;
    scale = 1.0f - 0.45f * p * p;
    alpha = 1.0f - p;
    open = 0.0f;
  } else if (t >= close_at) {
    open = 1.0f - EaseInOut((t - close_at) / kClose);
  }
  const float width = std::round(closed + (w_full - closed) * open);
  const float pivot_x = left + closed * 0.5f, pivot_y = top + half;
  int n = 0;
  auto add = [&](Layer layer, float x0, float y0, float x1, float y1, float u0, float u1, float xscale) {
    const float cx = (x0 + x1) * 0.5f;
    x0 = cx + (x0 - cx) * xscale;
    x1 = cx + (x1 - cx) * xscale;
    out[n++] = {layer,
                pivot_x + (x0 - pivot_x) * scale, pivot_y + (y0 - pivot_y) * scale,
                pivot_x + (x1 - pivot_x) * scale, pivot_y + (y1 - pivot_y) * scale,
                u0, 0.0f, u1, 1.0f, alpha};
  };
  // The pill: its left part as far as it is open, then its right end.
  add(Layer::kPill, left, top, left + width - half, top + h, 0.0f, (width - half) / w_full, 1.0f);
  add(Layer::kPill, left + width - half, top, left + width, top + h, (w_full - half) / w_full, 1.0f, 1.0f);
  const float badge_x = left + float(layers.badge_x), badge_y = top + float(layers.badge_y);
  add(Layer::kBadge, badge_x, badge_y, badge_x + float(layers.badge.width), badge_y + float(layers.badge.height), 0.0f,
      1.0f, 1.0f);
  if (style.mark) return n;

  // The badge's centre: which glyph, and how far it is turned.
  int shown = 0;
  float xscale = 1.0f;
  for (float at : kFlips) {
    if (t >= at + kFlip * 0.5f) {
      shown ^= 1;
    } else if (t > at - kFlip * 0.5f) {
      const float p = (t - (at - kFlip * 0.5f)) / kFlip;
      xscale = std::abs(std::cos(p * 3.14159265f));
      if (p >= 0.5f) shown ^= 1;
      break;
    } else {
      break;
    }
  }
  if (xscale > 0.02f) {
    const float g = float(layers.glyph[shown].width) * 0.5f;
    add(shown ? Layer::kGlyph1 : Layer::kGlyph0, pivot_x - g, pivot_y - g, pivot_x + g, pivot_y + g, 0.0f,
        1.0f, xscale);
  }
  return n;
}

}  // namespace fm4::achievement_toast
