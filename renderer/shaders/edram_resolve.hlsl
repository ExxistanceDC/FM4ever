// Direct resolve: a resolve copy reading a host render target instead of the
// EDRAM buffer, for a resolve whose every source tile the render target still owns - the store of
// those tiles into the EDRAM buffer (edram_dump.hlsl) is skipped, and done later only if something
// reads the EDRAM buffer there (edram.cpp, Edram::Resolve).
//
// The result must be the EDRAM buffer path's bit for bit: every dword the SDK's resolve copy
// shader would load from the EDRAM buffer is made here as the dump would have stored it (the
// address decoded back to the render target's sample, read and packed with edram.hlsli's
// PackColor / PackDepth), and the copy itself is the SDK's - Xenia's resolve shaders as the SDK
// has them, of 2025 (before 2026's rework of resolution-scaled destinations;
// src\xenia\gpu\shaders\resolve*.xesli, pixel_formats.xesli, texture_address.xesli, endian.xesli
// and edram.xesli; Copyright (c) 2022 Ben Vanik and Xenia project contributors, BSD licence, as
// in sdk\rexglue-sdk\LICENSE), ported to HLSL with the same operations in the same order as the
// SDK's compiled code (sums left to right, the unorm packing a multiply-add). Checked against it: every resolve of the baseline captures identical at scale 1
// and 2.
//
// Variants: RESOLVE_KIND (draw_util::ResolveCopyShaderIndex: 0-3 fast 32bpp 1x/2x, 32bpp 4x, 64bpp
// 1x/2x, 64bpp 4x; 4-8 full 8, 16, 32, 64, 128bpp), RESOLVE_SCALED (resolution scale: the SDK's
// *_scaled shaders' destination addressing, no destination base), SOURCE_DEPTH, SOURCE_MSAA, HOST_DEST
// (kinds 0, 1 and 6: the texels also stored into the host texture that samples the destination).
//
// Constants: edram_constants (edram.hlsli) as for the render target's dump (base, pitch, format,
// flags, size), and the resolve's ResolveCopyShaderConstants after them.
//
// SPECIALISED: a variant for one of the copies
// the game makes most (renderer\CMakeLists.txt, kEdramResolveSpecialisations), at scale 1 from a 32bpp
// render target. What the general shader reads from its constants is fixed at compile time - the render
// target's format (SPEC_SOURCE_FORMAT) and sample count (SPEC_SAMPLES_LOG2), the resolve's EDRAM format
// (SPEC_EDRAM_FORMAT), sample selection (SPEC_SAMPLE_SELECT), destination format (SPEC_DEST_FORMAT, full
// copies) and host texture format (SPEC_HOST_FORMAT) - and edram.cpp picks the variant only for a copy
// whose constants hold those values, so every switch over them folds to the one case taken. The full
// 32bpp copies (kind 6) and the fast 4x one (kind 1) also decode the EDRAM address once a thread: every
// sample the thread reads lies in one row pair of one tile (DirectSamples), so they are read by host
// pixel and sample index; and a 7e3 render target's float16 samples go to 7e3 and back in integer
// operations (Float16To7e3To32). The same bits as the general shader.
//
// FRACTIONAL (with RESOLVE_SCALED):
// a rational scale in the layout of N = ceil(scale) (edram.hlsli). The copy runs over the slots of the
// layout as the whole-number one does, but: a slot row of the destination that is unused (its texel's
// block on the destination texture, counted from the texture's origin) is not written; the source row
// of a used one is the same guest row on the source surface with its slot clamped to that row's
// block (blocks of the source and the destination lie differently where their offsets differ); the
// half-pixel fill takes the host rows and columns before the first covered one from it; a render
// target is read through its own host pixels (RasterPixelOfSlot); HOST_DEST writes the dense host
// texel of each used slot. BUFFER_SOURCE: from the EDRAM buffer (t0, raw) instead of a render target,
// in place of the SDK's scaled copy shaders (which would write every slot).

#if SPECIALISED
  #define EDRAM_FIXED_SAMPLES_LOG2 SPEC_SAMPLES_LOG2
#endif
#define EDRAM_RESOLVE_CONSTANTS 1
#if FRACTIONAL
  #define FRACTION_TABLES t2  // after the sources (edram.hlsli; Edram::AllocateViews)
#endif
#include "edram.hlsli"
#include "texture_address.hlsli"

// The render target's format (edram_constants.format: its storage colour or depth format).
uint SourceFormat() {
#if SPECIALISED
  return SPEC_SOURCE_FORMAT;
#else
  return edram_constants.format;
#endif
}

#if BUFFER_SOURCE
ByteAddressBuffer edram_source : register(t0);
#elif SOURCE_DEPTH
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

#if RESOLVE_KIND == 4 || RESOLVE_KIND == 5
RWBuffer<uint2> dest : register(u0);
void Store8(uint address, uint2 value) { dest[address >> 3] = value; }
#else
RWBuffer<uint4> dest : register(u0);
void Store16(uint address, uint4 value) { dest[address >> 4] = value; }
#endif


// ---------------------------------------------------------------------------------------------
// The source: EDRAM buffer dwords as the render target's dump writes them.

// The resolution scale and the render target's raster: constants without a scale (where divisions
// by the tile's size become multiplies).
#if RESOLVE_SCALED
uint2 SourceScale() { return Scale(); }
uint2 SourceRaster() { return Raster(); }
#else
uint2 SourceScale() { return uint2(1, 1); }
uint2 SourceRaster() { return uint2(1, 1); }
#endif

// n / d and n % d for d known only at run time: a float estimate (off by at most one for the
// numbers here, n < 2^28) corrected exactly.
uint2 DivMod(uint n, uint d) {
  uint q = uint(float(n) * (1.0f / float(d)));
  int r = int(n) - int(q * d);
  if (r < 0) {
    --q;
    r += int(d);
  } else if (r >= int(d)) {
    ++q;
    r -= int(d);
  }
  return uint2(q, uint(r));
}

#if FRACTIONAL
// The same with the divisor's reciprocal made once a thread (edram.hlsli kInvTile).
static const float kInvTileDwords = rcp(float(kEdramTileDwords * Scale().x * Scale().y));
static const float kInvPitch = rcp(float(edram_constants.pitch_tiles));
uint2 DivModBy(uint n, uint d, float inv) {
  uint q = uint(float(n) * inv);
  int r = int(n) - int(q * d);
  if (r < 0) {
    --q;
    r += int(d);
  } else if (r >= int(d)) {
    ++q;
    r -= int(d);
  }
  return uint2(q, uint(r));
}
#endif

// Where the dword at byte `address` of the EDRAM buffer comes from (the resolve's layout: depth
// halves swapped when its edram_info says depth): the guest sample of the render target, and the
// dword's place in its tile (its parity picks a 64bpp sample's half).
struct EdramPlace {
  uint2 sample;
  uint in_tile;
};
EdramPlace EdramPlaceOf(uint address) {
  uint2 scale = SourceScale();
  uint dword = address >> 2;
#if FRACTIONAL
  uint2 tile_split = DivModBy(dword, kEdramTileDwords * scale.x * scale.y, kInvTileDwords);
#elif RESOLVE_SCALED
  uint2 tile_split = DivMod(dword, kEdramTileDwords * scale.x * scale.y);
#else
  uint2 tile_split = uint2(dword / kEdramTileDwords, dword % kEdramTileDwords);
#endif
  uint tile = tile_split.x, in_tile = tile_split.y;
  uint row, x, tile_width;
  [branch] if (Is64bpp()) {
    tile_width = 40 * scale.x;
#if FRACTIONAL
    uint2 split = DivModBy(in_tile >> 1, tile_width, kInvTile.x);
    row = split.x, x = split.y;
#elif RESOLVE_SCALED
    uint2 split = DivMod(in_tile >> 1, tile_width);
    row = split.x, x = split.y;
#else
    row = (in_tile >> 1) / 40, x = (in_tile >> 1) % 40;
#endif
  } else {
    tile_width = 80 * scale.x;
#if FRACTIONAL
    uint2 split = DivModBy(in_tile, tile_width, kInvTile.x);
    row = split.x, x = split.y;
#elif RESOLVE_SCALED
    uint2 split = DivMod(in_tile, tile_width);
    row = split.x, x = split.y;
#else
    row = in_tile / 80, x = in_tile % 80;
#endif
  }
  if (edram_constants.resolve_edram_info & (1u << 12)) {
    uint half_width = tile_width >> 1;
    x = x < half_width ? x + half_width : x - half_width;
  }
  uint relative = tile - edram_constants.base_tiles;
  if (!(edram_constants.flags & 32u)) relative &= kEdramTileCount - 1;
#if FRACTIONAL
  uint2 tile_rc = DivModBy(relative, edram_constants.pitch_tiles, kInvPitch);
#else
  uint2 tile_rc = DivMod(relative, edram_constants.pitch_tiles);
#endif
  EdramPlace place;
  place.sample = uint2(tile_rc.y * tile_width + x, tile_rc.x * 16 * scale.y + row);
  place.in_tile = in_tile;
  return place;
}

#if BUFFER_SOURCE
// The EDRAM buffer itself.
uint EdramDword(uint address) { return edram_source.Load(address); }
uint2 EdramLoad8(uint address) { return edram_source.Load2(address); }
uint4 EdramLoad16(uint address) { return edram_source.Load4(address); }
#else
// A guest sample of the render target as the dump stores it: both dwords of a 64bpp one, the
// first of a 32bpp one.
uint2 EdramSample(uint2 sample) {
  uint2 pixel;
  uint host_sample;
  HostOfGuestSample(sample, pixel, host_sample);
#if FRACTIONAL
  pixel = RasterPixelOfSlot(pixel);  // the render target pixel this slot holds
#elif RESOLVE_SCALED
  pixel = pixel * SourceRaster() / SourceScale();  // the render target pixel covering this scaled pixel
#endif
#if SOURCE_DEPTH
  #if SOURCE_MSAA
  float depth = source_depth.Load(int2(pixel), int(host_sample));
  uint stencil = source_stencil.Load(int2(pixel), int(host_sample)).g;
  #else
  float depth = source_depth.Load(int3(pixel, 0));
  uint stencil = source_stencil.Load(int3(pixel, 0)).g;
  #endif
  return uint2(PackDepth(depth, stencil, SourceFormat()), 0);
#else
  #if SOURCE_MSAA
  uint4 texel = source.Load(int2(pixel), int(host_sample));
  #else
  uint4 texel = source.Load(int3(pixel, 0));
  #endif
  return PackColor(texel, SourceFormat());
#endif
}

