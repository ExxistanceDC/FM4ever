// The gfx layer's value types.
//
// The layer is shaped like Direct3D 12, which the executor was written for: resource states,
// descriptor tables, root constants, copies by subresource or placed footprint. Where D3D12 has a
// numeric code (resource states, formats, topologies, query types), the gfx code is the same number,
// a canonical code as exec\pipeline_key.h already uses: the D3D12 backend passes it through, the
// Vulkan backend maps it with a table (a state to an image layout, stages and access mask; a format
// to a VkFormat).
//
// Objects are opaque handles: the backend's own objects behind them (D3D12: the native interface
// pointers themselves, so passing one costs nothing; Vulkan: its own structs). Descriptors and GPU
// addresses are 64-bit numbers the backend gave out (D3D12: heap handles and virtual addresses;
// Vulkan: places in its descriptor store, buffer device addresses).
#pragma once

#include <cstdint>

namespace renderer::gfx {

// Opaque backend objects (never defined in the layer).
struct Resource;        // a buffer or a texture
struct Pipeline;        // a graphics or compute pipeline
struct PipelineLayout;  // D3D12 root signature / Vulkan pipeline layout
struct DescriptorHeap;  // a shader-visible descriptor heap (Vulkan: the descriptor store)
struct QueryHeap;       // timestamp and occlusion queries (Vulkan: a query pool)
struct CommandPool;     // what a command list records into (D3D12 allocator / Vulkan pool)

using GpuAddress = uint64_t;
struct CpuDescriptor {
  uint64_t ptr = 0;
};
struct GpuDescriptor {
  uint64_t ptr = 0;
};

struct Rect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
};
struct Viewport {
  float x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 0;
};
// The farthest a viewport may reach (D3D12's; Vulkan's viewportBoundsRange is at least this).
constexpr int32_t kViewportBoundsMax = 32767;
struct Box {
  uint32_t left = 0, top = 0, front = 0, right = 0, bottom = 0, back = 0;
};
// A sample position in 1/16 pixel units, -8..7 (D3D12_SAMPLE_POSITION).
struct SamplePosition {
  int8_t x = 0, y = 0;
};

// Formats: the DXGI_FORMAT numbers (the canonical code; any DXGI value may be cast in).
// The typeless ones name a size class whose formats views may take; the depth-stencil ones with
// a typeless part are the plane views of a depth format (its depth or its stencil).
enum class Format : uint32_t {
  kUnknown = 0,
  kR32G32B32A32Typeless = 1,
  kR32G32B32A32Float = 2,
  kR32G32B32A32Uint = 3,
  kR16G16B16A16Typeless = 9,
  kR16G16B16A16Float = 10,
  kR16G16B16A16Unorm = 11,
  kR16G16B16A16Uint = 12,
  kR16G16B16A16Snorm = 13,
  kR32G32Typeless = 15,
  kR32G32Float = 16,
  kR32G32Uint = 17,
  kR32G8X24Typeless = 19,
  kD32FloatS8X24Uint = 20,
  kR32FloatX8X24Typeless = 21,
  kX32TypelessG8X24Uint = 22,
  kR10G10B10A2Typeless = 23,
  kR10G10B10A2Unorm = 24,
  kR10G10B10A2Uint = 25,
  kR11G11B10Float = 26,
  kR8G8B8A8Typeless = 27,
  kR8G8B8A8Unorm = 28,
  kR8G8B8A8Uint = 30,
  kR16G16Typeless = 33,
  kR16G16Float = 34,
  kR16G16Unorm = 35,
  kR16G16Uint = 36,
  kR16G16Snorm = 37,
  kR32Typeless = 39,
  kD32Float = 40,
  kR32Float = 41,
  kR32Uint = 42,
  kR24G8Typeless = 44,
  kD24UnormS8Uint = 45,
  kR24UnormX8Typeless = 46,
  kX24TypelessG8Uint = 47,
  kR8G8Unorm = 49,
  kR16Float = 54,
  kD16Unorm = 55,
  kR16Unorm = 56,
  kR16Uint = 57,
  kR8Unorm = 61,
  kBC1Unorm = 71,
  kBC2Unorm = 74,
  kBC3Unorm = 77,
  kB8G8R8A8Unorm = 87,
  kB8G8R8A8Typeless = 90,
};

