// FM4_DEBUG_VERIFY_SCALED (a test aid): a texture loaded at the resolution scale against the same
// texture loaded from the shared memory at 1x - texel (x * sx, y * sy) of the scaled one must hold
// exactly texel (x, y) of the other (replicate mode: render targets at 1x fill whole blocks).
// One thread per texel of a 1x level and array slice; mismatches are counted in result[0], the
// first one's position in result[1-3].
//
// FRACTIONAL: a dense texture of a rational scale (scale = the ratio, edram.hlsli's
// packing; width and height the dense level's): every texel (h, v) must hold texel (Guest(h),
// Guest(v)) of the 1x one. One thread per texel of the dense level.

struct VerifyConstants {
  uint scale;   // sx | sy << 8; FRACTIONAL: p and q - 1 per axis
  uint level;
  uint width;   // of the 1x level; FRACTIONAL: of the dense one
  uint height;
};
ConstantBuffer<VerifyConstants> verify_constants : register(b0);
Texture2DArray<float4> scaled_texture : register(t0);
Texture2DArray<float4> reference : register(t1);
RWByteAddressBuffer result : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= verify_constants.width || id.y >= verify_constants.height) return;
#if FRACTIONAL
  uint r = verify_constants.scale;
  uint2 p = uint2(r & 0x1FFu, (r >> 15) & 0x1FFu);
  uint2 q = uint2(((r >> 9) & 0x3Fu) + 1u, ((r >> 24) & 0x3Fu) + 1u);
  uint2 guest = ((id.xy + 1u) * q - 1u) / p;
  float4 a = scaled_texture.Load(int4(id.x, id.y, id.z, verify_constants.level));
  float4 b = reference.Load(int4(guest, id.z, verify_constants.level));
#else
  uint sx = verify_constants.scale & 0xFF, sy = verify_constants.scale >> 8;
  float4 a = scaled_texture.Load(int4(id.x * sx, id.y * sy, id.z, verify_constants.level));
  float4 b = reference.Load(int4(id.x, id.y, id.z, verify_constants.level));
#endif
  if (any(asuint(a) != asuint(b))) {
    uint previous;
    result.InterlockedAdd(0, 1, previous);
    if (previous == 0) {
      result.Store3(4, uint3(id.x | (id.y << 16), id.z | (verify_constants.level << 16),
                             asuint(a.x) ^ asuint(b.x)));
    }
  }
}
