// FM4's own UI fonts; see game_font.h.
//
// The format (*_vector_aa.dt in media\UI\Fonts.zip; read from the files themselves), all
// big-endian:
//   - a container: the .data section from 0x190, its size at 0x60; the .gpu section right after it;
//   - in .data, after the header and the character map, the glyph records, 40 bytes each: +0 0,
//     +4 1.0f, +8 the character (u32), +0xC its advance (f32, em units), +0x14 its first vertex (byte
//     offset in .gpu), +0x18 its vertex count, +0x1C its first index (in u16s), +0x20 its triangle
//     count, +0x24 a shift added to the mesh's x (f32, em units: the meshes sit in a box with a margin;
//     with it every glyph's ink starts at its left side bearing);
//   - in .gpu, every glyph's vertices (8 bytes: four half floats x, y, z, w), then every glyph's
//     indices (u16, three a triangle).
// A glyph is a mesh around its outline, in em units with y up and the baseline at 0: |x|, y is the
// position, x's sign the side of the outline (+ the ink, - around it, out to the glyph's box). z and
// w place the outline: f = z^2 - w is 0 on it, negative on the ink side - a straight edge has z 0 and
// w the distance ramp (0 on the edge, 1 at the mesh's far vertex), a curved one a quadratic arc in
// z, w (the canonical -1,1 / 0,-1 / 1,1 of a curve's three control points). The game draws it with
// coverage from f over its screen gradient: a pixel f/|grad f| pixels from the outline is 0.5 - that
// distance covered (ink side) or 0.5 + it (the other side), clamped - the antialiased edge of the
// game's text at any size. Here the same, per pixel, on the CPU.
#include "app/game_font.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

namespace fm4::game_font {

namespace {

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

float Half(uint16_t h) {
  const uint32_t sign = uint32_t(h >> 15) << 31;
  const uint32_t exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
  uint32_t bits;
  if (exponent == 0) {
    if (mantissa == 0) {
      bits = sign;
    } else {  // subnormal
      float v = std::ldexp(float(mantissa), -24);
      return sign ? -v : v;
    }
  } else if (exponent == 31) {
    bits = sign | 0x7F800000u | (mantissa << 13);
  } else {
    bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
  }
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

struct Vertex {
  float x, y, z, w;
  bool ink;  // the ink side of the outline
};

struct Glyph {
  float advance = 0.0f;
  float shift = 0.0f;  // added to the mesh's x (em units): the record's +0x24
  std::vector<Vertex> vertices;
  std::vector<uint16_t> indices;
};

}  // namespace

class Font {
 public:
  std::map<uint32_t, Glyph> glyphs;
  float cap = 0.7f, ascent = 0.9f, descent = 0.25f;

