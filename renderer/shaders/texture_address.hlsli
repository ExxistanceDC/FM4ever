// Guest texture tiling (Xenia's texture_address.xesli as the SDK has it, of 2025; Copyright (c) 2022
// Ben Vanik and Xenia project contributors, BSD licence, as in sdk\rexglue-sdk\LICENSE): the byte
// offset of a texel in a tiled 2D surface or 3D volume, from its first macro tile.
// Shared by edram_resolve.hlsl and scaled_fraction.hlsl.

int TiledAddressCombine(int outer_inner_bytes, int bank, int pipe, int y_lsb) {
  return (y_lsb << 4) | (pipe << 6) | (bank << 11) | (outer_inner_bytes & 0xF) |
         (((outer_inner_bytes >> 4) & 0x1) << 5) | (((outer_inner_bytes >> 5) & 0x7) << 8) |
         (outer_inner_bytes >> 8 << 12);
}
int TiledAddress2D(int2 p, uint pitch_macro_tiles, uint bytes_per_block_log2) {
  int outer_blocks = ((p.y >> 5) * int(pitch_macro_tiles) + (p.x >> 5)) << 6;
  int inner_blocks = (((p.y >> 1) & 0x7) << 3) | (p.x & 0x7);
  int outer_inner_bytes = (outer_blocks | inner_blocks) << bytes_per_block_log2;
  int bank = (p.y >> 4) & 0x1;
  int pipe = ((p.x >> 3) & 0x3) ^ (((p.y >> 3) & 0x1) << 1);
  return TiledAddressCombine(outer_inner_bytes, bank, pipe, p.y & 1);
}
int TiledAddress3D(int3 p, uint pitch_macro_tiles, uint height_macro_tiles, uint bytes_per_block_log2) {
  int outer_blocks =
      ((((p.z >> 2) * int(height_macro_tiles) + (p.y >> 4)) * int(pitch_macro_tiles)) + (p.x >> 5)) << 7;
  int inner_blocks = ((p.z & 0x3) << 5) | (((p.y >> 1) & 0x3) << 3) | (p.x & 0x7);
  int outer_inner_bytes = (outer_blocks | inner_blocks) << bytes_per_block_log2;
  int bank = ((p.y >> 3) ^ (p.z >> 2)) & 0x1;
  int pipe = ((p.x >> 3) & 0x3) ^ (bank << 1);
  return TiledAddressCombine(outer_inner_bytes, bank, pipe, p.y & 1);
}

// The texels guest tiling keeps consecutive along x (8, 8, 4, 2, 1 for 1-16 bytes), log2.
uint TiledConsecutiveBlocksLog2(uint bytes_per_block_log2) { return min(4u - bytes_per_block_log2, 3u); }
