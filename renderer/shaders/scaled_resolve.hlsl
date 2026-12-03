// Scaled resolve destinations (2.2 and 4.3).
//
// The SDK's scaled resolve copy shaders (and its scaled texture loaders) store a destination with
// each 16-byte unit of guest memory - k = 16 / b texels of b bytes along x - expanded to sx * sy
// units: host texel h = j * sx + ox of guest texel j (ox < sx), host row oy < sy, is at byte
// ((h / k) * sy + oy) * 16 + (h % k) * b of the unit's 16 * sx * sy bytes. Unit u of the scaled
// buffer mirrors guest bytes [origin + 16 * u, + 16).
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

// One thread per scaled unit (sx * sy per guest unit).
[numthreads(64, 1, 1)]
void seed(uint3 id : SV_DispatchThreadID) {
  uint sx = scaled_constants.scale & 0xFF, sy = scaled_constants.scale >> 8, area = sx * sy;
  if (id.x >= scaled_constants.unit_count * area) return;
  uint unit = scaled_constants.unit_first + id.x / area;
  uint sub = id.x % area;  // (h / k) * sy + oy
  uint unit_x = sub / sy;  // h / k
  uint b_log2 = scaled_constants.texel_bytes_log2;
  uint k_log2 = 4 - b_log2;
  uint4 guest = shared_memory.Load4(scaled_constants.origin + unit * 16);
  uint4 result = 0;
  for (uint o = 0; o < 16; ++o) {
    uint h = (unit_x << k_log2) + (o >> b_log2);
    uint j = h / sx;
    uint byte = ByteOf(guest, (j << b_log2) | (o & ((1u << b_log2) - 1)));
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
  uint k_log2 = 4 - b_log2;
  uint4 result = 0;
  for (uint o = 0; o < 16; ++o) {
    uint h = (o >> b_log2) * sx + ox;
    uint source = (unit * area + (h >> k_log2) * sy + oy) * 16 +
                  ((h & ((1u << k_log2) - 1)) << b_log2) + (o & ((1u << b_log2) - 1));
    uint byte = (scaled.Load(source & ~3u) >> ((source & 3) * 8)) & 0xFF;
    result[o >> 2] |= byte << ((o & 3) * 8);
  }
  shared_memory.Store4(scaled_constants.origin + unit * 16, result);
}

// Box: the destination formats with a decoder (xenos::ColorFormat k_8_8_8_8, k_2_10_10_10,
// k_8_8, k_16_16_FLOAT, k_16_16_16_16_FLOAT, k_32_FLOAT).
static const uint kBox8888 = 1, kBox2101010 = 2, kBox88 = 3, kBoxHalf2 = 4, kBoxHalf4 = 5,
                  kBoxFloat = 6;

// xenos::Endian128 on a 16-byte unit (each mode is its own inverse).
uint4 Swap(uint4 v, uint endian) {
  if (endian == 1) return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);  // 8in16
  if (endian == 3) return (v << 16) | (v >> 16);                                // 16in32
  if (endian == 2 || endian >= 4) {                                              // 8in32/64/128
    v = (v << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
    if (endian == 4) v = v.yxwz;
    if (endian == 5) v = v.wzyx;
  }
  return v;
}

// Texel t (of 2, 4 or 8 bytes) of a unit in host byte order; .y: the second dword of 8.
uint2 TexelBits(uint4 unit, uint t, uint b_log2) {
  if (b_log2 == 3) return uint2(unit[t * 2], unit[t * 2 + 1]);
  if (b_log2 == 2) return uint2(unit[t], 0);
  return uint2((unit[t >> 1] >> ((t & 1) * 16)) & 0xFFFF, 0);
}
void PlaceTexel(inout uint4 unit, uint t, uint b_log2, uint2 bits) {
  if (b_log2 == 3) {
    unit[t * 2] = bits.x;
    unit[t * 2 + 1] = bits.y;
  } else if (b_log2 == 2) {
    unit[t] = bits.x;
  } else {
    unit[t >> 1] |= (bits.x & 0xFFFF) << ((t & 1) * 16);
  }
}

float4 Decode(uint2 bits, uint format) {
  uint v = bits.x;
  switch (format) {
    case kBox8888:
      return float4(v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, v >> 24);
    case kBox2101010:
      return float4(v & 0x3FF, (v >> 10) & 0x3FF, (v >> 20) & 0x3FF, v >> 30);
    case kBox88:
      return float4(v & 0xFF, (v >> 8) & 0xFF, 0, 0);
    case kBoxHalf2:
      return float4(f16tof32(v), f16tof32(v >> 16), 0, 0);
    case kBoxHalf4:
      return float4(f16tof32(v), f16tof32(v >> 16), f16tof32(bits.y), f16tof32(bits.y >> 16));
    default:  // kBoxFloat
      return float4(asfloat(v), 0, 0, 0);
  }
}
// From the average of Decode's values (unorm formats are in their integer steps).
uint2 Encode(float4 c, uint format) {
  switch (format) {
    case kBox8888: {
      uint4 u = uint4(round(clamp(c, 0.0f, 255.0f)));
      return uint2(u.r | (u.g << 8) | (u.b << 16) | (u.a << 24), 0);
    }
    case kBox2101010: {
      uint4 u = uint4(round(clamp(c, 0.0f, float4(1023.0f, 1023.0f, 1023.0f, 3.0f))));
      return uint2(u.r | (u.g << 10) | (u.b << 20) | (u.a << 30), 0);
    }
    case kBox88: {
      uint2 u = uint2(round(clamp(c.xy, 0.0f, 255.0f)));
      return uint2(u.x | (u.y << 8), 0);
    }
    case kBoxHalf2:
      return uint2(f32tof16(c.x) | (f32tof16(c.y) << 16), 0);
    case kBoxHalf4:
      return uint2(f32tof16(c.x) | (f32tof16(c.y) << 16), f32tof16(c.z) | (f32tof16(c.w) << 16));
    default:  // kBoxFloat
      return uint2(asuint(c.x), 0);
  }
}

// One thread per guest unit.
[numthreads(64, 1, 1)]
void downscale_box(uint3 id : SV_DispatchThreadID) {
  if (id.x >= scaled_constants.unit_count) return;
  uint sx = scaled_constants.scale & 0xFF, sy = scaled_constants.scale >> 8, area = sx * sy;
  uint unit = scaled_constants.unit_first + id.x;
  uint b_log2 = scaled_constants.texel_bytes_log2;
  uint k_log2 = 4 - b_log2;
  uint format = scaled_constants.box_format, endian = scaled_constants.endian;
  uint4 result = 0;
  for (uint j = 0; j < (1u << k_log2); ++j) {
    float4 sum = 0.0f;
    uint2 first_bits = 0;
    bool same = true;
    for (uint oy = 0; oy < sy; ++oy) {
      for (uint ox = 0; ox < sx; ++ox) {
        uint h = j * sx + ox;
        uint4 host = Swap(scaled.Load4((unit * area + (h >> k_log2) * sy + oy) * 16), endian);
        uint2 bits = TexelBits(host, h & ((1u << k_log2) - 1), b_log2);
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
