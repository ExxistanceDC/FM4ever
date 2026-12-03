// Frame generation's inputs (Executor::FrameGenHudless
// / FrameGenInputs in exec\framegen_passes.cpp).
//
// hudless: the frame without its HUD and menus, for NVIDIA DLSS frame generation's HUD-less colour
// - inside this frame's tone-mapped rectangle the game's composite as its tone-map draw wrote it
// (hdr_tonemap.hlsl's `reference`: the frontbuffer bit for bit wherever no 2D draw went), outside
// it the frontbuffer. SDR: those 10-bit codes as they are (the presenter puts both images through
// the same gamma ramp). HDR: as hdr_compose.hlsl's picture with no 2D layer - the expanded scene
// where it belongs to the scene, else the codes as SDR shows them at the paper white.
//
// inputs: the scene's depth and motion vectors (SceneUpscale: render size, the scene's own
// orientation - the race's composite samples it turned by 180 degrees) at the render size in the
// screen's orientation, as the tone-map draw maps the screen to the scene: depth as NDC z (near 0),
// motion vectors in screen pixels of that size (previous position minus current).

struct HudlessConstants {
  int4 rect;     // host pixels of this frame's tone-mapped part (x0, y0, x1, y1; empty: none)
  uint hdr;      // 1: the HDR picture (16-bit float, display-linear), 0: SDR codes
  uint3 pad;
};

Texture2D<float4> hudless_frame : register(t0);      // the frontbuffer (its view applies its order)
Texture2D<float4> hudless_hdr : register(t1);        // hdr_tonemap.hlsl's `hdr`
Texture2D<float4> hudless_reference : register(t2);  // hdr_tonemap.hlsl's `reference`
Buffer<float4> hudless_linear : register(t3);        // per 10-bit code: display-linear R, G, B
RWTexture2D<float4> hudless_output : register(u0);
ConstantBuffer<HudlessConstants> hudless_c : register(b0);

[numthreads(8, 8, 1)]
void hudless(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  hudless_output.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const int2 p = int2(id.xy);
  const bool scene = all(p >= hudless_c.rect.xy) && all(p < hudless_c.rect.zw);
  const float3 code = scene ? hudless_reference.Load(int3(p, 0)).rgb
                            : saturate(hudless_frame.Load(int3(p, 0)).rgb);
  if (hudless_c.hdr == 0) {
    hudless_output[id.xy] = float4(code, 1.0);
    return;
  }
  const uint3 f = uint3(code * 1023.0 + 0.5);
  float3 result = float3(hudless_linear[f.r].r, hudless_linear[f.g].g, hudless_linear[f.b].b);
  if (scene) {
    const float4 expanded = hudless_hdr.Load(int3(p, 0));
    if (expanded.a > 0.5) result = expanded.rgb;
  }
  hudless_output[id.xy] = float4(result, 1.0);
}

struct InputsConstants {
  // Scene texel (guest pixels of the scene texture) of a screen position: the tone-map draw's
  // uv = (composite host pixel + 0.5) * uv_map.xy + uv_map.zw, times scene_size.
  float4 uv_map;
  float2 composite_size;  // the composite's host pixels
  float2 scene_size;      // the scene texture's guest texels (uv 0..1)
  float2 out_size;        // render size: this pass's output, and the depth / motion textures
  float2 render_scale;    // render pixels a scene guest texel (render size / 1280 x 720)
  float2 depth_to_ndc;    // NDC z = depth buffer * x + y
  float2 pad;
};

Texture2D<float> inputs_depth : register(t0);    // SceneUpscale's depth copy (render size)
Texture2D<float2> inputs_motion : register(t1);  // SceneUpscale's motion vectors (render size)
RWTexture2D<float> inputs_out_depth : register(u0);
RWTexture2D<float2> inputs_out_motion : register(u1);
ConstantBuffer<InputsConstants> inputs_c : register(b0);

[numthreads(8, 8, 1)]
void inputs(uint3 id : SV_DispatchThreadID) {
  if (id.x >= uint(inputs_c.out_size.x) || id.y >= uint(inputs_c.out_size.y)) return;
  // The screen position, in the composite's host pixels, and the scene texel there.
  const float2 composite = (float2(id.xy) + 0.5) * inputs_c.composite_size / inputs_c.out_size;
  const float2 uv = composite * inputs_c.uv_map.xy + inputs_c.uv_map.zw;
  const float2 render = uv * inputs_c.scene_size * inputs_c.render_scale;
  const int2 at = clamp(int2(floor(render)), int2(0, 0), int2(inputs_c.out_size) - 1);
  inputs_out_depth[id.xy] = inputs_depth.Load(int3(at, 0)) * inputs_c.depth_to_ndc.x +
                            inputs_c.depth_to_ndc.y;
  // Render pixels of the scene a screen pixel of the output spans (negative: turned).
  const float2 span = inputs_c.uv_map.xy * inputs_c.scene_size * inputs_c.render_scale *
                      inputs_c.composite_size / inputs_c.out_size;
  inputs_out_motion[id.xy] = inputs_motion.Load(int3(at, 0)) / span;
}
