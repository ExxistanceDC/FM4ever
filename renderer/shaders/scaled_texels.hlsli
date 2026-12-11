// Texels of a scaled resolve destination's 16-byte units for the box downscale (scaled_resolve.hlsl
// downscale_box, scaled_fraction.hlsl downscale): the endian swap, a texel's bits, and the formats
// with a decoder.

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