// Resource states: the D3D12_RESOURCE_STATES bits.
enum class ResourceState : uint32_t {
  kCommon = 0,
  kVertexAndConstantBuffer = 0x1,
  kIndexBuffer = 0x2,
  kRenderTarget = 0x4,
  kUnorderedAccess = 0x8,
  kDepthWrite = 0x10,
  kDepthRead = 0x20,
  kNonPixelShaderResource = 0x40,
  kPixelShaderResource = 0x80,
  kIndirectArgument = 0x200,
  kPredication = 0x200,  // D3D12 shares the bit with indirect arguments
  kCopyDest = 0x400,
  kCopySource = 0x800,
  kResolveDest = 0x1000,
  kResolveSource = 0x2000,
  kAllShaderResource = 0x40 | 0x80,
  kGenericRead = 0x1 | 0x2 | 0x40 | 0x80 | 0x200 | 0x800,
};
constexpr ResourceState operator|(ResourceState a, ResourceState b) {
  return ResourceState(uint32_t(a) | uint32_t(b));
}
constexpr ResourceState operator&(ResourceState a, ResourceState b) {
  return ResourceState(uint32_t(a) & uint32_t(b));
}
constexpr ResourceState& operator|=(ResourceState& a, ResourceState b) { return a = a | b; }

// A resource barrier: a state transition of one subresource or all, or a UAV barrier (writes by
// shaders finished before later shader accesses; resource null: any resource).
enum class BarrierType : uint32_t { kTransition = 0, kUav = 2 };
constexpr uint32_t kAllSubresources = 0xFFFFFFFFu;
struct Barrier {
  BarrierType type = BarrierType::kTransition;
  Resource* resource = nullptr;
  uint32_t subresource = kAllSubresources;
  ResourceState before = ResourceState::kCommon, after = ResourceState::kCommon;

  static Barrier Transition(Resource* resource, ResourceState before, ResourceState after,
                            uint32_t subresource = kAllSubresources) {
    return {BarrierType::kTransition, resource, subresource, before, after};
  }
  static Barrier Uav(Resource* resource) { return {BarrierType::kUav, resource}; }
};

// One side of a texture copy: a texture's subresource, or a buffer laid out as one (a placed
// footprint: rows of row_pitch bytes from offset).
struct Footprint {
  Format format = Format::kUnknown;
  uint32_t width = 0, height = 0, depth = 0, row_pitch = 0;
};
struct TextureCopyLocation {
  enum class Type : uint32_t { kSubresource = 0, kPlacedFootprint = 1 };
  Resource* resource = nullptr;
  Type type = Type::kSubresource;
  uint32_t subresource = 0;  // kSubresource
  uint64_t offset = 0;       // kPlacedFootprint
  Footprint footprint;       // kPlacedFootprint
};

struct IndexBufferView {
  GpuAddress address = 0;
  uint32_t size = 0;
  Format format = Format::kUnknown;  // kR16Uint or kR32Uint
};

// D3D_PRIMITIVE_TOPOLOGY numbers.
enum class PrimitiveTopology : uint32_t {
  kUndefined = 0,
  kPointList = 1,
  kLineList = 2,
  kLineStrip = 3,
  kTriangleList = 4,
  kTriangleStrip = 5,
  kLineListAdj = 10,
};

// D3D12_QUERY_TYPE numbers.
enum class QueryType : uint32_t { kOcclusion = 0, kBinaryOcclusion = 1, kTimestamp = 2 };

// D3D12_CLEAR_FLAGS bits.
enum class ClearFlags : uint32_t { kDepth = 1, kStencil = 2, kDepthStencil = 3 };

// D3D12_PREDICATION_OP numbers: the draws are skipped when the 64-bit value is zero / not zero.
enum class PredicationOp : uint32_t { kEqualZero = 0, kNotEqualZero = 1 };

// Textures. A texture of a typeless format takes views of the formats of its size class (D3D12's
// typeless formats; Vulkan: a mutable-format image with the view formats listed).
enum class TextureDimension : uint32_t { k2D = 3, k3D = 4 };  // D3D12_RESOURCE_DIMENSION numbers
// What a texture is used as besides a copy source / destination and a shader resource (the
// D3D12_RESOURCE_FLAGS bits).
enum TextureUsage : uint32_t {
  kTextureRenderTarget = 0x1,
  kTextureDepthStencil = 0x2,
  kTextureShaderWrite = 0x4,  // unordered access
};
struct TextureDesc {
  TextureDimension dimension = TextureDimension::k2D;
  Format format = Format::kUnknown;
  uint32_t width = 1, height = 1;
  uint16_t depth_or_array_size = 1;  // 3D: depth; 2D: array slices (a cube: 6)
  uint16_t mip_levels = 1;
  uint32_t samples = 1;
  uint32_t usage = 0;  // TextureUsage bits
};
// The value a render target or depth buffer is cleared to fastest (the D3D12 optimized clear
// value; Vulkan ignores it).
struct ClearValue {
  Format format = Format::kUnknown;
  float color[4] = {};
  float depth = 0.0f;
  uint8_t stencil = 0;
};
// Where one subresource lies in a buffer for a copy (D3D12's placed footprint), and its rows.
struct SubresourceFootprint {
  uint64_t offset = 0;
  Footprint footprint;
  uint32_t rows = 0;        // rows of blocks
  uint64_t row_bytes = 0;   // the bytes of one row without its padding
};
// Textures copied to and from buffers: rows start at multiples of this, subresources at
// multiples of kTextureDataPlacement (D3D12's, which Vulkan's buffer-image copies accept).
constexpr uint32_t kTextureDataPitch = 256;
constexpr uint32_t kTextureDataPlacement = 512;