uint EdramDword(uint address) {
  EdramPlace place = EdramPlaceOf(address);
  uint2 packed = EdramSample(place.sample);
  return (Is64bpp() && (place.in_tile & 1)) ? packed.y : packed.x;
}
uint2 EdramLoad8(uint address) { return uint2(EdramDword(address), EdramDword(address + 4)); }
// 16 bytes from a 16-byte boundary lie in one row of one tile and one half of it (the tile's
// width and half width are multiples of 4 samples, 2 at 64bpp): the place is decoded once and the
// samples are its neighbours in the row - the same dwords as four EdramDword calls.
uint4 EdramLoad16(uint address) {
  [branch] if (address & 15u) {
    return uint4(EdramDword(address), EdramDword(address + 4), EdramDword(address + 8),
                 EdramDword(address + 12));
  }
  EdramPlace place = EdramPlaceOf(address);
  [branch] if (Is64bpp()) {
    uint2 first = EdramSample(place.sample);
    uint2 second = EdramSample(place.sample + uint2(1, 0));
    return uint4(first, second);
  }
  return uint4(EdramSample(place.sample).x, EdramSample(place.sample + uint2(1, 0)).x,
               EdramSample(place.sample + uint2(2, 0)).x, EdramSample(place.sample + uint2(3, 0)).x);
}
#endif  // BUFFER_SOURCE
// The fast copies read the EDRAM buffer through typed views of 16 (8) bytes an element: the
// element at address >> 4 (>> 3), whatever the low bits.
uint4 EdramElement16(uint address) { return EdramLoad16(address & ~15u); }
uint2 EdramElement8(uint address) { return EdramLoad8(address & ~7u); }

// ---------------------------------------------------------------------------------------------
// Xenia's resolve.xesli.

static const uint kCopySampleSelect_0 = 0, kCopySampleSelect_1 = 1, kCopySampleSelect_2 = 2,
                  kCopySampleSelect_3 = 3, kCopySampleSelect_01 = 4, kCopySampleSelect_23 = 5,
                  kCopySampleSelect_0123 = 6;
static const uint kMsaaSamples_4X = 2;

struct ResolveInfo {
  uint edram_pitch_tiles;
  uint edram_msaa_samples;
  bool edram_is_depth;
  uint edram_base_tiles;
  uint edram_format;
  uint edram_format_ints_log2;
  uint2 resolution_scale;
  uint2 half_pixel_offset_fill_source;
  uint2 edram_offset_scaled;
  uint width_div_8_scaled;
  uint dest_endian_128;
  bool dest_is_array;
  uint dest_slice;
  uint dest_format;
  float dest_exp_bias_factor;
  bool dest_swap;
  uint dest_row_pitch_macro_tiles;
  uint dest_slice_pitch_3d_macro_tiles;
  uint2 dest_xy_offset_scaled;
  uint sample_select;
  uint dest_base;
};

ResolveInfo GetResolveInfo() {
  ResolveInfo info;
  uint edram_info = edram_constants.resolve_edram_info;
  uint coordinate_info = edram_constants.resolve_coordinate_info;
  info.edram_pitch_tiles = edram_info & ((1u << 10u) - 1u);
  info.edram_msaa_samples = (edram_info >> 10u) & ((1u << 2u) - 1u);
  info.edram_is_depth = (edram_info & (1u << 12u)) != 0u;
  info.edram_base_tiles = (edram_info >> 13u) & ((1u << 11u) - 1u);
  info.edram_format = (edram_info >> 24u) & ((1u << 4u) - 1u);
  info.edram_format_ints_log2 = (edram_info >> 28u) & 1u;
#if RESOLVE_SCALED
  info.resolution_scale = (uint2(coordinate_info, coordinate_info) >> uint2(16u, 19u)) & 7u;
  if ((edram_info & (1u << 29u)) != 0u) {
#if FRACTIONAL
    // In host pixels: those before the first one a half-pixel offset covers, ceil((s - 1) / 2) for
    // s = p / q (N >> 1 when whole). main applies them (FillSourceSlotX, SourceRow).
    info.half_pixel_offset_fill_source = (FractionP() + FractionQ() - 1u) / (2u * FractionQ());
#else
    info.half_pixel_offset_fill_source = info.resolution_scale >> 1u;
#endif
  } else {
    info.half_pixel_offset_fill_source = uint2(0u, 0u);
  }
#else
  info.resolution_scale = uint2(1u, 1u);
  info.half_pixel_offset_fill_source = uint2(0u, 0u);
#endif
  info.edram_offset_scaled =
      (((uint2(coordinate_info, coordinate_info) >> uint2(0u, 4u)) &
        ((uint2(1u, 1u) << uint2(4u, 1u)) - 1u)) << 3u) * info.resolution_scale;
  info.width_div_8_scaled = ((coordinate_info >> 5u) & ((1u << 11u) - 1u)) * info.resolution_scale.x;
  uint dest_info = edram_constants.resolve_dest_info;
  uint dest_coordinate_info = edram_constants.resolve_dest_coordinate_info;
  info.dest_endian_128 = dest_info & ((1u << 3u) - 1u);
  info.dest_is_array = (dest_info & (1u << 3u)) != 0u;
  info.dest_slice = (dest_info >> 4u) & ((1u << 3u) - 1u);
  info.dest_format = (dest_info >> 7u) & ((1u << 6u) - 1u);
  info.dest_exp_bias_factor =
      asfloat((int(dest_info) << (32 - (16 + 6)) >> (32 - 6) << 23) + asint(1.0f));
  info.dest_swap = (dest_info & (1u << 24u)) != 0u;
  info.dest_row_pitch_macro_tiles = dest_coordinate_info & ((1u << 10u) - 1u);
  // XENOS_TEXTURE_MACRO_TILE_HEIGHT_3D_LOG2 = 4.
  info.dest_slice_pitch_3d_macro_tiles = ((dest_coordinate_info >> 10u) & ((1u << 10u) - 1u)) << 1;
  info.dest_xy_offset_scaled =
      (((uint2(dest_coordinate_info, dest_coordinate_info) >> uint2(20u, 24u)) & ((1u << 4u) - 1u))
       << 3u) * info.resolution_scale;
  info.sample_select = (dest_coordinate_info >> 28u) & ((1u << 3u) - 1u);
#if RESOLVE_SCALED
  info.dest_base = 0;
#else
  info.dest_base = edram_constants.resolve_dest_base;
#endif
#if SPECIALISED
  info.edram_msaa_samples = SPEC_SAMPLES_LOG2;  // xenos::MsaaSamples is the log2
  info.edram_format = SPEC_EDRAM_FORMAT;
  info.edram_format_ints_log2 = 0u;
  info.sample_select = SPEC_SAMPLE_SELECT;
  #ifdef SPEC_DEST_FORMAT
  info.dest_format = SPEC_DEST_FORMAT;
  #endif
#endif
  return info;
}

// edram.xesli.
uint EdramOffsetBytes(uint2 pixel_index, uint base_tiles, uint pitch_tiles, uint msaa_samples,
                      bool is_depth, uint format_ints_log2, uint pixel_sample_index,
                      uint2 resolution_scale) {
  uint2 rt_sample_index =
      pixel_index << uint2(msaa_samples >= 2u ? 1u : 0u, msaa_samples >= 1u ? 1u : 0u);
  rt_sample_index += (uint2(pixel_sample_index, pixel_sample_index) >> uint2(1u, 0u)) & 1u;
  uint2 tile_size_at_32bpp = uint2(80u, 16u) * resolution_scale;
  uint2 tile_size_samples = tile_size_at_32bpp >> uint2(format_ints_log2, 0u);
  uint2 tile_offset_xy = rt_sample_index / tile_size_samples;
  base_tiles += tile_offset_xy.y * pitch_tiles + tile_offset_xy.x;
  rt_sample_index -= tile_offset_xy * tile_size_samples;
  if (is_depth) {
    uint tile_width_half = tile_size_samples.x >> 1u;
    rt_sample_index.x = uint(int(rt_sample_index.x) + ((rt_sample_index.x >= tile_width_half)
                                                           ? -int(tile_width_half)
                                                           : int(tile_width_half)));
  }
  uint address = base_tiles * (tile_size_at_32bpp.x * tile_size_at_32bpp.y) +
                 ((rt_sample_index.y * tile_size_samples.x + rt_sample_index.x) << format_ints_log2);
  // EDRAM addressing wraps - but not on an oversized target (flags bit 5: the one-pass scene, edram.h),
  // drawn taller than the EDRAM holds.
  if (!(edram_constants.flags & 32u)) address %= tile_size_at_32bpp.x * tile_size_at_32bpp.y * 2048u;
  return address << 2;
}

// texture_address.xesli: texture_address.hlsli.

// The destination: guest tiling (texture_address.xesli) - at a resolution scale the SDK's layout
// (Xenia's of 2025, XeTextureScaledTiledOffset): N x 1 host pixels, N the pixels guest tiling
// keeps consecutive (8, 8, 4, 2, 1 for 1-16 bytes; TiledConsecutiveBlocksLog2), are a sub-unit; a
// guest unit's sx * sy sub-units follow each other column-major.
uint TiledOddConsecutiveBlocksOffset(uint bytes_per_block_log2) {
  return bytes_per_block_log2 >= 2u ? 32u : 64u;
}

uint DestTiledAddress(ResolveInfo info, uint2 position, uint bytes_per_block_log2) {
  uint address;
  [branch] if (info.dest_is_array) {
    address = uint(TiledAddress3D(int3(uint3(position, info.dest_slice)), info.dest_row_pitch_macro_tiles,
                                  info.dest_slice_pitch_3d_macro_tiles, bytes_per_block_log2));
  } else {
    address = uint(TiledAddress2D(int2(position), info.dest_row_pitch_macro_tiles, bytes_per_block_log2));
  }
  return address;
}

uint DestPixelAddress(ResolveInfo info, uint2 p, uint bytes_per_block_log2) {
  p += info.dest_xy_offset_scaled;
#if RESOLVE_SCALED
  uint2 scale = info.resolution_scale;
  uint unit_width_log2 = TiledConsecutiveBlocksLog2(bytes_per_block_log2);
  uint x_subunits = p.x >> unit_width_log2;
  uint2 xy_unit_guest = uint2(x_subunits, p.y) / scale;
  uint unit_guest_address =
      DestTiledAddress(info, uint2(xy_unit_guest.x << unit_width_log2, xy_unit_guest.y),
                       bytes_per_block_log2);
  uint2 unit_subunit = uint2(x_subunits, p.y) - xy_unit_guest * scale;
  return unit_guest_address * (scale.x * scale.y) +
         ((((unit_subunit.x * scale.y + unit_subunit.y) << unit_width_log2) +
           (p.x & ((1u << unit_width_log2) - 1u))) << bytes_per_block_log2);
#else
  return DestTiledAddress(info, p, bytes_per_block_log2) + info.dest_base;
#endif
}

