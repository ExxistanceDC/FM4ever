// HDR output (Executor::ComposeHdr): the frame to present as an
// HDR picture - display-linear BT.709, 1 = SDR white (the paper white) - from the frontbuffer the
// game presents (its SDR frame with the HUD and menus) and this frame's tone-map passes
// (hdr_tonemap.hlsl: `reference`, the game's composite as its tone-map draw wrote it, and `hdr`,
// that composite with the highlights expanded, alpha 1 where the expansion belongs to it).
// - Where no 2D draw touched the pixel (`coverage`, Executor::FlushHdrCoverage: the 2D layer drawn
//   again into a shadow of the render target cleared to a marker) and the frontbuffer still holds
//   the composite bit for bit: the HDR picture (where its alpha says it is the scene shown there).
// - Everywhere else - every pixel a 2D draw covered: the HUD, menus, panels however translucent,
//   fades, text - and outside this frame's tone-mapped rectangle (2D screens, loading screens,
//   videos): the frontbuffer exactly as SDR shows it, at the paper white.
// History (in the menus): until then the 2D layer was
// told from the scene by value alone - the scene was kept where the frontbuffer was within a few
// 10-bit steps of a recomputed composite, and scaled where something seemed to darken it evenly.
// An opaque grey menu panel over bright parts of the showroom passed the second test where the
// panel's grey divided by the scene's came out alike in each channel, and the showroom's
// highlights showed through it. Comparing with the composite itself, bit for bit, still fails
// wherever a 2D draw happens to leave the value the scene had (a white panel over clipped white),
// so coverage is now known, not inferred.

struct ComposeConstants {
  int4 rect;  // host pixels of this frame's tone-mapped part (x0, y0, x1, y1; empty: none)
};
ConstantBuffer<ComposeConstants> c : register(b0);
Texture2D<float4> frame : register(t0);  // the frontbuffer (its view applies its channel order)
Texture2D<float4> hdr : register(t1);
Texture2D<float4> reference : register(t2);
// Per 10-bit code: display-linear R, G, B - the presenter's gamma ramp, then the 2.2 power.
Buffer<float4> linear_table : register(t3);
Texture2D<float> coverage : register(t4);  // 1 where a 2D draw went
// R16G16B16A16_FLOAT (Executor::ComposeHdr); SPIR-V says so (else it declares Rgba32f, which Vulkan
// leaves undefined on a 16-bit view - the validation run). DXIL ignores the attribute.
[[vk::image_format("rgba16f")]] RWTexture2D<float4> output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  output.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const int2 p = int2(id.xy);
  const uint3 f = uint3(saturate(frame.Load(int3(p, 0)).rgb) * 1023.0 + 0.5);
  float3 result = float3(linear_table[f.r].r, linear_table[f.g].g, linear_table[f.b].b);
  if (all(p >= c.rect.xy) && all(p < c.rect.zw)) {
    const uint3 s = uint3(reference.Load(int3(p, 0)).rgb * 1023.0 + 0.5);
    const float4 scene = hdr.Load(int3(p, 0));
    // The frontbuffer differing from the composite counts too: a draw's change the shadow's marker
    // hid (a tint too faint to move the marker's 10-bit value).
    const bool covered = coverage.Load(int3(p, 0)) > 0.5 || any(f != s);
    if (!covered && scene.a > 0.5) result = scene.rgb;
  }
  output[id.xy] = float4(result, 1.0);
}
