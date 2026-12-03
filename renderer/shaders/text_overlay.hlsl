// Text over the presented frame (Executor::DrawOverlayText, the performance overlay): copies the
// frame to present and, inside the backing rectangle, darkens it and adds the text, which the CPU
// laid out and rasterized at the size shown (exec\overlay_font.cpp): per texel of the
// box its ink coverage and the light it adds (white values, grey labels). Channels are written
// alike (white and grey are the same in any component order); the one the presented alpha comes
// from is copied as is, as in side_fade.hlsl. The copy may be larger than the frame (the window's
// shape): the frame sits at `offset`, the rest is black.

struct OverlayConstants {
  uint4 box;           // the backing, texture pixels of the copy: x0, y0, x1, y1 (end exclusive)
  uint pitch;          // texels a row of `text` (the box's width)
  uint alpha_channel;  // 0-3, or 4: none
  float backing;       // the frame under the backing is multiplied by this
  uint pad;
  uint2 offset;        // the frame's top-left corner in the copy
  uint2 pad2;
};
ConstantBuffer<OverlayConstants> overlay : register(b0);
Texture2D<float4> source : register(t0);
Buffer<float2> text : register(t1);  // R8G8: ink, light
RWTexture2D<float4> destination : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  destination.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  uint source_width, source_height;
  source.GetDimensions(source_width, source_height);
  // Black outside the frame (opaque, where the presented alpha comes from a channel).
  float4 texel = float4(overlay.alpha_channel == 0 ? 1.0 : 0.0, overlay.alpha_channel == 1 ? 1.0 : 0.0,
                        overlay.alpha_channel == 2 ? 1.0 : 0.0, overlay.alpha_channel == 3 ? 1.0 : 0.0);
  if (all(id.xy >= overlay.offset) && all(id.xy - overlay.offset < uint2(source_width, source_height))) {
    texel = source.Load(int3(id.xy - overlay.offset, 0));
  }
  if (all(id.xy >= overlay.box.xy) && all(id.xy < overlay.box.zw)) {
    const uint2 p = id.xy - overlay.box.xy;
    const float2 ink = text[p.y * overlay.pitch + p.x];
    const float4 shown = texel * (overlay.backing * (1.0 - ink.x)) + ink.y;
    texel = float4(overlay.alpha_channel == 0 ? texel.x : shown.x,
                   overlay.alpha_channel == 1 ? texel.y : shown.y,
                   overlay.alpha_channel == 2 ? texel.z : shown.z,
                   overlay.alpha_channel == 3 ? texel.w : shown.w);
  }
  destination[id.xy] = texel;
}
