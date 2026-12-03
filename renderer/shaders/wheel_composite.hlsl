// The real-wheel blur's composite: lays the wheel layer
// over the scene. The layer holds, per pixel (sample, with MSAA), what the blur's copies of a rim
// drew into it with the blend colour += colour * colour, alpha += alpha: the sum of the squares of
// the copies' colours and how many covered the pixel. The game's pixel shaders write sqrt(linear
// light) (FM4 encodes its scene with a gamma of 2), so the square root of that sum over the
// covering copies is the linear-light average of the copies' colours, in the scene's encoding; the
// share of copies covering the pixel is the blur's coverage. Blended over the scene (colour ONE,
// INV_SRC_ALPHA; alpha ONE, ONE). The layer's depth buffer holds the nearest copy's depth: it is
// this pixel's depth, tested against the scene's (what was drawn in front of the rim
// after its copies stays in front).
//
// Entry points: vs_main (one triangle across the viewport; the scissor limits it to the wheel's
// rectangle), ps_main compiled with LAYER_MSAA for a multisampled layer (shaded per sample).

#if LAYER_MSAA
Texture2DMS<float4> layer : register(t0);
Texture2DMS<float> layer_depth : register(t1);
#define SAMPLE_INPUT , uint sample_index : SV_SampleIndex
#define LOAD(texture, position) texture.Load(int2(position.xy), sample_index)
#else
Texture2D<float4> layer : register(t0);
Texture2D<float> layer_depth : register(t1);
#define SAMPLE_INPUT
#define LOAD(texture, position) texture.Load(int3(int2(position.xy), 0))
#endif

cbuffer Constants : register(b0) {
  float inverse_count;  // 1 / the number of copies the layer holds
};

float4 vs_main(uint vertex : SV_VertexID) : SV_Position {
  float2 corner = float2((vertex << 1) & 2, vertex & 2);
  return float4(corner * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
}

struct Output {
  float4 color : SV_Target;
  float depth : SV_Depth;
};

Output ps_main(float4 position : SV_Position SAMPLE_INPUT) {
  float4 sum = LOAD(layer, position);
  if (sum.a <= 1e-4f) discard;  // no copy here
  float coverage = saturate(sum.a * inverse_count);
  Output output;
  output.color = float4(sqrt(max(sum.rgb, 0.0f) / sum.a) * coverage, coverage);
  output.depth = LOAD(layer_depth, position);
  return output;
}
