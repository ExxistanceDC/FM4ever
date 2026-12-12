// The one-pass scene's targets past the EDRAM (exec\edram_footprint.h): a wrapping footprint
// kept clear of an oversized target; the own rows a 2x surface and the XDK's half-width 4x view of it hand
// over - the same EDRAM samples tile for tile, at whole and rational layouts, wrapping as the EDRAM does.
#include <cstdint>
#include <set>
#include <utility>

#include <catch2/catch_test_macros.hpp>

#include "exec/edram_footprint.h"

using renderer::exec::DrawRows;
using renderer::exec::DrawRowsOf;
using renderer::exec::EdramSampleDword32;
using renderer::exec::OwnTileRows;
using renderer::exec::OwnTileRowsOf;
using renderer::exec::ScaledSampleOf;
using renderer::exec::WholeTileRows;
using renderer::exec::WrappedFootprintCap;

namespace {
constexpr uint32_t kTiles = 2048;
}  // namespace

TEST_CASE("edram footprint: the 2X menus' half-width depth clear stops at the colour target") {
  // 1280x720 at 2X drawn as a 4X target 640 wide: pitch 16, 90 tile rows = 1440 tiles from base 1024,
  // wrapping onto tiles 0-415 - the oversized colour target at base 0 keeps them.
  CHECK(WrappedFootprintCap(1024, 1440, 0, kTiles) == 1024);
  // The Xbox 360's band (512 rows, 1024 tiles) ends exactly at the EDRAM's end: whole.
  CHECK(WrappedFootprintCap(1024, 1024, 0, kTiles) == 1024);
}

TEST_CASE("edram footprint: a footprint that does not wrap is left whole") {
  CHECK(WrappedFootprintCap(0, 1440, 1024, kTiles) == 1440);
  CHECK(WrappedFootprintCap(0, 2048, 1024, kTiles) == 2048);
  CHECK(WrappedFootprintCap(600, 1448, 0, kTiles) == 1448);
}

TEST_CASE("edram footprint: only targets in the wrapped part cap it") {
  // Base 1500, 1000 tiles: wraps onto tiles 0-451.
  CHECK(WrappedFootprintCap(1500, 1000, 200, kTiles) == 748);   // in the wrapped part
  CHECK(WrappedFootprintCap(1500, 1000, 0, kTiles) == 548);     // at the wrapped part's start
  CHECK(WrappedFootprintCap(1500, 1000, 600, kTiles) == 1000);  // past the footprint
  CHECK(WrappedFootprintCap(1500, 1000, 1800, kTiles) == 1000); // before the EDRAM's end: not this rule's
  CHECK(WrappedFootprintCap(1500, 1000, 1500, kTiles) == 1000); // the same base
}