// The offset of a copy's second 16-byte store from its first (x: the host pixel of the first,
// without the destination offset, as the SDK has it).
uint DestRightOffset(ResolveInfo info, uint x, uint bytes_per_block_log2) {
  uint tiled_consecutive_offset = TiledOddConsecutiveBlocksOffset(bytes_per_block_log2);
#if RESOLVE_SCALED
  uint2 scale = info.resolution_scale;
  uint right_columns;
  [branch] if (scale.x > 1u) {
    uint subunit_width_log2 = TiledConsecutiveBlocksLog2(bytes_per_block_log2);
    uint subunit_size_log2 = subunit_width_log2 + bytes_per_block_log2;
    uint x_subunits = x >> subunit_width_log2;
    uint unit_subunit_x = x_subunits - (x_subunits / scale.x) * scale.x;
    if (unit_subunit_x + 1u == scale.x) {
      right_columns = tiled_consecutive_offset * scale.x - (unit_subunit_x << subunit_size_log2);
    } else {
      right_columns = 1u << subunit_size_log2;
    }
  } else {
    right_columns = tiled_consecutive_offset;
  }
  return right_columns * scale.y;
#else
  return tiled_consecutive_offset;
#endif
}
uint FirstSampleIndex(uint sample_select) {
  uint sample_index;
  if (sample_select <= kCopySampleSelect_3) {
    sample_index = sample_select;
  } else if (sample_select == kCopySampleSelect_23) {
    sample_index = 2u;
  } else {
    sample_index = 0u;
  }
  return sample_index;
}

uint EdramPixelStrideBytes(ResolveInfo info) {
  return 4u << (info.edram_format_ints_log2 + uint(info.edram_msaa_samples >= kMsaaSamples_4X));
}

uint ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(ResolveInfo info, uint2 pixel_index) {
  return EdramOffsetBytes(uint2(pixel_index.x, max(pixel_index.y, info.half_pixel_offset_fill_source.y)) +
                              info.edram_offset_scaled,
                          info.edram_base_tiles, info.edram_pitch_tiles, info.edram_msaa_samples,
                          false, info.edram_format_ints_log2, FirstSampleIndex(info.sample_select),
                          info.resolution_scale);
}

// endian.xesli (Endian128: 1 8in16, 2 8in32, 3 16in32, 4 8in64, 5 8in128).
uint2 EndianSwap16(uint2 value, uint endian) {
  if (endian == 1u) value = ((value & 0x00FF00FFu) << 8u) | ((value & 0xFF00FF00u) >> 8u);
  return value;
}
uint4 EndianSwap32(uint4 value, uint endian) {
  if (endian == 1u || endian == 2u) value = ((value & 0x00FF00FFu) << 8u) | ((value & 0xFF00FF00u) >> 8u);
  if (endian == 2u || endian == 3u) value = (value << 16u) | (value >> 16u);
  return value;
}
uint4 EndianSwap64(uint4 value, uint endian) {
  if (endian == 4u) {
    value = value.yxwz;
    endian = 2u;
  }
  return EndianSwap32(value, endian);
}
uint4 EndianSwap128(uint4 value, uint endian) {
  if (endian == 5u) {
    value = value.wzyx;
    endian = 2u;
  }
  return EndianSwap64(value, endian);
}

// pixel_formats.xesli: EDRAM color unpacking.
float4 UnpackR8UNormX4(uint4 p) { return float4(p & 255u) * (1.0f / 255.0f); }
float4 UnpackR8G8B8A8UNorm(uint p) {
  return float4((uint4(p, p, p, p) >> uint4(0u, 8u, 16u, 24u)) & 255u) * (1.0f / 255.0f);
}
float4 UnpackR10UNormX4(uint4 p) { return float4(p & 1023u) * (1.0f / 1023.0f); }
float4 UnpackR10G10B10A2UNorm(uint p) {
  return float4((uint4(p, p, p, p) >> uint4(0u, 10u, 20u, 30u)) & uint4(1023u, 1023u, 1023u, 3u)) *
         float4(1.0f / 1023.0f, 1.0f / 1023.0f, 1.0f / 1023.0f, 1.0f / 3.0f);
}
float4 UnpackR10FloatX4(uint4 p) {
  uint4 f10u32 = p & 0x3FFu;
  uint4 mantissa = f10u32 & 0x7Fu;
  uint4 exponent = f10u32 >> 7u;
  bool4 is_denormalized = exponent == 0u;
  uint4 mantissa_lzcnt = 7u - firstbithigh(mantissa);
  exponent = select(is_denormalized, 1u - mantissa_lzcnt, exponent);
  mantissa = select(is_denormalized, (mantissa << mantissa_lzcnt) & 0x7Fu, mantissa);
  return asfloat(select(f10u32 == 0u, 0u, ((exponent + 124u) << 23u) | (mantissa << 16u)));
}
float4 UnpackR10G10B10A2Float(uint p) {
  uint3 rgb_f10u32 = (uint3(p, p, p) >> uint3(0u, 10u, 20u)) & 0x3FFu;
  uint3 mantissa = rgb_f10u32 & 0x7Fu;
  uint3 exponent = rgb_f10u32 >> 7u;
  bool3 is_denormalized = exponent == 0u;
  uint3 mantissa_lzcnt = 7u - firstbithigh(mantissa);
  exponent = select(is_denormalized, 1u - mantissa_lzcnt, exponent);
  mantissa = select(is_denormalized, (mantissa << mantissa_lzcnt) & 0x7Fu, mantissa);
  uint3 rgb_f32u32 = select(rgb_f10u32 == 0u, 0u, ((exponent + 124u) << 23u) | (mantissa << 16u));
  return float4(asfloat(rgb_f32u32), float(p >> 30u) * (1.0f / 3.0f));
}
float4 UnpackR16EdramX4(uint4 p) {
  return max(-1.0f, float4(int4(p) << 16 >> 16) * (32.0f / 32767.0f));
}
float2 UnpackR16G16Edram(uint p) {
  return max(-1.0f, float2(int2(int(p), int(p)) << int2(16, 0) >> 16) * (32.0f / 32767.0f));
}
float4 UnpackR16G16B16A16Edram(uint2 p) {
  return max(-1.0f, float4(int4(int(p.x), int(p.x), int(p.y), int(p.y)) << int4(16, 0, 16, 0) >> 16) *
                        (32.0f / 32767.0f));
}
// Float32To7e3(f16tof32(h)) unpacked again (UnpackR10G10B10A2Float's per channel) in integer operations on
// the float16 bits: rounded to the nearest 7e3 value, ties to even, and clamped to
// 31.875, 7e3's largest; negatives, zeros and NaNs 0. The same bits as the two conversions for every one
// of the 65,536 float16 values (fpk resolvetest).
float Float16To7e3To32(uint h) {
  uint v = h & 0x7FFFu;
  uint e = v >> 10u;
  // 0.25 and up (7e3 normals): the 10-bit mantissa rounded to 7 bits, a carry going into the exponent,
  // then the exponent's bias from 15 to 127.
  uint normal = min((((v + 3u + ((v >> 3u) & 1u)) >> 3u) + (112u << 7u)) << 16u, 0x41FF0000u);
  // Below 0.25 (7e3 denormals): a multiple of 2^-9.
  uint shift = 16u - max(e, 1u);
  uint mantissa = (e != 0u ? 0x400u : 0u) | (v & 0x3FFu);
  uint k = (mantissa + (1u << (shift - 1u)) - 1u + ((mantissa >> shift) & 1u)) >> shift;
  float value = e >= 13u ? asfloat(normal) : float(k) * (1.0f / 512.0f);
  return ((h & 0x8000u) != 0u || v > 0x7C00u) ? 0.0f : value;
}
// A 2_10_10_10_FLOAT render target's texel (float16 components) as the general shader reads it: its dump's
// dword (PackColor) unpacked by UnpackR10G10B10A2Float.
float4 Unpack7e3Texel(uint4 texel) {
  uint a = uint(saturate(f16tof32(texel.a)) * 3.0f + 0.5f);
  return float4(Float16To7e3To32(texel.r), Float16To7e3To32(texel.g), Float16To7e3To32(texel.b),
                float(a) * (1.0f / 3.0f));
}

float2 UnpackHalf2x16(uint p) { return f16tof32(uint2(p, p >> 16)); }
uint PackHalf2x16(float2 f) { return f32tof16(f.x) | (f32tof16(f.y) << 16); }

// xenos::ColorRenderTargetFormat (edram.hlsli has the names) and xenos::ColorFormat.
static const uint kFormat_1_5_5_5 = 3, kFormat_5_6_5 = 4, kFormat_6_5_5 = 5, kFormat_8_8_8_8 = 6,
                  kFormat_2_10_10_10 = 7, kFormat_8_8 = 10, kFormat_8_8_8_8_A = 14,
                  kFormat_4_4_4_4 = 15, kFormat_10_11_11 = 16, kFormat_11_11_10 = 17,
                  kFormat_16 = 24, kFormat_16_16 = 25, kFormat_16_16_16_16 = 26,
                  kFormat_16_16_FLOAT = 31, kFormat_16_16_16_16_FLOAT = 32,
                  kFormat_8_8_8_8_AS_16_16_16_16 = 50, kFormat_2_10_10_10_AS_16_16_16_16 = 54,
                  kFormat_10_11_11_AS_16_16_16_16 = 55, kFormat_11_11_10_AS_16_16_16_16 = 56;