// Descriptor heaps (D3D12_DESCRIPTOR_HEAP_TYPE numbers). Shader-visible ones hold the tables draws
// and dispatches bind; CPU-only ones the views made once and copied into those (and every render
// target and depth view). Vulkan keeps the views in its own store and builds the tables as push
// descriptors from it.
enum class DescriptorHeapType : uint32_t { kViews = 0, kSamplers = 1, kRenderTargets = 2, kDepthStencils = 3 };

// A view of a buffer or a texture: shader resource, unordered access, render target or depth
// stencil view (one description for all four; each takes the fields its kind has).
enum class ViewDimension : uint8_t {
  kBuffer, kTexture2D, kTexture2DArray, kTexture2DMS, kTexture3D, kTextureCube
};
// The component mapping of a shader resource view: D3D12's encoding (3 bits per component, the
// source 0-3 or 4 = 0, 5 = 1, bit 12 always set).
constexpr uint32_t kMappingAlwaysSet = 1u << 12;
constexpr uint32_t kDefaultMapping = 0 | (1 << 3) | (2 << 6) | (3 << 9) | kMappingAlwaysSet;
constexpr uint32_t kMappingZero = 4 | (4 << 3) | (4 << 6) | (4 << 9) | kMappingAlwaysSet;
constexpr uint32_t kMappingOne = 5;  // a component's source: 1
// Where a component of a mapping comes from (0-3 a channel, 4 zero, kMappingOne one).
constexpr uint32_t MappingSource(uint32_t mapping, uint32_t component) {
  return (mapping >> (3 * component)) & 7;
}
// The largest width or height of a 2D texture (D3D12's; Vulkan guarantees 4096, the GPUs FM4ever
// runs on 16384 or more).
constexpr uint32_t kMaxTextureDimension = 16384;
struct ViewDesc {
  Format format = Format::kUnknown;
  ViewDimension dimension = ViewDimension::kTexture2D;
  bool raw = false;                // buffer: 32-bit words, byte-addressed (format R32 typeless)
  uint32_t mapping = kDefaultMapping;  // shader resource views
  // Textures: the first (most detailed) mip and, for shader resource views, how many; the first
  // array slice and how many (arrays).
  uint32_t first_mip = 0, mip_levels = 0;
  uint32_t first_slice = 0, slices = 0;
  uint32_t plane = 0;  // single-sampled 2D shader resource views: the plane (1: a depth format's stencil)
  // Buffers: elements of the format's size (or `stride` bytes; raw: 4 bytes).
  uint64_t first_element = 0;
  uint32_t elements = 0, stride = 0;
};

// A sampler: D3D12_SAMPLER_DESC's fields and numbers (filter, address modes, comparison).
struct SamplerDesc {
  uint32_t filter = 0;
  uint32_t address_u = 1, address_v = 1, address_w = 1;  // 1: wrap
  float mip_lod_bias = 0.0f;
  uint32_t max_anisotropy = 0;
  uint32_t comparison = 0;
  float border_color[4] = {};
  float min_lod = 0.0f, max_lod = 0.0f;
};
// Filters, address modes and the comparison the code names; the largest float (an open LOD range).
constexpr uint32_t kFilterPoint = 0, kFilterLinear = 0x15;  // min, mag and mip alike
constexpr uint32_t kAddressClamp = 3;
constexpr uint32_t kComparisonNever = 1;
constexpr float kFloat32Max = 3.402823466e+38f;
// Constant buffers start at multiples of this many bytes (D3D12's; Vulkan's
// minUniformBufferOffsetAlignment is at most 256).
constexpr uint32_t kConstantBufferAlignment = 256;

}  // namespace renderer::gfx
