// The paint room's room change (exec\scene_hold.cpp): a picture of the scene held over
// it while the game loads another room, then faded into the new one. Built once per pass with
// PASS:
//   1 copy (compute; SOURCE_MSAA for a multisampled target): a band of the game's colour target -
//     the tone-mapped scene, its samples averaged - into a screen-space picture:
//     picture[p] = target[p + offset] for p in rect.
//   2 measure (compute, 4 x 4 groups): the picture's mean colour in 4 x 4 cells (one group each),
//     into a 16 x 1 texture: rgb the mean, a the pixels read.
//   3 HDR output's scene (compute): hdr[p] = lerp(live[p], held[p], weight) for p in rect.
//   4 the held picture over the colour target (vs_main, ps_main): its colour with alpha = the
//     held share, blended SRC_ALPHA / INV_SRC_ALPHA (the target's alpha kept); the scissor limits
//     the triangle to the band.

#if PASS == 1

struct CopyConstants {
  int4 rect;    // the screen's host pixels [x0, y0, x1, y1)
  int4 offset;  // xy: + this = the target's pixel
};
ConstantBuffer<CopyConstants> c : register(b0);
#if SOURCE_MSAA
Texture2DMS<float4> target : register(t0);
#else
Texture2D<float4> target : register(t0);
#endif
[[vk::image_format("rgb10a2")]] RWTexture2D<unorm float4> picture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const int2 p = c.rect.xy + int2(id.xy);
  if (any(p >= c.rect.zw)) return;
  const int2 t = p + c.offset.xy;
#if SOURCE_MSAA
  uint width, height, samples;
  target.GetDimensions(width, height, samples);
  float4 sum = 0.0f;
  for (uint s = 0; s < samples; ++s) sum += target.Load(t, s);
  picture[p] = sum / float(max(samples, 1u));
#else
  picture[p] = target.Load(int3(t, 0));
#endif
}

#elif PASS == 2

struct MeasureConstants {
  int4 size;  // xy: the picture's pixels
};
ConstantBuffer<MeasureConstants> c : register(b0);
Texture2D<float4> picture : register(t0);
[[vk::image_format("rgba32f")]] RWTexture2D<float4> cells : register(u0);

groupshared float4 sums[256];

// Every 4th pixel of every 4th row of the cell.
[numthreads(16, 16, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex) {
  const int2 first = int2(group.xy) * c.size.xy / 4;
  const int2 end = (int2(group.xy) + 1) * c.size.xy / 4;
  float4 sum = 0.0f;
  for (int y = first.y + int(thread.y) * 4; y < end.y; y += 64) {
    for (int x = first.x + int(thread.x) * 4; x < end.x; x += 64) {
      sum += float4(picture.Load(int3(x, y, 0)).rgb, 1.0f);
    }
  }
  sums[index] = sum;
  GroupMemoryBarrierWithGroupSync();
  for (uint step = 128; step > 0; step >>= 1) {
    if (index < step) sums[index] += sums[index + step];
    GroupMemoryBarrierWithGroupSync();
  }
  if (index == 0) {
    const float4 total = sums[0];
    cells[int2(group.y * 4 + group.x, 0)] = float4(total.rgb / max(total.a, 1.0f), total.a);
  }
}

#elif PASS == 3

struct BlendConstants {
  int4 rect;      // the screen's host pixels [x0, y0, x1, y1)
  float4 weight;  // x: the held picture's share
};
ConstantBuffer<BlendConstants> c : register(b0);
Texture2D<float4> live : register(t0);
Texture2D<float4> held : register(t1);
[[vk::image_format("rgba16f")]] RWTexture2D<float4> hdr : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const int2 p = c.rect.xy + int2(id.xy);
  if (any(p >= c.rect.zw)) return;
  hdr[p] = lerp(live.Load(int3(p, 0)), held.Load(int3(p, 0)), c.weight.x);
}

#elif PASS == 4

cbuffer HoldConstants : register(b0) {
  int offset_x;  // the target's pixel - this = the picture's
  int offset_y;
  float weight;  // the held picture's share
};
Texture2D<float4> held : register(t0);

float4 vs_main(uint vertex : SV_VertexID) : SV_Position {
  float2 corner = float2((vertex << 1) & 2, vertex & 2);
  return float4(corner * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
}

float4 ps_main(float4 position : SV_Position) : SV_Target {
  const int2 p = int2(position.xy) - int2(offset_x, offset_y);
  return float4(held.Load(int3(p, 0)).rgb, weight);
}

#endif
