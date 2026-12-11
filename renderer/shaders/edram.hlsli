// EDRAM layout and pixel formats shared by the dump (render target -> EDRAM buffer) and load
// (EDRAM buffer -> render target) shaders.
//
// The EDRAM buffer mirrors the Xbox 360's 10 MB EDRAM exactly as the SDK's resolve and clear
// shaders read it (the layout of its render target cache's dumps): 2048 tiles of 80x16 32-bit
// samples, row-major within a tile; 64bpp surfaces use tiles of 40x16 64-bit samples and twice
// the pitch in tiles; depth tiles have their two 40-sample halves swapped. A surface's sample
// (x, y) is in tile (base + (y / 16) * pitch_tiles + x / tile_width) modulo 2048. MSAA samples are
// spread over sample rows (2x) or 2x2 sample blocks (4x).
//
// Pixel formats are the guest's bits in EDRAM; host render targets are read and written through
// UINT views of typeless resources, so most formats move bit for bit. Conversions: 7e3 (host
// float16), gamma (host linear UNORM16 <-> 8-bit PWL gamma), depth (host D24 unorm or D32 float
// <-> 24-bit unorm or 20e4).
//
// Resolution scale (sx, sy): the layout of the SDK's scaled resolve shaders (its render target
// cache's scaled dumps) - a tile is (80 * sx) x (16 * sy) samples (64bpp: 40 * sx wide), still
// row-major, depth halves of (tile width / 2) swapped, tiles still indexed in guest units. A
// sample coordinate is then (scaled pixel << MSAA shift) | sample bit. A render target may rasterize
// at another scale than the EDRAM's (rx, ry render target pixels per guest pixel: 1 in the
// "replicate" test mode, lower for a scene FSR upscales): its pixel x covers scaled pixels from
// x * sx / rx, and scaled pixel x is its pixel x * rx / sx (nearest, rounded down).
//
// FRACTIONAL: a rational scale
// p/q per axis in the whole-number layout of N = ceil(p/q) (Scale() is N). Guest pixel g owns the
// N slots g * N .. g * N + N - 1 of an axis; its host pixels are HostEdge(g) .. HostEdge(g + 1) - 1
// (HostEdge(g) = floor(g p / q)), held in its first BlockSize(g) slots (1 or 2 at 3/2). The other
// slots are unused: rows of them are never written, and a column of them holds the copy of the
// block's last host pixel (the dump's), so a reader whose blocks lie elsewhere reads a neighbour,
// never garbage. A render target's raster field (bits 18-23) is 0 for the scale itself (the render
// target has HostEdge(width) pixels) or a whole raster r (replicate: 1). The ratio is a constant
// after the variant's others (fraction_ratio), never in the whole-number variants' layout.

