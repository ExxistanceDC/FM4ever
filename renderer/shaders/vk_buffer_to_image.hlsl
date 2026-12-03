// Buffer-to-image copies on the Vulkan backend (vulkan\sink.cpp, SPIR-V only):
// on NVIDIA vkCmdCopyBufferToImage moves 137 GB/s where D3D12's
// CopyTextureRegion moves 1200 (RTX 5080), and the guest texture loads are such
// copies. A copy into an image the backend made shader-writable is this dispatch
// instead: one texel (a compressed image: one block) a thread, read from D3D12's
// placed footprint, written through a view of the image in the unsigned integer
// format of the texel's size. TEXEL_BYTES: 1, 2, 4, 8 or 16. VOLUME: 0 a view of
// one layer of a 2D image (a 2D array of one layer), 1 a 3D image's mip.

struct Constants {
  uint offset;       // bytes into the buffer of the region's first texel
  uint row_pitch;    // bytes from one row of texels (blocks) to the next
  uint slice_pitch;  // bytes from one slice to the next (3D)
  uint width, height, depth;  // the region in texels (blocks)
  uint x, y, z;               // where it goes in the image
};
[[vk::push_constant]] Constants c;

[[vk::binding(0, 0)]] ByteAddressBuffer source;

#if TEXEL_BYTES == 1
#define FORMAT "r8ui"
#define TEXEL uint
#elif TEXEL_BYTES == 2
#define FORMAT "r16ui"
#define TEXEL uint
#elif TEXEL_BYTES == 4
#define FORMAT "r32ui"
#define TEXEL uint
#elif TEXEL_BYTES == 8
#define FORMAT "rg32ui"
#define TEXEL uint2
#else
#define FORMAT "rgba32ui"
#define TEXEL uint4
#endif

#if VOLUME
[[vk::binding(1, 0)]] [[vk::image_format(FORMAT)]] RWTexture3D<TEXEL> dest;
#else
[[vk::binding(1, 0)]] [[vk::image_format(FORMAT)]] RWTexture2DArray<TEXEL> dest;
#endif

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= c.width || id.y >= c.height) return;
  uint address = c.offset + id.z * c.slice_pitch + id.y * c.row_pitch + id.x * TEXEL_BYTES;
#if TEXEL_BYTES == 1
  TEXEL value = (source.Load(address & ~3u) >> ((address & 3u) * 8u)) & 0xFFu;
#elif TEXEL_BYTES == 2
  TEXEL value = (source.Load(address & ~3u) >> ((address & 2u) * 8u)) & 0xFFFFu;
#elif TEXEL_BYTES == 4
  TEXEL value = source.Load(address);
#elif TEXEL_BYTES == 8
  TEXEL value = source.Load2(address);
#else
  TEXEL value = source.Load4(address);
#endif
#if VOLUME
  dest[uint3(c.x + id.x, c.y + id.y, c.z + id.z)] = value;
#else
  dest[uint3(c.x + id.x, c.y + id.y, 0)] = value;
#endif
}
