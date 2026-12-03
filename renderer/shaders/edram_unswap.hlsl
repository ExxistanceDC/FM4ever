// Unswap: copies the tiles of a depth resolve's EDRAM span into a second EDRAM-sized buffer with
// the two halves of every tile row back in sample order, for the SDK's fast 4x MSAA resolve to
// read as color (its per-thread 16-sample loads straddle a depth half at odd scales; edram.cpp).
// SV_GroupID.x = tile of the span, row-major (first_tile = tiles per row, tile_count = rows);
// SV_GroupID.y * 64 + thread = dword within the (scaled) tile.

#include "edram.hlsli"

ByteAddressBuffer edram : register(t0);
RWByteAddressBuffer unswapped : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  uint row_length = edram_constants.first_tile;
  uint tile = (edram_constants.base_tiles + (group.x / row_length) * edram_constants.pitch_tiles +
               group.x % row_length) & (kEdramTileCount - 1);
  uint2 scale = Scale();
  uint tile_width = 80 * scale.x;
  uint dword = group.y * 64 + thread.x;
  uint x = dword % tile_width, y = dword / tile_width;
  uint half_width = tile_width >> 1;
  uint swapped = x < half_width ? x + half_width : x - half_width;
  uint tile_dword = tile * (kEdramTileDwords * scale.x * scale.y);
  unswapped.Store((tile_dword + dword) * 4, edram.Load((tile_dword + y * tile_width + swapped) * 4));
}