struct EdramConstants {
  uint base_tiles;     // the surface's EDRAM base
  uint pitch_tiles;    // tiles per row of the surface (doubled for 64bpp)
  uint first_tile;     // first tile of the range, relative to the base
  uint tile_count;
  uint format;         // xenos::ColorRenderTargetFormat or DepthRenderTargetFormat
  // 0: depth; 1: 64bpp; 2-3: log2 samples; 4: host 2x sample of guest sample 0; 5 (direct resolves):
  // an oversized target, its EDRAM addresses not wrapped; 8-10: stencil bit
  // (loads); 12-14, 15-17: resolution scale x, y (0 = 1); 18-20, 21-23: the render target's raster
  // scale x, y - its pixels per guest pixel (0 = the resolution scale); 24-31 (dumps and loads):
  // the tiles are rows of that many, pitch_tiles apart (0: tile_count in a row).
  uint flags;
  uint target_width;   // host render target size (load vertex shader)
  uint target_height;
#ifdef EDRAM_DIRECT_LOAD
  // edram_load.hlsl's DIRECT variants: the render target that holds the tiles
  // being loaded, in the same fields' encoding (its dump's constants).
  uint source_base;
  uint source_pitch_tiles;
  uint source_unused0;
  uint source_unused1;
  uint source_format;
  uint source_flags;
  uint source_width;
  uint source_height;
#endif
#ifdef EDRAM_RESOLVE_CONSTANTS
  // edram_resolve.hlsl: the resolve's draw_util::ResolveCopyShaderConstants (dest_base unused at
  // a resolution scale).
  uint resolve_edram_info;
  uint resolve_coordinate_info;
  uint resolve_dest_info;
  uint resolve_dest_coordinate_info;
  uint resolve_dest_base;
#if HOST_DEST || FRACTIONAL
  // edram_resolve.hlsl's HOST_DEST variants: the host texture the destination is
  // also written into - the texel of the destination's adjusted base (x | y << 16, host texels; at a
  // FRACTIONAL scale guest texels, the host texel of each made by HostEdge), its size (width | height
  // << 16), and how its texels are made (bits 0-1 the view: R32, R10G10B10A2, R8G8B8A8, R16G16
  // unsigned integer; 2-3 the load shader's transform: none, 20e4 depth, 24-bit unorm depth; 4-5 the
  // texture's endianness). Present in every FRACTIONAL resolve variant, so its ratio is at one place.
  uint host_origin;
  uint host_size;
  uint host_format;
  uint host_unused;
#endif
#endif
#if FRACTIONAL
  // p and q - 1 of x (bits 0-8, 9-14) and of y (15-23, 24-29).
  uint fraction_ratio;
  // Resolves and clears: the rectangle's origin on its surface in guest pixels (x | y << 16), where
  // the blocks of its rows and columns are counted from. Downscales: the extent's origin.
  uint fraction_origin;
  // A render target's raster R that is neither the scale nor whole (a scene drawn below the scale at
  // the screen's shape; 0: none): R as fraction_ratio packs it, and R / S per axis
  // (p | q << 16) - its pixels and the slots then meet by position, each slot taking the pixel under
  // its host pixel's centre, each pixel loading the first host pixel whose centre it holds.
  uint fraction_raster;
  uint fraction_raster_x;
  uint fraction_raster_y;
#endif
};
ConstantBuffer<EdramConstants> edram_constants : register(b0);

static const uint kEdramTileCount = 2048;
static const uint kEdramTileDwords = 80 * 16;

bool IsDepth() { return (edram_constants.flags & 1) != 0; }
// edram_resolve.hlsl's specialised variants fix the 32bpp layout and the sample
// count at compile time; the caller picks them only for a render target that has them.
#ifdef EDRAM_FIXED_SAMPLES_LOG2
bool Is64bpp() { return false; }
uint SamplesLog2() { return EDRAM_FIXED_SAMPLES_LOG2; }
#else
bool Is64bpp() { return (edram_constants.flags & 2) != 0; }
uint SamplesLog2() { return (edram_constants.flags >> 2) & 3; }
#endif
uint TileWidthSamples() { return Is64bpp() ? 40 : 80; }
uint2 Scale() {
  return max(uint2((edram_constants.flags >> 12) & 7, (edram_constants.flags >> 15) & 7), 1);
}
uint2 Raster() {
  uint2 raster = uint2((edram_constants.flags >> 18) & 7, (edram_constants.flags >> 21) & 7);
  return uint2(raster.x ? raster.x : Scale().x, raster.y ? raster.y : Scale().y);
}
// log2 of the samples per pixel along x and y.
uint2 MsaaShift() {
  uint samples_log2 = SamplesLog2();
  return uint2(samples_log2 >= 2 ? 1 : 0, samples_log2 >= 1 ? 1 : 0);
}

