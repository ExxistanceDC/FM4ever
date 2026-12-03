// The frame to present brought to its shape (Executor::ResampleToShape): at unequal resolution
// scales the frame has whole-number columns per guest column, not the columns of its shape, and this
// copies it to the shape's width at the same height. Catmull-Rom across, the kernel widened by how
// much the frame shrinks (a 16:9 frame from 3840 columns to 2560); the result stays within the taps
// that weigh in, so a hard edge (HUD text) does not ring. Channels are filtered raw (the presenter
// applies the frame's component mapping).

struct ResampleConstants {
  float source_step;   // source columns per column of the copy
  float kernel_scale;  // source columns per kernel unit (at least 1)
  int source_width;
  uint pad;
};
ConstantBuffer<ResampleConstants> resample : register(b0);
Texture2D<float4> source : register(t0);
RWTexture2D<float4> destination : register(u0);

float CatmullRom(float t) {
  t = abs(t);
  return t < 1.0f ? ((1.5f * t - 2.5f) * t * t + 1.0f)
                  : (((-0.5f * t + 2.5f) * t - 4.0f) * t + 2.0f);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  destination.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const float centre = (float(id.x) + 0.5f) * resample.source_step;
  const int first = int(ceil(centre - 0.5f - 2.0f * resample.kernel_scale));
  const int last = int(floor(centre - 0.5f + 2.0f * resample.kernel_scale));
  float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
  float4 smallest = float4(1e30f, 1e30f, 1e30f, 1e30f);
  float4 largest = -smallest;
  float weights = 0.0f;
  for (int column = first; column <= last; ++column) {
    const float t = (float(column) + 0.5f - centre) / resample.kernel_scale;
    if (abs(t) >= 2.0f) continue;
    const float weight = CatmullRom(t);
    const float4 texel = source.Load(int3(clamp(column, 0, resample.source_width - 1), id.y, 0));
    sum += texel * weight;
    weights += weight;
    if (weight > 0.0f) {
      smallest = min(smallest, texel);
      largest = max(largest, texel);
    }
  }
  destination[id.xy] = clamp(sum / weights, smallest, largest);
}
