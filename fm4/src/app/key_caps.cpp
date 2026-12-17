// The keyboard's key caps (see key_caps.h). The run-time drawing follows cap() and
// text_into() for the look "rim": the picture drawn 4x larger with the cap's rounded
// rectangles as hard shapes and the letters' coverage from Inter, then brought down to size.
#include "app/key_caps.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "exec/overlay_font.h"

namespace fm4::key_caps {
namespace {

namespace prompts = fm4::key_prompts;
using prompts::Canvas;
using prompts::Face;
using prompts::Recipe;

constexpr int kSS = 4;  // drawn this much larger, as the script's SS
constexpr float kBody[3] = {34, 34, 38}, kSymbol[3] = {232, 232, 232}, kEdge[3] = {206, 206, 206};
constexpr float kEdgeWidth = 5.0f, kRadius = 16.0f;  // at 128 px
constexpr float kTabGrey = 119.0f, kTabLit = 182.0f;
constexpr float kShortBox[4] = {4, 36, 124, 92};  // a long key's word across the square (SHORT_BOX)

// A picture being drawn at kSS: premultiplied R, G, B, A in 0-1.
struct Layer {
  int w = 0, h = 0;
  std::vector<float> px;
  Layer(int width, int height) : w(width), h(height), px(size_t(width) * height * 4, 0.0f) {}
  // The colour over the pixel with `amount` (Pillow's composite: a plain mix, alpha too).
  void Mix(size_t i, const float c[3], float amount) {
    float* p = &px[i * 4];
    for (int k = 0; k < 3; ++k) p[k] = p[k] * (1.0f - amount) + c[k] / 255.0f * amount;
    p[3] = p[3] * (1.0f - amount) + amount;
  }
};

// Pillow's rounded_rectangle, filled, as hard shapes (the pixel's centre inside), corners inclusive as Pillow draws.
void FillRoundRect(Layer& l, float x0, float y0, float x1, float y1, float r, const float colour[3]) {
  r = std::max(0.0f, std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f));
  const int ix0 = std::max(0, int(std::floor(x0))), ix1 = std::min(l.w - 1, int(std::ceil(x1)));
  const int iy0 = std::max(0, int(std::floor(y0))), iy1 = std::min(l.h - 1, int(std::ceil(y1)));
  for (int y = iy0; y <= iy1; ++y) {
    for (int x = ix0; x <= ix1; ++x) {
      const float px = float(x), py = float(y);
      if (px < x0 || px > x1 || py < y0 || py > y1) continue;
      const float dx = px < x0 + r ? x0 + r - px : px > x1 - r ? px - (x1 - r) : 0.0f;
      const float dy = py < y0 + r ? y0 + r - py : py > y1 - r ? py - (y1 - r) : 0.0f;
      if (dx * dx + dy * dy > r * r) continue;
      l.Mix(size_t(y) * l.w + x, colour, 1.0f);
    }
  }
}

// Text_into(): `text` with its capitals `cap_h` tall (smaller when its ink is wider than `max_w`), its
// cap band centred on cy and its ink on cx. The script asks Pillow for a whole-pixel font size.
void Text(std::vector<uint8_t>& mask, int w, int h, std::u32string_view text, float cx, float cy, float cap_h,
          float max_w) {
  const float cap_em = renderer::exec::InterCapHeight();
  float em = std::max(1.0f, std::round(cap_h / 0.727f));
  float left = 0, right = 0;
  if (!renderer::exec::InterInk(text, &left, &right)) return;
  if ((right - left) * em > max_w) {
    em = std::max(1.0f, std::round(cap_h / 0.727f * max_w / ((right - left) * em)));
  }
  const float ch = cap_em * em;
  const float x = cx - (left + right) * em * 0.5f, base = cy + ch * 0.5f;
  renderer::exec::InterDraw(text, em, x, base, mask.data(), w, h);
  // Inter's capital I is a bare bar: serifs, as the script gives it.
  if (text == U"I") {
    const float stem = ch * 0.135f, half = stem * 1.7f;
    auto rect = [&](float ax, float ay, float bx, float by) {
      for (int y = std::max(0, int(std::ceil(ay))); y <= std::min(h - 1, int(std::floor(by))); ++y) {
        for (int xx = std::max(0, int(std::ceil(ax))); xx <= std::min(w - 1, int(std::floor(bx))); ++xx) {
          mask[size_t(y) * w + xx] = 255;
        }
      }
    };
    rect(cx - half, base - ch, cx + half, base - ch + stem * 0.85f);
    rect(cx - half, base - stem * 0.85f, cx + half, base);
  }
}

// What a cap says, drawn into the mask over the face (x0, y0, x1, y1) at kSS (label_into).
struct Label {
  enum class Kind { kNone, kText, kTwoLines, kNumpad, kWord } kind = Kind::kNone;
  std::u32string a, b;
  float word_cap = 0.5f;  // kWord: the capitals' share of the face's height
};

void DrawLabel(std::vector<uint8_t>& mask, int w, int h, const Label& label, float x0, float y0, float x1, float y1) {
  const float fw = x1 - x0, fh = y1 - y0, cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, u = fh / 96.0f;
  switch (label.kind) {
    case Label::Kind::kText: {
      size_t n = 0;
      for (char32_t c : label.a) n += c != U' ';
      const float ch = n == 1 ? 50.0f : n == 2 ? 40.0f : 30.0f;
      Text(mask, w, h, label.a, cx, cy, ch * u, fw - 22.0f * u);
      break;
    }
    case Label::Kind::kTwoLines:
      Text(mask, w, h, label.a, cx, cy - 17.0f * u, 26.0f * u, fw - 22.0f * u);
      Text(mask, w, h, label.b, cx, cy + 19.0f * u, 26.0f * u, fw - 22.0f * u);
      break;
    case Label::Kind::kNumpad:
      Text(mask, w, h, U"NUM", cx, y0 + 18.0f * u, 13.0f * u, fw - 30.0f * u);
      Text(mask, w, h, label.a, cx, cy + 10.0f * u, 44.0f * u, fw - 22.0f * u);
      break;
    case Label::Kind::kWord:
      Text(mask, w, h, label.a, cx, cy, label.word_cap * fh, fw - 0.42f * fh);
      break;
    default:
      break;
  }
}

// Down to size: the mean of each kSS x kSS block, straight colours out.
Image Shrink(const Layer& l) {
  Image out;
  out.width = uint32_t(l.w / kSS);
  out.height = uint32_t(l.h / kSS);
  out.rgba.resize(size_t(out.width) * out.height * 4);
  for (uint32_t y = 0; y < out.height; ++y) {
    for (uint32_t x = 0; x < out.width; ++x) {
      float sum[4] = {0, 0, 0, 0};
      for (int sy = 0; sy < kSS; ++sy) {
        for (int sx = 0; sx < kSS; ++sx) {
          const float* p = &l.px[(size_t(y * kSS + sy) * l.w + x * kSS + sx) * 4];
          for (int k = 0; k < 4; ++k) sum[k] += p[k];
        }
      }
      uint8_t* o = &out.rgba[(size_t(y) * out.width + x) * 4];
      const float a = sum[3] / float(kSS * kSS);
      for (int k = 0; k < 3; ++k) o[k] = a > 0.0f ? uint8_t(std::lround(std::clamp(sum[k] / sum[3], 0.0f, 1.0f) * 255.0f)) : 0;
      o[3] = uint8_t(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
    }
  }
  return out;
}

// Cap(): a w x h picture, the cap over `box` (default 16 in from every side at 128), the label on it.
Image Cap(int w, int h, const float* box, const Label& label) {
  const float k = float(h) / 128.0f;
  const float b[4] = {box ? box[0] : 16.0f, box ? box[1] : 16.0f, box ? box[2] : float(w) - 16.0f,
                      box ? box[3] : float(h) - 16.0f};
  Layer l(w * kSS, h * kSS);
  const float rad = kRadius * k * kSS, ew = kEdgeWidth * k * kSS;
  const float x0 = b[0] * kSS, y0 = b[1] * kSS, x1 = b[2] * kSS, y1 = b[3] * kSS;
  FillRoundRect(l, x0, y0, x1, y1, rad, kEdge);
  FillRoundRect(l, x0 + ew, y0 + ew, x1 - ew, y1 - ew, std::max(1.0f, rad - ew), kBody);
  std::vector<uint8_t> mask(size_t(l.w) * l.h, 0);
  DrawLabel(mask, l.w, l.h, label, x0, y0, x1, y1);
  for (size_t i = 0; i < mask.size(); ++i) {
    if (mask[i]) l.Mix(i, kSymbol, mask[i] / 255.0f);
  }
  return Shrink(l);
}

// ---- Lanczos (a = 3) resampling, premultiplied, for the HUD D-pads' fits ----

float Sinc(float x) {
  if (std::abs(x) < 1e-6f) return 1.0f;
  const float p = 3.14159265f * x;
  return std::sin(p) / p;
}
float Lanczos(float x) { return std::abs(x) < 3.0f ? Sinc(x) * Sinc(x / 3.0f) : 0.0f; }

// One direction: `n_in` samples of `count` channels a step `stride` apart -> `n_out`.
std::vector<float> Resample1D(const std::vector<float>& in, int lines, int n_in, int n_out, bool horizontal, int width) {
  std::vector<float> out(size_t(lines) * n_out * 4, 0.0f);
  const float scale = float(n_in) / float(n_out);
  const float support = 3.0f * std::max(1.0f, scale);
  for (int o = 0; o < n_out; ++o) {
    const float centre = (float(o) + 0.5f) * scale;
    const int lo = std::max(0, int(std::floor(centre - support))), hi = std::min(n_in - 1, int(std::ceil(centre + support)));
    std::vector<float> weights;
    float total = 0.0f;
    for (int i = lo; i <= hi; ++i) {
      const float wgt = Lanczos((float(i) + 0.5f - centre) / std::max(1.0f, scale));
      weights.push_back(wgt);
      total += wgt;
    }
    if (total == 0.0f) continue;
    for (int line = 0; line < lines; ++line) {
      float acc[4] = {0, 0, 0, 0};
      for (int i = lo; i <= hi; ++i) {
        const size_t at = horizontal ? (size_t(line) * width + i) * 4 : (size_t(i) * width + line) * 4;
        for (int c = 0; c < 4; ++c) acc[c] += in[at + c] * weights[size_t(i - lo)];
      }
      const size_t to = horizontal ? (size_t(line) * n_out + o) * 4 : (size_t(o) * width + line) * 4;
      for (int c = 0; c < 4; ++c) out[to + c] = acc[c] / total;
    }
  }
  return out;
}

// The part (sx, sy, sw, sh) of `image` resized to (dw, dh) and laid at (dx, dy) of a transparent cw x ch picture.
Image Fit(const Image& image, int sx, int sy, int sw, int sh, int cw, int ch, int dx, int dy, int dw, int dh) {
  std::vector<float> src(size_t(sw) * sh * 4);
  for (int y = 0; y < sh; ++y) {
    for (int x = 0; x < sw; ++x) {
      const uint8_t* p = &image.rgba[(size_t(sy + y) * image.width + sx + x) * 4];
      const float a = p[3] / 255.0f;
      float* q = &src[(size_t(y) * sw + x) * 4];
      for (int c = 0; c < 3; ++c) q[c] = p[c] / 255.0f * a;
      q[3] = a;
    }
  }
  const std::vector<float> across = Resample1D(src, sh, sw, dw, true, sw);
  const std::vector<float> both = Resample1D(across, dw, sh, dh, false, dw);
  Image out;
  out.width = uint32_t(cw);
  out.height = uint32_t(ch);
  out.rgba.assign(size_t(cw) * ch * 4, 0);
  for (int y = 0; y < dh; ++y) {
    for (int x = 0; x < dw; ++x) {
      if (dx + x < 0 || dx + x >= cw || dy + y < 0 || dy + y >= ch) continue;
      const float* q = &both[(size_t(y) * dw + x) * 4];
      const float a = std::clamp(q[3], 0.0f, 1.0f);
      uint8_t* o = &out.rgba[(size_t(dy + y) * cw + dx + x) * 4];
      for (int c = 0; c < 3; ++c) o[c] = a > 0.0f ? uint8_t(std::lround(std::clamp(q[c] / a, 0.0f, 1.0f) * 255.0f)) : 0;
      o[3] = uint8_t(std::lround(a * 255.0f));
    }
  }
  return out;
}

// ---- Faces ----

std::u32string Joined(const std::vector<std::u32string>& parts) {
  std::u32string out;
  for (size_t i = 0; i < parts.size(); ++i) out += (i ? U" " : U"") + parts[i];
  return out;
}

Image SquareOf(const Library& lib, uint8_t key, const prompts::CharLabels& labels, bool* whole) {
  const Face face = prompts::FaceOf(key, labels);
  if (const Image* p = lib.Find("sq:" + face.id); p && !face.id.empty()) return *p;
  if (whole) *whole = false;
  Label label;
  if (face.long_key) {
    label.kind = Label::Kind::kWord;
    label.a = face.text;
    return Cap(128, 128, kShortBox, label);
  }
  label.kind = face.kind == Face::Kind::kNumpad ? Label::Kind::kNumpad : Label::Kind::kText;
  label.a = face.text;
  return Cap(128, 128, nullptr, label);
}

Image ClusterOf(const Library& lib, const std::vector<uint8_t>& keys, const prompts::CharLabels& labels, bool* whole) {
  if (const Image* p = lib.Find(prompts::ClusterId(keys, labels))) return *p;
  if (whole) *whole = false;
  std::vector<std::u32string> parts;
  bool numpad = true;
  for (uint8_t k : keys) {
    const Face f = prompts::FaceOf(k, labels);
    numpad = numpad && f.kind == Face::Kind::kNumpad;
    parts.push_back(f.text);
  }
  Label label;
  if (keys.size() == 4) {
    label.kind = Label::Kind::kTwoLines;
    label.a = parts[0];
    label.b = Joined({parts[1], parts[2], parts[3]});
  } else if (keys.size() == 3 && numpad) {
    label.kind = Label::Kind::kTwoLines;
    label.a = U"NUM";
    label.b = Joined(parts);
  } else {
    label.kind = Label::Kind::kText;
    label.a = Joined(parts);
  }
  return Cap(128, 128, nullptr, label);
}

Image EmptyCap() { return Cap(128, 128, nullptr, Label{}); }

// A square picture fitted to a HUD D-pad's canvas (slot_picture with SLOT_SIZES).
Image HudFit(const Image& square, Canvas canvas) {
  if (canvas == Canvas::kHud76) return Fit(square, 16, 16, 96, 96, 76, 76, 0, 0, 76, 76);
  return Fit(square, 16, 16, 96, 96, 96, 96, 0, 4, 92, 92);
}

const char* TabName(const Recipe& r) {
  if (r.tab == 0) return r.lit ? "tab_lbh" : "tab_lb";
  return r.lit ? "tab_rbh" : "tab_rb";
}

// A tab label's key drawn into its blank (the outlined key at x0..x0+64, 4..68;
// capitals 34 tall, at most 40 wide; in the tab's grey, lighter when lit).
Image TabWith(const Image& blank, const Recipe& r, const std::u32string& text) {
  const float x0 = r.tab == 0 ? (r.lit ? 18.0f : 92.0f) : (r.lit ? 78.0f : 92.0f);
  const int w = int(blank.width) * kSS, h = int(blank.height) * kSS;
  std::vector<uint8_t> mask(size_t(w) * h, 0);
  Text(mask, w, h, text, (x0 + 32.0f) * kSS, 36.0f * kSS, 34.0f * kSS, 40.0f * kSS);
  Image out = blank;
  const float grey = r.lit ? kTabLit : kTabGrey;
  for (uint32_t y = 0; y < blank.height; ++y) {
    for (uint32_t x = 0; x < blank.width; ++x) {
      float cov = 0.0f;
      for (int sy = 0; sy < kSS; ++sy) {
        for (int sx = 0; sx < kSS; ++sx) cov += mask[size_t(y * kSS + sy) * w + x * kSS + sx];
      }
      cov /= 255.0f * kSS * kSS;
      if (cov <= 0.0f) continue;
      uint8_t* p = &out.rgba[(size_t(y) * blank.width + x) * 4];
      const float a = p[3] / 255.0f, oa = cov + a * (1.0f - cov);
      for (int c = 0; c < 3; ++c) {
        p[c] = uint8_t(std::lround((grey * cov + p[c] * a * (1.0f - cov)) / std::max(oa, 1e-6f)));
      }
      p[3] = uint8_t(std::lround(oa * 255.0f));
    }
  }
  return out;
}

}  // namespace

bool Library::Load(const Image& atlas, std::string_view index) {
  pictures_.clear();
  size_t at = 0;
  while (at < index.size()) {
    size_t end = index.find('\n', at);
    if (end == std::string_view::npos) end = index.size();
    std::string line(index.substr(at, end - at));
    at = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    const size_t space = line.find(' ');
    if (space == std::string::npos) continue;
    const std::string name = line.substr(0, space);
    char* p = line.data() + space;
    long v[4];
    bool ok = true;
    for (long& n : v) {
      char* next = nullptr;
      n = std::strtol(p, &next, 10);
      ok = ok && next != p;
      p = next;
    }
    if (!ok || v[0] < 0 || v[1] < 0 || v[2] <= 0 || v[3] <= 0 || uint32_t(v[0] + v[2]) > atlas.width ||
        uint32_t(v[1] + v[3]) > atlas.height) {
      continue;
    }
    Image image;
    image.width = uint32_t(v[2]);
    image.height = uint32_t(v[3]);
    image.rgba.resize(size_t(image.width) * image.height * 4);
    for (uint32_t y = 0; y < image.height; ++y) {
      std::memcpy(&image.rgba[size_t(y) * image.width * 4],
                  &atlas.rgba[(size_t(v[1] + y) * atlas.width + size_t(v[0])) * 4], size_t(image.width) * 4);
    }
    pictures_[name] = std::move(image);
  }
  return !pictures_.empty();
}

const Image* Library::Find(std::string_view name) const {
  const auto it = pictures_.find(name);
  return it == pictures_.end() ? nullptr : &it->second;
}

Image Draw(const Library& lib, const Recipe& recipe, const prompts::CharLabels& labels, bool* from_library) {
  bool whole = true;
  Image out;
  const bool key = recipe.kind == Recipe::Kind::kKey && !recipe.keys.empty();
  const bool cluster = recipe.kind == Recipe::Kind::kCluster && recipe.keys.size() > 1;
  auto square = [&] {
    if (key) return SquareOf(lib, recipe.keys[0], labels, &whole);
    if (cluster) return ClusterOf(lib, recipe.keys, labels, &whole);
    whole = false;
    return EmptyCap();
  };
  switch (recipe.canvas) {
    case Canvas::kHud76:
    case Canvas::kHud96: {
      const std::string name =
          std::string(recipe.canvas == Canvas::kHud76 ? "hud76:" : "hud96:") +
          (key ? prompts::FaceOf(recipe.keys[0], labels).id : cluster ? prompts::ClusterId(recipe.keys, labels) : "");
      if (const Image* p = (key || cluster) ? lib.Find(name) : nullptr) {
        out = *p;
      } else {
        whole = false;
        out = HudFit(square(), recipe.canvas);
      }
      break;
    }
    case Canvas::kTab: {
      const std::string tab = TabName(recipe);
      const Face face = key ? prompts::FaceOf(recipe.keys[0], labels) : Face{};
      if (const Image* p = key ? lib.Find(tab + ":" + face.id) : nullptr) {
        out = *p;
      } else if (const Image* blank = lib.Find(tab + ":blank")) {
        whole = false;
        out = key ? TabWith(*blank, recipe, face.text) : *blank;
      } else {
        whole = false;
        out = square();
      }
      break;
    }
    case Canvas::kWide: {
      const Face face = key ? prompts::FaceOf(recipe.keys[0], labels) : Face{};
      if (key && face.long_key) {
        if (const Image* p = lib.Find("wide:" + face.id)) {
          out = *p;
        } else {
          whole = false;
          Label label{Label::Kind::kWord, face.wide_text, U"", 0.36f};
          out = Cap(256, 128, nullptr, label);
        }
      } else {
        out = square();
      }
      break;
    }
    default:
      out = square();
      break;
  }
  if (from_library) *from_library = whole;
  return out;
}

Image Resized(const Image& image, uint32_t width, uint32_t height) {
  if (!image.width || !image.height || !width || !height) return {};
  if (width == image.width && height == image.height) return image;
  return Fit(image, 0, 0, int(image.width), int(image.height), int(width), int(height), 0, 0, int(width),
             int(height));
}

Image KeyCap(const Library& lib, uint8_t key, bool wide, const prompts::CharLabels& labels) {
  Recipe r;
  r.kind = Recipe::Kind::kKey;
  r.keys = {key};
  r.canvas = wide ? Canvas::kWide : Canvas::kSquare;
  return Draw(lib, r, labels);
}

}  // namespace fm4::key_caps
