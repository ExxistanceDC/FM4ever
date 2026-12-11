// The source game labels' pictures; see port_label_art.h and game\port_labels.h.
//
// Each picture is the tile (ICON_LG's quad, 220 x 123 units) at port_labels::kArtScale pixels a unit: transparent,
// with the label in font A at an em of 19 units, RGB 52 / 52 / 52 with the font's coverage as alpha (RGB the same
// everywhere, so the edges filter to grey, never to black), its ink centred across, its capitals centred on the
// badges' row (port_labels::Place). It replaces the label's signal texture wherever that is drawn as a HUD quad
// (renderer\exec\wide_art.h, WideArtKind::kReplacement), which is only on the tiles: no scene and no code of the
// game names those textures. The texture is known by its size, format and an XXH3 of its base level, read here
// from the player's own Textures.zip (an .xds: a 52-byte header with the Xenos fetch constant in its last six
// dwords at 0x1C, then the texture as the GPU reads it; the hash is of the base level's tiled bytes, the form the
// renderer records: for the help bars' E3_Arrow, XXH3 of its 4096 bytes after the header is wide_art.h's
// kPromptLongKeyHash).
#include "gpu/port_label_art.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <xxhash.h>

#include "app/game_font.h"
#include "app/game_ui_art.h"
#include "game/port_labels.h"

REXCVAR_DECLARE(bool, fm4_renderer_present);  // gpu\shadow_capture.cpp

namespace fm4::gpu {

namespace {

using fm4::port_labels::kLabels;
using rex::graphics::xenos::TextureFormat;

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

struct Original {
  uint32_t width = 0, height = 0, format = 0;
  uint64_t hash = 0;
};

bool ReadOriginal(std::string_view member, Original* out) {
  std::vector<uint8_t> xds;
  if (!game_ui_art::ReadUiZipMember("Textures.zip", member, &xds)) return false;
  if (xds.size() < 0x34) return false;
  uint32_t f[6];
  for (int i = 0; i < 6; ++i) f[i] = Be32(&xds[0x1C + 4 * i]);
  out->format = f[1] & 0x3F;
  out->width = (f[2] & 0x1FFF) + 1;
  out->height = ((f[2] >> 13) & 0x1FFF) + 1;
  const size_t base = size_t(f[1] >> 12) << 12;
  const size_t level = port_labels::BaseLevelBytes(out->format, out->width, out->height);
  if (!level || 0x34 + base + level > xds.size()) {
    REXLOG_WARN("[port labels] {}: {}x{} format {}, {} bytes: not a texture this reads", member, out->width,
                out->height, out->format, xds.size());
    return false;
  }
  out->hash = XXH3_64bits(xds.data() + 0x34 + base, level);
  return true;
}

// The picture of `text`: transparent but for the text.
bool Picture(const game_font::Font* font, std::u16string_view text, uint32_t* width, uint32_t* height,
             std::vector<uint8_t>* rgba) {
  const float em = port_labels::kEm * float(port_labels::kArtScale);
  // The ink measured first: drawn at x 0 on a strip, its covered columns.
  game_ui_art::Image strip;
  strip.width = uint32_t(std::ceil(em * (game_font::Advance(font, text) + 1.0f))) + 8;
  strip.height = uint32_t(std::ceil(em * 2.0f));
  strip.rgba.assign(size_t(strip.width) * strip.height * 4, 0);
  const float strip_baseline = std::round(em * 1.4f);
  game_font::Draw(font, text, em, 4.0f, strip_baseline, &strip);
  int left = -1, right = -1;
  for (uint32_t x = 0; x < strip.width; ++x) {
    for (uint32_t y = 0; y < strip.height; ++y) {
      if (strip.rgba[(size_t(y) * strip.width + x) * 4 + 3] > 0) {
        if (left < 0) left = int(x);
        right = int(x) + 1;
        break;
      }
    }
  }
  if (left < 0) return false;
  const port_labels::Placement p =
      port_labels::Place(float(left) - 4.0f, float(right) - 4.0f, game_font::CapHeight(font) * em);
  game_ui_art::Image image;
  image.width = uint32_t(p.width);
  image.height = uint32_t(p.height);
  image.rgba.assign(size_t(image.width) * image.height * 4, 0);
  for (size_t i = 0; i < image.rgba.size(); i += 4) {
    image.rgba[i] = image.rgba[i + 1] = image.rgba[i + 2] = port_labels::kGrey;
  }
  game_font::Draw(font, text, p.em, p.pen_x, p.baseline, &image);
  *width = image.width;
  *height = image.height;
  *rgba = std::move(image.rgba);
  return true;
}

}  // namespace

void AddPortLabelArt(std::vector<renderer::exec::WideArtImage>* images) {
  if (!REXCVAR_GET(fm4_renderer_present)) return;
  port_labels::LoadSources();
  const game_font::Font* font = game_font::Get(game_font::Face::kA);
  if (!font) {
    REXLOG_WARN("[port labels] font A not read: no source game labels");
    return;
  }
  uint32_t ready = 0;
  for (int i = 0; i < port_labels::kLabelCount; ++i) {
    Original original;
    if (!ReadOriginal(kLabels[i].member, &original)) continue;
    renderer::exec::WideArtImage image;
    image.name = fmt::format("source game label {}", kLabels[i].text);
    image.kind = renderer::exec::WideArtKind::kReplacement;
    image.width = original.width;
    image.height = original.height;
    image.format = TextureFormat(original.format);
    image.hash = original.hash;
    const std::string text = kLabels[i].text;
    if (!Picture(font, std::u16string(text.begin(), text.end()), &image.image_width, &image.image_height,
                 &image.rgba)) {
      continue;
    }
    REXLOG_INFO("[port labels] {}: {}x{} on {} ({}x{}, format {}, xxh3 {:016X})", kLabels[i].text,
                image.image_width, image.image_height, kLabels[i].member, original.width, original.height,
                original.format, original.hash);
    images->push_back(std::move(image));
    ready |= 1u << i;
  }
  port_labels::SetArtReady(ready);
}

}  // namespace fm4::gpu