#if FRACTIONAL
uint2 FractionP() {
  uint r = edram_constants.fraction_ratio;
  return uint2(r & 0x1FFu, (r >> 15) & 0x1FFu);
}
uint2 FractionQ() {
  uint r = edram_constants.fraction_ratio;
  return uint2(((r >> 9) & 0x3Fu) + 1u, ((r >> 24) & 0x3Fu) + 1u);
}
// The reciprocals of the divisors every sample is divided by, made once a thread (at each
// call site they were a float division of their own): the layout N, q, p, and a tile's size in samples.
static const float2 kInvScale = rcp(float2(Scale()));
static const float2 kInvQ = rcp(float2(FractionQ()));
static const float2 kInvP = rcp(float2(FractionP()));
static const float2 kInvTile = rcp(float2(float(TileWidthSamples() * Scale().x), float(16u * Scale().y)));
// n / d for the quotients here (below 2^22), `inv` the reciprocal of d: a float estimate, off by at most
// one, corrected exactly - far cheaper on a GPU than an integer division, which it emulates.
uint FastDivBy(uint n, uint d, float inv) {
  uint q = uint(float(n) * inv);
  int r = int(n) - int(q * d);
  return r < 0 ? q - 1u : (r >= int(d) ? q + 1u : q);
}
uint FastDiv(uint n, uint d) { return FastDivBy(n, d, rcp(float(d))); }
uint2 FastDiv2(uint2 n, uint2 d) { return uint2(FastDiv(n.x, d.x), FastDiv(n.y, d.y)); }
// An axis (0 x, 1 y) whose scale is a whole number (q = 1, N = p): every slot of it holds
// a host pixel and slot and host pixel are the same number, so its mappings below are the
// identity (uniform branches; the divisions were made for it all the same - y at every
// INTERNAL RESOLUTION row count, both axes at a whole scale with a rational scene raster).
bool AxisWhole(uint axis) { return FractionQ()[axis] == 1u; }
uint DivScale(uint slot, uint axis) { return FastDivBy(slot, Scale()[axis], kInvScale[axis]); }
// The host pixel edge of guest pixel edge g: floor(g p / q) (renderer\exec\scale.h, Ratio::Host).
uint HostEdgeAxis(uint g, uint axis) {
  [branch] if (AxisWhole(axis)) return g * FractionP()[axis];
  return FastDivBy(g * FractionP()[axis], FractionQ()[axis], kInvQ[axis]);
}
uint2 HostEdge(uint2 g) { return uint2(HostEdgeAxis(g.x, 0u), HostEdgeAxis(g.y, 1u)); }
// The host pixels of guest pixel g: 1 or 2 at 3/2.
uint2 BlockSize(uint2 g) { return HostEdge(g + 1u) - HostEdge(g); }
// The guest pixel host pixel h lies in: ((h + 1) q - 1) / p (Ratio::Guest).
uint GuestOfHostAxis(uint h, uint axis) {
  return FastDivBy((h + 1u) * FractionQ()[axis] - 1u, FractionP()[axis], kInvP[axis]);
}
uint2 GuestOfHost(uint2 h) { return uint2(GuestOfHostAxis(h.x, 0u), GuestOfHostAxis(h.y, 1u)); }
// A render target's whole raster per axis (0: the scale itself).
uint2 WholeRaster() { return uint2((edram_constants.flags >> 18) & 7, (edram_constants.flags >> 21) & 7); }
// The host pixel that slot `slot` of an axis holds: its own, or for an unused slot its block's last.
uint HostPixelOfSlotAxis(uint slot, uint axis) {
  [branch] if (AxisWhole(axis)) return slot;
  uint n = Scale()[axis];
  uint g = DivScale(slot, axis);
  uint first = HostEdgeAxis(g, axis);
  uint b = HostEdgeAxis(g + 1u, axis) - first;
  return first + min(slot - g * n, b - 1u);
}
// The slot of an axis that holds host pixel h.
uint SlotOfHostPixelAxis(uint h, uint axis) {
  [branch] if (AxisWhole(axis)) return h;
  uint g = GuestOfHostAxis(h, axis);
  return g * Scale()[axis] + (h - HostEdgeAxis(g, axis));
}
#ifdef FRACTION_TABLES
// The mappings every sample goes through, looked up: Edram builds them once per pair of
// rasters with the formulas below (Edram::BuildFractionTables: the same integers), so a sample costs
// two loads where it cost six divisions - which made the copies a third slower than a whole scale's.
// Dwords: the render target pixel of slot x (kFractionSlots entries), of slot y; the slot of render
// target pixel x (kFractionPixels entries), of pixel y; then for the scale itself, whatever the render
// target's raster, the host pixel of slot x and of slot y with bit 31 set for an unused slot, and the slot
// of host pixel x and of host pixel y (resolve destinations, and a resolve's rows and half-pixel fill).
// An index past a table takes its last entry: past every render target and texture.
ByteAddressBuffer fraction_tables : register(FRACTION_TABLES);
static const uint kFractionSlots = 65536u, kFractionPixels = 32768u;
uint2 RasterPixelOfSlot(uint2 slot) {
  uint2 s = min(slot, kFractionSlots - 1u);
  return uint2(fraction_tables.Load(s.x << 2u), fraction_tables.Load((kFractionSlots + s.y) << 2u));
}
uint2 SlotOfRasterPixel(uint2 pixel) {
  uint2 p = min(pixel, kFractionPixels - 1u);
  return uint2(fraction_tables.Load((2u * kFractionSlots + p.x) << 2u),
               fraction_tables.Load((2u * kFractionSlots + kFractionPixels + p.y) << 2u));
}
// The scale's slot `slot` of an axis (from a texture's or surface's origin): its host pixel, bit 31 set
// if the slot is unused.
uint ScaleSlotEntry(uint slot, uint axis) {
  return fraction_tables.Load(
      (2u * kFractionSlots + 2u * kFractionPixels + axis * kFractionSlots + min(slot, kFractionSlots - 1u)) << 2u);
}
// The scale's slot that holds host pixel h of an axis.
uint ScalePixelSlot(uint h, uint axis) {
  return fraction_tables.Load(
      (4u * kFractionSlots + 2u * kFractionPixels + axis * kFractionPixels + min(h, kFractionPixels - 1u)) << 2u);
}
#else// The render target pixel that slot `slot` of the layout holds (slots relative to the surface's
// origin): its own host pixel, or for an unused slot of a column the block's last; through a whole
// raster r, the block's r pixels spread over its host pixels (pixel g r + o r / b).
uint2 RasterPixelOfSlot(uint2 slot) {
  [branch] if (edram_constants.fraction_raster) {
    // A rational raster: the pixel under this host pixel's centre, floor((own + 1/2) R / S).
    uint2 own = uint2(HostPixelOfSlotAxis(slot.x, 0u), HostPixelOfSlotAxis(slot.y, 1u));
    uint2 tp = uint2(edram_constants.fraction_raster_x & 0xFFFFu, edram_constants.fraction_raster_y & 0xFFFFu);
    uint2 tq = uint2(edram_constants.fraction_raster_x >> 16, edram_constants.fraction_raster_y >> 16);
    return ((2u * own + 1u) * tp) / (2u * tq);
  }
  uint2 r = WholeRaster();
  // The render target at the scale itself (the usual case; uniform): its own pixel, without the
  // whole raster's divisions (a select would compute both).
  [branch] if (all(r == 0u)) return uint2(HostPixelOfSlotAxis(slot.x, 0u), HostPixelOfSlotAxis(slot.y, 1u));
  uint2 n = Scale();
  uint2 g = uint2(DivScale(slot.x, 0u), DivScale(slot.y, 1u));
  uint2 first = HostEdge(g);
  uint2 b = HostEdge(g + 1u) - first;
  uint2 o = min(slot - g * n, b - 1u);
  uint2 own = first + o;
  uint2 whole = g * r + FastDiv2(o * r, b);
  return uint2(r.x ? whole.x : own.x, r.y ? whole.y : own.y);
}
// The slot a render target pixel is loaded from: the inverse of RasterPixelOfSlot on its used slots
// (for a whole raster r, the first slot of the pixel's part of the block).
uint2 SlotOfRasterPixel(uint2 pixel) {
  uint2 n = Scale();
  [branch] if (edram_constants.fraction_raster) {
    // A rational raster: the first host pixel whose centre lies in this pixel, ceil(pixel S / R - 1/2)
    // (one exists for R <= S), then its slot.
    uint2 tp = uint2(edram_constants.fraction_raster_x & 0xFFFFu, edram_constants.fraction_raster_y & 0xFFFFu);
    uint2 tq = uint2(edram_constants.fraction_raster_x >> 16, edram_constants.fraction_raster_y >> 16);
    uint2 twice = 2u * pixel * tq;
    uint2 h = uint2(twice.x >= tp.x ? (twice.x + tp.x - 1u) / (2u * tp.x) : 0u,
                    twice.y >= tp.y ? (twice.y + tp.y - 1u) / (2u * tp.y) : 0u);
    return uint2(SlotOfHostPixelAxis(h.x, 0u), SlotOfHostPixelAxis(h.y, 1u));
  }
  uint2 r = WholeRaster();
  // At the scale itself (uniform): the pixel's own slot, without the whole raster's divisions.
  [branch] if (all(r == 0u)) return uint2(SlotOfHostPixelAxis(pixel.x, 0u), SlotOfHostPixelAxis(pixel.y, 1u));
  uint2 g_own = GuestOfHost(pixel);
  uint2 rr = max(r, 1u);
  uint2 g_whole = FastDiv2(pixel, rr);
  uint2 g = uint2(r.x ? g_whole.x : g_own.x, r.y ? g_whole.y : g_own.y);
  uint2 first = HostEdge(g);
  uint2 b = HostEdge(g + 1u) - first;
  uint2 o_whole = FastDiv2((pixel - g * rr) * b + rr - 1u, rr);
  uint2 o_own = pixel - first;
  return g * n + uint2(r.x ? o_whole.x : o_own.x, r.y ? o_whole.y : o_own.y);
}
#endif  // FRACTION_TABLES
// Whether slot row `row` (of slots relative to the surface's origin) holds host pixels.
bool SlotRowUsed(uint row) {
  [branch] if (AxisWhole(1u)) return true;
  uint n = Scale().y;
  uint g = DivScale(row, 1u);
  return row - g * n < HostEdgeAxis(g + 1u, 1u) - HostEdgeAxis(g, 1u);
}
// A render target's pixel edge of guest pixel edge g (load quads): HostEdge, or g r for a whole raster.
uint2 RasterEdge(uint2 g) {
  [branch] if (edram_constants.fraction_raster) {
    uint f = edram_constants.fraction_raster;
    return FastDiv2(g * uint2(f & 0x1FFu, (f >> 15) & 0x1FFu), uint2(((f >> 9) & 0x3Fu) + 1u, ((f >> 24) & 0x3Fu) + 1u));
  }
  uint2 r = WholeRaster();
  uint2 own = HostEdge(g);
  return uint2(r.x ? g.x * r.x : own.x, r.y ? g.y * r.y : own.y);
}
#endif
// Dword address in the EDRAM buffer of a surface sample (scaled sample coordinates relative to the
// surface origin).
uint EdramSampleDword(uint2 sample) {
  uint2 scale = Scale();
  uint tile_width = TileWidthSamples() * scale.x;
  uint tile_height = 16 * scale.y;
#if FRACTIONAL
  // The same quotients through FastDiv (exact): the GPU emulates an integer division.
  uint2 tile_xy = uint2(FastDivBy(sample.x, tile_width, kInvTile.x), FastDivBy(sample.y, tile_height, kInvTile.y));
  uint tile = (edram_constants.base_tiles + tile_xy.y * edram_constants.pitch_tiles + tile_xy.x) &
              (kEdramTileCount - 1);
  uint x = sample.x - tile_xy.x * tile_width;
  uint half_width = tile_width >> 1;
  if (IsDepth()) x = x < half_width ? x + half_width : x - half_width;
  return tile * (kEdramTileDwords * scale.x * scale.y) +
         ((sample.y - tile_xy.y * tile_height) * tile_width + x) * (Is64bpp() ? 2 : 1);
#else
  uint tile = (edram_constants.base_tiles + (sample.y / tile_height) * edram_constants.pitch_tiles +
               sample.x / tile_width) & (kEdramTileCount - 1);
  uint x = sample.x % tile_width;
  uint half_width = tile_width >> 1;
  if (IsDepth()) x = x < half_width ? x + half_width : x - half_width;
  return tile * (kEdramTileDwords * scale.x * scale.y) +
         ((sample.y % tile_height) * tile_width + x) * (Is64bpp() ? 2 : 1);
#endif
}

