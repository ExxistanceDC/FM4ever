// Scaled resolve destinations at a rational scale. The destination keeps
// the whole-number layout of N = ceil(p/q) (scaled_resolve.hlsl: slot
// (ox, oy) of guest texel t of a unit of U bytes is host texel h = t *
// Nx + ox, row oy, at byte ((h / k) * Ny + oy) * U + (h % k) * b of the
// unit's U * Nx * Ny bytes, k = U / b; U is 16, 8 at one byte a texel),
// of which a texel's first BlockSize(texel) slots per axis are its host
// texels (edram.hlsli; blocks counted from the texture's origin).
//
//   downscale: the 1x copy of a resolve's rectangle in guest memory - per guest texel the average of
//              its used slots (box formats, scaled_texels.hlsli; identical ones copied as they are,
//              so a replicated block comes back bit for bit), or its first slot (the rest). One
//              thread per run of texels guest tiling keeps consecutive (8, 8, 4, 2, 1 for 1-16
//              bytes, 8 or 16 bytes) in a row.
//   dense:     a texture's texels at the scale, dense (HostEdge(width) x HostEdge(height)), into a
//              linear buffer of the guest's bytes - which the texture's 1x load shader then loads as
//              an untiled texture of that size, so every format converts as at 1x. One thread per 16
//              bytes of a row of a slice.

#include "texture_address.hlsli"
#include "scaled_texels.hlsli"

struct FractionConstants {
  uint ratio;                 // p and q - 1 of x (bits 0-8, 9-14) and of y (15-23, 24-29)
  uint layout;                // N x | N y << 8
  uint texel_bytes_log2;      // 0-4
  uint base_offset;           // the texture's / destination base's guest byte from the scaled buffer's origin
  uint dest_info;             // downscale: RB_COPY_DEST_INFO as the copy had it
  uint dest_coordinate_info;  // downscale: the copy's ResolveCopyDestCoordinateInfo
  uint size;                  // downscale: the rectangle in texels; dense: the dense size (w | h << 16)
  uint origin;                // downscale: the destination base's texel on its texture (x | y << 16)
  uint guest_base;            // downscale: the destination base's guest address
  uint box_format;            // downscale: kBox* (scaled_texels.hlsli), 0 the first slot
  uint pitch_macro_tiles;     // dense: the texture's pitch in 32-texel macro tiles
  uint dense_pitch;           // dense: bytes per row of the dense buffer
  uint guest_slice_bytes;     // dense: the guest's bytes per array slice
  uint dense_slice_bytes;     // dense: bytes per slice of the dense buffer
  uint dense_row_first;       // dense: the first host row gathered (a band's; 0 all)
  uint dense_row_end;         // dense: the host row after the last gathered
};
ConstantBuffer<FractionConstants> fraction_constants : register(b0);

uint2 FractionP() { uint r = fraction_constants.ratio; return uint2(r & 0x1FFu, (r >> 15) & 0x1FFu); }
uint2 FractionQ() {
  uint r = fraction_constants.ratio;
  return uint2(((r >> 9) & 0x3Fu) + 1u, ((r >> 24) & 0x3Fu) + 1u);
}
// n / d (quotients below 2^22), `inv` the reciprocal of d (made once a thread): a float
// estimate corrected exactly, cheaper than an integer division.
static const float2 kInvQ = rcp(float2(FractionQ()));
static const float2 kInvP = rcp(float2(FractionP()));
uint FastDivBy(uint n, uint d, float inv) {
  uint q = uint(float(n) * inv);
  int r = int(n) - int(q * d);
  return r < 0 ? q - 1u : (r >= int(d) ? q + 1u : q);
}
// (An axis at a whole scale, q = 1: the plain product, by a uniform branch.)
uint HostEdgeAxis(uint g, uint axis) {
  [branch] if (FractionQ()[axis] == 1u) return g * FractionP()[axis];
  return FastDivBy(g * FractionP()[axis], FractionQ()[axis], kInvQ[axis]);
}
uint2 HostEdge(uint2 g) { return uint2(HostEdgeAxis(g.x, 0u), HostEdgeAxis(g.y, 1u)); }
uint2 BlockSize(uint2 g) { return HostEdge(g + 1u) - HostEdge(g); }
uint2 GuestOfHost(uint2 h) {
  uint2 n = (h + 1u) * FractionQ() - 1u;
  return uint2(FastDivBy(n.x, FractionP().x, kInvP.x), FastDivBy(n.y, FractionP().y, kInvP.y));
}
uint2 Layout() { return uint2(fraction_constants.layout & 0xFFu, (fraction_constants.layout >> 8) & 0xFFu); }

