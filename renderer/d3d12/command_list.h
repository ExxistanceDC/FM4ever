// The D3D12 backend of the command list (gfx\command_list.h): ListSink
// records each gfx call into an ID3D12GraphicsCommandList and submits it to the queue. The
// recorder in front of it (direct or deferred) is gfx::CommandList, the same for every API.
#pragma once

#include <memory>

#include <d3d12.h>
#include <wrl/client.h>

#include "d3d12/native.h"
#include "gfx/command_list.h"

namespace renderer::d3d12 {

using gfx::GpuPass;
using gfx::GpuPassName;
using gfx::GpuPassScope;
using gfx::GpuProfiler;

class ListSink final : public gfx::CommandSink {
 public:
  // `list`: the real command list (closed), `queue` and `fence` for submissions.
  ListSink(ID3D12GraphicsCommandList* list, ID3D12CommandQueue* queue, ID3D12Fence* fence);

  ID3D12GraphicsCommandList* list() const { return list_.Get(); }

  bool Begin(gfx::CommandPool* pool) override;
  bool Submit(uint64_t fence_value) override;

  void ResourceBarrier(uint32_t count, const gfx::Barrier* barriers) override;
  void SetDescriptorHeaps(uint32_t count, gfx::DescriptorHeap* const* heaps) override;
  void SetPipelineState(gfx::Pipeline* pipeline) override;
  void SetComputeRootSignature(gfx::PipelineLayout* layout) override;
  void SetGraphicsRootSignature(gfx::PipelineLayout* layout) override;
  void SetComputeRootDescriptorTable(uint32_t index, gfx::GpuDescriptor table) override;
  void SetGraphicsRootDescriptorTable(uint32_t index, gfx::GpuDescriptor table) override;
  void SetComputeRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                    uint32_t offset) override;
  void SetGraphicsRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                     uint32_t offset) override;
  void SetGraphicsRootConstantBufferView(uint32_t index, gfx::GpuAddress address) override;
  void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
  void DrawInstanced(uint32_t vertices, uint32_t instances, uint32_t first_vertex,
                     uint32_t first_instance) override;
  void DrawIndexedInstanced(uint32_t indices, uint32_t instances, uint32_t first_index,
                            int32_t base_vertex, uint32_t first_instance) override;
  void CopyBufferRegion(gfx::Resource* dest, uint64_t dest_offset, gfx::Resource* source,
                        uint64_t source_offset, uint64_t bytes) override;
  void CopyTextureRegion(const gfx::TextureCopyLocation& dest, uint32_t x, uint32_t y, uint32_t z,
                         const gfx::TextureCopyLocation& source, const gfx::Box* box) override;
  void IASetPrimitiveTopology(gfx::PrimitiveTopology topology) override;
  void IASetIndexBuffer(const gfx::IndexBufferView* view) override;
  void RSSetViewports(uint32_t count, const gfx::Viewport* viewports) override;
  void RSSetScissorRects(uint32_t count, const gfx::Rect* rects) override;
  void OMSetRenderTargets(uint32_t count, const gfx::CpuDescriptor* rtvs, bool single,
                          const gfx::CpuDescriptor* dsv) override;
  void OMSetStencilRef(uint32_t ref) override;
  void OMSetBlendFactor(const float factor[4]) override;
  void ClearDepthStencilView(gfx::CpuDescriptor dsv, gfx::ClearFlags flags, float depth,
                             uint8_t stencil, uint32_t rect_count, const gfx::Rect* rects) override;
  void ClearRenderTargetView(gfx::CpuDescriptor rtv, const float color[4], uint32_t rect_count,
                             const gfx::Rect* rects) override;
  void ClearUnorderedAccessViewUint(gfx::GpuDescriptor gpu, gfx::CpuDescriptor cpu,
                                    gfx::Resource* resource, const uint32_t values[4],
                                    uint32_t rect_count, const gfx::Rect* rects) override;
  void BeginQuery(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t index) override;
  void EndQuery(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t index) override;
  void ResolveQueryData(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t start, uint32_t count,
                        gfx::Resource* dest, uint64_t dest_offset) override;
  void SetPredication(gfx::Resource* buffer, uint64_t offset, gfx::PredicationOp op) override;
  void SetSamplePositions(uint32_t samples_per_pixel, uint32_t pixels,
                          const gfx::SamplePosition* positions) override;

 private:
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list_;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList1> list1_;
  ID3D12CommandQueue* queue_;
  ID3D12Fence* fence_;
};

// The native command list behind a sink of this backend (CommandList::External: the vendor SDKs).
inline ID3D12GraphicsCommandList* NativeList(gfx::CommandSink& sink) {
  return static_cast<ListSink&>(sink).list();
}

}  // namespace renderer::d3d12