// Guest sample position of a host pixel's sample, and the reverse.
uint2 GuestSampleOfHost(uint2 pixel, uint host_sample) {
  uint samples_log2 = SamplesLog2();
  if (samples_log2 == 2) return uint2(pixel.x * 2 + (host_sample & 1), pixel.y * 2 + (host_sample >> 1));
  if (samples_log2 == 1) {
    uint guest_sample = host_sample == ((edram_constants.flags >> 4) & 1) ? 0 : 1;
    return uint2(pixel.x, pixel.y * 2 + guest_sample);
  }
  return pixel;
}
void HostOfGuestSample(uint2 sample, out uint2 pixel, out uint host_sample) {
  uint samples_log2 = SamplesLog2();
  if (samples_log2 == 2) {
    pixel = sample >> 1;
    host_sample = (sample.x & 1) | ((sample.y & 1) << 1);
  } else if (samples_log2 == 1) {
    pixel = uint2(sample.x, sample.y >> 1);
    uint host_of_guest_0 = (edram_constants.flags >> 4) & 1;
    host_sample = (sample.y & 1) ? 1 - host_of_guest_0 : host_of_guest_0;
  } else {
    pixel = sample;
    host_sample = 0;
  }
}

// xenos::ColorRenderTargetFormat.
static const uint k_8_8_8_8 = 0, k_8_8_8_8_GAMMA = 1, k_2_10_10_10 = 2, k_2_10_10_10_FLOAT = 3,
                  k_16_16 = 4, k_16_16_16_16 = 5, k_16_16_FLOAT = 6, k_16_16_16_16_FLOAT = 7,
                  k_2_10_10_10_AS_10_10_10_10 = 10, k_2_10_10_10_FLOAT_AS_16_16_16_16 = 12,
                  k_32_FLOAT = 14, k_32_32_FLOAT = 15;
