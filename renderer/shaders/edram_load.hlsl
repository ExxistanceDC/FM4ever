// Load: fills a range of a host render target's EDRAM tiles from the EDRAM buffer (edram.hlsli)
// - when the render target takes over tiles another render target or a resolve clear wrote.
// Drawn as one quad (6 vertices) per tile instance; the pixel shader runs per sample.
//
// Entry points: vs_main; ps_color (UINT render target view of the host format) and ps_depth
// (depth and stencil reference output), compiled with SOURCE_MSAA for multisampled targets, and with
// FRACTIONAL at a rational scale (edram.hlsli: each pixel reads its own slot).
//
// DIRECT (32bpp, resolution scale 1): the tiles are taken straight from the
// render target that holds them (t1, t2: its dump's views) instead of from the EDRAM buffer after
// a dump of them - each dword made as edram_dump.hlsl makes it (the same sample, read and packed
// the same way), so the result is the dump-then-load's bit for bit; a sample the dump would not
// write (outside the holder's size) is the EDRAM buffer's, as there. DIRECT_DEPTH: the holder is a
// depth target; DIRECT_MSAA: it is multisampled.

#if DIRECT
#define EDRAM_DIRECT_LOAD 1
#endif
#if FRACTIONAL
  #define FRACTION_TABLES t1  // after the EDRAM buffer (edram.hlsli; Edram::AllocateViews)
#endif
#include "edram.hlsli"

ByteAddressBuffer edram : register(t0);

#if DIRECT
  #if DIRECT_DEPTH
    #if DIRECT_MSAA
Texture2DMS<float> source_depth : register(t1);
Texture2DMS<uint2> source_stencil : register(t2);
    #else
Texture2D<float> source_depth : register(t1);
Texture2D<uint2> source_stencil : register(t2);
    #endif
  #else
    #if DIRECT_MSAA
Texture2DMS<uint4> source : register(t1);
    #else
Texture2D<uint4> source : register(t1);
    #endif
  #endif
#endif

float4 vs_main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) : SV_Position {
  // Flags bits 24-31: the tiles are rows of that many, a pitch apart (0: one run).
  uint run = edram_constants.flags >> 24;
  uint tile = edram_constants.first_tile +
              (run ? (instance / run) * edram_constants.pitch_tiles + instance % run : instance);
  // The render target pixels of a tile (80 x 16 guest samples, 40 x 16 for 64bpp).
  uint2 tile_pixels = (uint2(TileWidthSamples(), 16) * Raster()) >> MsaaShift();
  uint2 origin = uint2(tile % edram_constants.pitch_tiles, tile / edram_constants.pitch_tiles) *
                 tile_pixels;
  // Two triangles: corners 0 1 2, 2 1 3.
  static const uint kCorner[6] = {0, 1, 2, 2, 1, 3};
  uint corner = kCorner[vertex];
#if FRACTIONAL
  // The tile's edges in guest pixels, then in the render target's.
  uint2 tile_guest = uint2(TileWidthSamples(), 16) >> MsaaShift();
  uint2 guest_origin = uint2(tile % edram_constants.pitch_tiles, tile / edram_constants.pitch_tiles) *
                       tile_guest;
  float2 pixel = float2(RasterEdge(guest_origin + tile_guest * uint2(corner & 1, corner >> 1)));
#else
  float2 pixel = float2(origin + tile_pixels * uint2(corner & 1, corner >> 1));
#endif
  float2 ndc = pixel / float2(edram_constants.target_width, edram_constants.target_height) *
                   float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
  return float4(ndc, 0.0f, 1.0f);
}

// A render target pixel reads the first scaled pixel of the area it covers.
uint EdramDwordAt(float4 position, uint host_sample) {
#if FRACTIONAL
  return EdramSampleDword(GuestSampleOfHost(SlotOfRasterPixel(uint2(position.xy)), host_sample));
#else
  return EdramSampleDword(GuestSampleOfHost(uint2(position.xy) * Scale() / Raster(), host_sample));
#endif
}

