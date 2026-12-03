// HDR output (Executor::EncodeHdr): the HDR picture (display-linear
// BT.709, 1 = the paper white; hdr_compose.hlsl, then the side fade and the overlay) as the HDR10
// signal the presenter shows as it is: BT.2020 primaries, nits up to the display's peak, encoded
// with the SMPTE ST 2084 (PQ) curve, into R10G10B10A2 (red in the lowest bits).

struct EncodeConstants {
  float paper_white;  // nits of 1.0
  float peak;         // nits
  float2 unused;
};
ConstantBuffer<EncodeConstants> c : register(b0);
Texture2D<float4> source : register(t0);
// R10G10B10A2_UNORM (Executor::EncodeHdr); SPIR-V says so (else Rgba32f, undefined on a 10-bit view
// by Vulkan's rules - the validation run). DXIL ignores the attribute.
[[vk::image_format("rgb10a2")]] RWTexture2D<float4> destination : register(u0);

static const float3x3 kBt709ToBt2020 = {
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950};

float3 Pq(float3 y) {  // y: luminance / 10000 nits
  const float m1 = 0.1593017578125, m2 = 78.84375;
  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
  const float3 p = pow(max(y, 0.0), m1);
  return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  destination.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const float3 linear709 = max(source.Load(int3(id.xy, 0)).rgb, 0.0);
  const float3 nits = clamp(mul(kBt709ToBt2020, linear709) * c.paper_white, 0.0, c.peak);
  destination[id.xy] = float4(Pq(nits / 10000.0), 1.0);
}
