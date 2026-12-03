// Ultrawide side fade (Executor::FadeSwapSides): copies the frame to present, multiplying
// the columns outside [keep_from, keep_to) by `visibility` - the sides of a wide frame
// fade to and from black around loading screens while its centred 16:9 part stays as it
// is. With `rows` set the rows outside [keep_from, keep_to) instead: a taller frame's
// rows above and below its 16:9 band. Channels are copied raw (the presenter applies the
// frame's component mapping); the one the mapping takes alpha from is left alone.

struct FadeConstants {
  uint keep_from;  // host pixels
  uint keep_to;
  float visibility;
  uint alpha_channel;  // 0-3, or 4: none
  uint rows;           // 0: columns, 1: rows
};
ConstantBuffer<FadeConstants> fade : register(b0);
Texture2D<float4> source : register(t0);
RWTexture2D<float4> destination : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  destination.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  float4 texel = source.Load(int3(id.xy, 0));
  const uint at = fade.rows != 0 ? id.y : id.x;
  if (at < fade.keep_from || at >= fade.keep_to) {
    const float4 faded = texel * fade.visibility;
    texel = float4(fade.alpha_channel == 0 ? texel.x : faded.x,
                   fade.alpha_channel == 1 ? texel.y : faded.y,
                   fade.alpha_channel == 2 ? texel.z : faded.z,
                   fade.alpha_channel == 3 ? texel.w : faded.w);
  }
  destination[id.xy] = texel;
}