#if DIRECT
// The dword at dword index `dword` of the EDRAM as the holder's dump would store it (edram_dump.hlsl
// at scale 1: the tile relative to its base, the sample in the tile with a depth tile's halves
// swapped back, HostOfGuestSample with its sample count, PackColor / PackDepth with its format).
uint EdramLoadDword(uint dword) {
  uint tile = dword / kEdramTileDwords, in_tile = dword % kEdramTileDwords;
  uint row = in_tile / 80, x = in_tile % 80;
  if (edram_constants.source_flags & 1u) x = x < 40 ? x + 40 : x - 40;
  uint relative = (tile - edram_constants.source_base) & (kEdramTileCount - 1);
  uint pitch = edram_constants.source_pitch_tiles;
  uint2 sample = uint2((relative % pitch) * 80 + x, (relative / pitch) * 16 + row);
  uint samples_log2 = (edram_constants.source_flags >> 2) & 3;
  uint2 pixel;
  uint host_sample;
  if (samples_log2 == 2) {
    pixel = sample >> 1;
    host_sample = (sample.x & 1) | ((sample.y & 1) << 1);
  } else if (samples_log2 == 1) {
    pixel = uint2(sample.x, sample.y >> 1);
    uint host_of_guest_0 = (edram_constants.source_flags >> 4) & 1;
    host_sample = (sample.y & 1) ? 1 - host_of_guest_0 : host_of_guest_0;
  } else {
    pixel = sample;
    host_sample = 0;
  }
  [branch] if (pixel.x >= edram_constants.source_width || pixel.y >= edram_constants.source_height) {
    return edram.Load(dword * 4);
  }
  #if DIRECT_DEPTH
    #if DIRECT_MSAA
  float depth = source_depth.Load(int2(pixel), int(host_sample));
  uint stencil = source_stencil.Load(int2(pixel), int(host_sample)).g;
    #else
  float depth = source_depth.Load(int3(pixel, 0));
  uint stencil = source_stencil.Load(int3(pixel, 0)).g;
    #endif
  return PackDepth(depth, stencil, edram_constants.source_format);
  #else
    #if DIRECT_MSAA
  uint4 texel = source.Load(int2(pixel), int(host_sample));
    #else
  uint4 texel = source.Load(int3(pixel, 0));
    #endif
  return PackColor(texel, edram_constants.source_format).x;
  #endif
}
#else
uint EdramLoadDword(uint dword) { return edram.Load(dword * 4); }
#endif

#if SOURCE_MSAA
  #define SAMPLE_INPUT , uint host_sample : SV_SampleIndex
  #define HOST_SAMPLE host_sample
#else
  #define SAMPLE_INPUT
  #define HOST_SAMPLE 0
#endif

uint4 ps_color(float4 position : SV_Position SAMPLE_INPUT) : SV_Target {
  uint dword = EdramDwordAt(position, HOST_SAMPLE);
#if DIRECT
  uint2 v = uint2(EdramLoadDword(dword), 0);
#else
  uint2 v = Is64bpp() ? edram.Load2(dword * 4) : uint2(edram.Load(dword * 4), 0);
#endif
  return UnpackColor(v, edram_constants.format);
}

#if STENCIL_REFERENCE_OUTPUT
void ps_depth(float4 position : SV_Position SAMPLE_INPUT, out float depth : SV_Depth,
              out uint stencil : SV_StencilRef) {
  uint v = EdramLoadDword(EdramDwordAt(position, HOST_SAMPLE));
  depth = UnpackDepth(v, edram_constants.format);
  stencil = v & 0xFF;
}
#endif

// Without SV_StencilRef (e.g. NVIDIA): depth first (stencil replaced with 0 by the pipeline),
// then one pass per stencil bit - flags bits 8-10 - replacing that bit (write mask) where set.
float ps_depth_only(float4 position : SV_Position SAMPLE_INPUT) : SV_Depth {
  return UnpackDepth(EdramLoadDword(EdramDwordAt(position, HOST_SAMPLE)), edram_constants.format);
}
void ps_stencil_bit(float4 position : SV_Position SAMPLE_INPUT) {
  uint v = EdramLoadDword(EdramDwordAt(position, HOST_SAMPLE));
  if (!((v >> ((edram_constants.flags >> 8) & 7)) & 1)) discard;
}
