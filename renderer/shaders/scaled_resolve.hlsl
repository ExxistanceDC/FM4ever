// Scaled resolve destinations (2.2 and 4.3).
//
// The SDK's scaled resolve copy shaders (and its scaled texture loaders) store a destination with
// each unit of U guest bytes - the k = U / b texels of b bytes guest tiling keeps consecutive along
// x: U = 16, but 8 at one byte a texel (edram_resolve.hlsl DestPixelAddress) - expanded to sx * sy
// units: host texel h = j * sx + ox of guest texel j (ox < sx), host row oy < sy, is at byte
// ((h / k) * sy + oy) * U + (h % k) * b of the unit's U * sx * sy bytes. The shaders below work on
// 16 guest bytes at a time ("unit" u: guest bytes [origin + 16 * u, + 16), scaled bytes
// [16 * sx * sy * u, + 16 * sx * sy)), one or two of the SDK's units (8bpp destinations
// were taken as 16-byte units, their 1x copies and seeds runs of 8 texels from the wrong rows).
//
//   seed:          guest bytes (the shared memory) -> scaled units, each host texel a copy of its
//                  guest texel (what a destination holds before a resolve writes part of it)
//   downscale:     scaled units -> guest bytes, the host texel (ox, oy) of every guest texel
//                  ("point": depth, integers, formats without a decoder here)
//   downscale_box: scaled units -> guest bytes, the average of every guest texel's sx * sy host
//                  texels, decoded by format after undoing the destination's endian swap (color
//                  resolves: the 1x copy the CPU and 1x texture loads read is then the supersampled
//                  image). Identical samples are copied as they are, so a replicated block (1x
//                  rasterization) comes back bit for bit.
//
// seed and downscale move bytes as they are: endianness and format do not matter, only the texel
// size.

struct ScaledConstants {
  uint unit_first;        // first unit processed
  uint unit_count;
  uint origin;            // guest address of unit 0 (a multiple of 16)
  uint texel_bytes_log2;  // 0-4
  uint scale;             // sx | sy << 8
  uint sample_at;         // downscale: ox | oy << 8
  uint box_format;        // downscale_box: kBox* below
  uint endian;            // downscale_box: xenos::Endian128 of the destination
};
ConstantBuffer<ScaledConstants> scaled_constants : register(b0);
RWByteAddressBuffer scaled : register(u0);
RWByteAddressBuffer shared_memory : register(u1);

uint ByteOf(uint4 dwords, uint i) { return (dwords[i >> 2] >> ((i & 3) * 8)) & 0xFF; }

// log2 of the texels in the SDK's unit (texture_address.hlsli TiledConsecutiveBlocksLog2), and of
// its bytes.
uint UnitTexelsLog2(uint b_log2) { return min(4u - b_log2, 3u); }
uint UnitBytesLog2(uint b_log2) { return UnitTexelsLog2(b_log2) + b_log2; }
// The scaled byte (from the 16 guest bytes' scaled bytes) of byte `i` of host texel h, row oy, of
// the guest unit `g` among them.
uint ScaledByteOf(uint g, uint h, uint oy, uint i, uint sy, uint area, uint b_log2) {
  uint k_log2 = UnitTexelsLog2(b_log2), u_log2 = UnitBytesLog2(b_log2);
  return ((g * area + (h >> k_log2) * sy + oy) << u_log2) + ((h & ((1u << k_log2) - 1)) << b_log2) + i;
}

