// Dump: copies a range of a host render target's EDRAM tiles into the EDRAM buffer (edram.hlsli)
// - before another render target or a resolve uses those tiles. One thread per EDRAM sample;
// groups of 40x16 samples, SV_GroupID.x = tile within the range, .y = 40x16 block of the (scaled)
// tile, row-major: 2 * sx * sy blocks for 32bpp, sx * sy for 64bpp.
//
// Variants: SOURCE_DEPTH (depth + stencil planes), SOURCE_MSAA, FRACTIONAL (a rational scale,
// edram.hlsli: rows of unused slots skipped).

#if FRACTIONAL
  #define FRACTION_TABLES t2  // after the source views (edram.hlsli; Edram::AllocateViews)
#endif
#include "edram.hlsli"

#if SOURCE_DEPTH
  #if SOURCE_MSAA
Texture2DMS<float> source_depth : register(t0);
Texture2DMS<uint2> source_stencil : register(t1);
  #else
Texture2D<float> source_depth : register(t0);
Texture2D<uint2> source_stencil : register(t1);
  #endif
#else
  #if SOURCE_MSAA
Texture2DMS<uint4> source : register(t0);
  #else
Texture2D<uint4> source : register(t0);
  #endif
#endif
RWByteAddressBuffer edram : register(u0);

[numthreads(40, 16, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  // Flags bits 24-31: the tiles are rows of that many, a pitch apart (0: one run).
  uint run = edram_constants.flags >> 24;
  uint tile = edram_constants.first_tile +
              (run ? (group.x / run) * edram_constants.pitch_tiles + group.x % run : group.x);
  uint2 scale = Scale();
  uint tile_width = TileWidthSamples() * scale.x;
  uint blocks_x = tile_width / 40;
  uint2 block = uint2(group.y % blocks_x, group.y / blocks_x);
  uint2 sample = uint2((tile % edram_constants.pitch_tiles) * tile_width + block.x * 40 + thread.x,
                       (tile / edram_constants.pitch_tiles) * 16 * scale.y + block.y * 16 + thread.y);
  uint2 pixel;
  uint host_sample;
  HostOfGuestSample(sample, pixel, host_sample);
#if FRACTIONAL
  // An unused slot takes its block's last pixel (rows and columns): a surface of another sample
  // count over the same tiles reads rows of slots this one leaves unused (2x / 4x sample rows
  // interleave with the slots), so every slot holds a pixel of the surface. Flags bit 7: rows of
  // unused slots left as they are (Edram's sparse rows, filled before such a reader).
  if ((edram_constants.flags & 0x80u) && !SlotRowUsed(pixel.y)) return;
  pixel = RasterPixelOfSlot(pixel);
#else
  pixel = pixel * Raster() / scale;  // the render target pixel covering this scaled pixel
#endif
  if (pixel.x >= edram_constants.target_width || pixel.y >= edram_constants.target_height) return;
  uint address = EdramSampleDword(sample) * 4;
#if SOURCE_DEPTH
  #if SOURCE_MSAA
  float depth = source_depth.Load(int2(pixel), int(host_sample));
  uint stencil = source_stencil.Load(int2(pixel), int(host_sample)).g;
  #else
  float depth = source_depth.Load(int3(pixel, 0));
  uint stencil = source_stencil.Load(int3(pixel, 0)).g;
  #endif
  edram.Store(address, PackDepth(depth, stencil, edram_constants.format));
#else
  #if SOURCE_MSAA
  uint4 texel = source.Load(int2(pixel), int(host_sample));
  #else
  uint4 texel = source.Load(int3(pixel, 0));
  #endif
  uint2 packed = PackColor(texel, edram_constants.format);
  if (Is64bpp()) {
    edram.Store2(address, packed);
  } else {
    edram.Store(address, packed.x);
  }
#endif
}
