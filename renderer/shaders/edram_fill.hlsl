// Fill: writes one dword into every (scaled) sample of a span of EDRAM tiles - the
// value a render target holding a constant (a clear rectangle's) would have dumped
// there (edram.cpp, Materialize). The value is the same in every sample, so
// neither depth's swapped halves nor the sample layout matter. SV_GroupID.x = tile
// of the span, row-major (first_tile = tiles per row, tile_count = rows);
// SV_GroupID.y * 64 + thread = dword within the (scaled) tile; format = the value.

#include "edram.hlsli"

RWByteAddressBuffer edram : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  uint row_length = edram_constants.first_tile;
  uint tile = (edram_constants.base_tiles + (group.x / row_length) * edram_constants.pitch_tiles +
               group.x % row_length) & (kEdramTileCount - 1);
  uint2 scale = Scale();
  uint tile_dword = tile * (kEdramTileDwords * scale.x * scale.y);
  edram.Store((tile_dword + group.y * 64 + thread.x) * 4, edram_constants.format);
}