// One thread per 16 scaled bytes (sx * sy per 16 guest bytes).
[numthreads(64, 1, 1)]
void seed(uint3 id : SV_DispatchThreadID) {
  uint sx = scaled_constants.scale & 0xFF, sy = scaled_constants.scale >> 8, area = sx * sy;
  if (id.x >= scaled_constants.unit_count * area) return;
  uint unit = scaled_constants.unit_first + id.x / area;
  uint sub = id.x % area;
  uint b_log2 = scaled_constants.texel_bytes_log2;
  uint k_log2 = UnitTexelsLog2(b_log2), u_log2 = UnitBytesLog2(b_log2);
  uint4 guest = shared_memory.Load4(scaled_constants.origin + unit * 16);
  uint4 result = 0;
  for (uint o = 0; o < 16; ++o) {
    uint q = sub * 16 + o;  // the scaled byte among the 16 guest bytes' scaled bytes
    uint s = q >> u_log2;   // the SDK sub-unit: guest unit g's (h / k) * sy + oy
    uint g = s / area;
    uint unit_x = (s % area) / sy;  // h / k
    uint i = q & ((1u << u_log2) - 1);
    uint h = (unit_x << k_log2) + (i >> b_log2);
    uint j = (g << k_log2) + h / sx;  // the guest texel among the 16 bytes
    uint byte = ByteOf(guest, (j << b_log2) | (i & ((1u << b_log2) - 1)));
    result[o >> 2] |= byte << ((o & 3) * 8);
  }
  scaled.Store4((unit * area + sub) * 16, result);
}

// One thread per guest unit.
[numthreads(64, 1, 1)]
void downscale(uint3 id : SV_DispatchThreadID) {
  if (id.x >= scaled_constants.unit_count) return;
  uint sx = scaled_constants.scale & 0xFF, sy = scaled_constants.scale >> 8, area = sx * sy;
  uint ox = scaled_constants.sample_at & 0xFF, oy = scaled_constants.sample_at >> 8;
  uint unit = scaled_constants.unit_first + id.x;
  uint b_log2 = scaled_constants.texel_bytes_log2;
  uint k_log2 = UnitTexelsLog2(b_log2);
  uint4 result = 0;
  for (uint o = 0; o < 16; ++o) {
    uint j = o >> b_log2;  // the guest texel among the 16 bytes
    uint h = (j & ((1u << k_log2) - 1)) * sx + ox;
    uint source = unit * area * 16 +
                  ScaledByteOf(j >> k_log2, h, oy, o & ((1u << b_log2) - 1), sy, area, b_log2);
    uint byte = (scaled.Load(source & ~3u) >> ((source & 3) * 8)) & 0xFF;
    result[o >> 2] |= byte << ((o & 3) * 8);
  }
  shared_memory.Store4(scaled_constants.origin + unit * 16, result);
}

// Box formats, Swap, TexelBits, PlaceTexel, Decode, Encode: scaled_texels.hlsli.
#include "scaled_texels.hlsli"

// One thread per guest unit.
[numthreads(64, 1, 1)]
void downscale_box(uint3 id : SV_DispatchThreadID) {
  if (id.x >= scaled_constants.unit_count) return;
  uint sx = scaled_constants.scale & 0xFF, sy = scaled_constants.scale >> 8, area = sx * sy;
  uint unit = scaled_constants.unit_first + id.x;
  uint b_log2 = scaled_constants.texel_bytes_log2;
  uint k_log2 = UnitTexelsLog2(b_log2);
  uint format = scaled_constants.box_format, endian = scaled_constants.endian;
  uint4 result = 0;
  for (uint j = 0; j < (16u >> b_log2); ++j) {
    float4 sum = 0.0f;
    uint2 first_bits = 0;
    bool same = true;
    for (uint oy = 0; oy < sy; ++oy) {
      for (uint ox = 0; ox < sx; ++ox) {
        uint h = (j & ((1u << k_log2) - 1)) * sx + ox;
        uint byte = unit * area * 16 + ScaledByteOf(j >> k_log2, h, oy, 0u, sy, area, b_log2);
        uint4 host = Swap(scaled.Load4(byte & ~15u), endian);
        uint2 bits = TexelBits(host, (byte & 15u) >> b_log2, b_log2);
        if (ox == 0 && oy == 0) {
          first_bits = bits;
        } else {
          same = same && all(bits == first_bits);
        }
        sum += Decode(bits, format);
      }
    }
    PlaceTexel(result, j, b_log2, same ? first_bits : Encode(sum / float(area), format));
  }
  shared_memory.Store4(scaled_constants.origin + unit * 16, Swap(result, endian));
}
