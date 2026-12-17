// The pictures that show the keyboard's race keys (see binding_pictures.h).
#include "app/binding_pictures.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

#include "app/game_font.h"
#include "app/key_caps.h"

namespace fm4::binding_pictures {
namespace {

constexpr uint8_t kRed[3] = {212, 44, 17};       // FM4's red (the bindings screen's changed mark and UNBOUND)
constexpr uint8_t kRule[3] = {78, 78, 78};       // the list's lines
constexpr uint8_t kTick[3] = {62, 50, 50};       // HOW TO PLAY's ticks (the game's as seen)
constexpr float kCapMargin = 16.0f / 128.0f;     // a cap picture's transparent edge, of its height

// `src` over `dst` with its top left at (x, y) (straight alpha).
void Over(Image& dst, const Image& src, int x, int y) {
  for (uint32_t sy = 0; sy < src.height; ++sy) {
    const int dy = y + int(sy);
    if (dy < 0 || dy >= int(dst.height)) continue;
    for (uint32_t sx = 0; sx < src.width; ++sx) {
      const int dx = x + int(sx);
      if (dx < 0 || dx >= int(dst.width)) continue;
      const uint8_t* s = &src.rgba[(size_t(sy) * src.width + sx) * 4];
      if (!s[3]) continue;
      uint8_t* d = &dst.rgba[(size_t(dy) * dst.width + size_t(dx)) * 4];
      const float a = s[3] / 255.0f, under = d[3] / 255.0f * (1.0f - a), out = a + under;
      for (int c = 0; c < 3; ++c) d[c] = uint8_t(std::lround((s[c] * a + d[c] * under) / out));
      d[3] = uint8_t(std::lround(out * 255.0f));
    }
  }
}

// A colour over `dst` with `amount` (0-1) at one pixel.
void Tint(Image& dst, size_t i, const uint8_t colour[3], float amount) {
  if (amount <= 0.0f) return;
  uint8_t* d = &dst.rgba[i * 4];
  const float a = std::min(amount, 1.0f), under = d[3] / 255.0f * (1.0f - a), out = a + under;
  for (int c = 0; c < 3; ++c) d[c] = uint8_t(std::lround((colour[c] * a + d[c] * under) / out));
  d[3] = uint8_t(std::lround(out * 255.0f));
}

// A box of `colour` with its edges' pixels covered in part (each pixel by its share of the box).
void Box(Image& dst, float x0, float y0, float x1, float y1, const uint8_t colour[3]) {
  const int ix0 = std::max(0, int(std::floor(x0))), ix1 = std::min(int(dst.width), int(std::ceil(x1)));
  const int iy0 = std::max(0, int(std::floor(y0))), iy1 = std::min(int(dst.height), int(std::ceil(y1)));
  for (int y = iy0; y < iy1; ++y) {
    const float cy = std::min(float(y + 1), y1) - std::max(float(y), y0);
    for (int x = ix0; x < ix1; ++x) {
      const float cx = std::min(float(x + 1), x1) - std::max(float(x), x0);
      Tint(dst, size_t(y) * dst.width + size_t(x), colour, cx * cy);
    }
  }
}

// A mask of text coverage (the alpha of an image the font draws into), tinted over `dst`.
void TintMask(Image& dst, const Image& mask, const uint8_t colour[3]) {
  for (size_t i = 0; i < size_t(dst.width) * dst.height; ++i) Tint(dst, i, colour, mask.rgba[i * 4 + 3] / 255.0f);
}

std::u16string U16(std::string_view text) {
  std::u16string out;
  for (char c : text) out.push_back(char16_t(uint8_t(c)));
  return out;
}

// The caps of `keys`, `height` pixels tall (the whole picture, rim and margin), from the source. A key without a cap
// is left out.
std::vector<Image> Caps(const std::vector<uint8_t>& keys, const CapSource& cap, float height) {
  std::vector<Image> out;
  for (uint8_t key : keys) {
    const Image raw = cap ? cap(key) : Image{};
    if (!raw.width || !raw.height) continue;
    const float k = height / float(raw.height);
    out.push_back(key_caps::Resized(raw, uint32_t(std::max(1L, std::lround(raw.width * k))),
                                    uint32_t(std::max(1L, std::lround(height)))));
  }
  return out;
}

// The caps' width rim to rim, with `gap` between them.
float CapsWidth(const std::vector<Image>& caps, float gap) {
  float w = 0.0f;
  for (const Image& c : caps) w += float(c.width) - 2.0f * kCapMargin * float(c.height);
  return caps.empty() ? 0.0f : w + gap * float(caps.size() - 1);
}

// The caps laid right to left from `right` (their rims' right edge), their middle on `cy`.
void LayCaps(Image& dst, const std::vector<Image>& caps, float right, float cy, float gap) {
  float x = right;
  for (size_t i = caps.size(); i-- > 0;) {
    const Image& c = caps[i];
    const float margin = kCapMargin * float(c.height);
    const float left = x + margin - float(c.width);  // the picture's left edge
    Over(dst, c, int(std::lround(left)), int(std::lround(cy - float(c.height) * 0.5f)));
    x = left + margin - gap;
  }
}

}  // namespace

bool ShowsList(const kp::BindingSet& bindings, kp::Layout layout) {
  // The race's mouse camera is not on the keyboard picture or in the list (MOUSE LOOK's description names
  // its key), so its key alone changes neither.
  for (kp::Group g : {kp::Group::kMenus, kp::Group::kRace, kp::Group::kCameras}) {
    for (size_t i = 0; i < kp::Actions(g).size(); ++i) {
      if (g == kp::Group::kRace && i == kp::kRaceMouseCamera) continue;
      if (!(bindings.Keys(g, layout, i) == kp::TemplateKeys(g, layout, i))) return true;
    }
  }
  return false;
}

int PagePicture(bool page_shown, int layout, bool list) {
  if (!page_shown) return -1;
  layout = layout == 1 ? 1 : 0;
  return list ? kListPicture + layout : layout;
}

std::vector<Row> RaceList(const kp::BindingSet& bindings, kp::Layout layout) {
  std::vector<Row> rows;
  const auto actions = kp::Actions(kp::Group::kRace);
  for (size_t i = 0; i < actions.size(); ++i) {
    if (i == kp::kRaceMouseCamera) continue;  // the keyboard's race keys only (the mouse camera: MOUSE LOOK's words)
    Row r;
    r.label = actions[i].label;
    r.keys = bindings.Keys(kp::Group::kRace, layout, i);
    r.changed = !(r.keys == kp::TemplateKeys(kp::Group::kRace, layout, i));
    rows.push_back(r);
  }
  return rows;
}

bool DrawList(const std::vector<Row>& rows, const game_font::Font* font, const CapSource& cap, const ListLook& look,
              Image* out) {
  if (!font || !look.width || !look.height) return false;
  Image img;
  img.width = look.width;
  img.height = look.height;
  img.rgba.assign(size_t(img.width) * img.height * 4, 0);
  Image words = img, red_words = img;  // the text's coverage, tinted at the end
  const float u = look.pixels_per_unit;
  const float col_w = float(img.width) / float(kListColumns);
  const float pitch = float(img.height) / float(kListRowsPerColumn);
  const float line = std::max(1.0f, std::round(1.0f * u));  // one unit, as the game's own rules
  const float cap_h = 22.0f * u / (1.0f - 2.0f * kCapMargin);  // the caps 22 units rim to rim
  const float gap = 4.0f * u, inset = 8.0f * u, between = 8.0f * u;
  const float cap_em = game_font::CapHeight(font);
  // The lines: between the rows of a column (the last column's five rows only), and between the columns.
  for (size_t c = 0; c < kListColumns; ++c) {
    const float x0 = col_w * float(c);
    for (size_t r = 1; r < kListRowsPerColumn && c * kListRowsPerColumn + r < rows.size(); ++r) {
      const float y = std::round(pitch * float(r) - line * 0.5f);
      Box(img, x0 + 4.0f * u, y, x0 + col_w - 4.0f * u, y + line, kRule);
    }
    if (c > 0) Box(img, std::round(x0 - line * 0.5f), 0.0f, std::round(x0 - line * 0.5f) + line, float(img.height), kRule);
  }
  for (size_t i = 0; i < rows.size() && i < kListColumns * kListRowsPerColumn; ++i) {
    const Row& row = rows[i];
    const float x0 = col_w * float(i / kListRowsPerColumn), x1 = x0 + col_w;
    const float cy = pitch * (float(i % kListRowsPerColumn) + 0.5f);
    std::vector<uint8_t> keys(row.keys.keys.begin(), row.keys.keys.begin() + row.keys.count);
    std::vector<Image> caps = Caps(keys, cap, cap_h);
    const std::u16string label = U16(row.label);
    const float advance = game_font::Advance(font, label);
    float em = look.label_em;
    const float room = (x1 - inset) - (x0 + inset) - between;
    // A long label and many caps: the label a little smaller first, then the caps.
    float caps_w = caps.empty() ? 0.0f : CapsWidth(caps, gap);
    if (!caps.empty() && advance * em + caps_w > room) {
      em = std::max(look.label_em * 0.8f, (room - caps_w) / std::max(advance, 1e-3f));
      if (advance * em + caps_w > room) {
        const float k = std::max(0.3f, (room - advance * em) / caps_w);
        caps = Caps(keys, cap, cap_h * k);
        caps_w = CapsWidth(caps, gap * k);
        LayCaps(img, caps, x1 - inset, cy, gap * k);
      } else {
        LayCaps(img, caps, x1 - inset, cy, gap);
      }
    } else if (!caps.empty()) {
      LayCaps(img, caps, x1 - inset, cy, gap);
    }
    const float baseline = cy + cap_em * em * 0.5f;
    game_font::Draw(font, label, em, x0 + inset, baseline, &words);
    if (caps.empty()) {
      const std::u16string unbound = u"UNBOUND";
      const float w = game_font::Advance(font, unbound) * look.label_em;
      game_font::Draw(font, unbound, look.label_em, x1 - inset - w, cy + cap_em * look.label_em * 0.5f, &red_words);
    }
    if (row.changed) {
      // The bindings screen's mark: a short red bar left of the label.
      const float h = cap_em * look.label_em * 1.6f;
      Box(img, x0 + 2.5f * u, cy - h * 0.5f, x0 + 3.7f * u, cy + h * 0.5f, kRed);
    }
  }
  TintMask(img, words, look.label_colour);
  TintMask(img, red_words, kRed);
  *out = std::move(img);
  return true;
}

std::array<CardRow, kCardRows> Card(const kp::BindingSet& bindings, kp::Layout layout) {
  auto index = [](const char* id) { return size_t(kp::FindAction(kp::Group::kRace, id)); };
  auto keys = [&](const char* id) { return bindings.Keys(kp::Group::kRace, layout, index(id)); };
  auto changed = [&](const char* id) {
    return !(keys(id) == kp::TemplateKeys(kp::Group::kRace, layout, index(id)));
  };
  auto row = [&](const char* label, const char* id) {
    CardRow r;
    r.label = label;
    const kp::KeyList k = keys(id);
    r.keys.assign(k.keys.begin(), k.keys.begin() + k.count);
    r.changed = changed(id);
    return r;
  };
  std::array<CardRow, kCardRows> out;
  out[0] = row("GAS", "accelerate");
  out[1] = row("BRAKE", "brake");
  CardRow& steer = out[2];
  steer.label = "STEERING";
  const kp::KeyList left = keys("steer_left"), right = keys("steer_right");
  for (size_t i = 0; i < kp::kMaxKeys; ++i) {
    if (i < left.count) steer.keys.push_back(left.keys[i]);
    if (i < right.count) steer.keys.push_back(right.keys[i]);
  }
  steer.changed = changed("steer_left") || changed("steer_right");
  out[3] = row("HANDBRAKE", "handbrake");
  out[4] = row("CHANGE VIEW", "camera");
  out[5] = row("REWIND", "rewind");
  return out;
}

bool DrawCard(const std::array<CardRow, kCardRows>& rows, const game_font::Font* font, const CapSource& cap,
              Image* out) {
  constexpr float s = kCardPixelsPerUnit;
  Image img;
  img.width = uint32_t(std::lround((kCardRight - kCardLeft) * s));
  img.height = uint32_t(std::lround((kCardBottom - kCardTop) * s));
  img.rgba.assign(size_t(img.width) * img.height * 4, 0);
  Image red_words = img;
  const float cap_h = kCardFace * s / (1.0f - 2.0f * kCapMargin);
  const float right = (kCardCapsRight - kCardLeft) * s;
  const float room = right;  // the caps reach at most the card's left edge
  for (size_t i = 0; i < kCardRows; ++i) {
    const CardRow& row = rows[i];
    const float cy = (CardRowY(i) - kCardTop) * s;
    std::vector<Image> caps = Caps(row.keys, cap, cap_h);
    if (caps.size() != row.keys.size()) return false;
    float gap = kCardCapGap * s;
    // Wide keys that do not fit (three long words, or six steering keys): all smaller together.
    const float w = CapsWidth(caps, gap);
    if (w > room) {
      const float k = room / w;
      caps = Caps(row.keys, cap, cap_h * k);
      gap *= k;
    }
    LayCaps(img, caps, right, cy, gap);
    if (row.keys.empty() && font) {
      // The scene's labels are 9.5 units to their capitals' top (HOW TO PLAY's own size).
      const float em = 9.5f * s / game_font::CapHeight(font);
      const std::u16string unbound = u"UNBOUND";
      const float tw = game_font::Advance(font, unbound) * em;
      game_font::Draw(font, unbound, em, right - tw, cy + game_font::CapHeight(font) * em * 0.5f, &red_words);
    }
    // The tick: 1 x 13 units.
    const float tx = (kCardTickX - kCardLeft) * s;
    Box(img, tx - 0.5f * s, cy - 6.5f * s, tx + 0.5f * s, cy + 6.5f * s, kTick);
  }
  TintMask(img, red_words, kRed);
  *out = std::move(img);
  return true;
}

}  // namespace fm4::binding_pictures