  const Glyph* Find(char32_t c) const {
    const auto it = glyphs.find(uint32_t(c));
    return it == glyphs.end() ? nullptr : &it->second;
  }
};

namespace {

bool Parse(const std::vector<uint8_t>& d, Font* font) {
  if (d.size() < 0x200 || std::memcmp(d.data(), "CAFF", 4) != 0) return false;
  const size_t gpu = 0x190 + size_t(Be32(&d[0x60]));
  if (gpu >= d.size()) return false;
  static const uint8_t kOne[8] = {0, 0, 0, 0, 0x3F, 0x80, 0, 0};
  auto is_record = [&](size_t p) { return p + 40 <= gpu && std::memcmp(&d[p], kOne, 8) == 0; };
  size_t first = 0;
  for (size_t p = 0x190; p + 120 <= gpu; p += 4) {
    if (is_record(p) && is_record(p + 40) && is_record(p + 80)) {
      first = p;
      break;
    }
  }
  if (!first) return false;
  struct Record {
    uint32_t code;
    float advance, shift;
    uint32_t vertex, vertices, index, triangles;
  };
  std::vector<Record> records;
  const size_t gpu_size = d.size() - gpu;
  size_t vertex_end = 0;
  for (size_t p = first; is_record(p); p += 40) {
    Record r;
    r.code = Be32(&d[p + 8]);
    uint32_t advance_bits = Be32(&d[p + 0xC]);
    std::memcpy(&r.advance, &advance_bits, 4);
    r.vertex = Be32(&d[p + 0x14]);
    r.vertices = Be32(&d[p + 0x18]);
    r.index = Be32(&d[p + 0x1C]);
    r.triangles = Be32(&d[p + 0x20]);
    uint32_t shift_bits = Be32(&d[p + 0x24]);
    std::memcpy(&r.shift, &shift_bits, 4);
    if (uint64_t(r.vertex) + uint64_t(r.vertices) * 8 > gpu_size) continue;
    vertex_end = std::max(vertex_end, size_t(r.vertex) + size_t(r.vertices) * 8);
    records.push_back(r);
  }
  const size_t index_base = gpu + vertex_end;
  float top = 0.0f, bottom = 0.0f;
  for (const Record& r : records) {
    if (uint64_t(index_base) + (uint64_t(r.index) + uint64_t(r.triangles) * 3) * 2 > d.size()) continue;
    Glyph g;
    g.advance = r.advance;
    g.shift = std::fabs(r.shift) < 1.0f ? r.shift : 0.0f;
    g.vertices.reserve(r.vertices);
    for (uint32_t i = 0; i < r.vertices; ++i) {
      const uint8_t* v = &d[gpu + r.vertex + size_t(i) * 8];
      const uint16_t hx = Be16(v);
      Vertex vx{std::fabs(Half(hx)), Half(Be16(v + 2)), Half(Be16(v + 4)), Half(Be16(v + 6)), (hx >> 15) == 0};
      g.vertices.push_back(vx);
      // The box of the printable Latin glyphs (the control and placeholder glyphs are not text).
      const bool latin = (r.code >= 0x21 && r.code <= 0x7E) || (r.code >= 0xC0 && r.code <= 0xFF);
      if (vx.ink && latin && std::fabs(vx.y) < 2.0f) {
        top = std::max(top, vx.y);
        bottom = std::min(bottom, vx.y);
      }
    }
    g.indices.resize(size_t(r.triangles) * 3);
    bool ok = true;
    for (size_t i = 0; i < g.indices.size(); ++i) {
      g.indices[i] = Be16(&d[index_base + (size_t(r.index) + i) * 2]);
      ok = ok && g.indices[i] < r.vertices;
    }
    if (ok) font->glyphs[r.code] = std::move(g);
  }
  if (font->glyphs.empty()) return false;
  font->ascent = top;
  font->descent = -bottom;
  if (const Glyph* h = font->Find(U'H')) {
    float cap = 0.0f;
    for (const Vertex& v : h->vertices) {
      if (v.ink) cap = std::max(cap, v.y);
    }
    if (cap > 0.0f) font->cap = cap;
  }
  return true;
}

// UTF-16 to code points (lone surrogates dropped).
std::vector<char32_t> CodePoints(std::u16string_view text) {
  std::vector<char32_t> out;
  for (size_t i = 0; i < text.size(); ++i) {
    const char16_t c = text[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000) {
      out.push_back(0x10000 + ((char32_t(c) - 0xD800) << 10) + (char32_t(text[++i]) - 0xDC00));
    } else if (c < 0xD800 || c >= 0xE000) {
      out.push_back(c);
    }
  }
  return out;
}

void DrawGlyph(const Glyph& g, float em, float ox, float baseline, game_ui_art::Image* image) {
  const int width = int(image->width), height = int(image->height);
  for (size_t t = 0; t + 2 < g.indices.size(); t += 3) {
    const Vertex& a = g.vertices[g.indices[t]];
    const Vertex& b = g.vertices[g.indices[t + 1]];
    const Vertex& c = g.vertices[g.indices[t + 2]];
    const float x0 = ox + a.x * em, y0 = baseline - a.y * em;
    const float x1 = ox + b.x * em, y1 = baseline - b.y * em;
    const float x2 = ox + c.x * em, y2 = baseline - c.y * em;
    const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (std::fabs(area) < 1e-9f) continue;
    // z's and w's gradients over the triangle, per pixel.
    auto gradient = [&](float q0, float q1, float q2, float* gx, float* gy) {
      *gx = ((q1 - q0) * (y2 - y0) - (q2 - q0) * (y1 - y0)) / area;
      *gy = ((q2 - q0) * (x1 - x0) - (q1 - q0) * (x2 - x0)) / area;
    };
    float zx, zy, wx, wy;
    gradient(a.z, b.z, c.z, &zx, &zy);
    gradient(a.w, b.w, c.w, &wx, &wy);
    const float det = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
    const int px0 = std::max(0, int(std::floor(std::min({x0, x1, x2}))));
    const int px1 = std::min(width - 1, int(std::ceil(std::max({x0, x1, x2}))));
    const int py0 = std::max(0, int(std::floor(std::min({y0, y1, y2}))));
    const int py1 = std::min(height - 1, int(std::ceil(std::max({y0, y1, y2}))));
    for (int py = py0; py <= py1; ++py) {
      const float Y = float(py) + 0.5f;
      for (int px = px0; px <= px1; ++px) {
        const float X = float(px) + 0.5f;
        const float l0 = ((y1 - y2) * (X - x2) + (x2 - x1) * (Y - y2)) / det;
        const float l1 = ((y2 - y0) * (X - x2) + (x0 - x2) * (Y - y2)) / det;
        const float l2 = 1.0f - l0 - l1;
        constexpr float kEdge = -1e-5f;  // a pixel on a shared edge counts in both (the higher wins)
        if (l0 < kEdge || l1 < kEdge || l2 < kEdge) continue;
        const float z = l0 * a.z + l1 * b.z + l2 * c.z;
        const float w = l0 * a.w + l1 * b.w + l2 * c.w;
        const float f = z * z - w;
        const float fx = 2.0f * z * zx - wx, fy = 2.0f * z * zy - wy;
        const float gradient_length = std::sqrt(fx * fx + fy * fy);
        float distance;
        if (gradient_length > 1e-9f) {
          distance = f / gradient_length;
        } else {
          distance = f < 0.0f ? -1e9f : 1e9f;
        }
        const float cover = std::clamp(a.ink ? 0.5f - distance : 0.5f + distance, 0.0f, 1.0f);
        uint8_t& alpha = image->rgba[(size_t(py) * image->width + size_t(px)) * 4 + 3];
        alpha = std::max(alpha, uint8_t(cover * 255.0f + 0.5f));
      }
    }
  }
}

}  // namespace

std::unique_ptr<Font, void (*)(Font*)> Load(const std::vector<uint8_t>& bytes) {
  std::unique_ptr<Font, void (*)(Font*)> font(new Font, [](Font* f) { delete f; });
  if (!Parse(bytes, font.get())) font.reset();
  return font;
}

size_t GlyphCount(const Font* font) { return font ? font->glyphs.size() : 0; }

float CapHeight(const Font* font) { return font ? font->cap : 0.7f; }
float Ascent(const Font* font) { return font ? font->ascent : 0.9f; }
float Descent(const Font* font) { return font ? font->descent : 0.25f; }

float Advance(const Font* font, std::u16string_view text) {
  if (!font) return 0.0f;
  float advance = 0.0f;
  const Glyph* space = font->Find(U' ');
  for (char32_t c : CodePoints(text)) {
    const Glyph* g = font->Find(c);
    advance += g ? g->advance : (space ? space->advance : 0.25f);
  }
  return advance;
}

void Draw(const Font* font, std::u16string_view text, float em, float x, float baseline,
          game_ui_art::Image* image) {
  if (!font || !image || image->rgba.empty()) return;
  const Glyph* space = font->Find(U' ');
  for (char32_t c : CodePoints(text)) {
    const Glyph* g = font->Find(c);
    // The space's mesh is a placeholder box: spaces (and unknown characters) only advance.
    if (g && c != U' ' && c != 0xA0) DrawGlyph(*g, em, x + g->shift * em, baseline, image);
    x += (g ? g->advance : (space ? space->advance : 0.25f)) * em;
  }
}

}  // namespace fm4::game_font
