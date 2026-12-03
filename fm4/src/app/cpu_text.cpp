// CPU text with stb_truetype; see cpu_text.h.
#include "app/cpu_text.h"
#include "app/path_text.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <vector>

#include <rex/logging.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

namespace fm4::cpu_text {

class Font {
 public:
  std::vector<unsigned char> data;  // the font file, which info points into
  stbtt_fontinfo info{};
  float units_to_em = 1.0f;  // font units to em units
  float cap = 0.7f, ascent = 0.9f, descent = 0.2f;
};

namespace {

std::unique_ptr<Font> LoadFace(Face face) {
  std::error_code ec;
  const std::filesystem::path fonts = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "fonts";
  const char* const regular[] = {"LiberationSans-Regular.ttf", "DejaVuSans.ttf", "selawk.ttf"};
  const char* const bold[] = {"LiberationSans-Bold.ttf", "DejaVuSans-Bold.ttf", "selawkb.ttf"};
  for (const char* name : face == Face::kBold ? bold : regular) {
    std::ifstream in(fonts / name, std::ios::binary);
    if (!in) continue;
    auto font = std::make_unique<Font>();
    font->data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (font->data.empty() ||
        !stbtt_InitFont(&font->info, font->data.data(), stbtt_GetFontOffsetForIndex(font->data.data(), 0))) {
      continue;
    }
    font->units_to_em = stbtt_ScaleForMappingEmToPixels(&font->info, 1.0f);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (stbtt_GetCodepointBox(&font->info, 'H', &x0, &y0, &x1, &y1) && y1 > y0) {
      font->cap = float(y1 - y0) * font->units_to_em;
    }
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&font->info, &asc, &desc, &gap);
    font->ascent = float(asc) * font->units_to_em;
    font->descent = float(-desc) * font->units_to_em;
    REXLOG_INFO("[text] {} face: {}", face == Face::kBold ? "bold" : "regular", name);
    return font;
  }
  REXLOG_WARN("[text] no {} font in {}", face == Face::kBold ? "bold" : "regular", fm4::PathText(fonts));
  return nullptr;
}

// UTF-16 to code points (a lone surrogate becomes U+FFFD).
std::vector<int> CodePoints(std::u16string_view text) {
  std::vector<int> out;
  for (size_t i = 0; i < text.size(); ++i) {
    const char16_t c = text[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000) {
      out.push_back(0x10000 + ((int(c) - 0xD800) << 10) + (int(text[i + 1]) - 0xDC00));
      ++i;
    } else if (c >= 0xD800 && c < 0xE000) {
      out.push_back(0xFFFD);
    } else {
      out.push_back(int(c));
    }
  }
  return out;
}

}  // namespace

const Font* Get(Face face) {
  static std::once_flag once[2];
  static std::unique_ptr<Font> fonts[2];
  const int i = face == Face::kBold ? 1 : 0;
  std::call_once(once[i], [&] { fonts[i] = LoadFace(face); });
  return fonts[i].get();
}

float CapHeight(const Font* font) { return font->cap; }
float Ascent(const Font* font) { return font->ascent; }
float Descent(const Font* font) { return font->descent; }

float Advance(const Font* font, std::u16string_view text) {
  float x = 0.0f;
  int prev = 0;
  for (const int cp : CodePoints(text)) {
    if (prev) x += float(stbtt_GetCodepointKernAdvance(&font->info, prev, cp));
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(&font->info, cp, &advance, &bearing);
    x += float(advance);
    prev = cp;
  }
  return x * font->units_to_em;
}

void Draw(const Font* font, std::u16string_view text, float em, float x, float baseline, game_ui_art::Image* image) {
  const float scale = font->units_to_em * em;
  float pen = 0.0f;
  int prev = 0;
  std::vector<unsigned char> bitmap;
  for (const int cp : CodePoints(text)) {
    if (prev) pen += scale * float(stbtt_GetCodepointKernAdvance(&font->info, prev, cp));
    prev = cp;
    const float gx = x + pen;
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(&font->info, cp, &advance, &bearing);
    pen += scale * float(advance);
    const float whole_x = std::floor(gx), shift_x = gx - whole_x;
    const float whole_y = std::floor(baseline), shift_y = baseline - whole_y;
    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    stbtt_GetCodepointBitmapBoxSubpixel(&font->info, cp, scale, scale, shift_x, shift_y, &ix0, &iy0, &ix1, &iy1);
    const int w = ix1 - ix0, h = iy1 - iy0;
    if (w <= 0 || h <= 0) continue;
    bitmap.assign(size_t(w) * size_t(h), 0);
    stbtt_MakeCodepointBitmapSubpixel(&font->info, bitmap.data(), w, h, w, scale, scale, shift_x, shift_y, cp);
    const int ox = int(whole_x) + ix0, oy = int(whole_y) + iy0;
    for (int row = 0; row < h; ++row) {
      const int ty = oy + row;
      if (ty < 0 || ty >= int(image->height)) continue;
      for (int col = 0; col < w; ++col) {
        const int tx = ox + col;
        if (tx < 0 || tx >= int(image->width)) continue;
        uint8_t& a = image->rgba[(size_t(ty) * image->width + size_t(tx)) * 4 + 3];
        a = std::max(a, bitmap[size_t(row) * size_t(w) + size_t(col)]);
      }
    }
  }
}

}  // namespace fm4::cpu_text
