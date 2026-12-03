// The D3D12 backend's side of the gfx layer's types (gfx\types.h): the opaque objects are the
// native interface pointers themselves, the descriptors and GPU addresses the native numbers, so a
// conversion costs nothing. ToGfx goes into the layer, Native back out (the backend, and the escape
// hatch for vendor interop: the upscalers keep the native objects).
#pragma once

#include <bit>
#include <cstddef>

#include <d3d12.h>
#include <wrl/client.h>

#include "gfx/pipeline.h"
#include "gfx/ref.h"
#include "gfx/types.h"

namespace renderer::d3d12 {

inline gfx::Resource* ToGfx(ID3D12Resource* r) { return reinterpret_cast<gfx::Resource*>(r); }
inline gfx::Pipeline* ToGfx(ID3D12PipelineState* p) { return reinterpret_cast<gfx::Pipeline*>(p); }
inline gfx::PipelineLayout* ToGfx(ID3D12RootSignature* r) {
  return reinterpret_cast<gfx::PipelineLayout*>(r);
}
inline gfx::DescriptorHeap* ToGfx(ID3D12DescriptorHeap* h) {
  return reinterpret_cast<gfx::DescriptorHeap*>(h);
}
inline gfx::QueryHeap* ToGfx(ID3D12QueryHeap* h) { return reinterpret_cast<gfx::QueryHeap*>(h); }
inline gfx::CommandPool* ToGfx(ID3D12CommandAllocator* a) {
  return reinterpret_cast<gfx::CommandPool*>(a);
}
inline gfx::CpuDescriptor ToGfx(D3D12_CPU_DESCRIPTOR_HANDLE h) { return {uint64_t(h.ptr)}; }
inline gfx::GpuDescriptor ToGfx(D3D12_GPU_DESCRIPTOR_HANDLE h) { return {h.ptr}; }
inline gfx::Format ToGfx(DXGI_FORMAT f) { return gfx::Format(f); }
inline gfx::ResourceState ToGfx(D3D12_RESOURCE_STATES s) { return gfx::ResourceState(s); }
inline gfx::Rect ToGfx(const D3D12_RECT& r) {
  return {int32_t(r.left), int32_t(r.top), int32_t(r.right), int32_t(r.bottom)};
}

inline ID3D12Resource* Native(gfx::Resource* r) { return reinterpret_cast<ID3D12Resource*>(r); }
inline ID3D12PipelineState* Native(gfx::Pipeline* p) {
  return reinterpret_cast<ID3D12PipelineState*>(p);
}
inline ID3D12RootSignature* Native(gfx::PipelineLayout* r) {
  return reinterpret_cast<ID3D12RootSignature*>(r);
}
inline ID3D12DescriptorHeap* Native(gfx::DescriptorHeap* h) {
  return reinterpret_cast<ID3D12DescriptorHeap*>(h);
}
inline ID3D12QueryHeap* Native(gfx::QueryHeap* h) { return reinterpret_cast<ID3D12QueryHeap*>(h); }
inline ID3D12CommandAllocator* Native(gfx::CommandPool* a) {
  return reinterpret_cast<ID3D12CommandAllocator*>(a);
}
inline D3D12_CPU_DESCRIPTOR_HANDLE Native(gfx::CpuDescriptor d) { return {SIZE_T(d.ptr)}; }
inline D3D12_GPU_DESCRIPTOR_HANDLE Native(gfx::GpuDescriptor d) { return {d.ptr}; }
inline DXGI_FORMAT Native(gfx::Format f) { return DXGI_FORMAT(f); }
inline D3D12_RESOURCE_STATES Native(gfx::ResourceState s) { return D3D12_RESOURCE_STATES(s); }
inline D3D12_RECT Native(const gfx::Rect& r) { return {r.left, r.top, r.right, r.bottom}; }

// The layer's structs that have the native layout (checked here), passed through as they are.
static_assert(sizeof(gfx::Rect) == sizeof(D3D12_RECT) && offsetof(D3D12_RECT, bottom) == 12);
static_assert(sizeof(gfx::Viewport) == sizeof(D3D12_VIEWPORT) &&
              offsetof(D3D12_VIEWPORT, MaxDepth) == offsetof(gfx::Viewport, max_depth));
static_assert(sizeof(gfx::Box) == sizeof(D3D12_BOX) && offsetof(D3D12_BOX, back) == 20);
static_assert(sizeof(gfx::SamplePosition) == sizeof(D3D12_SAMPLE_POSITION));
static_assert(sizeof(gfx::CpuDescriptor) == sizeof(D3D12_CPU_DESCRIPTOR_HANDLE));
static_assert(sizeof(gfx::GpuDescriptor) == sizeof(D3D12_GPU_DESCRIPTOR_HANDLE));
inline const D3D12_RECT* Native(const gfx::Rect* r) { return reinterpret_cast<const D3D12_RECT*>(r); }
inline const D3D12_VIEWPORT* Native(const gfx::Viewport* v) {
  return reinterpret_cast<const D3D12_VIEWPORT*>(v);
}
inline const D3D12_BOX* Native(const gfx::Box* b) { return reinterpret_cast<const D3D12_BOX*>(b); }
inline const D3D12_CPU_DESCRIPTOR_HANDLE* Native(const gfx::CpuDescriptor* d) {
  return reinterpret_cast<const D3D12_CPU_DESCRIPTOR_HANDLE*>(d);
}
inline const gfx::Rect* ToGfx(const D3D12_RECT* r) { return reinterpret_cast<const gfx::Rect*>(r); }
inline const gfx::Viewport* ToGfx(const D3D12_VIEWPORT* v) {
  return reinterpret_cast<const gfx::Viewport*>(v);
}
inline const gfx::Box* ToGfx(const D3D12_BOX* b) { return reinterpret_cast<const gfx::Box*>(b); }
inline const gfx::CpuDescriptor* ToGfx(const D3D12_CPU_DESCRIPTOR_HANDLE* d) {
  return reinterpret_cast<const gfx::CpuDescriptor*>(d);
}

static_assert(sizeof(gfx::SamplerDesc) == sizeof(D3D12_SAMPLER_DESC) &&
              offsetof(D3D12_SAMPLER_DESC, MaxLOD) == offsetof(gfx::SamplerDesc, max_lod) &&
              offsetof(D3D12_SAMPLER_DESC, BorderColor) == offsetof(gfx::SamplerDesc, border_color));
inline const D3D12_SAMPLER_DESC* Native(const gfx::SamplerDesc* s) {
  return reinterpret_cast<const D3D12_SAMPLER_DESC*>(s);
}
inline gfx::SamplerDesc ToGfx(const D3D12_SAMPLER_DESC& s) { return std::bit_cast<gfx::SamplerDesc>(s); }

inline D3D12_RESOURCE_DESC Native(const gfx::TextureDesc& d) {
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION(d.dimension);
  desc.Width = d.width;
  desc.Height = d.height;
  desc.DepthOrArraySize = d.depth_or_array_size;
  desc.MipLevels = d.mip_levels;
  desc.Format = Native(d.format);
  desc.SampleDesc.Count = d.samples;
  desc.Flags = D3D12_RESOURCE_FLAGS(d.usage);
  return desc;
}
inline gfx::TextureDesc ToGfx(const D3D12_RESOURCE_DESC& d) {
  gfx::TextureDesc desc;
  desc.dimension = gfx::TextureDimension(d.Dimension);
  desc.width = uint32_t(d.Width);
  desc.height = d.Height;
  desc.depth_or_array_size = d.DepthOrArraySize;
  desc.mip_levels = d.MipLevels;
  desc.format = ToGfx(d.Format);
  desc.samples = d.SampleDesc.Count;
  desc.usage = uint32_t(d.Flags) & (gfx::kTextureRenderTarget | gfx::kTextureDepthStencil |
                                    gfx::kTextureShaderWrite);
  return desc;
}
inline D3D12_PLACED_SUBRESOURCE_FOOTPRINT Native(const gfx::SubresourceFootprint& f) {
  return {f.offset,
          {Native(f.footprint.format), f.footprint.width, f.footprint.height, f.footprint.depth,
           f.footprint.row_pitch}};
}

// The layer's codes are the native numbers (gfx\types.h, gfx\pipeline.h).
#define FM4_SAME(a, b) static_assert(uint32_t(a) == uint32_t(b))
FM4_SAME(gfx::Format::kR32G32B32A32Typeless, DXGI_FORMAT_R32G32B32A32_TYPELESS);
FM4_SAME(gfx::Format::kR32G32B32A32Uint, DXGI_FORMAT_R32G32B32A32_UINT);
FM4_SAME(gfx::Format::kR16G16B16A16Typeless, DXGI_FORMAT_R16G16B16A16_TYPELESS);
FM4_SAME(gfx::Format::kR16G16B16A16Snorm, DXGI_FORMAT_R16G16B16A16_SNORM);
FM4_SAME(gfx::Format::kR32G32Typeless, DXGI_FORMAT_R32G32_TYPELESS);
FM4_SAME(gfx::Format::kR32G32Uint, DXGI_FORMAT_R32G32_UINT);
FM4_SAME(gfx::Format::kR32G8X24Typeless, DXGI_FORMAT_R32G8X24_TYPELESS);
FM4_SAME(gfx::Format::kD32FloatS8X24Uint, DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
FM4_SAME(gfx::Format::kR32FloatX8X24Typeless, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
FM4_SAME(gfx::Format::kX32TypelessG8X24Uint, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT);
FM4_SAME(gfx::Format::kR10G10B10A2Typeless, DXGI_FORMAT_R10G10B10A2_TYPELESS);
FM4_SAME(gfx::Format::kR11G11B10Float, DXGI_FORMAT_R11G11B10_FLOAT);
FM4_SAME(gfx::Format::kR8G8B8A8Typeless, DXGI_FORMAT_R8G8B8A8_TYPELESS);
FM4_SAME(gfx::Format::kR16G16Typeless, DXGI_FORMAT_R16G16_TYPELESS);
FM4_SAME(gfx::Format::kR16G16Snorm, DXGI_FORMAT_R16G16_SNORM);
FM4_SAME(gfx::Format::kR32Typeless, DXGI_FORMAT_R32_TYPELESS);
FM4_SAME(gfx::Format::kR24G8Typeless, DXGI_FORMAT_R24G8_TYPELESS);
FM4_SAME(gfx::Format::kD24UnormS8Uint, DXGI_FORMAT_D24_UNORM_S8_UINT);
FM4_SAME(gfx::Format::kR24UnormX8Typeless, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
FM4_SAME(gfx::Format::kX24TypelessG8Uint, DXGI_FORMAT_X24_TYPELESS_G8_UINT);
FM4_SAME(gfx::Format::kB8G8R8A8Unorm, DXGI_FORMAT_B8G8R8A8_UNORM);
FM4_SAME(gfx::Format::kB8G8R8A8Typeless, DXGI_FORMAT_B8G8R8A8_TYPELESS);
FM4_SAME(gfx::kMappingOne, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
FM4_SAME(gfx::kMappingAlwaysSet, D3D12_SHADER_COMPONENT_MAPPING_ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES);
FM4_SAME(gfx::kDefaultMapping, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING);
FM4_SAME(gfx::kMaxTextureDimension, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
FM4_SAME(gfx::kFilterLinear, D3D12_FILTER_MIN_MAG_MIP_LINEAR);
FM4_SAME(gfx::kFilterPoint, D3D12_FILTER_MIN_MAG_MIP_POINT);
FM4_SAME(gfx::kAddressClamp, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
FM4_SAME(gfx::kConstantBufferAlignment, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
static_assert(gfx::kFloat32Max == D3D12_FLOAT32_MAX);
FM4_SAME(gfx::kViewportBoundsMax, D3D12_VIEWPORT_BOUNDS_MAX);
FM4_SAME(gfx::Format::kBC3Unorm, DXGI_FORMAT_BC3_UNORM);
FM4_SAME(gfx::Format::kD16Unorm, DXGI_FORMAT_D16_UNORM);
FM4_SAME(gfx::Format::kR16Unorm, DXGI_FORMAT_R16_UNORM);
FM4_SAME(gfx::kFillSolid, D3D12_FILL_MODE_SOLID);
FM4_SAME(gfx::kCullBack, D3D12_CULL_MODE_BACK);
FM4_SAME(gfx::kCompareNever, D3D12_COMPARISON_FUNC_NEVER);
FM4_SAME(gfx::kCompareAlways, D3D12_COMPARISON_FUNC_ALWAYS);
FM4_SAME(gfx::kStencilReplace, D3D12_STENCIL_OP_REPLACE);
FM4_SAME(gfx::kBlendInvDestAlpha, D3D12_BLEND_INV_DEST_ALPHA);
FM4_SAME(gfx::kBlendOpAdd, D3D12_BLEND_OP_ADD);
FM4_SAME(gfx::kWriteAll, D3D12_COLOR_WRITE_ENABLE_ALL);
#undef FM4_SAME

}  // namespace renderer::d3d12
