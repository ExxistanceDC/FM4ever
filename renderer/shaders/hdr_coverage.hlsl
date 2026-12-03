// HDR output (Executor::FlushHdrCoverage): the 2D layer's
// coverage, from the shadow of the tone-map draw's render target. The shadow was cleared to the
// marker (magenta) right after the tone-map draw, and every later draw into that target (HUD,
// menus, panels, fades, text) was drawn into it too: a pixel any of whose samples no longer holds
// the marker was changed by the 2D layer - however translucent, whatever the scene under it - and
// is covered (1); the rest is the scene alone (0).

struct CoverageConstants {
  int4 rect;           // screen host pixels to write (x0, y0, x1, y1)
  int4 target_offset;  // + this = the shadow's pixel
};
ConstantBuffer<CoverageConstants> c : register(b0);
#if SHADOW_MSAA
Texture2DMS<float4> shadow : register(t0);
#else
Texture2D<float4> shadow : register(t0);
#endif
// R8_UNORM (exec\hdr_passes.cpp); SPIR-V says so (else R32f, undefined on an 8-bit view by Vulkan's
// rules - the validation run). DXIL ignores it.
[[vk::image_format("r8")]] RWTexture2D<unorm float> coverage : register(u0);

bool Marker(float4 v) {
  // kHdrMarker (1, 0, 1) as the 10-bit target stores it.
  return all(uint3(saturate(v.rgb) * 1023.0 + 0.5) == uint3(1023, 0, 1023));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const int2 p = c.rect.xy + int2(id.xy);
  if (any(p >= c.rect.zw)) return;
  const int2 at = p + c.target_offset.xy;
  bool covered = false;
#if SHADOW_MSAA
  uint width, height, samples;
  shadow.GetDimensions(width, height, samples);
  for (uint i = 0; i < samples; ++i) covered = covered || !Marker(shadow.Load(at, i));
#else
  covered = !Marker(shadow.Load(int3(at, 0)));
#endif
  coverage[p] = covered ? 1.0 : 0.0;
}