// xenos::DepthRenderTargetFormat.
static const uint kD24S8 = 0, kD24FS8 = 1;

// xenos::Float32To20e4 (round to nearest even) and Float20e4To32.
uint Float32To20e4(float f) {
  if (!(f > 0.0f)) return 0;
  uint u = asuint(f);
  if (u >= 0x3FFFFFF8u) return 0xFFFFFFu;
  if (u < 0x38800000u) {
    u = (0x800000u | (u & 0x7FFFFFu)) >> min(113u - (u >> 23), 24u);
  } else {
    u += 0xC8000000u;
  }
  u += 3u + ((u >> 3) & 1u);
  return (u >> 3) & 0xFFFFFFu;
}
float Float20e4To32(uint f24) {
  f24 &= 0xFFFFFFu;
  if (!f24) return 0.0f;
  uint mantissa = f24 & 0xFFFFFu;
  uint exponent = f24 >> 20;
  if (!exponent) {
    uint lz = firstbithigh(mantissa);  // mantissa != 0 here
    uint shift = 20 - lz;
    exponent = 1 - shift;
    mantissa = (mantissa << shift) & 0xFFFFFu;
  }
  return asfloat(((exponent + 112) << 23) | (mantissa << 3));
}

// 7e3 (the guest's 10-bit float: 3-bit exponent, 7-bit mantissa, [0, 31.875]); rounding to
// nearest even, so values that came from 7e3 convert back exactly.
uint Float32To7e3(float f) {
  if (!(f > 0.0f)) return 0;
  uint u = asuint(f);
  if (u >= 0x41FF8000u) return 0x3FFu;
  if (u < 0x3E800000u) {
    u = (0x800000u | (u & 0x7FFFFFu)) >> min(125u - (u >> 23), 24u);
  } else {
    u += 0xC2000000u;
  }
  u += 0x7FFFu + ((u >> 16) & 1u);
  return (u >> 16) & 0x3FFu;
}
float Float7e3To32(uint f10) {
  f10 &= 0x3FFu;
  if (!f10) return 0.0f;
  uint mantissa = f10 & 0x7Fu;
  uint exponent = f10 >> 7;
  if (!exponent) {
    uint shift = 7 - firstbithigh(mantissa);
    exponent = 1 - shift;
    mantissa = (mantissa << shift) & 0x7Fu;
  }
  return asfloat(((exponent + 124) << 23) | (mantissa << 16));
}