void Unpack32bpp2Samples(uint2 packed, uint format, out float4 sample_0, out float4 sample_1) {
  switch (format) {
    case k_8_8_8_8:
    case k_8_8_8_8_GAMMA:
      sample_0 = UnpackR8G8B8A8UNorm(packed.x);
      sample_1 = UnpackR8G8B8A8UNorm(packed.y);
      break;
    case k_2_10_10_10:
    case k_2_10_10_10_AS_10_10_10_10:
      sample_0 = UnpackR10G10B10A2UNorm(packed.x);
      sample_1 = UnpackR10G10B10A2UNorm(packed.y);
      break;
    case k_2_10_10_10_FLOAT:
    case k_2_10_10_10_FLOAT_AS_16_16_16_16:
      sample_0 = UnpackR10G10B10A2Float(packed.x);
      sample_1 = UnpackR10G10B10A2Float(packed.y);
      break;
    case k_16_16:
      sample_0 = float4(UnpackR16G16Edram(packed.x), 0.0f, 0.0f);
      sample_1 = float4(UnpackR16G16Edram(packed.y), 0.0f, 0.0f);
      break;
    case k_16_16_FLOAT:
      sample_0 = float4(UnpackHalf2x16(packed.x), 0.0f, 0.0f);
      sample_1 = float4(UnpackHalf2x16(packed.y), 0.0f, 0.0f);
      break;
    default:  // 32_FLOAT
      sample_0 = float2(asfloat(packed.x), 0.0f).xyyy;
      sample_1 = float2(asfloat(packed.y), 0.0f).xyyy;
      break;
  }
}

void Unpack32bpp4Samples(uint4 packed, uint format, out float4 sample_0, out float4 sample_1,
                         out float4 sample_2, out float4 sample_3) {
  Unpack32bpp2Samples(packed.xy, format, sample_0, sample_1);
  Unpack32bpp2Samples(packed.zw, format, sample_2, sample_3);
}

void Unpack32bpp8RedSamples(uint4 packed_0123, uint4 packed_4567, uint format, bool swap,
                            out float4 samples_0123, out float4 samples_4567) {
  switch (format) {
    case k_8_8_8_8:
    case k_8_8_8_8_GAMMA: {
      uint shift = swap ? 16u : 0u;
      samples_0123 = UnpackR8UNormX4(packed_0123 >> shift);
      samples_4567 = UnpackR8UNormX4(packed_4567 >> shift);
    } break;
    case k_2_10_10_10:
    case k_2_10_10_10_AS_10_10_10_10: {
      uint shift = swap ? 20u : 0u;
      samples_0123 = UnpackR10UNormX4(packed_0123 >> shift);
      samples_4567 = UnpackR10UNormX4(packed_4567 >> shift);
    } break;
    case k_2_10_10_10_FLOAT:
    case k_2_10_10_10_FLOAT_AS_16_16_16_16: {
      uint shift = swap ? 20u : 0u;
      samples_0123 = UnpackR10FloatX4(packed_0123 >> shift);
      samples_4567 = UnpackR10FloatX4(packed_4567 >> shift);
    } break;
    case k_16_16:
      samples_0123 = UnpackR16EdramX4(packed_0123);
      samples_4567 = UnpackR16EdramX4(packed_4567);
      break;
    case k_16_16_FLOAT:
      samples_0123 = f16tof32(packed_0123);
      samples_4567 = f16tof32(packed_4567);
      break;
    default:  // 32_FLOAT
      samples_0123 = asfloat(packed_0123);
      samples_4567 = asfloat(packed_4567);
      break;
  }
}

void Unpack64bpp2Samples(uint4 packed, uint format, out float4 sample_0, out float4 sample_1) {
  switch (format) {
    case k_16_16_16_16:
      sample_0 = UnpackR16G16B16A16Edram(packed.xy);
      sample_1 = UnpackR16G16B16A16Edram(packed.zw);
      break;
    case k_16_16_16_16_FLOAT:
      sample_0.xy = UnpackHalf2x16(packed.x);
      sample_0.zw = UnpackHalf2x16(packed.y);
      sample_1.xy = UnpackHalf2x16(packed.z);
      sample_1.zw = UnpackHalf2x16(packed.w);
      break;
    default:  // 32_32_FLOAT
      sample_0 = float4(asfloat(packed.xy), 0.0f, 0.0f);
      sample_1 = float4(asfloat(packed.zw), 0.0f, 0.0f);
      break;
  }
}

void Unpack64bpp8RedUnswappedSamples(uint4 packed_0123, uint4 packed_4567, uint format,
                                     out float4 samples_0123, out float4 samples_4567) {
  switch (format) {
    case k_16_16_16_16:
      samples_0123 = UnpackR16EdramX4(packed_0123);
      samples_4567 = UnpackR16EdramX4(packed_4567);
      break;
    case k_16_16_16_16_FLOAT:
      samples_0123 = f16tof32(packed_0123);
      samples_4567 = f16tof32(packed_4567);
      break;
    default:  // 32_32_FLOAT
      samples_0123 = asfloat(packed_0123);
      samples_4567 = asfloat(packed_4567);
      break;
  }
}

void Load2RGBAUnswappedPixelSamples(uint address, uint pixel_stride_bytes, uint format_ints_log2,
                                    uint format, out float4 pixel_0, out float4 pixel_1) {
  [branch] if (format_ints_log2 != 0u) {
    uint4 packed;
    packed.xy = EdramLoad8(address);
    packed.zw = EdramLoad8(address + pixel_stride_bytes);
    Unpack64bpp2Samples(packed, format, pixel_0, pixel_1);
  } else {
    uint2 packed;
    packed.x = EdramDword(address);
    packed.y = EdramDword(address + pixel_stride_bytes);
    Unpack32bpp2Samples(packed, format, pixel_0, pixel_1);
  }
}

void Load4RGBAUnswappedPixelSamples(uint address, uint pixel_stride_bytes, uint format_ints_log2,
                                    uint format, out float4 pixel_0, out float4 pixel_1,
                                    out float4 pixel_2, out float4 pixel_3) {
  [branch] if (format_ints_log2 != 0u) {
    uint4 packed_01, packed_23;
    packed_01.xy = EdramLoad8(address);
    packed_01.zw = EdramLoad8(address + pixel_stride_bytes);
    packed_23.xy = EdramLoad8(address + 2u * pixel_stride_bytes);
    packed_23.zw = EdramLoad8(address + 3u * pixel_stride_bytes);
    Unpack64bpp2Samples(packed_01, format, pixel_0, pixel_1);
    Unpack64bpp2Samples(packed_23, format, pixel_2, pixel_3);
  } else {
    uint4 packed;
    packed.x = EdramDword(address);
    packed.y = EdramDword(address + pixel_stride_bytes);
    packed.z = EdramDword(address + 2u * pixel_stride_bytes);
    packed.w = EdramDword(address + 3u * pixel_stride_bytes);
    Unpack32bpp4Samples(packed, format, pixel_0, pixel_1, pixel_2, pixel_3);
  }
}

void Load8RedPixelSamples(uint address, uint pixel_stride_bytes, uint format_ints_log2, uint format,
                          bool swap_32bpp, out float4 pixels_0123, out float4 pixels_4567) {
  uint4 packed_0123, packed_4567;
  packed_0123.x = EdramDword(address);
  packed_0123.y = EdramDword(address + pixel_stride_bytes);
  packed_0123.z = EdramDword(address + 2u * pixel_stride_bytes);
  packed_0123.w = EdramDword(address + 3u * pixel_stride_bytes);
  packed_4567.x = EdramDword(address + 4u * pixel_stride_bytes);
  packed_4567.y = EdramDword(address + 5u * pixel_stride_bytes);
  packed_4567.z = EdramDword(address + 6u * pixel_stride_bytes);
  packed_4567.w = EdramDword(address + 7u * pixel_stride_bytes);
  [branch] if (format_ints_log2 != 0u) {
    Unpack64bpp8RedUnswappedSamples(packed_0123, packed_4567, format, pixels_0123, pixels_4567);
  } else {
    Unpack32bpp8RedSamples(packed_0123, packed_4567, format, swap_32bpp, pixels_0123, pixels_4567);
  }
}

// Averaging: the samples summed in order, then one multiply by the exponent bias (with 1/2 or
// 1/4 folded in), as the SDK's code does.
void Load2RGBAColors(ResolveInfo info, uint address, out float4 pixel_0, out float4 pixel_1) {
  uint pixel_stride_bytes = EdramPixelStrideBytes(info);
  Load2RGBAUnswappedPixelSamples(address, pixel_stride_bytes, info.edram_format_ints_log2,
                                 info.edram_format, pixel_0, pixel_1);
  float exp_bias = info.dest_exp_bias_factor;
  [branch] if (info.sample_select >= kCopySampleSelect_01) {
    uint tile_row_stride_bytes = 4u * 80u * info.resolution_scale.x;
    exp_bias *= 0.5f;
    float4 msaa_0, msaa_1;
    Load2RGBAUnswappedPixelSamples(address + tile_row_stride_bytes, pixel_stride_bytes,
                                   info.edram_format_ints_log2, info.edram_format, msaa_0, msaa_1);
    pixel_0 += msaa_0;
    pixel_1 += msaa_1;
    [branch] if (info.sample_select >= kCopySampleSelect_0123) {
      uint sample_stride_bytes = 4u << info.edram_format_ints_log2;
      exp_bias *= 0.5f;
      Load2RGBAUnswappedPixelSamples(address + sample_stride_bytes, pixel_stride_bytes,
                                     info.edram_format_ints_log2, info.edram_format, msaa_0, msaa_1);
      pixel_0 += msaa_0;
      pixel_1 += msaa_1;
      Load2RGBAUnswappedPixelSamples(address + tile_row_stride_bytes + sample_stride_bytes,
                                     pixel_stride_bytes, info.edram_format_ints_log2,
                                     info.edram_format, msaa_0, msaa_1);
      pixel_0 += msaa_0;
      pixel_1 += msaa_1;
    }
  }
  pixel_0 *= exp_bias;
  pixel_1 *= exp_bias;
  [branch] if (info.dest_swap) {
    pixel_0 = pixel_0.bgra;
    pixel_1 = pixel_1.bgra;
  }
}