TEST_CASE("edram own rows: the tile rows a draw reaches past the tracked tiles") {
  // The 2X depth at base 1024 tracks 1024 tiles = tile rows 0-63 (8 guest rows each); a full-screen draw
  // reaches own tile rows 64-89 (guest rows 512-719).
  const OwnTileRows full = OwnTileRowsOf(0, 720, 8, 1024, 16, 512);
  CHECK(full.first == 64);
  CHECK(full.end == 90);
  // A panel's clear rectangle reaching rows 539-600: tile rows 67-75 only.
  const DrawRows panel = DrawRowsOf(true, 539, 601, 720);
  CHECK(panel.first == 539);
  CHECK(panel.end == 601);
  const OwnTileRows panel_rows = OwnTileRowsOf(panel.first, panel.end, 8, 1024, 16, 512);
  CHECK(panel_rows.first == 67);
  CHECK(panel_rows.end == 76);
  // Rows written whole: only whole tile rows within the reach (540-600 -> 544-600).
  const DrawRows whole = WholeTileRows(540, 600, 8, 539, 601);
  CHECK(whole.first == 544);
  CHECK(whole.end == 600);
  // Less than a tile row written whole: none (empty at the reach's end).
  const DrawRows thin = WholeTileRows(541, 547, 8, 0, 720);
  CHECK(thin.first == 720);
  CHECK(thin.end == 720);
  // A full-screen clear: every tile row of the reach.
  const DrawRows screen = WholeTileRows(0, 720, 8, 0, 720);
  CHECK(screen.first == 0);
  CHECK(screen.end == 720);
  // Above the tracked boundary: nothing of its own.
  const OwnTileRows above = OwnTileRowsOf(100, 400, 8, 1024, 16, 512);
  CHECK(above.end <= above.first);
  // A tracked part ending inside a tile row: that row counts (its tiles past the boundary are own).
  CHECK(OwnTileRowsOf(0, 720, 8, 1030, 16, 512).first == 64);
  // The 4X scene (pitch 32) tracking 1024 tiles: own from tile row 32.
  CHECK(OwnTileRowsOf(0, 720, 8, 1024, 32, 512).first == 32);
  // Capped at the rows a group keeps.
  CHECK(OwnTileRowsOf(0, 16384, 8, 0, 1, 512).end == 512);
  // Not a rectangle, or one reaching no row: from the top to the draw's bottom.
  CHECK(DrawRowsOf(false, 0, 0, 720).first == 0);
  CHECK(DrawRowsOf(false, 0, 0, 720).end == 720);
  CHECK(DrawRowsOf(true, 300, 300, 512).end == 512);
  // A rectangle past the draw's bottom is cut there; one below it reaches nothing.
  CHECK(DrawRowsOf(true, 0, 768, 720).end == 720);
  CHECK(DrawRowsOf(true, 730, 768, 720).first == 720);
  CHECK(DrawRowsOf(true, 730, 768, 720).end == 720);
}

TEST_CASE("edram own rows: a 4x view of half the width is the 2x surface, sample for sample") {
  // Every layout the scales give (whole 1-3, the rational 3/2 and 43/16 x 2's ceilings 2 and 3 x 2): a host
  // pixel of the 4X view (640 wide) and its sample are the same EDRAM dword as the 2X surface's (1280 wide)
  // pixel 2x + (sample & 1), sample sample >> 1 - colour and depth (its halves swapped alike), in the own
  // rows past the EDRAM's end (base 1024, tile rows 64-89).
  for (const auto [nx, ny] : {std::pair{1u, 1u}, std::pair{2u, 2u}, std::pair{3u, 3u}, std::pair{3u, 2u}}) {
    for (const bool depth : {false, true}) {
      bool same = true;
      for (uint32_t y = 512 * ny; y < 720 * ny && same; y += 7) {
        for (uint32_t x = 0; x < 640 * nx && same; x += 3) {
          for (uint32_t s = 0; s < 4; ++s) {
            const auto v = ScaledSampleOf(2, x, y, s);
            const auto w = ScaledSampleOf(1, 2 * x + (s & 1), y, s >> 1);
            same = same && EdramSampleDword32(1024, 16, depth, nx, ny, v.x, v.y, kTiles) ==
                               EdramSampleDword32(1024, 16, depth, nx, ny, w.x, w.y, kTiles);
          }
        }
      }
      CHECK(same);
    }
  }
}

TEST_CASE("edram own rows: their addresses wrap without meeting each other or the tracked rows' tiles") {
  // The 2X depth's own rows (base 1024, pitch 16, tile rows 64-89) land in tiles 0-415 of the hand-over's
  // buffer, each once; the 4X scene's (base 0, pitch 32, tile rows 32-89) in tiles 1024-2047 and 0-831.
  std::set<uint32_t> tiles;
  for (uint32_t k = 1024; k < 1440; ++k) tiles.insert((1024 + k) & (kTiles - 1));
  CHECK(tiles.size() == 416);
  CHECK(*tiles.begin() == 0);
  CHECK(*tiles.rbegin() == 415);
  tiles.clear();
  for (uint32_t k = 1024; k < 2880; ++k) tiles.insert((0 + k) & (kTiles - 1));
  CHECK(tiles.size() == 1856);
  // Same tile, same sample: the dword of the first own row's first sample at layout 2 x 2.
  CHECK(EdramSampleDword32(1024, 16, false, 2, 2, 0, 512 * 2 * 2, kTiles) == 0u);
}
