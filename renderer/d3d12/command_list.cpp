#include "d3d12/command_list.h"

#include <vector>

namespace renderer::d3d12 {

namespace {

// A small array of converted values on the stack, on the heap past N.
template <typename T, size_t N = 16>
class Converted {
 public:
  explicit Converted(uint32_t count) : data_(count <= N ? local_ : (heap_.resize(count), heap_.data())) {}
  T& operator[](size_t i) { return data_[i]; }
  T* data() { return data_; }

 private:
  T local_[N];
  std::vector<T> heap_;
  T* data_;
};

D3D12_TEXTURE_COPY_LOCATION Native(const gfx::TextureCopyLocation& l) {
  D3D12_TEXTURE_COPY_LOCATION n = {};
  n.pResource = d3d12::Native(l.resource);
  n.Type = D3D12_TEXTURE_COPY_TYPE(l.type);
  if (l.type == gfx::TextureCopyLocation::Type::kSubresource) {
    n.SubresourceIndex = l.subresource;
  } else {
    n.PlacedFootprint.Offset = l.offset;
    n.PlacedFootprint.Footprint = {DXGI_FORMAT(l.footprint.format), l.footprint.width,
                                   l.footprint.height, l.footprint.depth, l.footprint.row_pitch};
  }
  return n;
}

}  // namespace

ListSink::ListSink(ID3D12GraphicsCommandList* list, ID3D12CommandQueue* queue, ID3D12Fence* fence)
    : list_(list), queue_(queue), fence_(fence) {
  list_.As(&list1_);
}

bool ListSink::Begin(gfx::CommandPool* pool) {
  ID3D12CommandAllocator* allocator = Native(pool);
  return SUCCEEDED(allocator->Reset()) && SUCCEEDED(list_->Reset(allocator, nullptr));
}

bool ListSink::Submit(uint64_t fence_value) {
  if (FAILED(list_->Close())) return false;
  ID3D12CommandList* lists[] = {list_.Get()};
  queue_->ExecuteCommandLists(1, lists);
  return SUCCEEDED(queue_->Signal(fence_, fence_value));
}

void ListSink::ResourceBarrier(uint32_t count, const gfx::Barrier* barriers) {
  Converted<D3D12_RESOURCE_BARRIER> native(count);
  for (uint32_t i = 0; i < count; ++i) {
    const gfx::Barrier& b = barriers[i];
    D3D12_RESOURCE_BARRIER& n = native[i];
    n = {};
    if (b.type == gfx::BarrierType::kUav) {
      n.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
      n.UAV.pResource = Native(b.resource);
    } else {
      n.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      n.Transition.pResource = Native(b.resource);
      n.Transition.Subresource = b.subresource;
      n.Transition.StateBefore = Native(b.before);
      n.Transition.StateAfter = Native(b.after);
    }
  }
  list_->ResourceBarrier(count, native.data());
}

void ListSink::SetDescriptorHeaps(uint32_t count, gfx::DescriptorHeap* const* heaps) {
  Converted<ID3D12DescriptorHeap*, 4> native(count);
  for (uint32_t i = 0; i < count; ++i) native[i] = Native(heaps[i]);
  list_->SetDescriptorHeaps(count, native.data());
}

void ListSink::SetPipelineState(gfx::Pipeline* pipeline) { list_->SetPipelineState(Native(pipeline)); }

void ListSink::SetComputeRootSignature(gfx::PipelineLayout* layout) {
  list_->SetComputeRootSignature(Native(layout));
}

void ListSink::SetGraphicsRootSignature(gfx::PipelineLayout* layout) {
  list_->SetGraphicsRootSignature(Native(layout));
}

void ListSink::SetComputeRootDescriptorTable(uint32_t index, gfx::GpuDescriptor table) {
  list_->SetComputeRootDescriptorTable(index, Native(table));
}

void ListSink::SetGraphicsRootDescriptorTable(uint32_t index, gfx::GpuDescriptor table) {
  list_->SetGraphicsRootDescriptorTable(index, Native(table));
}

void ListSink::SetComputeRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                            uint32_t offset) {
  list_->SetComputeRoot32BitConstants(index, count, data, offset);
}

void ListSink::SetGraphicsRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                             uint32_t offset) {
  list_->SetGraphicsRoot32BitConstants(index, count, data, offset);
}

void ListSink::SetGraphicsRootConstantBufferView(uint32_t index, gfx::GpuAddress address) {
  list_->SetGraphicsRootConstantBufferView(index, address);
}

void ListSink::Dispatch(uint32_t x, uint32_t y, uint32_t z) { list_->Dispatch(x, y, z); }