void Load4RGBAColors(ResolveInfo info, uint address, out float4 pixel_0, out float4 pixel_1,
                     out float4 pixel_2, out float4 pixel_3) {
  uint pixel_stride_bytes = EdramPixelStrideBytes(info);
  Load4RGBAUnswappedPixelSamples(address, pixel_stride_bytes, info.edram_format_ints_log2,
                                 info.edram_format, pixel_0, pixel_1, pixel_2, pixel_3);
  float exp_bias = info.dest_exp_bias_factor;
  [branch] if (info.sample_select >= kCopySampleSelect_01) {
    uint tile_row_stride_bytes = 4u * 80u * info.resolution_scale.x;
    exp_bias *= 0.5f;
    float4 msaa_0, msaa_1, msaa_2, msaa_3;
    Load4RGBAUnswappedPixelSamples(address + tile_row_stride_bytes, pixel_stride_bytes,
                                   info.edram_format_ints_log2, info.edram_format, msaa_0, msaa_1,
                                   msaa_2, msaa_3);
    pixel_0 += msaa_0;
    pixel_1 += msaa_1;
    pixel_2 += msaa_2;
    pixel_3 += msaa_3;
    [branch] if (info.sample_select >= kCopySampleSelect_0123) {
      uint sample_stride_bytes = 4u << info.edram_format_ints_log2;
      exp_bias *= 0.5f;
      Load4RGBAUnswappedPixelSamples(address + sample_stride_bytes, pixel_stride_bytes,
                                     info.edram_format_ints_log2, info.edram_format, msaa_0, msaa_1,
                                     msaa_2, msaa_3);
      pixel_0 += msaa_0;
      pixel_1 += msaa_1;
      pixel_2 += msaa_2;
      pixel_3 += msaa_3;
      Load4RGBAUnswappedPixelSamples(address + tile_row_stride_bytes + sample_stride_bytes,
                                     pixel_stride_bytes, info.edram_format_ints_log2,
                                     info.edram_format, msaa_0, msaa_1, msaa_2, msaa_3);
      pixel_0 += msaa_0;
      pixel_1 += msaa_1;
      pixel_2 += msaa_2;
      pixel_3 += msaa_3;
    }
  }
  pixel_0 *= exp_bias;
  pixel_1 *= exp_bias;
  pixel_2 *= exp_bias;
  pixel_3 *= exp_bias;
  [branch] if (info.dest_swap) {
    pixel_0 = pixel_0.bgra;
    pixel_1 = pixel_1.bgra;
    pixel_2 = pixel_2.bgra;
    pixel_3 = pixel_3.bgra;
  }
}

#if SPECIALISED && RESOLVE_KIND == 6
// The specialised full copies: a guest sample of the render target as the general
// shader unpacks its EDRAM dword.
float4 DirectSampleColor(uint2 sample) {
  #if SPEC_SOURCE_FORMAT == 3 && SPEC_EDRAM_FORMAT == 3  // k_2_10_10_10_FLOAT
  uint2 pixel;
  uint host_sample;
  HostOfGuestSample(sample, pixel, host_sample);
    #if SOURCE_MSAA
  return Unpack7e3Texel(source.Load(int2(pixel), int(host_sample)));
    #else
  return Unpack7e3Texel(source.Load(int3(pixel, 0)));
    #endif
  #else
  float4 sample_0, sample_1;
  Unpack32bpp2Samples(uint2(EdramSample(sample).x, 0u), SPEC_EDRAM_FORMAT, sample_0, sample_1);
  return sample_0;
  #endif
}

// Load4RGBAColors with the address decoded once: `origin` is the guest sample of the first pixel's
// first sample (EdramPlaceOf of the address). The pixels start 4 apart, at a multiple of 4 guest
// pixels from the tile's edge, and their sample rows at an even one, so every dword Load4RGBAColors
// reads lies in the same tile, in that row or the next: pixel_stride_bytes is the next pixel's
// sample in the row, tile_row_stride_bytes the sample under it, sample_stride_bytes the one beside
// it. Summed in the same order.
void Load4RGBAColorsDirect(ResolveInfo info, uint2 origin, out float4 pixel_0, out float4 pixel_1,
                           out float4 pixel_2, out float4 pixel_3) {
  uint step = EdramPixelStrideBytes(info) >> 2u;
  pixel_0 = DirectSampleColor(origin);
  pixel_1 = DirectSampleColor(origin + uint2(step, 0u));
  pixel_2 = DirectSampleColor(origin + uint2(2u * step, 0u));
  pixel_3 = DirectSampleColor(origin + uint2(3u * step, 0u));
  float exp_bias = info.dest_exp_bias_factor;
  [branch] if (info.sample_select >= kCopySampleSelect_01) {
    exp_bias *= 0.5f;
    pixel_0 += DirectSampleColor(origin + uint2(0u, 1u));
    pixel_1 += DirectSampleColor(origin + uint2(step, 1u));
    pixel_2 += DirectSampleColor(origin + uint2(2u * step, 1u));
    pixel_3 += DirectSampleColor(origin + uint2(3u * step, 1u));
    [branch] if (info.sample_select >= kCopySampleSelect_0123) {
      exp_bias *= 0.5f;
      pixel_0 += DirectSampleColor(origin + uint2(1u, 0u));
      pixel_1 += DirectSampleColor(origin + uint2(step + 1u, 0u));
      pixel_2 += DirectSampleColor(origin + uint2(2u * step + 1u, 0u));
      pixel_3 += DirectSampleColor(origin + uint2(3u * step + 1u, 0u));
      pixel_0 += DirectSampleColor(origin + uint2(1u, 1u));
      pixel_1 += DirectSampleColor(origin + uint2(step + 1u, 1u));
      pixel_2 += DirectSampleColor(origin + uint2(2u * step + 1u, 1u));
      pixel_3 += DirectSampleColor(origin + uint2(3u * step + 1u, 1u));
    }
  }
  pixel_0 *= exp_bias;
  pixel_1 *= exp_bias;
  pixel_2 *= exp_bias;
  pixel_3 *= exp_bias;
  [branch] if (info.dest_swap) {
    pixel_0 = pixel_0.bgra;
    pixel_1 = pixel_1.bgra;
    pixel_2 = pixel_2.bgra;
    pixel_3 = pixel_3.bgra;
  }
}
#endif

void Load8RedColors(ResolveInfo info, uint address, out float4 pixels_0123, out float4 pixels_4567) {
  uint pixel_stride_bytes = EdramPixelStrideBytes(info);
  if (info.dest_swap && info.edram_format_ints_log2 != 0u) address += 4u;
  Load8RedPixelSamples(address, pixel_stride_bytes, info.edram_format_ints_log2, info.edram_format,
                       info.dest_swap, pixels_0123, pixels_4567);
  float exp_bias = info.dest_exp_bias_factor;
  [branch] if (info.sample_select >= kCopySampleSelect_01) {
    uint tile_row_stride_bytes = 4u * 80u * info.resolution_scale.x;
    exp_bias *= 0.5f;
    float4 msaa_0123, msaa_4567;
    Load8RedPixelSamples(address + tile_row_stride_bytes, pixel_stride_bytes,
                         info.edram_format_ints_log2, info.edram_format, info.dest_swap, msaa_0123,
                         msaa_4567);
    pixels_0123 += msaa_0123;
    pixels_4567 += msaa_4567;
    [branch] if (info.sample_select >= kCopySampleSelect_0123) {
      uint sample_stride_bytes = 4u << info.edram_format_ints_log2;
      exp_bias *= 0.5f;
      Load8RedPixelSamples(address + sample_stride_bytes, pixel_stride_bytes,
                           info.edram_format_ints_log2, info.edram_format, info.dest_swap,
                           msaa_0123, msaa_4567);
      pixels_0123 += msaa_0123;
      pixels_4567 += msaa_4567;
      Load8RedPixelSamples(address + tile_row_stride_bytes + sample_stride_bytes,
                           pixel_stride_bytes, info.edram_format_ints_log2, info.edram_format,
                           info.dest_swap, msaa_0123, msaa_4567);
      pixels_0123 += msaa_0123;
      pixels_4567 += msaa_4567;
    }
  }
  pixels_0123 *= exp_bias;
  pixels_4567 *= exp_bias;
}

uint4 SwapRedBlue_8_8_8_8(uint4 pixels) {
  return (pixels & ~0xFF00FFu) | ((pixels & 0xFFu) << 16u) | ((pixels >> 16u) & 0xFFu);
}
uint4 SwapRedBlue_2_10_10_10(uint4 pixels) {
  return (pixels & ~0x3FF003FFu) | ((pixels & 0x3FFu) << 20u) | ((pixels >> 20u) & 0x3FFu);
}
void Swap8PixelsRedBlue32bpp(ResolveInfo info, inout uint4 pixels_0123, inout uint4 pixels_4567) {
  [branch] if (info.dest_swap) {
    switch (info.edram_format) {
      case k_8_8_8_8:
      case k_8_8_8_8_GAMMA:
        pixels_0123 = SwapRedBlue_8_8_8_8(pixels_0123);
        pixels_4567 = SwapRedBlue_8_8_8_8(pixels_4567);
        break;
      case k_2_10_10_10:
      case k_2_10_10_10_FLOAT:
      case k_2_10_10_10_AS_10_10_10_10:
      case k_2_10_10_10_FLOAT_AS_16_16_16_16:
        pixels_0123 = SwapRedBlue_2_10_10_10(pixels_0123);
        pixels_4567 = SwapRedBlue_2_10_10_10(pixels_4567);
        break;
    }
  }
}
void Swap4PixelsRedBlue64bpp(ResolveInfo info, inout uint4 pixels_01, inout uint4 pixels_23) {
  [branch] if (info.dest_swap) {
    [branch] if (info.edram_format == k_16_16_16_16 || info.edram_format == k_16_16_16_16_FLOAT) {
      pixels_01 = (pixels_01 & ~0xFFFFu) | (pixels_01.yxwz & 0xFFFFu);
      pixels_23 = (pixels_23 & ~0xFFFFu) | (pixels_23.yxwz & 0xFFFFu);
    }
  }
}

// pixel_formats.xesli: destination packing (unorm: saturate, then a multiply-add).
uint PackR5G5B5A1UNorm(float4 f) {
  uint4 n = uint4(mad(saturate(f), float4(31.0f, 31.0f, 31.0f, 1.0f), 0.5f));
  return n.r | (n.g << 5) | (n.b << 10) | (n.a << 15);
}
uint PackR5G6B5UNorm(float3 f) {
  uint3 n = uint3(mad(saturate(f), float3(31.0f, 63.0f, 31.0f), 0.5f));
  return n.r | (n.g << 5) | (n.b << 11);
}
uint PackR5G5B6UNorm(float3 f) {
  uint3 n = uint3(mad(saturate(f), float3(31.0f, 31.0f, 63.0f), 0.5f));
  return n.r | (n.g << 5) | (n.b << 10);
}
uint PackR8G8B8A8UNorm(float4 f) {
  uint4 n = uint4(mad(saturate(f), 255.0f, 0.5f));
  return n.r | (n.g << 8) | (n.b << 16) | (n.a << 24);
}
uint PackR10G10B10A2UNorm(float4 f) {
  uint4 n = uint4(mad(saturate(f), float4(1023.0f, 1023.0f, 1023.0f, 3.0f), 0.5f));
  return n.r | (n.g << 10) | (n.b << 20) | (n.a << 30);
}
uint PackR4G4B4A4UNorm(float4 f) {
  uint4 n = uint4(mad(saturate(f), 15.0f, 0.5f));
  return n.r | (n.g << 4) | (n.b << 8) | (n.a << 12);
}
uint PackR11G11B10UNorm(float3 f) {
  uint3 n = uint3(mad(saturate(f), float3(2047.0f, 2047.0f, 1023.0f), 0.5f));
  return n.r | (n.g << 11) | (n.b << 22);
}
uint PackR10G11B11UNorm(float3 f) {
  uint3 n = uint3(mad(saturate(f), float3(1023.0f, 2047.0f, 2047.0f), 0.5f));
  return n.r | (n.g << 10) | (n.b << 21);
}
uint PackR16G16UNorm(float2 f) {
  uint2 n = uint2(mad(saturate(f), 65535.0f, 0.5f));
  return n.r | (n.g << 16);
}
uint2 PackR16G16B16A16UNorm(float4 f) {
  uint4 n = uint4(mad(saturate(f), 65535.0f, 0.5f));
  return n.rb | (n.ga << 16);
}