// The byte of the scaled buffer holding slot `o` of the texel at guest byte `guest` (from the
// scaled buffer's origin). The unit is what the copies write as one (edram_resolve.hlsl
// DestPixelAddress): the k texels guest tiling keeps consecutive - 16 bytes, but 8 at one byte a
// texel (read as 16-byte units, 8bpp destinations came back as runs of 8 texels from the
// wrong slot rows - the livery editor's highlight mask in stripes at 1080p).
uint ScaledByte(uint guest, uint2 o) {
  uint b_log2 = fraction_constants.texel_bytes_log2;
  uint k_log2 = TiledConsecutiveBlocksLog2(b_log2);
  uint u_log2 = k_log2 + b_log2;
  uint2 n = Layout();
  uint unit = guest >> u_log2;
  uint t = (guest & ((1u << u_log2) - 1u)) >> b_log2;
  uint h = t * n.x + o.x;
  return ((unit * n.x * n.y + (h >> k_log2) * n.y + o.y) << u_log2) + ((h & ((1u << k_log2) - 1u)) << b_log2);
}

#ifdef DOWNSCALE
RWByteAddressBuffer scaled : register(u0);
RWByteAddressBuffer shared_memory : register(u1);

uint ScaledByteValue(uint byte) { return (scaled.Load(byte & ~3u) >> ((byte & 3u) * 8u)) & 0xFFu; }

[numthreads(8, 8, 1)]
void downscale(uint3 id : SV_DispatchThreadID) {
  uint b_log2 = fraction_constants.texel_bytes_log2;
  uint run_log2 = TiledConsecutiveBlocksLog2(b_log2);
  uint run = 1u << run_log2;
  uint2 rect = uint2(fraction_constants.size & 0xFFFFu, fraction_constants.size >> 16);
  if ((id.x << run_log2) >= rect.x || id.y >= rect.y) return;
  uint dci = fraction_constants.dest_coordinate_info;
  uint dest_info = fraction_constants.dest_info;
  uint2 p = (uint2((dci >> 20) & 15u, (dci >> 24) & 15u) << 3u) + uint2(id.x << run_log2, id.y);
  uint address;
  [branch] if ((dest_info >> 3) & 1u) {
    address = uint(TiledAddress3D(int3(uint3(p, (dest_info >> 4) & 7u)), dci & 0x3FFu,
                                  ((dci >> 10) & 0x3FFu) << 1, b_log2));
  } else {
    address = uint(TiledAddress2D(int2(p), dci & 0x3FFu, b_log2));
  }
  uint2 origin = uint2(fraction_constants.origin & 0xFFFFu, fraction_constants.origin >> 16);
  uint guest = fraction_constants.base_offset + address;  // the run's first byte from the scaled origin
  uint run_bytes = run << b_log2;  // 8 or 16
  uint4 result = 0;
  uint format = fraction_constants.box_format;
  [branch] if (format != 0u) {
    // Box (2-8 byte texels, a run of 16 bytes): in host byte order, as scaled_resolve.hlsl's.
    uint endian = dest_info & 7u;
    for (uint j = 0u; j < run; ++j) {
      uint2 block = BlockSize(origin + p + uint2(j, 0u));
      uint texel = guest + (j << b_log2);
      uint t = (texel & 15u) >> b_log2;
      float4 sum = 0.0f;
      uint2 first_bits = 0;
      bool same = true;
      for (uint oy = 0u; oy < block.y; ++oy) {
        for (uint ox = 0u; ox < block.x; ++ox) {
          uint byte = ScaledByte(texel, uint2(ox, oy));
          uint4 chunk = Swap(scaled.Load4(byte & ~15u), endian);
          uint2 bits = TexelBits(chunk, (byte & 15u) >> b_log2, b_log2);
          if (ox == 0u && oy == 0u) {
            first_bits = bits;
          } else {
            same = same && all(bits == first_bits);
          }
          sum += Decode(bits, format);
        }
      }
      PlaceTexel(result, t, b_log2, same ? first_bits : Encode(sum / float(block.x * block.y), format));
    }
    result = Swap(result, endian);
  } else {
    // The first slot's bytes, as they are.
    for (uint i = 0u; i < run_bytes; i += 4u) {
      uint dword = 0u;
      [branch] if (b_log2 >= 2u) {
        dword = scaled.Load(ScaledByte(guest + i, uint2(0u, 0u)) + (i & ((1u << b_log2) - 1u) & ~3u));
      } else {
        for (uint k = 0u; k < 4u; ++k) {
          uint texel_byte = guest + i + k;
          uint texel = texel_byte & ~((1u << b_log2) - 1u);
          dword |= ScaledByteValue(ScaledByte(texel, uint2(0u, 0u)) + (texel_byte - texel)) << (k * 8u);
        }
      }
      result[i >> 2] = dword;
    }
  }
  uint store_at = fraction_constants.guest_base + address;
  [branch] if (run_bytes == 16u) {
    shared_memory.Store4(store_at, result);
  } else {
    shared_memory.Store2(store_at, result.xy);
  }
}
#endif