void ListSink::DrawInstanced(uint32_t vertices, uint32_t instances, uint32_t first_vertex,
                             uint32_t first_instance) {
  list_->DrawInstanced(vertices, instances, first_vertex, first_instance);
}

void ListSink::DrawIndexedInstanced(uint32_t indices, uint32_t instances, uint32_t first_index,
                                    int32_t base_vertex, uint32_t first_instance) {
  list_->DrawIndexedInstanced(indices, instances, first_index, base_vertex, first_instance);
}

void ListSink::CopyBufferRegion(gfx::Resource* dest, uint64_t dest_offset, gfx::Resource* source,
                                uint64_t source_offset, uint64_t bytes) {
  list_->CopyBufferRegion(Native(dest), dest_offset, Native(source), source_offset, bytes);
}

void ListSink::CopyTextureRegion(const gfx::TextureCopyLocation& dest, uint32_t x, uint32_t y,
                                 uint32_t z, const gfx::TextureCopyLocation& source,
                                 const gfx::Box* box) {
  const D3D12_TEXTURE_COPY_LOCATION d = Native(dest), s = Native(source);
  list_->CopyTextureRegion(&d, x, y, z, &s, d3d12::Native(box));
}

void ListSink::IASetPrimitiveTopology(gfx::PrimitiveTopology topology) {
  list_->IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY(topology));
}

void ListSink::IASetIndexBuffer(const gfx::IndexBufferView* view) {
  if (!view) return list_->IASetIndexBuffer(nullptr);
  const D3D12_INDEX_BUFFER_VIEW v = {view->address, view->size, Native(view->format)};
  list_->IASetIndexBuffer(&v);
}

void ListSink::RSSetViewports(uint32_t count, const gfx::Viewport* viewports) {
  list_->RSSetViewports(count, Native(viewports));
}

void ListSink::RSSetScissorRects(uint32_t count, const gfx::Rect* rects) {
  list_->RSSetScissorRects(count, Native(rects));
}

void ListSink::OMSetRenderTargets(uint32_t count, const gfx::CpuDescriptor* rtvs, bool single,
                                  const gfx::CpuDescriptor* dsv) {
  list_->OMSetRenderTargets(count, Native(rtvs), single ? TRUE : FALSE, Native(dsv));
}

void ListSink::OMSetStencilRef(uint32_t ref) { list_->OMSetStencilRef(ref); }

void ListSink::OMSetBlendFactor(const float factor[4]) { list_->OMSetBlendFactor(factor); }

void ListSink::ClearDepthStencilView(gfx::CpuDescriptor dsv, gfx::ClearFlags flags, float depth,
                                     uint8_t stencil, uint32_t rect_count, const gfx::Rect* rects) {
  list_->ClearDepthStencilView(Native(dsv), D3D12_CLEAR_FLAGS(flags), depth, stencil, rect_count,
                               Native(rects));
}

void ListSink::ClearRenderTargetView(gfx::CpuDescriptor rtv, const float color[4],
                                     uint32_t rect_count, const gfx::Rect* rects) {
  list_->ClearRenderTargetView(Native(rtv), color, rect_count, Native(rects));
}

void ListSink::ClearUnorderedAccessViewUint(gfx::GpuDescriptor gpu, gfx::CpuDescriptor cpu,
                                            gfx::Resource* resource, const uint32_t values[4],
                                            uint32_t rect_count, const gfx::Rect* rects) {
  list_->ClearUnorderedAccessViewUint(Native(gpu), Native(cpu), Native(resource), values, rect_count,
                                      Native(rects));
}

void ListSink::BeginQuery(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t index) {
  list_->BeginQuery(Native(heap), D3D12_QUERY_TYPE(type), index);
}

void ListSink::EndQuery(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t index) {
  list_->EndQuery(Native(heap), D3D12_QUERY_TYPE(type), index);
}

void ListSink::ResolveQueryData(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t start,
                                uint32_t count, gfx::Resource* dest, uint64_t dest_offset) {
  list_->ResolveQueryData(Native(heap), D3D12_QUERY_TYPE(type), start, count, Native(dest), dest_offset);
}

void ListSink::SetPredication(gfx::Resource* buffer, uint64_t offset, gfx::PredicationOp op) {
  list_->SetPredication(Native(buffer), offset, D3D12_PREDICATION_OP(op));
}

void ListSink::SetSamplePositions(uint32_t samples_per_pixel, uint32_t pixels,
                                  const gfx::SamplePosition* positions) {
  if (!list1_) return;
  list1_->SetSamplePositions(
      samples_per_pixel, pixels,
      const_cast<D3D12_SAMPLE_POSITION*>(reinterpret_cast<const D3D12_SAMPLE_POSITION*>(positions)));
}

}  // namespace renderer::d3d12