// xenos::PWLGammaToLinear / LinearToPWLGamma.
float PWLGammaToLinear(float gamma) {
  gamma = saturate(gamma);
  float scale, offset;
  if (gamma >= 96.0f / 255.0f) {
    if (gamma >= 192.0f / 255.0f) { scale = 8.0f / 1024.0f; offset = -1024.0f; }
    else { scale = 4.0f / 1024.0f; offset = -256.0f; }
  } else {
    if (gamma >= 64.0f / 255.0f) { scale = 2.0f / 1024.0f; offset = -64.0f; }
    else { scale = 1.0f / 1024.0f; offset = 0.0f; }
  }
  float linear_value = gamma * ((255.0f * 1024.0f) * scale) + offset;
  linear_value += trunc(linear_value * scale);
  return linear_value * (1.0f / 1023.0f);
}
float LinearToPWLGamma(float linear_value) {
  linear_value = saturate(linear_value);
  float scale, offset;
  if (linear_value >= 128.0f / 1023.0f) {
    if (linear_value >= 512.0f / 1023.0f) { scale = 1023.0f / 8.0f; offset = 128.0f / 255.0f; }
    else { scale = 1023.0f / 4.0f; offset = 64.0f / 255.0f; }
  } else {
    if (linear_value >= 64.0f / 1023.0f) { scale = 1023.0f / 2.0f; offset = 32.0f / 255.0f; }
    else { scale = 1023.0f; offset = 0.0f; }
  }
  return trunc(linear_value * scale) * (1.0f / 255.0f) + offset;
}

