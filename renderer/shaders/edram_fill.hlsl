// Fill: writes one dword into every (scaled) sample of a span of EDRAM tiles - the
// value a render target holding a constant (a clear rectangle's) would have dumped
// there (edram.cpp, Materialize). The value is the same in every sample, so
// neither depth's swapped halves nor the sample layout matter. SV_GroupID.x = tile
// of the span, row-major (first_tile = tiles per row, tile_count = rows);
// SV_GroupID.y * 64 + thread = dword within the (scaled) tile; format = the value.
//
// clear (FRACTIONAL): a resolve's clear of its rectangle at a rational scale, in
// place of the SDK's scaled clear shaders - the samples of the rectangle's used slot rows only
// (edram.hlsli), every slot of a row. Constants: base_tiles = the clear's ResolveEdramInfo,
// pitch_tiles = its ResolveCoordinateInfo, first_tile = its height / 8, tile_count and format = the
// clear value (the second dword of a 64bpp sample: format), flags = the layout N (bits 12-17),
// fraction_origin = the rectangle's origin on its surface (guest pixels). One thread per sample.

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

#if FRACTIONAL
// fill_rows (FRACTIONAL): a span of tiles whose writer left its rows of unused slots out (sparse) made
// whole for a reader of another row layout - each unused slot row takes its block's last used row (the
// same sample row parity), as a dump writing every row would have. The tiles as main's (first_tile =
// tiles per row, tile_count = rows); format = the writer's layout: bit 0 its sample rows per pixel row
// (2x / 4x), bits 1-7 the phase - its surface's guest row at the tiles' first row, modulo q.
[numthreads(64, 1, 1)]
void fill_rows(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  uint row_length = edram_constants.first_tile;
  uint tile = (edram_constants.base_tiles + (group.x / row_length) * edram_constants.pitch_tiles +
               group.x % row_length) & (kEdramTileCount - 1);
  uint2 n = Scale();
  uint tile_dword = tile * (kEdramTileDwords * n.x * n.y);
  uint dword = group.y * 64 + thread.x;
  uint row_dwords = 80u * n.x;
  uint row = dword / row_dwords;
  uint x = dword - row * row_dwords;
  uint my = edram_constants.format & 1u;
  uint phase = edram_constants.format >> 1;
  uint slot = row >> my;
  uint g = slot / n.y;
  uint o = slot - g * n.y;
  uint b = BlockSize(uint2(0u, phase + g)).y;
  if (o < b) return;
  uint source_row = ((slot - o + b - 1u) << my) | (row & my);
  edram.Store((tile_dword + dword) * 4, edram.Load((tile_dword + source_row * row_dwords + x) * 4));
}

[numthreads(8, 8, 1)]
void clear(uint3 id : SV_DispatchThreadID) {
  uint edram_info = edram_constants.base_tiles;
  uint coordinate_info = edram_constants.pitch_tiles;
  uint pitch_tiles = edram_info & 0x3FFu;
  uint msaa_samples = (edram_info >> 10) & 3u;
  bool is_depth = (edram_info & (1u << 12)) != 0u;
  uint base_tiles = (edram_info >> 13) & 0x7FFu;
  uint ints_log2 = (edram_info >> 28) & 1u;  // 64bpp
  uint2 msaa_shift = uint2(msaa_samples >= 2u ? 1u : 0u, msaa_samples >= 1u ? 1u : 0u);
  uint2 n = Scale();
  // The rectangle in samples of slots.
  uint2 size = (uint2((coordinate_info >> 5) & 0x7FFu, edram_constants.first_tile) << 3u << msaa_shift) * n;
  if (any(id.xy >= size)) return;
  // Its slot row on its surface: with flags bit 7, rows of unused slots are left as they are (Edram's
  // sparse rows; a surface of another sample count reads them as used ones).
  uint2 origin = uint2(edram_constants.fraction_origin & 0xFFFFu, edram_constants.fraction_origin >> 16);
  if ((edram_constants.flags & 0x80u) && !SlotRowUsed(origin.y * n.y + (id.y >> msaa_shift.y))) return;
  // edram_resolve.hlsl's EdramOffsetBytes: the sample from the base tile's origin.
  uint2 offset_pixels = uint2(coordinate_info & 0xFu, (coordinate_info >> 4) & 1u) << 3u;
  uint2 sample = ((offset_pixels << msaa_shift) * n) + id.xy;
  uint2 tile_size_at_32bpp = uint2(80u, 16u) * n;
  uint2 tile_size = tile_size_at_32bpp >> uint2(ints_log2, 0u);
  uint2 tile_xy = sample / tile_size;
  uint tile = base_tiles + tile_xy.y * pitch_tiles + tile_xy.x;
  sample -= tile_xy * tile_size;
  if (is_depth) {
    uint half_width = tile_size.x >> 1;
    sample.x = sample.x >= half_width ? sample.x - half_width : sample.x + half_width;
  }
  uint tile_dwords = tile_size_at_32bpp.x * tile_size_at_32bpp.y;
  uint dword = (tile & (kEdramTileCount - 1u)) * tile_dwords + ((sample.y * tile_size.x + sample.x) << ints_log2);
  if (ints_log2) {
    edram.Store2(dword * 4, uint2(edram_constants.tile_count, edram_constants.format));
  } else {
    edram.Store(dword * 4, edram_constants.tile_count);
  }
}
#endif
