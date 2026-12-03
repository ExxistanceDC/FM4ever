// HDR output (Executor::RecordSunFlare): the sun flare's
// own light, from the shadow of the scene's render target the flare draw was drawn into (cleared to
// black first: what it holds is the flare's added light, in the target's units), into the
// screen-space layer the tone-map pass reads, at the place the band's resolve puts the scene there
// (layer pixel = target pixel - offset). MSAA: the samples' mean, as the resolve takes it.

struct FlareConstants {
  int4 rect;    // the target's host pixels the flare's band covers (x0, y0, x1, y1)
  int4 offset;  // xy: target pixel - this = layer pixel; z: 1 = the whole layer (0 outside rect)
};
ConstantBuffer<FlareConstants> c : register(b0);
#if SHADOW_MSAA
Texture2DMS<float4> shadow : register(t0);
#else
Texture2D<float4> shadow : register(t0);
#endif
// R16G16B16A16_FLOAT (exec\hdr_passes.cpp); SPIR-V says so (else Rgba32f, undefined on this view by
// Vulkan's rules). DXIL ignores it.
[[vk::image_format("rgba16f")]] RWTexture2D<float4> layer : register(u0);

float3 Light(int2 p) {
#if SHADOW_MSAA
  uint width, height, samples;
  shadow.GetDimensions(width, height, samples);
  float3 sum = 0.0;
  for (uint i = 0; i < samples; ++i) sum += shadow.Load(p, i).rgb;
  return sum / float(max(samples, 1u));
#else
  return shadow.Load(int3(p, 0)).rgb;
#endif
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  layer.GetDimensions(width, height);
  int2 q, p;
  if (c.offset.z != 0) {
    q = int2(id.xy);
    p = q + c.offset.xy;
  } else {
    p = c.rect.xy + int2(id.xy);
    q = p - c.offset.xy;
    if (any(p >= c.rect.zw)) return;
  }
  if (any(q < 0) || any(q >= int2(width, height))) return;
  const bool inside = all(p >= c.rect.xy) && all(p < c.rect.zw);
  layer[q] = float4(inside ? max(Light(p), 0.0) : float3(0.0, 0.0, 0.0), 1.0);
}