// Host render target texel (UINT view components) -> EDRAM dwords (.y for 64bpp).
uint2 PackColor(uint4 texel, uint format) {
  switch (format) {
    case k_8_8_8_8:
      return uint2(texel.r | (texel.g << 8) | (texel.b << 16) | (texel.a << 24), 0);
    case k_8_8_8_8_GAMMA: {
      // Linear UNORM16 on the host.
      uint4 g = uint4(float4(LinearToPWLGamma(texel.r / 65535.0f), LinearToPWLGamma(texel.g / 65535.0f),
                             LinearToPWLGamma(texel.b / 65535.0f), 0.0f) * 255.0f + 0.5f);
      g.a = uint(texel.a / 65535.0f * 255.0f + 0.5f);
      return uint2(g.r | (g.g << 8) | (g.b << 16) | (g.a << 24), 0);
    }
    case k_2_10_10_10:
    case k_2_10_10_10_AS_10_10_10_10:
      return uint2(texel.r | (texel.g << 10) | (texel.b << 20) | (texel.a << 30), 0);
    case k_2_10_10_10_FLOAT:
    case k_2_10_10_10_FLOAT_AS_16_16_16_16: {
      // Float16 on the host.
      uint a = uint(saturate(f16tof32(texel.a)) * 3.0f + 0.5f);
      return uint2(Float32To7e3(f16tof32(texel.r)) | (Float32To7e3(f16tof32(texel.g)) << 10) |
                   (Float32To7e3(f16tof32(texel.b)) << 20) | (a << 30), 0);
    }
    case k_16_16:
    case k_16_16_FLOAT:
      return uint2(texel.r | (texel.g << 16), 0);
    case k_16_16_16_16:
    case k_16_16_16_16_FLOAT:
      return uint2(texel.r | (texel.g << 16), texel.b | (texel.a << 16));
    case k_32_32_FLOAT:
      return uint2(texel.r, texel.g);
    default:  // k_32_FLOAT
      return uint2(texel.r, 0);
  }
}

