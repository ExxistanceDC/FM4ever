// The one-pass scene's targets past the EDRAM (exec\edram.cpp BindForDraw and SyncOwnRows):
// a footprint that wraps past the EDRAM's end, the own rows two targets sharing them copy
// between them, and the EDRAM layout's sample addresses they are moved in.
#pragma once

#include <algorithm>
#include <cstdint>

namespace renderer::exec {

// The tiles of a footprint of `natural` tiles from `base` (EDRAM tiles, `tile_count` of them: a power of
// two) that stay clear of an oversized target at `other_base`: those before it when it lies in the part
// of the footprint wrapped past the EDRAM's end, else all of them. A footprint that does not wrap, and a
// target at the same base, are left whole.
constexpr uint32_t WrappedFootprintCap(uint32_t base, uint32_t natural, uint32_t other_base, uint32_t tile_count) {
  if (base + natural <= tile_count || other_base == base) return natural;
  const uint32_t distance = (other_base - base) & (tile_count - 1);
  return distance >= tile_count - base ? std::min(natural, distance) : natural;
}

// The tile rows (from the surface's base) of guest rows [row0, row1) that hold own tiles of a target
// tracking `tracked_tiles` (`row_pixels` guest rows a tile row): from the first row with a tile past the
// tracked ones, at most `max_rows`. Empty: end <= first.
struct OwnTileRows {
  uint32_t first = 0, end = 0;
};
constexpr OwnTileRows OwnTileRowsOf(uint32_t row0, uint32_t row1, uint32_t row_pixels, uint32_t tracked_tiles,
                                    uint32_t pitch_tiles, uint32_t max_rows) {
  if (row1 <= row0 || !pitch_tiles || !row_pixels) return {};
  const uint32_t first = std::max(row0 / row_pixels, tracked_tiles / pitch_tiles);
  const uint32_t end = std::min((row1 + row_pixels - 1) / row_pixels, max_rows);
  return {first, std::max(first, end)};
}

// The guest rows a draw may read or write: a rectangle's (the XDK's clears; Edram::Overwrite's rows
// [reach_y0, reach_y1) it reaches at all) within its bottom `rows`, else from the top to `rows`.
struct DrawRows {
  uint32_t first = 0, end = 0;
};
constexpr DrawRows DrawRowsOf(bool rect, uint32_t reach_y0, uint32_t reach_y1, uint32_t rows) {
  if (!rect || reach_y1 <= reach_y0) return {0, rows};
  const uint32_t end = std::min(rows, reach_y1);
  return {std::min(reach_y0, end), end};
}

// Of guest rows [y0, y1) a draw writes whole (every sample and channel), the whole tile rows (`row_pixels`
// guest rows each) within [first, end): nothing of them needs taking from another target first.
constexpr DrawRows WholeTileRows(uint32_t y0, uint32_t y1, uint32_t row_pixels, uint32_t first, uint32_t end) {
  if (y1 <= y0 || !row_pixels) return {end, end};
  const uint32_t a = std::max(first, ((y0 + row_pixels - 1) / row_pixels) * row_pixels);
  const uint32_t b = std::min(end, (y1 / row_pixels) * row_pixels);
  return b > a ? DrawRows{a, b} : DrawRows{end, end};
}

// The EDRAM buffer's dword of a surface's sample, as shaders\edram.hlsli EdramSampleDword makes it for a
// 32bpp surface in the whole-number layout of N x M (a rational scale's layout: N and M its ceilings):
// (x, y) the scaled sample relative to the surface's origin - (scaled pixel << MSAA shift) | sample bit.
constexpr uint32_t EdramSampleDword32(uint32_t base, uint32_t pitch_tiles, bool depth, uint32_t layout_x,
                                      uint32_t layout_y, uint32_t x, uint32_t y, uint32_t tile_count) {
  const uint32_t tile_width = 80 * layout_x, tile_height = 16 * layout_y;
  const uint32_t tile = (base + (y / tile_height) * pitch_tiles + x / tile_width) & (tile_count - 1);
  uint32_t in_x = x % tile_width;
  const uint32_t half = tile_width >> 1;
  if (depth) in_x = in_x < half ? in_x + half : in_x - half;
  return tile * (80 * 16 * layout_x * layout_y) + (y % tile_height) * tile_width + in_x;
}

// The scaled sample of a host pixel's sample: 1x as it is; 2x a second sample row (sample s); 4x a 2x2
// block (sample s: column s & 1, row s >> 1). As edram.hlsli GuestSampleOfHost, with sample 0 for the
// guest's sample 0.
struct ScaledSample {
  uint32_t x = 0, y = 0;
};
constexpr ScaledSample ScaledSampleOf(uint32_t samples_log2, uint32_t pixel_x, uint32_t pixel_y, uint32_t sample) {
  if (samples_log2 == 2) return {pixel_x * 2 + (sample & 1), pixel_y * 2 + (sample >> 1)};
  if (samples_log2 == 1) return {pixel_x, pixel_y * 2 + sample};
  return {pixel_x, pixel_y};
}

}  // namespace renderer::exec