uint2 Pack16bpp4PixelsInUInt2(float4 pixel_0, float4 pixel_1, float4 pixel_2, float4 pixel_3,
                              uint format) {
  uint2 packed;
  switch (format) {
    case kFormat_1_5_5_5:
      packed.x = PackR5G5B5A1UNorm(pixel_0) | (PackR5G5B5A1UNorm(pixel_1) << 16u);
      packed.y = PackR5G5B5A1UNorm(pixel_2) | (PackR5G5B5A1UNorm(pixel_3) << 16u);
      break;
    case kFormat_5_6_5:
      packed.x = PackR5G6B5UNorm(pixel_0.rgb) | (PackR5G6B5UNorm(pixel_1.rgb) << 16u);
      packed.y = PackR5G6B5UNorm(pixel_2.rgb) | (PackR5G6B5UNorm(pixel_3.rgb) << 16u);
      break;
    case kFormat_6_5_5:
      packed.x = PackR5G5B6UNorm(pixel_0.rgb) | (PackR5G5B6UNorm(pixel_1.rgb) << 16u);
      packed.y = PackR5G5B6UNorm(pixel_2.rgb) | (PackR5G5B6UNorm(pixel_3.rgb) << 16u);
      break;
    case kFormat_8_8:
      packed.x = PackR8G8B8A8UNorm(float4(pixel_0.rg, pixel_1.rg));
      packed.y = PackR8G8B8A8UNorm(float4(pixel_2.rg, pixel_3.rg));
      break;
    case kFormat_4_4_4_4:
      packed.x = PackR4G4B4A4UNorm(pixel_0) | (PackR4G4B4A4UNorm(pixel_1) << 16u);
      packed.y = PackR4G4B4A4UNorm(pixel_2) | (PackR4G4B4A4UNorm(pixel_3) << 16u);
      break;
    case kFormat_16:
      packed = PackR16G16B16A16UNorm(float4(pixel_0.r, pixel_1.r, pixel_2.r, pixel_3.r));
      break;
    default:  // 16_FLOAT
      packed.x = PackHalf2x16(float2(pixel_0.r, pixel_1.r));
      packed.y = PackHalf2x16(float2(pixel_2.r, pixel_3.r));
      break;
  }
  return packed;
}

uint4 Pack32bpp4Pixels(float4 pixel_0, float4 pixel_1, float4 pixel_2, float4 pixel_3, uint format) {
  uint4 packed;
  switch (format) {
    case kFormat_8_8_8_8:
    case kFormat_8_8_8_8_A:
    case kFormat_8_8_8_8_AS_16_16_16_16:
      packed.x = PackR8G8B8A8UNorm(pixel_0);
      packed.y = PackR8G8B8A8UNorm(pixel_1);
      packed.z = PackR8G8B8A8UNorm(pixel_2);
      packed.w = PackR8G8B8A8UNorm(pixel_3);
      break;
    case kFormat_2_10_10_10:
    case kFormat_2_10_10_10_AS_16_16_16_16:
      packed.x = PackR10G10B10A2UNorm(pixel_0);
      packed.y = PackR10G10B10A2UNorm(pixel_1);
      packed.z = PackR10G10B10A2UNorm(pixel_2);
      packed.w = PackR10G10B10A2UNorm(pixel_3);
      break;
    case kFormat_10_11_11:
    case kFormat_10_11_11_AS_16_16_16_16:
      packed.x = PackR11G11B10UNorm(pixel_0.rgb);
      packed.y = PackR11G11B10UNorm(pixel_1.rgb);
      packed.z = PackR11G11B10UNorm(pixel_2.rgb);
      packed.w = PackR11G11B10UNorm(pixel_3.rgb);
      break;
    case kFormat_11_11_10:
    case kFormat_11_11_10_AS_16_16_16_16:
      packed.x = PackR10G11B11UNorm(pixel_0.rgb);
      packed.y = PackR10G11B11UNorm(pixel_1.rgb);
      packed.z = PackR10G11B11UNorm(pixel_2.rgb);
      packed.w = PackR10G11B11UNorm(pixel_3.rgb);
      break;
    case kFormat_16_16:
      packed.x = PackR16G16UNorm(pixel_0.rg);
      packed.y = PackR16G16UNorm(pixel_1.rg);
      packed.z = PackR16G16UNorm(pixel_2.rg);
      packed.w = PackR16G16UNorm(pixel_3.rg);
      break;
    case kFormat_16_16_FLOAT:
      packed.x = PackHalf2x16(pixel_0.rg);
      packed.y = PackHalf2x16(pixel_1.rg);
      packed.z = PackHalf2x16(pixel_2.rg);
      packed.w = PackHalf2x16(pixel_3.rg);
      break;
    default:  // 32_FLOAT
      packed = asuint(float4(pixel_0.r, pixel_1.r, pixel_2.r, pixel_3.r));
      break;
  }
  return packed;
}

void Pack64bpp4Pixels(float4 pixel_0, float4 pixel_1, float4 pixel_2, float4 pixel_3, uint format,
                      out uint4 packed_01, out uint4 packed_23) {
  switch (format) {
    case kFormat_16_16_16_16:
      packed_01.xy = PackR16G16B16A16UNorm(pixel_0);
      packed_01.zw = PackR16G16B16A16UNorm(pixel_1);
      packed_23.xy = PackR16G16B16A16UNorm(pixel_2);
      packed_23.zw = PackR16G16B16A16UNorm(pixel_3);
      break;
    case kFormat_16_16_16_16_FLOAT:
      packed_01.x = PackHalf2x16(pixel_0.rg);
      packed_01.y = PackHalf2x16(pixel_0.ba);
      packed_01.z = PackHalf2x16(pixel_1.rg);
      packed_01.w = PackHalf2x16(pixel_1.ba);
      packed_23.x = PackHalf2x16(pixel_2.rg);
      packed_23.y = PackHalf2x16(pixel_2.ba);
      packed_23.z = PackHalf2x16(pixel_3.rg);
      packed_23.w = PackHalf2x16(pixel_3.ba);
      break;
    default:  // 32_32_FLOAT
      packed_01 = asuint(float4(pixel_0.rg, pixel_1.rg));
      packed_23 = asuint(float4(pixel_2.rg, pixel_3.rg));
      break;
  }
}

#if HOST_DEST
// HOST_DEST (32bpp copies only): every dword
// stored into the destination is also made into the texel the texture cache's load would make of it
// (exec\textures.cpp: its endian swap, then the load shader's transform - Xenia's texture_load_32bpb,
// texture_load_depth_float and texture_load_depth_unorm, pixel_formats.xesli's XeFloat20e4To32 and
// XeUNorm24To32) and stored into the host texture that samples this destination, through an unsigned
// integer view of the texture's own size class.
RWTexture2D<uint4> host_dest : register(u1);

uint HostFloat20e4To32(uint f24) {
  uint mantissa = f24 & 0xFFFFFu;
  uint exponent = f24 >> 20u;
  bool is_denormalized = exponent == 0u;
  uint mantissa_lzcnt = 20u - firstbithigh(mantissa);
  exponent = is_denormalized ? (1u - mantissa_lzcnt) : exponent;
  mantissa = is_denormalized ? ((mantissa << mantissa_lzcnt) & 0xFFFFFu) : mantissa;
  return f24 != 0u ? ((exponent + 112u) << 23u) | (mantissa << 3u) : 0u;
}

#if FRACTIONAL
// On one axis, the host texel of slot `slot` (from the destination base) of a texture whose base texel is
// `origin`; false for an unused slot.
bool HostTexelAxis(uint slot, uint origin, uint axis, out uint texel) {
  // The texture's slot (from its origin), looked up (edram.hlsli: no arithmetic per texel).
  uint entry = ScaleSlotEntry(origin * Scale()[axis] + slot, axis);
  texel = entry & 0x7FFFFFFFu;
  return (entry >> 31u) == 0u;
}
#endif

// `stored`: the dword as the destination holds it; `p`: the host pixel of the copy (as DestPixelAddress
// takes it, without the destination offset).
void HostStore(ResolveInfo info, uint2 p, uint stored) {
#if FRACTIONAL
  // The slot's texel on the texture and its host texel there; an unused slot is not one.
  // (The row first: the same for every texel of a thread.)
  uint2 slot = info.dest_xy_offset_scaled + p;
  uint2 origin = uint2(edram_constants.host_origin & 0xFFFFu, edram_constants.host_origin >> 16);
  uint2 texel;
  if (!HostTexelAxis(slot.y, origin.y, 1u, texel.y)) return;
  if (!HostTexelAxis(slot.x, origin.x, 0u, texel.x)) return;
#else
  uint2 texel = uint2(edram_constants.host_origin & 0xFFFFu, edram_constants.host_origin >> 16) +
                info.dest_xy_offset_scaled + p;
#endif
  if (texel.x >= (edram_constants.host_size & 0xFFFFu) || texel.y >= (edram_constants.host_size >> 16)) {
    return;
  }
#ifdef SPEC_HOST_FORMAT
  uint host_format = SPEC_HOST_FORMAT;
#else
  uint host_format = edram_constants.host_format;
#endif
  uint value = EndianSwap32(uint4(stored, 0u, 0u, 0u), (host_format >> 4u) & 3u).x;
  uint transform = (host_format >> 2u) & 3u;
  if (transform == 1u) {
    value = HostFloat20e4To32(value >> 8u);
  } else if (transform == 2u) {
    uint n24 = value >> 8u;
    value = asuint(float(n24 + (n24 >> 23u)) * (1.0f / 16777216.0f));
  }
  uint4 components;
  switch (host_format & 3u) {
    case 1u:
      components = (uint4(value, value, value, value) >> uint4(0u, 10u, 20u, 30u)) &
                   uint4(1023u, 1023u, 1023u, 3u);
      break;
    case 2u:
      components = (uint4(value, value, value, value) >> uint4(0u, 8u, 16u, 24u)) & 255u;
      break;
    case 3u:
      components = uint4(value & 0xFFFFu, value >> 16u, 0u, 0u);
      break;
    default:
      components = uint4(value, 0u, 0u, 0u);
      break;
  }
  host_dest[texel] = components;
}
void HostStore4(ResolveInfo info, uint2 p, uint4 stored) {
  HostStore(info, p, stored.x);
  HostStore(info, p + uint2(1u, 0u), stored.y);
  HostStore(info, p + uint2(2u, 0u), stored.z);
  HostStore(info, p + uint2(3u, 0u), stored.w);
}
#endif

