// FM4ever's own pages drawn again into a screenshot; see shot_raster.h.
#include "app/shot_raster.h"

#include <algorithm>
#include <cmath>

namespace fm4::shot_raster {
namespace {

// A text in FM4's font into the screenshot: drawn into a coverage picture of its own, blended over
// in its colour.
void DrawVectorText(const Capture::VectorText& t, float scale, float ox, float oy, uint32_t width, uint32_t height,
                    std::vector<uint8_t>* rgb) {
  const float cap = t.cap * scale;
  const float em = cap / game_font::CapHeight(t.font);
  const float x = (t.x - ox) * scale, baseline = (t.baseline - oy) * scale;
  const float advance = game_font::Advance(t.font, t.text) * em;
  float left, top, right, bottom;
  if (t.ring > 0.0f) {
    const float r = t.ring * scale + t.ring_width * scale;
    left = x - r - 2.0f, right = x + r + 2.0f, top = baseline - r - 2.0f, bottom = baseline + r + 2.0f;
  } else {
    left = x - 2.0f, right = x + advance + 2.0f;
    top = baseline - game_font::Ascent(t.font) * em - 2.0f, bottom = baseline + game_font::Descent(t.font) * em + 2.0f;
  }
  const int x0 = std::max(0, int(std::floor(left))), y0 = std::max(0, int(std::floor(top)));
  const int x1 = std::min(int(width), int(std::ceil(right))), y1 = std::min(int(height), int(std::ceil(bottom)));
  if (x1 <= x0 || y1 <= y0) return;
  // A clipped text: its pixels outside [clip_x0, clip_x1) left as they are.
  const float clip0 = (t.clip_x0 - ox) * scale, clip1 = (t.clip_x1 - ox) * scale;
  Image piece;
  piece.width = uint32_t(x1 - x0);
  piece.height = uint32_t(y1 - y0);
  piece.rgba.assign(size_t(piece.width) * piece.height * 4, 0);
  if (t.ring > 0.0f) {
    const float r = t.ring * scale, w = std::max(1.5f, t.ring_width * scale);
    for (int py = 0; py < int(piece.height); ++py) {
      for (int px = 0; px < int(piece.width); ++px) {
        const float d = std::hypot(float(x0 + px) + 0.5f - x, float(y0 + py) + 0.5f - baseline);
        const float cover = std::clamp(w * 0.5f - std::abs(d - r) + 0.5f, 0.0f, 1.0f);
        piece.rgba[(size_t(py) * piece.width + size_t(px)) * 4 + 3] = uint8_t(cover * 255.0f + 0.5f);
      }
    }
    game_font::Draw(t.font, t.text, em, x - advance * 0.5f - float(x0), baseline + cap * 0.5f - float(y0), &piece);
  } else {
    game_font::Draw(t.font, t.text, em, x - float(x0), baseline - float(y0), &piece);
  }
  const float cr = float(t.colour & 0xFF) / 255.0f, cg = float((t.colour >> 8) & 0xFF) / 255.0f;
  const float cb = float((t.colour >> 16) & 0xFF) / 255.0f, ca = float((t.colour >> 24) & 0xFF) / 255.0f;
  for (uint32_t py = 0; py < piece.height; ++py) {
    for (uint32_t px = 0; px < piece.width; ++px) {
      const float column = float(x0 + int(px)) + 0.5f;
      if (column < clip0 || column >= clip1) continue;
      const float a = float(piece.rgba[(size_t(py) * piece.width + px) * 4 + 3]) / 255.0f * ca;
      if (a <= 0.0f) continue;
      uint8_t* d = &(*rgb)[(size_t(y0 + int(py)) * width + size_t(x0 + int(px))) * 3];
      const float c[3] = {cr, cg, cb};
      for (int k = 0; k < 3; ++k) {
        const float out = c[k] * a + float(d[k]) / 255.0f * (1.0f - a);
        d[k] = uint8_t(std::clamp(out, 0.0f, 1.0f) * 255.0f + 0.5f);
      }
    }
  }
}

// Bilinear, clamped; RGBA 0-1.
void Sample(const Image& image, float u, float v, float out[4]) {
  const float x = u * float(image.width) - 0.5f, y = v * float(image.height) - 0.5f;
  const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
  const float fx = x - float(x0), fy = y - float(y0);
  auto texel = [&](int tx, int ty, int c) {
    tx = std::clamp(tx, 0, int(image.width) - 1);
    ty = std::clamp(ty, 0, int(image.height) - 1);
    return float(image.rgba[(size_t(ty) * image.width + size_t(tx)) * 4 + c]) / 255.0f;
  };
  for (int c = 0; c < 4; ++c) {
    const float top = texel(x0, y0, c) * (1.0f - fx) + texel(x0 + 1, y0, c) * fx;
    const float bottom = texel(x0, y0 + 1, c) * (1.0f - fx) + texel(x0 + 1, y0 + 1, c) * fx;
    out[c] = top * (1.0f - fy) + bottom * fy;
  }
}

}  // namespace

void Rasterize(const Capture& cap, uint32_t width, uint32_t height, std::vector<uint8_t>* rgb) {
  if (!width || !height || cap.display_w < 1.0f || cap.display_h < 1.0f) return;
  // The screenshot is the presented frame, as large as the window holds and centred in it.
  const float aspect = float(width) / float(height);
  const float frame_w = std::min(cap.display_w, cap.display_h * aspect), frame_h = frame_w / aspect;
  const float ox = (cap.display_w - frame_w) * 0.5f, oy = (cap.display_h - frame_h) * 0.5f;
  const float scale = float(width) / frame_w;
  struct V {
    float x, y, u, v, c[4];
  };
  auto vertex = [&](uint32_t i) {
    const ImDrawVert& d = cap.vertices[i];
    V v{(d.pos.x - ox) * scale, (d.pos.y - oy) * scale, d.uv.x, d.uv.y, {}};
    for (int k = 0; k < 4; ++k) v.c[k] = float((d.col >> (8 * k)) & 0xFF) / 255.0f;  // R, G, B, A
    return v;
  };
  auto edge = [](const V& a, const V& b, float px, float py) {
    return (px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x);
  };
  // The tie rule: an edge on a pixel centre belongs to the triangle seeing it one way round.
  auto owns = [](const V& a, const V& b) { return b.y > a.y || (b.y == a.y && b.x > a.x); };
  const bool vector_texts = !cap.texts.empty();
  // The texts in their places among the triangles (in the order drawn; one with no place after them all).
  std::vector<size_t> text_order(cap.texts.size());
  for (size_t i = 0; i < text_order.size(); ++i) text_order[i] = i;
  std::stable_sort(text_order.begin(), text_order.end(),
                   [&](size_t a, size_t b) { return cap.texts[a].order < cap.texts[b].order; });
  size_t next_text = 0;
  for (const Capture::Triangle& t : cap.triangles) {
    while (next_text < text_order.size() && cap.texts[text_order[next_text]].order <= t.order) {
      DrawVectorText(cap.texts[text_order[next_text++]], scale, ox, oy, width, height, rgb);
    }
    if (vector_texts && t.picture >= 0 && t.picture == cap.text_picture) continue;  // drawn from the font
    V p0 = vertex(t.a), p1 = vertex(t.b), p2 = vertex(t.c);
    float area = edge(p0, p1, p2.x, p2.y);
    if (area == 0.0f) continue;
    if (area < 0.0f) {
      std::swap(p1, p2);
      area = -area;
    }
    const Image* picture =
        t.picture >= 0 && size_t(t.picture) < cap.pictures.size() ? cap.pictures[size_t(t.picture)].get() : nullptr;
    const int x0 = std::max(0, int(std::floor(std::min({p0.x, p1.x, p2.x}))));
    const int x1 = std::min(int(width) - 1, int(std::ceil(std::max({p0.x, p1.x, p2.x}))));
    const int y0 = std::max(0, int(std::floor(std::min({p0.y, p1.y, p2.y}))));
    const int y1 = std::min(int(height) - 1, int(std::ceil(std::max({p0.y, p1.y, p2.y}))));
    const bool own0 = owns(p1, p2), own1 = owns(p2, p0), own2 = owns(p0, p1);
    for (int y = y0; y <= y1; ++y) {
      const float py = float(y) + 0.5f;
      for (int x = x0; x <= x1; ++x) {
        const float px = float(x) + 0.5f;
        const float w0 = edge(p1, p2, px, py), w1 = edge(p2, p0, px, py), w2 = edge(p0, p1, px, py);
        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
        if ((w0 == 0.0f && !own0) || (w1 == 0.0f && !own1) || (w2 == 0.0f && !own2)) continue;
        const float b0 = w0 / area, b1 = w1 / area, b2 = w2 / area;
        float c[4];
        for (int k = 0; k < 4; ++k) c[k] = p0.c[k] * b0 + p1.c[k] * b1 + p2.c[k] * b2;
        if (picture) {
          float s[4];
          Sample(*picture, p0.u * b0 + p1.u * b1 + p2.u * b2, p0.v * b0 + p1.v * b1 + p2.v * b2, s);
          for (int k = 0; k < 4; ++k) c[k] *= s[k];
        }
        if (c[3] <= 0.0f) continue;
        uint8_t* d = &(*rgb)[(size_t(y) * width + size_t(x)) * 3];
        for (int k = 0; k < 3; ++k) {
          const float out = c[k] * c[3] + float(d[k]) / 255.0f * (1.0f - c[3]);
          d[k] = uint8_t(std::clamp(out, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
      }
    }
  }
  while (next_text < text_order.size()) DrawVectorText(cap.texts[text_order[next_text++]], scale, ox, oy, width, height, rgb);
}

}  // namespace fm4::shot_raster
