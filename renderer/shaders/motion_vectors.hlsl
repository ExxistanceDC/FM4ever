// Motion vectors for temporal upscaling: for each
// pixel of the scene, how far its surface moved since the previous image - the scene draws' own
// (their motion vector variants drew them into `drawn`: objects move with their World) where they
// have data, else the camera's, from the depth buffer and the camera's view-projections (right for
// the static world). Out: pixels of the render size, previous position minus current (FSR: the
// previous position is the current one plus the vector), without the jitter in either.

cbuffer Constants : register(b0) {
  // This image's clip position (unjittered NDC and depth, w 1) to the previous image's clip
  // position: previous view-projection * inverse(this view-projection). Rows.
  float4 reproject_x;
  float4 reproject_y;
  float4 reproject_w;
  float2 size;        // render size, pixels
  float2 jitter_ndc;  // this image's jitter (NDC), taken out before reprojecting
  // NDC depth = depth buffer * x + y: the viewport's depth mapping undone (FM4's scene is
  // reverse-Z: the viewport maps NDC 0..1 to 1..0).
  float2 depth_to_ndc;
  float drawn_valid;  // 1: `drawn` holds this image's draws' vectors
  float mask_valid;   // 1: `mask` holds this image's transparent effects
};

Texture2D<float> depth : register(t0);
// The draws' own vectors; -65504: no data (a draw without its object's motion, or none).
Texture2D<float2> drawn : register(t1);
// The transparent effects drawn again with their alpha by MAX (SceneUpscale::Reactive::kMask).
Texture2D<float4> mask : register(t2);
RWTexture2D<float2> motion : register(u0);
// The depth again as plain R32_FLOAT, for the upscaler (the render target is typeless).
RWTexture2D<float> depth_copy : register(u1);
// The reactive (FSR) / bias-current-colour (DLSS) mask: the effects' coverage, at most 0.9 (FSR's
// guidance: 1 would drop the history entirely, shimmering where an effect is faint).
RWTexture2D<float> reactive : register(u2);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= uint(size.x) || id.y >= uint(size.y)) return;
  const float z = depth[id.xy];
  const float2 uv = (float2(id.xy) + 0.5) / size;
  const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - jitter_ndc;
  const float4 position = float4(ndc, z * depth_to_ndc.x + depth_to_ndc.y, 1.0);
  const float w = dot(reproject_w, position);
  float2 previous_ndc = float2(dot(reproject_x, position), dot(reproject_y, position)) / w;
  // Behind the previous camera: no history to point at.
  if (!(w > 0.0)) previous_ndc = ndc;
  // Previous minus current, both without the jitter, as the draws' own vectors (pipelines.h
  // ClipCorrection): from `ndc`, the pixel's centre with this image's jitter taken out - not from
  // the jittered centre `uv`, which put this image's jitter into every camera vector, so the
  // upscaler moved the sky's history by the jitter each frame (the sky dome, drawn at
  // the far plane with no motion of its own, swayed through the jitter's 8-image cycle).
  float2 vector = (previous_ndc - ndc) * float2(0.5, -0.5) * size;
  if (drawn_valid > 0.5) {
    const float2 d = drawn[id.xy];
    if (d.x > -60000.0) vector = d;
  }
  motion[id.xy] = vector;
  depth_copy[id.xy] = z;
  if (mask_valid > 0.5) reactive[id.xy] = min(saturate(mask[id.xy].a), 0.9);
}

// Test aid (FM4_DEBUG_UPSCALE_MOTION=1): the scene tinted by its motion vectors - red: moving
// left (the surface was further right), green: moving up, blue: none; full at 16 pixels a frame.
Texture2D<float4> show_color : register(t0);
Texture2D<float2> show_motion : register(t1);
RWTexture2D<float4> show_output : register(u0);

[numthreads(8, 8, 1)]
void show(uint3 id : SV_DispatchThreadID) {
  if (id.x >= uint(size.x) || id.y >= uint(size.y)) return;
  const float4 c = show_color[id.xy];
  const float2 m = show_motion[id.xy] / 16.0;
  const float3 tint = float3(saturate(m.x), saturate(m.y), 1.0 - saturate(length(m)));
  show_output[id.xy] = float4(lerp(c.rgb, tint, 0.6), c.a);
}