#if FRACTIONAL
// ---------------------------------------------------------------------------------------------
// The fractional scale's rows, columns and half-pixel fill.

// Whether the copy writes its slot row `row` (from its first destination row): with flags bit 7, only
// rows of used slots on the destination texture (whose origin host_origin holds; the destination's
// offset in slots before it) - edram.cpp sets it where every texture over the destination counts its
// blocks alike (a denominator dividing 32: texture origins lie 32 rows apart), and dispatches only
// those rows (main); else every row, an unused one holding its block's last host row.
bool DestRowUsed(ResolveInfo info, uint row) {
  return !(edram_constants.flags & 0x80u) ||
         (ScaleSlotEntry((edram_constants.host_origin >> 16) * info.resolution_scale.y +
                             info.dest_xy_offset_scaled.y + row, 1u) >> 31u) == 0u;
}

// On one axis, the slot (from the rectangle's first) the copy reads for its slot s: the same guest
// pixel on the source surface (from fraction_origin) with the slot clamped to that pixel's block,
// and the `fill` host pixels before the first one a half-pixel offset covers taken from it.
uint SourceSlot(uint s, uint axis, uint fill) {
  // Looked up (edram.hlsli FRACTION_TABLES; slots and host pixels from the surface's origin).
  uint origin = axis ? (edram_constants.fraction_origin >> 16) : (edram_constants.fraction_origin & 0xFFFFu);
  uint base = origin * Scale()[axis];
  uint h = ScaleSlotEntry(base + s, axis) & 0x7FFFFFFFu;
  h = max(h, (ScaleSlotEntry(base, axis) & 0x7FFFFFFFu) + fill);
  return ScalePixelSlot(h, axis) - base;
}
// The half-pixel fill along x for the first slots of a row (a thread at the rectangle's left edge):
// each slot takes the value of the slot SourceSlot names, if this thread has it.
uint FillSlot(uint s, uint fill, uint count) { return min(SourceSlot(s, 0u, fill), count - 1u); }
// (Picked with selects: no local array indexed at run time, which every thread would carry as memory.)
uint Pick4(uint4 v, uint i) { return i == 0u ? v.x : (i == 1u ? v.y : (i == 2u ? v.z : v.w)); }
uint Pick8(uint4 a, uint4 b, uint i) { return i < 4u ? Pick4(a, i) : Pick4(b, i - 4u); }
float Pick4Float(float4 v, uint i) { return i == 0u ? v.x : (i == 1u ? v.y : (i == 2u ? v.z : v.w)); }
float Pick8Float(float4 a, float4 b, uint i) { return i < 4u ? Pick4Float(a, i) : Pick4Float(b, i - 4u); }
void FillX8(uint fill, inout uint4 a, inout uint4 b) {
  uint4 a0 = a, b0 = b;
  a = uint4(Pick8(a0, b0, FillSlot(0u, fill, 8u)), Pick8(a0, b0, FillSlot(1u, fill, 8u)),
            Pick8(a0, b0, FillSlot(2u, fill, 8u)), Pick8(a0, b0, FillSlot(3u, fill, 8u)));
  b = uint4(Pick8(a0, b0, FillSlot(4u, fill, 8u)), Pick8(a0, b0, FillSlot(5u, fill, 8u)),
            Pick8(a0, b0, FillSlot(6u, fill, 8u)), Pick8(a0, b0, FillSlot(7u, fill, 8u)));
}
void FillX8Float(uint fill, inout float4 a, inout float4 b) {
  float4 a0 = a, b0 = b;
  a = float4(Pick8Float(a0, b0, FillSlot(0u, fill, 8u)), Pick8Float(a0, b0, FillSlot(1u, fill, 8u)),
             Pick8Float(a0, b0, FillSlot(2u, fill, 8u)), Pick8Float(a0, b0, FillSlot(3u, fill, 8u)));
  b = float4(Pick8Float(a0, b0, FillSlot(4u, fill, 8u)), Pick8Float(a0, b0, FillSlot(5u, fill, 8u)),
             Pick8Float(a0, b0, FillSlot(6u, fill, 8u)), Pick8Float(a0, b0, FillSlot(7u, fill, 8u)));
}
// Four slots of 2 dwords: a.xy, a.zw, b.xy, b.zw.
uint2 PickWide(uint4 a, uint4 b, uint i) { return i == 0u ? a.xy : (i == 1u ? a.zw : (i == 2u ? b.xy : b.zw)); }
void FillX4Wide(uint fill, inout uint4 a, inout uint4 b) {
  uint4 a0 = a, b0 = b;
  a = uint4(PickWide(a0, b0, FillSlot(0u, fill, 4u)), PickWide(a0, b0, FillSlot(1u, fill, 4u)));
  b = uint4(PickWide(a0, b0, FillSlot(2u, fill, 4u)), PickWide(a0, b0, FillSlot(3u, fill, 4u)));
}
void FillX4(uint fill, inout uint4 a) {
  uint4 a0 = a;
  a = uint4(Pick4(a0, FillSlot(0u, fill, 4u)), Pick4(a0, FillSlot(1u, fill, 4u)),
            Pick4(a0, FillSlot(2u, fill, 4u)), Pick4(a0, FillSlot(3u, fill, 4u)));
}
// Four 16-bit slots in two dwords.
void FillX4Half(uint fill, inout uint2 a) {
  uint4 v = uint4(a.x & 0xFFFFu, a.x >> 16u, a.y & 0xFFFFu, a.y >> 16u);
  a = uint2(Pick4(v, FillSlot(0u, fill, 4u)) | (Pick4(v, FillSlot(1u, fill, 4u)) << 16u),
            Pick4(v, FillSlot(2u, fill, 4u)) | (Pick4(v, FillSlot(3u, fill, 4u)) << 16u));
}
void FillX2Float4(uint fill, inout float4 a, inout float4 b) {
  float4 a0 = a, b0 = b;
  a = FillSlot(0u, fill, 2u) == 0u ? a0 : b0;
  b = FillSlot(1u, fill, 2u) == 0u ? a0 : b0;
}
#endif