#ifdef DENSE
ByteAddressBuffer scaled_source : register(t0);
RWByteAddressBuffer dense_out : register(u0);

uint ScaledSourceByte(uint byte) { return (scaled_source.Load(byte & ~3u) >> ((byte & 3u) * 8u)) & 0xFFu; }

[numthreads(8, 8, 1)]
void dense(uint3 id : SV_DispatchThreadID) {
  uint b_log2 = fraction_constants.texel_bytes_log2;
  uint per_log2 = 4u - b_log2;  // texels per 16 bytes
  uint2 size = uint2(fraction_constants.size & 0xFFFFu, fraction_constants.size >> 16);
  uint x0 = id.x << per_log2;
  uint row = fraction_constants.dense_row_first + id.y;
  if (x0 >= size.x || row >= min(size.y, fraction_constants.dense_row_end)) return;
  uint slice_offset = id.z * fraction_constants.guest_slice_bytes;
  uint4 result = 0;
  for (uint k = 0u; k < (1u << per_log2); ++k) {
    uint2 h = uint2(x0 + k, row);
    if (h.x >= size.x) break;
    uint2 g = GuestOfHost(h);
    uint2 o = h - HostEdge(g);
    uint guest = fraction_constants.base_offset + slice_offset +
                 uint(TiledAddress2D(int2(g), fraction_constants.pitch_macro_tiles, b_log2));
    uint byte = ScaledByte(guest, o);
    [branch] if (b_log2 == 4u) {
      result = scaled_source.Load4(byte);
    } else if (b_log2 == 3u) {
      uint2 v = scaled_source.Load2(byte);
      result[k * 2u] = v.x;
      result[k * 2u + 1u] = v.y;
    } else if (b_log2 == 2u) {
      result[k] = scaled_source.Load(byte);
    } else if (b_log2 == 1u) {
      uint v = ScaledSourceByte(byte) | (ScaledSourceByte(byte + 1u) << 8u);
      result[k >> 1] |= v << ((k & 1u) * 16u);
    } else {
      result[k >> 2] |= ScaledSourceByte(byte) << ((k & 3u) * 8u);
    }
  }
  dense_out.Store4(id.z * fraction_constants.dense_slice_bytes + row * fraction_constants.dense_pitch +
                       (id.x << 4u),
                   result);
}
#endif