// EDRAM dwords -> host render target texel (UINT view components).
uint4 UnpackColor(uint2 edram, uint format) {
  uint v = edram.x;
  switch (format) {
    case k_8_8_8_8:
      return uint4(v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, v >> 24);
    case k_8_8_8_8_GAMMA: {
      // Rounded up: PackColor truncates, so the 16-bit value must not fall below the code's linear
      // value (rounding to nearest loses a step on 64 of the 256 codes; up is exact for all).
      uint4 linear16;
      linear16.r = uint(ceil(PWLGammaToLinear((v & 0xFF) / 255.0f) * 65535.0f));
      linear16.g = uint(ceil(PWLGammaToLinear(((v >> 8) & 0xFF) / 255.0f) * 65535.0f));
      linear16.b = uint(ceil(PWLGammaToLinear(((v >> 16) & 0xFF) / 255.0f) * 65535.0f));
      linear16.a = uint((v >> 24) / 255.0f * 65535.0f + 0.5f);
      return linear16;
    }
    case k_2_10_10_10:
    case k_2_10_10_10_AS_10_10_10_10:
      return uint4(v & 0x3FF, (v >> 10) & 0x3FF, (v >> 20) & 0x3FF, v >> 30);
    case k_2_10_10_10_FLOAT:
    case k_2_10_10_10_FLOAT_AS_16_16_16_16:
      return uint4(f32tof16(Float7e3To32(v)), f32tof16(Float7e3To32(v >> 10)),
                   f32tof16(Float7e3To32(v >> 20)), f32tof16(float(v >> 30) / 3.0f));
    case k_16_16:
    case k_16_16_FLOAT:
      return uint4(v & 0xFFFF, v >> 16, 0, 0);
    case k_16_16_16_16:
    case k_16_16_16_16_FLOAT:
      return uint4(v & 0xFFFF, v >> 16, edram.y & 0xFFFF, edram.y >> 16);
    case k_32_32_FLOAT:
      return uint4(v, edram.y, 0, 0);
    default:  // k_32_FLOAT
      return uint4(v, 0, 0, 0);
  }
}

// 24-bit unorm depth <-> the float the host's D24 unorm depth reads and writes as, exactly. In
// float32, round(f * 16777215) rounds the product before rounding to an integer (up to a whole
// step off near 1) and k / 16777215 is a division the shader model does not round correctly, so a
// surface dumped and loaded again could drift one step per transfer.
// f = m * 2^-s (m the 24-bit mantissa): f * (2^24 - 1) = (m * 2^24 - m) * 2^-s, a 48-bit product,
// rounded once.
uint Float32ToUnorm24(float f) {
  f = saturate(f);
  if (!(f > 0.0f)) return 0;
  uint bits = asuint(f);
  uint m = (bits & 0x7FFFFFu) | 0x800000u;
  uint s = 150u - (bits >> 23);  // 23 for f in [1, 2), more below
  // p = m * 2^24 - m + 2^(s - 1) as hi:lo.
  uint lo = (m << 24), hi = m >> 8;
  hi -= lo < m ? 1u : 0u;
  lo -= m;
  if (s - 1 < 32) {
    uint bias = 1u << (s - 1);
    lo += bias;
    hi += lo < bias ? 1u : 0u;
  } else if (s - 1 < 64) {
    hi += 1u << (s - 33);
  }
  if (s >= 64) return 0;
  uint k = s >= 32 ? hi >> (s - 32) : (lo >> s) | (hi << (32 - s));
  return min(k, 0xFFFFFFu);
}
// k / (2^24 - 1) = k * 2^-24 + k * 2^-48 + (k * 2^-72 + ...): two exact terms and one correctly
// rounded add (the rest only decides exact ties, where even rounding agrees with the hardware's).
float Unorm24ToFloat32(uint k) {
  // precise: not refactored into k * (2^-24 + 2^-48), which float32 cannot hold.
  precise float f = float(k) * (1.0f / 16777216.0f) + float(k) * (1.0f / 281474976710656.0f);
  return f;
}

// Depth: 24 bits of depth over 8 of stencil. Host float24 depth holds the guest value * 0.5 (the
// executor's viewport maps the full [0, 2) 20e4 range to [0, 1): draw_util::GetHostViewportInfo
// with full_float24_in_0_to_1; the translator halves oDepth likewise).
uint PackDepth(float depth, uint stencil, uint format) {
  uint depth24 = format == kD24FS8 ? Float32To20e4(depth * 2.0f) : Float32ToUnorm24(depth);
  return (depth24 << 8) | (stencil & 0xFF);
}
float UnpackDepth(uint v, uint format) {
  return format == kD24FS8 ? Float20e4To32(v >> 8) * 0.5f : Unorm24ToFloat32(v >> 8);
}
