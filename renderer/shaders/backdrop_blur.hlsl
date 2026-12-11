// The in-game guide's backdrop (Executor::BlurBackdrop), blurred as FM4's own blurs: the
// frame to present blurred and
// darkened while the guide shows, in three steps at a quarter of its size:
//   down     a quarter of the size: each texel the average of a 4x4 block (the edge repeated past it);
//   blur     a Gaussian across (axis 0) or down (axis 1) at that size, `radius` taps each side (the edge repeated);
//   compose  back to full size, bilinear between the quarter's texel centres, darkened by `dim`, mixed with the
//            frame by `strength` (the guide's fade in and out).
// Channels are processed raw (the
// presenter applies the frame's component mapping); the one the mapping takes alpha from is the frame's own.

struct BlurConstants {
  uint axis;     // blur: 0 across, 1 down
  uint radius;   // blur: taps each side
  float sigma;   // blur: in quarter texels
  float strength;       // compose: 0 the frame as it is .. 1 fully blurred and darkened
  float dim;            // compose: the darkening (0.2 = 20 % darker)
  uint alpha_channel;   // compose: 0-3, or 4: none
  uint pad[2];
};
ConstantBuffer<BlurConstants> blur : register(b0);
Texture2D<float4> source : register(t0);
Texture2D<float4> quarter : register(t1);  // compose: the blurred quarter
RWTexture2D<float4> destination : register(u0);

[numthreads(8, 8, 1)]
void down(uint3 id : SV_DispatchThreadID) {
  uint width, height, source_width, source_height;
  destination.GetDimensions(width, height);
  source.GetDimensions(source_width, source_height);
  if (id.x >= width || id.y >= height) return;
  float4 sum = 0.0f;
  for (uint y = 0; y < 4; ++y) {
    for (uint x = 0; x < 4; ++x) {
      const uint2 at = min(id.xy * 4 + uint2(x, y), uint2(source_width - 1, source_height - 1));
      sum += source.Load(int3(at, 0));
    }
  }
  destination[id.xy] = sum / 16.0f;
}

[numthreads(8, 8, 1)]
void blur_axis(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  destination.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const int2 step = blur.axis == 0 ? int2(1, 0) : int2(0, 1);
  const int2 last = int2(width, height) - 1;
  float4 sum = 0.0f;
  float weights = 0.0f;
  const int r = int(blur.radius);
  for (int k = -r; k <= r; ++k) {
    const float w = exp(-0.5f * (float(k) / blur.sigma) * (float(k) / blur.sigma));
    const int2 at = clamp(int2(id.xy) + step * k, int2(0, 0), last);
    sum += w * source.Load(int3(at, 0));
    weights += w;
  }
  destination[id.xy] = sum / weights;
}

[numthreads(8, 8, 1)]
void compose(uint3 id : SV_DispatchThreadID) {
  uint width, height, quarter_width, quarter_height;
  destination.GetDimensions(width, height);
  quarter.GetDimensions(quarter_width, quarter_height);
  if (id.x >= width || id.y >= height) return;
  const float4 frame = source.Load(int3(id.xy, 0));
  // Bilinear between the quarter's texel centres (as a GPU's linear sampler, the edges clamped).
  const float2 at = (float2(id.xy) + 0.5f) * float2(quarter_width, quarter_height) / float2(width, height) - 0.5f;
  const float2 base = floor(at);
  const float2 f = at - base;
  const int2 last = int2(quarter_width, quarter_height) - 1;
  const int2 p0 = clamp(int2(base), int2(0, 0), last), p1 = clamp(int2(base) + 1, int2(0, 0), last);
  const float4 top = lerp(quarter.Load(int3(p0.x, p0.y, 0)), quarter.Load(int3(p1.x, p0.y, 0)), f.x);
  const float4 bottom = lerp(quarter.Load(int3(p0.x, p1.y, 0)), quarter.Load(int3(p1.x, p1.y, 0)), f.x);
  const float4 blurred = lerp(top, bottom, f.y) * (1.0f - blur.dim);
  const float4 mixed = lerp(frame, blurred, blur.strength);
  destination[id.xy] = float4(blur.alpha_channel == 0 ? frame.x : mixed.x,
                              blur.alpha_channel == 1 ? frame.y : mixed.y,
                              blur.alpha_channel == 2 ? frame.z : mixed.z,
                              blur.alpha_channel == 3 ? frame.w : mixed.w);
}