// ---------------------------------------------------------------------------------------------
// The copies (resolve_fast_*.xesli, resolve_full_*.xesli).

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) {
  ResolveInfo info = GetResolveInfo();
#if RESOLVE_KIND == 0 || RESOLVE_KIND == 1 || RESOLVE_KIND == 4
  // 8 host pixels per thread.
  [branch] if (thread_id.x >= info.width_div_8_scaled) return;
  uint2 pixel_index = thread_id.xy << uint2(3u, 0u);
#elif RESOLVE_KIND == 8
  // 2 host pixels per thread.
  uint2 pixel_index = thread_id.xy << uint2(1u, 0u);
  [branch] if (pixel_index.x >= info.width_div_8_scaled << 3u) return;
#else
  // 4 host pixels per thread.
  uint2 pixel_index = thread_id.xy << uint2(2u, 0u);
  [branch] if (pixel_index.x >= info.width_div_8_scaled << 3u) return;
#endif
#if FRACTIONAL
  // With the destination's unused rows left out (flags bit 7) the threads' rows are its host rows -
  // host_unused of them, from the host row of its first guest row - each made the slot row that holds
  // it: an early return for the unused ones would leave the lanes of every wave idle, not fewer waves.
  [branch] if (edram_constants.flags & 0x80u) {
    if (thread_id.y >= edram_constants.host_unused) return;
    // (The destination's offset is whole guest rows: `base` is its first row's first slot on the texture.)
    uint base = (edram_constants.host_origin >> 16) * info.resolution_scale.y + info.dest_xy_offset_scaled.y;
    pixel_index.y = ScalePixelSlot((ScaleSlotEntry(base, 1u) & 0x7FFFFFFFu) + thread_id.y, 1u) - base;
  }
#endif
  // Where the copy writes (pixel_index: where it reads, the same but at a FRACTIONAL scale).
  uint2 dest_index = pixel_index;
#if FRACTIONAL
  // Rows of unused slots on the destination are not written; the source row of a used one is its
  // guest row's on the surface (and the half-pixel fill's). The whole-number fill below is off;
  // the columns' is FillX* after the loads.
  [branch] if (!DestRowUsed(info, dest_index.y)) return;
  uint fill_x = info.half_pixel_offset_fill_source.x;
  bool fill_row = pixel_index.x == 0u && fill_x != 0u;
  pixel_index.y = SourceSlot(pixel_index.y, 1u, info.half_pixel_offset_fill_source.y);
  info.half_pixel_offset_fill_source = uint2(0u, 0u);
#endif

#if RESOLVE_KIND == 0 || RESOLVE_KIND == 1
  // Fast 32bpp.
  #if RESOLVE_KIND == 1
  uint msaa_samples = kMsaaSamples_4X;
  #else
  uint msaa_samples = info.edram_msaa_samples;
  #endif
  uint source_address = EdramOffsetBytes(
      uint2(pixel_index.x, max(pixel_index.y, info.half_pixel_offset_fill_source.y)) +
          info.edram_offset_scaled,
      info.edram_base_tiles, info.edram_pitch_tiles, msaa_samples, info.edram_is_depth, 0u,
      FirstSampleIndex(info.sample_select), info.resolution_scale);
  uint4 pixels_0123, pixels_4567;
  #if RESOLVE_KIND == 1
  // Of each 16-byte element, dwords 0 and 2 (samples 0 / 1) or 1 and 3 (samples 2 / 3): only
  // those are read.
  uint chunk = source_address & ~15u;
    #if SPECIALISED
  // Sample selection 0: every other sample of 16 in a row from the chunk's first, which starts at a
  // multiple of 16 from the tile's edge - one tile row, the address decoded once.
  uint2 origin = EdramPlaceOf(chunk).sample;
  pixels_0123 = uint4(EdramSample(origin).x, EdramSample(origin + uint2(2u, 0u)).x,
                      EdramSample(origin + uint2(4u, 0u)).x, EdramSample(origin + uint2(6u, 0u)).x);
  pixels_4567 = uint4(EdramSample(origin + uint2(8u, 0u)).x, EdramSample(origin + uint2(10u, 0u)).x,
                      EdramSample(origin + uint2(12u, 0u)).x, EdramSample(origin + uint2(14u, 0u)).x);
    #else
  uint odd = (info.sample_select != kCopySampleSelect_2 && info.sample_select != kCopySampleSelect_3)
                 ? 0u : 4u;
  pixels_0123.x = EdramDword(chunk + odd);
  pixels_0123.y = EdramDword(chunk + odd + 0x8u);
  pixels_0123.z = EdramDword(chunk + odd + 0x10u);
  pixels_0123.w = EdramDword(chunk + odd + 0x18u);
  pixels_4567.x = EdramDword(chunk + odd + 0x20u);
  pixels_4567.y = EdramDword(chunk + odd + 0x28u);
  pixels_4567.z = EdramDword(chunk + odd + 0x30u);
  pixels_4567.w = EdramDword(chunk + odd + 0x38u);
    #endif
  #else
  pixels_0123 = EdramElement16(source_address);
  pixels_4567 = EdramElement16(source_address + 16u);
  #endif
  [branch] if (pixel_index.x == 0u && info.half_pixel_offset_fill_source.x != 0u) {
    if (info.half_pixel_offset_fill_source.x >= 2u) {
      if (info.half_pixel_offset_fill_source.x >= 3u) pixels_0123.z = pixels_0123.w;
      pixels_0123.y = pixels_0123.z;
    }
    pixels_0123.x = pixels_0123.y;
  }
  #if FRACTIONAL
  [branch] if (fill_row) FillX8(fill_x, pixels_0123, pixels_4567);
  #endif
  Swap8PixelsRedBlue32bpp(info, pixels_0123, pixels_4567);
  uint dest_address = DestPixelAddress(info, dest_index, 2u);
  Store16(dest_address, EndianSwap32(pixels_0123, info.dest_endian_128));
  dest_address += DestRightOffset(info, dest_index.x, 2u);
  Store16(dest_address, EndianSwap32(pixels_4567, info.dest_endian_128));
  #if HOST_DEST
  HostStore4(info, dest_index, EndianSwap32(pixels_0123, info.dest_endian_128));
  HostStore4(info, dest_index + uint2(4u, 0u), EndianSwap32(pixels_4567, info.dest_endian_128));
  #endif

#elif RESOLVE_KIND == 2 || RESOLVE_KIND == 3
  // Fast 64bpp.
  #if RESOLVE_KIND == 3
  uint msaa_samples = kMsaaSamples_4X;
  #else
  uint msaa_samples = info.edram_msaa_samples;
  #endif
  uint source_address = EdramOffsetBytes(
      uint2(pixel_index.x, max(pixel_index.y, info.half_pixel_offset_fill_source.y)) +
          info.edram_offset_scaled,
      info.edram_base_tiles, info.edram_pitch_tiles, msaa_samples, false, 1u,
      FirstSampleIndex(info.sample_select), info.resolution_scale);
  uint4 pixels_01, pixels_23;
  #if RESOLVE_KIND == 3
  pixels_01.xy = EdramElement8(source_address);
  pixels_01.zw = EdramElement8(source_address + 0x10u);
  pixels_23.xy = EdramElement8(source_address + 0x20u);
  pixels_23.zw = EdramElement8(source_address + 0x30u);
  #else
  pixels_01 = EdramElement16(source_address);
  pixels_23 = EdramElement16(source_address + 16u);
  #endif
  [branch] if (pixel_index.x == 0u && info.half_pixel_offset_fill_source.x != 0u) {
    if (info.half_pixel_offset_fill_source.x >= 2u) {
      if (info.half_pixel_offset_fill_source.x >= 3u) pixels_23.xy = pixels_23.zw;
      pixels_01.zw = pixels_23.xy;
    }
    pixels_01.xy = pixels_01.zw;
  }
  #if FRACTIONAL
  [branch] if (fill_row) FillX4Wide(fill_x, pixels_01, pixels_23);
  #endif
  Swap4PixelsRedBlue64bpp(info, pixels_01, pixels_23);
  uint dest_address = DestPixelAddress(info, dest_index, 3u);
  Store16(dest_address, EndianSwap64(pixels_01, info.dest_endian_128));
  dest_address += DestRightOffset(info, dest_index.x, 3u);
  Store16(dest_address, EndianSwap64(pixels_23, info.dest_endian_128));

#elif RESOLVE_KIND == 4
  // Full 8bpp.
  float4 pixels_0123, pixels_4567;
  Load8RedColors(info, ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(info, pixel_index),
                 pixels_0123, pixels_4567);
  [branch] if (pixel_index.x == 0u && info.half_pixel_offset_fill_source.x != 0u) {
    if (info.half_pixel_offset_fill_source.x >= 2u) {
      if (info.half_pixel_offset_fill_source.x >= 3u) pixels_0123.z = pixels_0123.w;
      pixels_0123.y = pixels_0123.z;
    }
    pixels_0123.x = pixels_0123.y;
  }
  #if FRACTIONAL
  [branch] if (fill_row) FillX8Float(fill_x, pixels_0123, pixels_4567);
  #endif
  Store8(DestPixelAddress(info, dest_index, 0u),
         uint2(PackR8G8B8A8UNorm(pixels_0123), PackR8G8B8A8UNorm(pixels_4567)));

#elif RESOLVE_KIND == 5
  // Full 16bpp.
  float4 pixel_0, pixel_1, pixel_2, pixel_3;
  Load4RGBAColors(info, ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(info, pixel_index),
                  pixel_0, pixel_1, pixel_2, pixel_3);
  uint2 packed = Pack16bpp4PixelsInUInt2(pixel_0, pixel_1, pixel_2, pixel_3, info.dest_format);
  [branch] if (pixel_index.x == 0u && info.half_pixel_offset_fill_source.x != 0u) {
    if (info.half_pixel_offset_fill_source.x >= 2u) {
      if (info.half_pixel_offset_fill_source.x >= 3u) {
        packed.y = (packed.y >> 16u) | (packed.y & 0xFFFF0000u);
      }
      packed.x = (packed.x & 0xFFFFu) | (packed.y << 16u);
    }
    packed.x = (packed.x >> 16u) | (packed.x & 0xFFFF0000u);
  }
  #if FRACTIONAL
  [branch] if (fill_row) FillX4Half(fill_x, packed);
  #endif
  Store8(DestPixelAddress(info, dest_index, 1u), EndianSwap16(packed, info.dest_endian_128));

#elif RESOLVE_KIND == 6
  // Full 32bpp.
  float4 pixel_0, pixel_1, pixel_2, pixel_3;
  #if SPECIALISED
  Load4RGBAColorsDirect(
      info, EdramPlaceOf(ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(info, pixel_index)).sample,
      pixel_0, pixel_1, pixel_2, pixel_3);
  #else
  Load4RGBAColors(info, ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(info, pixel_index),
                  pixel_0, pixel_1, pixel_2, pixel_3);
  #endif
  uint4 packed = Pack32bpp4Pixels(pixel_0, pixel_1, pixel_2, pixel_3, info.dest_format);
  [branch] if (pixel_index.x == 0u && info.half_pixel_offset_fill_source.x != 0u) {
    if (info.half_pixel_offset_fill_source.x >= 2u) {
      if (info.half_pixel_offset_fill_source.x >= 3u) packed.z = packed.w;
      packed.y = packed.z;
    }
    packed.x = packed.y;
  }
  #if FRACTIONAL
  [branch] if (fill_row) FillX4(fill_x, packed);
  #endif
  Store16(DestPixelAddress(info, dest_index, 2u), EndianSwap32(packed, info.dest_endian_128));
  #if HOST_DEST
  HostStore4(info, dest_index, EndianSwap32(packed, info.dest_endian_128));
  #endif

#elif RESOLVE_KIND == 7
  // Full 64bpp.
  float4 pixel_0, pixel_1, pixel_2, pixel_3;
  Load4RGBAColors(info, ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(info, pixel_index),
                  pixel_0, pixel_1, pixel_2, pixel_3);
  uint4 packed_01, packed_23;
  Pack64bpp4Pixels(pixel_0, pixel_1, pixel_2, pixel_3, info.dest_format, packed_01, packed_23);
  [branch] if (pixel_index.x == 0u && info.half_pixel_offset_fill_source.x != 0u) {
    if (info.half_pixel_offset_fill_source.x >= 2u) {
      if (info.half_pixel_offset_fill_source.x >= 3u) packed_23.xy = packed_23.zw;
      packed_01.zw = packed_23.xy;
    }
    packed_01.xy = packed_01.zw;
  }
  #if FRACTIONAL
  [branch] if (fill_row) FillX4Wide(fill_x, packed_01, packed_23);
  #endif
  uint dest_address = DestPixelAddress(info, dest_index, 3u);
  Store16(dest_address, EndianSwap64(packed_01, info.dest_endian_128));
  dest_address += DestRightOffset(info, dest_index.x, 3u);
  Store16(dest_address, EndianSwap64(packed_23, info.dest_endian_128));

#elif RESOLVE_KIND == 8
  // Full 128bpp (32_32_32_32_FLOAT only).
  float4 pixel_0, pixel_1;
  Load2RGBAColors(info,
                  ColorCopySourcePixelAddressBytesYHalfPixelOffsetFilling(
                      info, uint2(max(pixel_index.x, info.half_pixel_offset_fill_source.x), pixel_index.y)),
                  pixel_0, pixel_1);
  [branch] if (pixel_index.x < info.half_pixel_offset_fill_source.x) pixel_1 = pixel_0;
  #if FRACTIONAL
  [branch] if (fill_row) FillX2Float4(fill_x, pixel_0, pixel_1);
  #endif
  uint dest_address = DestPixelAddress(info, dest_index, 4u);
  Store16(dest_address, EndianSwap128(asuint(pixel_0), info.dest_endian_128));
  dest_address += DestRightOffset(info, dest_index.x, 4u);
  Store16(dest_address, EndianSwap128(asuint(pixel_1), info.dest_endian_128));
#endif
}
