// vulkan::Sink: gfx::CommandSink's calls (D3D12's command list, gfx\command_list.h) recorded into
// a VkCommandBuffer (device.h has the mapping). D3D12's binding model is kept
// as state here - the root tables, constant buffer views and constants, the render target views
// - and turned into Vulkan at each draw and dispatch: one descriptor set from the records the
// tables point at (made once per contents in a command buffer; the constant buffers dynamic),
// and dynamic rendering begun for the views the pipeline renders to. Copies from buffers into
// the images made for it are a compute dispatch of the backend's own (CopyByShader).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/logging.h>
#include <xxhash.h>

#include "vulkan/device.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV
#include "vulkan/formats.h"

namespace renderer::vulkan {

namespace {

// FM4_VULKAN_TRACE=<file> (testing): a timestamp after every command the sink records, the queue
// waited for after each submission, and the GPU time each command added to the timeline summed
// per kind of command and pipeline; every 100 submissions the table is appended to <file>. The
// waits change the frame's timing: for finding where the time goes, not for measuring it. The
// second column: draws and dispatches their pipeline (Pipeline::trace_key), barriers their source
// stages << 32 | destination stages, buffer-to-image copies the format << 32 | width (the top bit:
// the copy shader's), the ends of rendering why (1 a barrier, 2 a dispatch, 3 a copy, 4 a clear,
// 5 a query, 6 other attachments, 7 the submission, 8 a timestamp), queries 0 an occlusion end,
// 1 a timestamp, 2 an occlusion begin.
enum class TraceKind : uint8_t {
  kStart, kBarrier, kDispatch, kDraw, kCopyBuffer, kCopyBufferToImage, kCopyImageToBuffer, kCopyImage,
  kClearRtv, kClearDsv, kClearUav, kBeginRendering, kEndRendering, kQuery, kCount
};
const char* const kTraceNames[] = {"start", "barrier", "dispatch", "draw", "copy buffer", "copy buffer->image",
                                   "copy image->buffer", "copy image", "clear rtv", "clear dsv", "clear uav",
                                   "begin rendering", "end rendering", "query"};
const char* TracePath() {
  static const char* path = FM4_TEST_ENV("FM4_VULKAN_TRACE");
  return path && *path ? path : nullptr;
}
struct TraceTotals {
  std::mutex mutex;
  struct Entry {
    uint64_t count = 0;
    uint64_t ticks = 0;
  };
  std::map<std::pair<uint32_t, uint64_t>, Entry> entries;  // (kind, pipeline or stages) -> totals
  uint64_t submissions = 0;
};
TraceTotals& Totals() {
  static TraceTotals totals;
  return totals;
}

constexpr uint32_t kMaxRootParameters = 32;
constexpr uint32_t kMaxRootConstants = 64;
constexpr uint64_t kConstantChunkBytes = 1ull << 20;
constexpr uint32_t kSetsPerPool = 4096;

VkPrimitiveTopology Topology(gfx::PrimitiveTopology t) {
  switch (t) {
    case gfx::PrimitiveTopology::kPointList: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case gfx::PrimitiveTopology::kLineList: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case gfx::PrimitiveTopology::kLineStrip: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case gfx::PrimitiveTopology::kTriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case gfx::PrimitiveTopology::kLineListAdj: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  }
}
bool IsStrip(gfx::PrimitiveTopology t) {
  return t == gfx::PrimitiveTopology::kLineStrip || t == gfx::PrimitiveTopology::kTriangleStrip;
}

// A subresource index (D3D12's: mip + layer * mips + plane * mips * layers) of an image.
struct Subresource {
  uint32_t mip = 0, layer = 0;
  VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
  uint32_t plane = 0;
};
Subresource SubresourceOf(const Resource* r, uint32_t index) {
  const uint32_t mips = std::max<uint32_t>(r->desc.mip_levels, 1);
  const uint32_t layers = r->layers;
  Subresource s;
  s.mip = index % mips;
  s.layer = (index / mips) % layers;
  s.plane = index / (mips * layers);
  if (r->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
    s.aspect = s.plane ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
  }
  return s;
}
VkExtent3D MipExtent(const Resource* r, uint32_t mip) {
  return {std::max(1u, r->desc.width >> mip), std::max(1u, r->desc.height >> mip),
          r->type == VK_IMAGE_TYPE_3D ? std::max(1u, uint32_t(r->desc.depth_or_array_size) >> mip) : 1u};
}

class Sink final : public gfx::CommandSink {
 public:
  Sink(Device* device, Fence* fence) : device_(device), fence_(fence) {}

  // The command buffer for a vendor library's own commands (NativeCommands): rendering ended, and
  // the next draw or dispatch binds its pipeline, descriptors and dynamic state again.
  VkCommandBuffer Native() {
    EndRendering(8);
    bound_graphics_ = bound_compute_ = nullptr;
    graphics_.set_for = compute_.set_for = nullptr;
    graphics_.dirty = compute_.dirty = true;
    viewport_dirty_ = scissor_dirty_ = topology_dirty_ = blend_dirty_ = stencil_dirty_ = true;
    restart_ = -1;
    locations_dirty_ = true;
    return cb_;
  }
  ~Sink() override {
    if (trace_pool_) vkDestroyQueryPool(device_->device(), trace_pool_, nullptr);
  }

  bool Begin(gfx::CommandPool* pool) override {
    pool_ = Get(pool);
    VkDevice d = device_->device();
    if (vkResetCommandPool(d, pool_->pool, 0) != VK_SUCCESS) return false;
    for (VkDescriptorPool p : pool_->descriptor_pools) vkResetDescriptorPool(d, p, 0);
    pool_->descriptor_pool = 0;
    device_->DestroyBufferViews(pool_->buffer_views);
    sets_.clear();
    pool_->constant_chunk = 0;
    pool_->constant_offset = 0;
    cb_ = pool_->commands;
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cb_, &begin) != VK_SUCCESS) return false;
    // D3D12 resets a list's state at Reset.
    graphics_ = {};
    compute_ = {};
    graphics_pipeline_ = compute_pipeline_ = nullptr;
    bound_graphics_ = bound_compute_ = nullptr;
    rtv_count_ = 0;
    has_dsv_ = false;
    rendering_ = false;
    viewport_dirty_ = scissor_dirty_ = topology_dirty_ = blend_dirty_ = stencil_dirty_ = true;
    restart_ = -1;
    locations_dirty_ = true;
    predicate_buffer_ = VK_NULL_HANDLE;
    if (TracePath()) {
      if (!trace_pool_) {
        VkQueryPoolCreateInfo info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = kTraceQueries;
        vkCreateQueryPool(d, &info, nullptr, &trace_pool_);
      }
      trace_labels_.clear();
      if (trace_pool_) vkCmdResetQueryPool(cb_, trace_pool_, 0, kTraceQueries);
      Mark(TraceKind::kStart, 0);
    }
    return true;
  }

  bool Submit(uint64_t fence_value) override {
    EndRendering(7);
    // What the GPU wrote is visible to the host once the fence has passed (D3D12 does this at
    // the end of every command list).
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    Dependency(barrier);
    if (vkEndCommandBuffer(cb_) != VK_SUCCESS) return false;
    const bool ok = device_->Submit(cb_, fence_ ? fence_->semaphore() : VK_NULL_HANDLE, fence_value);
    if (ok && trace_pool_ && TracePath()) TraceCollect();
    return ok;
  }

  void ResourceBarrier(uint32_t count, const gfx::Barrier* barriers) override {
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    image_barriers_.clear();
    for (uint32_t i = 0; i < count; ++i) {
      const gfx::Barrier& b = barriers[i];
      VkPipelineStageFlags2 src_stages, dst_stages;
      VkAccessFlags2 src_access, dst_access;
      if (b.type == gfx::BarrierType::kUav) {
        StateSync(gfx::ResourceState::kUnorderedAccess, &src_stages, &src_access);
        dst_stages = src_stages;
        dst_access = src_access;
        src_access = VK_ACCESS_2_SHADER_WRITE_BIT;
      } else {
        StateSync(b.before, &src_stages, &src_access);
        StateSync(b.after, &dst_stages, &dst_access);
        // A tracked-layout image (device.h) moves from the layout it is in to its new state's.
        Resource* r = b.resource ? Get(b.resource) : nullptr;
        if (r && r->tracked_layout) {
          const VkImageLayout layout = ColorLayoutFor(b.after);
          if (layout != r->layout) {
            image_barriers_.push_back(LayoutBarrier(r, layout, src_stages, src_access, dst_stages, dst_access));
            device_->CountLayoutTransition(false, layout == VK_IMAGE_LAYOUT_GENERAL);
            r->layout = layout;
            continue;
          }
        }
      }
      barrier.srcStageMask |= src_stages;
      barrier.srcAccessMask |= src_access;
      barrier.dstStageMask |= dst_stages;
      barrier.dstAccessMask |= dst_access;
    }
    if (!count) return;
    EndRendering(1);
    VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    if (barrier.srcStageMask | barrier.dstStageMask) {
      dependency.memoryBarrierCount = 1;
      dependency.pMemoryBarriers = &barrier;
    }
    dependency.imageMemoryBarrierCount = uint32_t(image_barriers_.size());
    dependency.pImageMemoryBarriers = image_barriers_.data();
    vkCmdPipelineBarrier2(cb_, &dependency);
    for (const VkImageMemoryBarrier2& ib : image_barriers_) {
      barrier.srcStageMask |= ib.srcStageMask;
      barrier.dstStageMask |= ib.dstStageMask;
    }
    Mark(TraceKind::kBarrier, barrier.srcStageMask << 32 | (barrier.dstStageMask & 0xFFFFFFFFu));
  }

  void SetDescriptorHeaps(uint32_t, gfx::DescriptorHeap* const*) override {}

  void SetPipelineState(gfx::Pipeline* pipeline) override {
    Pipeline* p = Get(pipeline);
    if (p && p->bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
      graphics_pipeline_ = p;
    } else {
      compute_pipeline_ = p;
    }
  }
  void SetComputeRootSignature(gfx::PipelineLayout* layout) override { SetLayout(compute_, layout); }
  void SetGraphicsRootSignature(gfx::PipelineLayout* layout) override { SetLayout(graphics_, layout); }
  void SetComputeRootDescriptorTable(uint32_t index, gfx::GpuDescriptor table) override {
    SetTable(compute_, index, table);
  }
  void SetGraphicsRootDescriptorTable(uint32_t index, gfx::GpuDescriptor table) override {
    SetTable(graphics_, index, table);
  }
  void SetComputeRoot32BitConstants(uint32_t index, uint32_t count, const void* data, uint32_t offset) override {
    SetConstants(compute_, index, count, data, offset);
  }
  void SetGraphicsRoot32BitConstants(uint32_t index, uint32_t count, const void* data, uint32_t offset) override {
    SetConstants(graphics_, index, count, data, offset);
  }
  void SetGraphicsRootConstantBufferView(uint32_t index, gfx::GpuAddress address) override {
    if (index >= kMaxRootParameters) return;
    graphics_.cbvs[index] = address;
    graphics_.dirty = true;
  }

  void Dispatch(uint32_t x, uint32_t y, uint32_t z) override {
    if (!compute_pipeline_) return;
    EndRendering(2);
    if (bound_compute_ != compute_pipeline_) {
      vkCmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipeline_->pipeline);
      bound_compute_ = compute_pipeline_;
      compute_.dirty = true;
    }
    if (!BindDescriptors(compute_, compute_pipeline_)) return;
    PredicateBegin();
    vkCmdDispatch(cb_, x, y, z);
    PredicateEnd();
    Mark(TraceKind::kDispatch, compute_pipeline_->trace_key);
  }

  void DrawInstanced(uint32_t vertices, uint32_t instances, uint32_t first_vertex,
                     uint32_t first_instance) override {
    if (!PrepareDraw()) return;
    PredicateBegin();
    vkCmdDraw(cb_, vertices, instances, first_vertex, first_instance);
    PredicateEnd();
    Mark(TraceKind::kDraw, graphics_pipeline_->trace_key);
  }
  void DrawIndexedInstanced(uint32_t indices, uint32_t instances, uint32_t first_index,
                            int32_t base_vertex, uint32_t first_instance) override {
    if (!PrepareDraw()) return;
    PredicateBegin();
    vkCmdDrawIndexed(cb_, indices, instances, first_index, base_vertex, first_instance);
    PredicateEnd();
    Mark(TraceKind::kDraw, graphics_pipeline_->trace_key);
  }

  void CopyBufferRegion(gfx::Resource* dest, uint64_t dest_offset, gfx::Resource* source,
                        uint64_t source_offset, uint64_t bytes) override {
    EndRendering(3);
    const VkBufferCopy region = {source_offset, dest_offset, bytes};
    vkCmdCopyBuffer(cb_, Get(source)->buffer, Get(dest)->buffer, 1, &region);
    Mark(TraceKind::kCopyBuffer, 0);
  }

  void CopyTextureRegion(const gfx::TextureCopyLocation& dest, uint32_t x, uint32_t y, uint32_t z,
                         const gfx::TextureCopyLocation& source, const gfx::Box* box) override {
    EndRendering(3);
    using Type = gfx::TextureCopyLocation::Type;
    Resource* dst = Get(dest.resource);
    Resource* src = Get(source.resource);
    if (dest.type == Type::kSubresource && source.type == Type::kSubresource) {
      const Subresource s = SubresourceOf(src, source.subresource), d = SubresourceOf(dst, dest.subresource);
      VkImageCopy region = {};
      region.srcSubresource = {s.aspect, s.mip, s.layer, 1};
      region.dstSubresource = {d.aspect, d.mip, d.layer, 1};
      const VkExtent3D extent = MipExtent(src, s.mip);
      if (box) {
        region.srcOffset = {int32_t(box->left), int32_t(box->top), int32_t(box->front)};
        region.extent = {box->right - box->left, box->bottom - box->top, std::max(1u, box->back - box->front)};
      } else {
        region.extent = extent;
      }
      region.dstOffset = {int32_t(x), int32_t(y), int32_t(z)};
      CopyLayout(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      CopyLayout(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      vkCmdCopyImage(cb_, src->image, LayoutOf(src), dst->image, LayoutOf(dst), 1, &region);
      Mark(TraceKind::kCopyImage, 0);
      return;
    }
    // Between a buffer (a placed footprint) and an image.
    const bool to_image = dest.type == Type::kSubresource;
    Resource* image = to_image ? dst : src;
    const gfx::TextureCopyLocation& buffer = to_image ? source : dest;
    const Subresource s = SubresourceOf(image, to_image ? dest.subresource : source.subresource);
    const FormatInfo& fi = Info(image->desc.format);
    const uint32_t block = fi.block_size;
    const uint32_t block_bytes = PlaneBlockBytes(image->desc.format, s.plane);
    VkBufferImageCopy region = {};
    region.bufferOffset = buffer.offset;
    region.bufferRowLength = block_bytes ? buffer.footprint.row_pitch / block_bytes * block : 0;
    region.bufferImageHeight = buffer.footprint.height;
    region.imageSubresource = {s.aspect, s.mip, s.layer, 1};
    const VkExtent3D mip = MipExtent(image, s.mip);
    VkOffset3D offset = {};
    VkExtent3D extent = {buffer.footprint.width, buffer.footprint.height, std::max(1u, buffer.footprint.depth)};
    if (to_image) {
      offset = {int32_t(x), int32_t(y), int32_t(z)};
      if (box) {
        // A part of the footprint.
        region.bufferOffset += uint64_t(box->front) * buffer.footprint.row_pitch *
                                   ((buffer.footprint.height + block - 1) / block) +
                               uint64_t(box->top / block) * buffer.footprint.row_pitch +
                               uint64_t(box->left / block) * block_bytes;
        extent = {box->right - box->left, box->bottom - box->top, std::max(1u, box->back - box->front)};
      }
    } else if (box) {
      offset = {int32_t(box->left), int32_t(box->top), int32_t(box->front)};
      extent = {box->right - box->left, box->bottom - box->top, std::max(1u, box->back - box->front)};
      region.bufferOffset += uint64_t(z) * buffer.footprint.row_pitch * ((buffer.footprint.height + block - 1) / block) +
                             uint64_t(y / block) * buffer.footprint.row_pitch + uint64_t(x / block) * block_bytes;
    } else {
      region.bufferOffset += uint64_t(y / block) * buffer.footprint.row_pitch + uint64_t(x / block) * block_bytes;
    }
    // A footprint of a compressed mip is whole blocks; the image's mip may end inside one.
    extent.width = std::min(extent.width, mip.width - uint32_t(offset.x));
    extent.height = std::min(extent.height, mip.height - uint32_t(offset.y));
    extent.depth = std::min(extent.depth, mip.depth - uint32_t(offset.z));
    region.imageOffset = offset;
    region.imageExtent = extent;
    CopyLayout(image, to_image ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (to_image) {
      if (image->shader_copies && s.plane == 0 &&
          CopyByShader(Get(buffer.resource), image, s, region, buffer.footprint.row_pitch, block, block_bytes)) {
        Mark(TraceKind::kCopyBufferToImage, 1ull << 63 | uint64_t(image->format) << 32 | image->desc.width);
        return;
      }
      vkCmdCopyBufferToImage(cb_, Get(buffer.resource)->buffer, image->image, LayoutOf(image), 1, &region);
      Mark(TraceKind::kCopyBufferToImage, uint64_t(image->format) << 32 | image->desc.width);
    } else {
      vkCmdCopyImageToBuffer(cb_, image->image, LayoutOf(image), Get(buffer.resource)->buffer, 1, &region);
      Mark(TraceKind::kCopyImageToBuffer, 0);
    }
  }

  void IASetPrimitiveTopology(gfx::PrimitiveTopology topology) override {
    if (topology != topology_) {
      topology_ = topology;
      topology_dirty_ = true;
    }
  }
  void IASetIndexBuffer(const gfx::IndexBufferView* view) override {
    if (!view) return;
    uint64_t offset = 0;
    Resource* r = device_->FindBuffer(view->address, &offset);
    if (!r) return;
    vkCmdBindIndexBuffer(cb_, r->buffer, offset,
                         view->format == gfx::Format::kR16Uint ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
  }
  void RSSetViewports(uint32_t count, const gfx::Viewport* viewports) override {
    if (!count) return;
    const gfx::Viewport& v = viewports[0];
    // D3D's y points down the framebuffer and its clip space's up: a negative height flips
    // Vulkan's the same way (VK_KHR_maintenance1, core).
    const float width = std::max(v.width, 1.0f), height = std::max(v.height, 1.0f);
    viewport_ = {v.x, v.y + height, width, -height, v.min_depth, v.max_depth};
    viewport_dirty_ = true;
  }
  void RSSetScissorRects(uint32_t count, const gfx::Rect* rects) override {
    if (!count) return;
    const gfx::Rect& r = rects[0];
    const int32_t left = std::max(r.left, 0), top = std::max(r.top, 0);
    scissor_ = {{left, top}, {uint32_t(std::max(r.right - left, 0)), uint32_t(std::max(r.bottom - top, 0))}};
    scissor_dirty_ = true;
  }
  void OMSetRenderTargets(uint32_t count, const gfx::CpuDescriptor* rtvs, bool single,
                          const gfx::CpuDescriptor* dsv) override {
    rtv_count_ = std::min(count, 8u);
    for (uint32_t i = 0; i < rtv_count_; ++i) rtvs_[i] = single ? Get(rtvs[0])[i] : *Get(rtvs[i]);
    has_dsv_ = dsv && Get(*dsv)->view;
    if (has_dsv_) dsv_ = *Get(*dsv);
  }
  void OMSetStencilRef(uint32_t ref) override {
    stencil_ref_ = ref;
    stencil_dirty_ = true;
  }
  void OMSetBlendFactor(const float factor[4]) override {
    std::memcpy(blend_, factor, sizeof(blend_));
    blend_dirty_ = true;
  }

  void ClearDepthStencilView(gfx::CpuDescriptor dsv, gfx::ClearFlags flags, float depth, uint8_t stencil,
                             uint32_t rect_count, const gfx::Rect* rects) override {
    const Descriptor& d = *Get(dsv);
    if (!d.view) return;
    VkImageAspectFlags aspects = 0;
    if (uint32_t(flags) & uint32_t(gfx::ClearFlags::kDepth)) aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (uint32_t(flags) & uint32_t(gfx::ClearFlags::kStencil)) aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    aspects &= d.aspects;
    if (!aspects) return;
    EndRendering(4);
    BeginAttachmentOnly(nullptr, &d);
    VkClearAttachment clear = {};
    clear.aspectMask = aspects;
    clear.clearValue.depthStencil = {depth, stencil};
    ClearRects(clear, d, rect_count, rects);
    vkCmdEndRendering(cb_);
    Mark(TraceKind::kClearDsv, 0);
  }
  void ClearRenderTargetView(gfx::CpuDescriptor rtv, const float color[4], uint32_t rect_count,
                             const gfx::Rect* rects) override {
    const Descriptor& d = *Get(rtv);
    if (!d.view) return;
    EndRendering(4);
    BeginAttachmentOnly(&d, nullptr);
    VkClearAttachment clear = {};
    clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    clear.colorAttachment = 0;
    // An integer view takes integer values (D3D12 converts the floats; the executor's are exact).
    const FormatInfo& fi = Info(d.format);
    for (uint32_t i = 0; i < 4; ++i) {
      if (fi.sint) {
        clear.clearValue.color.int32[i] = int32_t(color[i]);
      } else if (fi.integer) {
        clear.clearValue.color.uint32[i] = uint32_t(std::max(color[i], 0.0f));
      } else {
        clear.clearValue.color.float32[i] = color[i];
      }
    }
    ClearRects(clear, d, rect_count, rects);
    vkCmdEndRendering(cb_);
    Mark(TraceKind::kClearRtv, 0);
  }
  void ClearUnorderedAccessViewUint(gfx::GpuDescriptor, gfx::CpuDescriptor cpu, gfx::Resource* resource,
                                    const uint32_t values[4], uint32_t, const gfx::Rect*) override {
    const Descriptor& d = *Get(cpu);
    EndRendering(4);
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    Dependency(barrier);
    Resource* r = Get(resource);
    if (d.kind == Descriptor::Kind::kBuffer && r && r->buffer) {
      // As D3D12 clears a buffer view: a raw or 32-bit one-component view takes values[0] in every
      // element, a typed view its components in the format (the low bits of each). One dword
      // repeated is a fill; a wider element is written once and copied over the rest.
      uint32_t pattern[4] = {values[0], values[0], values[0], values[0]};
      uint32_t dwords = 1;
      switch (d.raw ? 42u : uint32_t(d.format)) {
        case 3: case 4:  // R32G32B32A32_UINT / _SINT
          std::memcpy(pattern, values, 16);
          dwords = 4;
          break;
        case 17: case 18:  // R32G32_UINT / _SINT
          pattern[1] = values[1];
          dwords = 2;
          break;
        case 12: case 14:  // R16G16B16A16_UINT / _SINT
          pattern[0] = (values[0] & 0xFFFF) | (values[1] << 16);
          pattern[1] = (values[2] & 0xFFFF) | (values[3] << 16);
          dwords = 2;
          break;
        case 36: case 38:  // R16G16_UINT / _SINT
          pattern[0] = (values[0] & 0xFFFF) | (values[1] << 16);
          break;
        case 30: case 32:  // R8G8B8A8_UINT / _SINT
          pattern[0] = (values[0] & 0xFF) | (values[1] & 0xFF) << 8 | (values[2] & 0xFF) << 16 |
                       values[3] << 24;
          break;
        case 57: case 59:  // R16_UINT / _SINT
          pattern[0] = (values[0] & 0xFFFF) * 0x10001u;
          break;
        case 62: case 64:  // R8_UINT / _SINT
          pattern[0] = (values[0] & 0xFF) * 0x01010101u;
          break;
        default:  // 32-bit one-component (R32_UINT, raw), and formats taken as one dword
          break;
      }
      const uint64_t size = d.range & ~uint64_t(3);
      bool repeated = true;
      for (uint32_t i = 1; i < dwords; ++i) repeated = repeated && pattern[i] == pattern[0];
      if (repeated || size < 4ull * dwords) {
        vkCmdFillBuffer(cb_, r->buffer, d.offset, size, pattern[0]);
      } else {
        // The first block written, then copied onto the next, doubling (each copy reads what the
        // one before wrote).
        const uint64_t element = 4ull * dwords;
        uint64_t done = std::min<uint64_t>(size, 4096) / element * element;
        std::vector<uint32_t> block(size_t(done / 4));
        for (size_t i = 0; i < block.size(); ++i) block[i] = pattern[i % dwords];
        vkCmdUpdateBuffer(cb_, r->buffer, d.offset, done, block.data());
        VkMemoryBarrier2 copy = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        copy.srcStageMask = copy.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        copy.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        copy.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        while (done < size) {
          Dependency(copy);
          const uint64_t n = std::min(done, (size - done) / element * element);
          if (!n) break;
          const VkBufferCopy region = {d.offset, d.offset + done, n};
          vkCmdCopyBuffer(cb_, r->buffer, r->buffer, 1, &region);
          done += n;
        }
      }
    } else if (r && r->image) {
      // The view's whole mip: D3D12's rectangles are not taken (the executor clears whole views).
      VkClearColorValue value;
      std::memcpy(value.uint32, values, sizeof(value.uint32));
      const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, d.mip, 1, 0, VK_REMAINING_ARRAY_LAYERS};
      vkCmdClearColorImage(cb_, r->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    }
    std::swap(barrier.srcStageMask, barrier.dstStageMask);
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    Dependency(barrier);
    Mark(TraceKind::kClearUav, 0);
  }

  // Queries are begun and ended outside dynamic rendering, where Vulkan lets them span
  // several render pass instances.
  void BeginQuery(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t index) override {
    QueryHeap* q = Get(heap);
    EndRendering(5);
    Reset(q, index);
    vkCmdBeginQuery(cb_, q->pool, index, type == gfx::QueryType::kOcclusion ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    Mark(TraceKind::kQuery, 2);
  }
  void EndQuery(gfx::QueryHeap* heap, gfx::QueryType type, uint32_t index) override {
    QueryHeap* q = Get(heap);
    if (type == gfx::QueryType::kTimestamp) {
      EndRendering(8);
      Reset(q, index);
      vkCmdWriteTimestamp2(cb_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q->pool, index);
      Mark(TraceKind::kQuery, 1);
      return;
    }
    EndRendering(5);
    vkCmdEndQuery(cb_, q->pool, index);
    Mark(TraceKind::kQuery, 0);
  }
  void ResolveQueryData(gfx::QueryHeap* heap, gfx::QueryType, uint32_t start, uint32_t count,
                        gfx::Resource* dest, uint64_t dest_offset) override {
    EndRendering(5);
    vkCmdCopyQueryPoolResults(cb_, Get(heap)->pool, start, count, Get(dest)->buffer, dest_offset,
                              sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    // Read: reset for their next use here, in one command (query commands run in order), not one
    // reset per query as it is begun (each a GPU wait on NVIDIA: 0.7 ms a frame of 360 timestamps).
    QueryHeap* q = Get(heap);
    if (start < q->ready.size()) {
      count = std::min<uint32_t>(count, uint32_t(q->ready.size()) - start);
      vkCmdResetQueryPool(cb_, q->pool, start, count);
      std::fill_n(q->ready.begin() + start, count, uint8_t(1));
    }
  }
  // A query about to be begun or written: reset first unless it is known to be (QueryHeap::ready).
  void Reset(QueryHeap* q, uint32_t index) {
    if (index < q->ready.size() && q->ready[index]) {
      q->ready[index] = 0;
      return;
    }
    vkCmdResetQueryPool(cb_, q->pool, index, 1);
  }
  void SetPredication(gfx::Resource* buffer, uint64_t offset, gfx::PredicationOp op) override {
    predicate_buffer_ = buffer ? Get(buffer)->buffer : VK_NULL_HANDLE;
    predicate_offset_ = offset;
    // D3D12 skips the work when the value is zero (kEqualZero) or not zero; Vulkan's conditional
    // rendering runs it when the 32-bit value is not zero, or (inverted) when it is.
    predicate_inverted_ = op == gfx::PredicationOp::kNotEqualZero;
  }
  void SetSamplePositions(uint32_t samples_per_pixel, uint32_t pixels,
                          const gfx::SamplePosition* positions) override {
    // D3D12's 1/16-pixel offsets from the centre as Vulkan's positions in the pixel; null: the
    // standard ones (2x: D3D's and Vulkan's are the same, (4, 4) and (-4, -4)).
    const gfx::SamplePosition standard[2] = {{4, 4}, {-4, -4}};
    if (!positions || samples_per_pixel != 2 || pixels != 1) positions = standard;
    for (uint32_t i = 0; i < 2; ++i) {
      const VkSampleLocationEXT l = {(positions[i].x + 8) / 16.0f, (positions[i].y + 8) / 16.0f};
      if (l.x != locations_[i].x || l.y != locations_[i].y) locations_dirty_ = true;
      locations_[i] = l;
    }
  }

 private:
  struct Root {
    PipelineLayout* layout = nullptr;
    uint64_t tables[kMaxRootParameters] = {};
    gfx::GpuAddress cbvs[kMaxRootParameters] = {};
    uint32_t constants[kMaxRootParameters][kMaxRootConstants] = {};
    bool dirty = true;
    Pipeline* set_for = nullptr;  // the pipeline the bound descriptor set was made for
  };

  void Dependency(const VkMemoryBarrier2& barrier) {
    VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cb_, &dependency);
  }

  // A tracked-layout image's transition from the layout it is in to `layout` (the whole image).
  static VkImageMemoryBarrier2 LayoutBarrier(const Resource* r, VkImageLayout layout, VkPipelineStageFlags2 src_stages,
                                             VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
                                             VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src_stages;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stages;
    b.dstAccessMask = dst_access;
    b.oldLayout = r->layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = r->image;
    b.subresourceRange = {r->aspects, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    return b;
  }
  // A tracked-layout image put in `layout` for a use the executor's barriers did not move it to
  // (a render target's first draw: it is made in the render target state, in GENERAL). Every
  // earlier access finished first; outside rendering.
  void UseLayout(Resource* r, VkImageLayout layout) {
    if (!r || !r->tracked_layout || r->layout == layout) return;
    const VkPipelineStageFlags2 all = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    const VkAccessFlags2 access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    const VkImageMemoryBarrier2 b = LayoutBarrier(r, layout, all, access, all, access);
    VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb_, &dependency);
    device_->CountLayoutTransition(true, layout == VK_IMAGE_LAYOUT_GENERAL);
    r->layout = layout;
    Mark(TraceKind::kBarrier, uint64_t(all) << 32 | (all & 0xFFFFFFFFu));
  }
  // A copy's image: in `layout` or GENERAL (both valid for the copy).
  void CopyLayout(Resource* r, VkImageLayout layout) {
    if (r && r->tracked_layout && r->layout != VK_IMAGE_LAYOUT_GENERAL) UseLayout(r, layout);
  }
  // The layout an image is used in by a copy or an attachment (tracked: the one it is in).
  static VkImageLayout LayoutOf(const Resource* r) {
    return r && r->tracked_layout ? r->layout : VK_IMAGE_LAYOUT_GENERAL;
  }

  // A copy from a buffer (D3D12's placed footprint: rows `row_pitch` bytes apart) into a
  // shader_copies image as the copy shader's dispatch (device.h): vkCmdCopyBufferToImage moves
  // a ninth of the bytes a second on NVIDIA. Compressed images by block.
  // False: not possible here (the caller copies as Vulkan does).
  bool CopyByShader(Resource* source, Resource* image, const Subresource& s, const VkBufferImageCopy& region,
                    uint32_t row_pitch, uint32_t block, uint32_t block_bytes) {
    if (!source || !source->buffer || region.bufferOffset > UINT32_MAX ||
        source->size > device_->limits().maxStorageBufferRange || s.aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
      return false;
    }
    const bool volume = image->type == VK_IMAGE_TYPE_3D;
    Device::CopyShader shader;
    if (!device_->BufferToImageShader(block_bytes, volume, &shader)) return false;
    const VkImageView view = device_->CopyView(image, s.mip, s.layer, block_bytes);
    if (!view) return false;
    const VkDescriptorSet set = AllocateSet(shader.set_layout);
    if (!set) return false;
    const VkDescriptorBufferInfo buffer_info = {source->buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorImageInfo image_info = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    writes[0].dstSet = writes[1].dstSet = set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[0].pBufferInfo = &buffer_info;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[1].pImageInfo = &image_info;
    vkUpdateDescriptorSets(device_->device(), 2, writes, 0, nullptr);
    // shaders\vk_buffer_to_image.hlsl's constants, in texels (blocks).
    const uint32_t rows = (region.bufferImageHeight + block - 1) / block;
    const uint32_t c[9] = {uint32_t(region.bufferOffset),
                           row_pitch,
                           row_pitch * rows,
                           (region.imageExtent.width + block - 1) / block,
                           (region.imageExtent.height + block - 1) / block,
                           std::max(region.imageExtent.depth, 1u),
                           uint32_t(region.imageOffset.x) / block,
                           uint32_t(region.imageOffset.y) / block,
                           uint32_t(region.imageOffset.z)};
    vkCmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_COMPUTE, shader.pipeline);
    vkCmdBindDescriptorSets(cb_, VK_PIPELINE_BIND_POINT_COMPUTE, shader.layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cb_, shader.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), c);
    vkCmdDispatch(cb_, (c[3] + 7) / 8, (c[4] + 7) / 8, c[5]);
    // The next Dispatch binds its own pipeline and descriptor set again.
    bound_compute_ = nullptr;
    compute_.set_for = nullptr;
    return true;
  }

  void SetLayout(Root& root, gfx::PipelineLayout* layout) {
    root.layout = Get(layout);
    root.dirty = true;
  }
  void SetTable(Root& root, uint32_t index, gfx::GpuDescriptor table) {
    if (index >= kMaxRootParameters) return;
    root.tables[index] = table.ptr;
    root.dirty = true;
  }
  void SetConstants(Root& root, uint32_t index, uint32_t count, const void* data, uint32_t offset) {
    if (index >= kMaxRootParameters || offset + count > kMaxRootConstants) return;
    std::memcpy(&root.constants[index][offset], data, count * sizeof(uint32_t));
    root.dirty = true;
  }

  // `why`: FM4_VULKAN_TRACE's reason.
  void EndRendering(uint32_t why = 0) {
    if (!rendering_) return;
    vkCmdEndRendering(cb_);
    rendering_ = false;
    Mark(TraceKind::kEndRendering, why);
  }

  // FM4_VULKAN_TRACE: a timestamp after a command, and what it was.
  static constexpr uint32_t kTraceQueries = 65536;
  void Mark(TraceKind kind, uint64_t key) {
    if (!trace_pool_ || trace_labels_.size() >= kTraceQueries) return;
    vkCmdWriteTimestamp2(cb_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, trace_pool_, uint32_t(trace_labels_.size()));
    trace_labels_.push_back({kind, key});
  }
  void TraceCollect() {
    device_->WaitIdle();
    const size_t n = trace_labels_.size();
    if (n < 2) return;
    std::vector<uint64_t> times(n);
    if (vkGetQueryPoolResults(device_->device(), trace_pool_, 0, uint32_t(n), n * 8, times.data(), 8,
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) {
      return;
    }
    TraceTotals& totals = Totals();
    std::lock_guard lock(totals.mutex);
    for (size_t i = 1; i < n; ++i) {
      auto& e = totals.entries[{uint32_t(trace_labels_[i].first), trace_labels_[i].second}];
      ++e.count;
      e.ticks += times[i] > times[i - 1] ? times[i] - times[i - 1] : 0;
    }
    if (++totals.submissions % 100) return;
    FILE* f = std::fopen(TracePath(), "a");
    if (!f) return;
    const double ms = 1000.0 / double(device_->timestamp_frequency()) / 100.0;
    std::vector<std::pair<uint64_t, std::pair<uint32_t, uint64_t>>> order;
    double kinds[size_t(TraceKind::kCount)] = {};
    double kind_counts[size_t(TraceKind::kCount)] = {};
    double total = 0;
    for (const auto& [k, e] : totals.entries) {
      order.push_back({e.ticks, k});
      kinds[k.first] += e.ticks * ms;
      kind_counts[k.first] += e.count / 100.0;
      total += e.ticks * ms;
    }
    std::sort(order.rbegin(), order.rend());
    std::fprintf(f, "== submissions %llu..%llu: %.3f ms a submission\n",
                 (unsigned long long)totals.submissions - 99, (unsigned long long)totals.submissions, total);
    for (size_t k = 0; k < size_t(TraceKind::kCount); ++k) {
      if (kind_counts[k]) std::fprintf(f, "  %-20s %8.1f  %7.3f ms\n", kTraceNames[k], kind_counts[k], kinds[k]);
    }
    for (size_t i = 0; i < order.size(); ++i) {
      const auto& k = order[i].second;
      if (i >= 80 && k.first != uint32_t(TraceKind::kEndRendering) && k.first != uint32_t(TraceKind::kBarrier)) continue;
      const auto& e = totals.entries[k];
      std::fprintf(f, "  %-20s %016llX %8.1f  %7.3f ms\n", kTraceNames[k.first], (unsigned long long)k.second,
                   e.count / 100.0, e.ticks * ms);
    }
    std::fclose(f);
    totals.entries.clear();
  }

  // A rendering instance of one attachment, for a clear.
  void BeginAttachmentOnly(const Descriptor* color, const Descriptor* depth) {
    const Descriptor& d = color ? *color : *depth;
    if (color) UseLayout(d.resource, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo attachment = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = d.view;
    attachment.imageLayout = LayoutOf(d.resource);
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {d.width, d.height}};
    info.layerCount = 1;
    if (color) {
      info.colorAttachmentCount = 1;
      info.pColorAttachments = &attachment;
    } else {
      if (d.aspects & VK_IMAGE_ASPECT_DEPTH_BIT) info.pDepthAttachment = &attachment;
      if (d.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) info.pStencilAttachment = &attachment;
    }
    vkCmdBeginRendering(cb_, &info);
  }
  void ClearRects(VkClearAttachment& clear, const Descriptor& d, uint32_t rect_count, const gfx::Rect* rects) {
    std::vector<VkClearRect> list;
    auto add = [&](int32_t l, int32_t t, int32_t r, int32_t b) {
      l = std::clamp(l, 0, int32_t(d.width));
      r = std::clamp(r, 0, int32_t(d.width));
      t = std::clamp(t, 0, int32_t(d.height));
      b = std::clamp(b, 0, int32_t(d.height));
      if (r > l && b > t) list.push_back({{{l, t}, {uint32_t(r - l), uint32_t(b - t)}}, 0, 1});
    };
    if (!rect_count) add(0, 0, int32_t(d.width), int32_t(d.height));
    for (uint32_t i = 0; i < rect_count; ++i) add(rects[i].left, rects[i].top, rects[i].right, rects[i].bottom);
    if (!list.empty()) vkCmdClearAttachments(cb_, 1, &clear, uint32_t(list.size()), list.data());
  }

  // Dynamic rendering for what the pipeline renders to: each bound view whose format and sample
  // count are the pipeline's (D3D12 would not draw to others either).
  void EnsureRendering(const Pipeline* p) {
    VkImageView colors[8] = {};
    VkImageView depth = VK_NULL_HANDLE;
    uint32_t width = UINT32_MAX, height = UINT32_MAX;
    for (uint32_t i = 0; i < p->color_count; ++i) {
      if (i < rtv_count_ && rtvs_[i].view && rtvs_[i].vk_format == p->color_formats[i] &&
          rtvs_[i].samples == p->samples) {
        colors[i] = rtvs_[i].view;
        width = std::min(width, rtvs_[i].width);
        height = std::min(height, rtvs_[i].height);
      }
    }
    if (p->depth_format != VK_FORMAT_UNDEFINED && has_dsv_ && dsv_.vk_format == p->depth_format &&
        dsv_.samples == p->samples) {
      depth = dsv_.view;
      width = std::min(width, dsv_.width);
      height = std::min(height, dsv_.height);
    }
    if (width == UINT32_MAX) {
      // Nothing bound to render to: the viewport's extent.
      width = uint32_t(std::max(viewport_.x + viewport_.width, 1.0f));
      height = uint32_t(std::max(viewport_.y, 1.0f));
    }
    if (rendering_ && rendering_count_ == p->color_count && rendering_depth_ == depth &&
        rendering_stencil_ == p->depth_has_stencil && rendering_width_ == width &&
        rendering_height_ == height && std::equal(colors, colors + 8, rendering_colors_)) {
      return;
    }
    EndRendering(6);
    VkRenderingAttachmentInfo attachments[8] = {};
    for (uint32_t i = 0; i < p->color_count; ++i) {
      Resource* r = colors[i] ? rtvs_[i].resource : nullptr;
      UseLayout(r, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      attachments[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      attachments[i].imageView = colors[i];
      attachments[i].imageLayout = colors[i] ? LayoutOf(r) : VK_IMAGE_LAYOUT_GENERAL;
      attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingAttachmentInfo depth_attachment = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth_attachment.imageView = depth;
    depth_attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {width, height}};
    info.layerCount = 1;
    info.colorAttachmentCount = p->color_count;
    info.pColorAttachments = attachments;
    if (depth) {
      info.pDepthAttachment = &depth_attachment;
      if (p->depth_has_stencil) info.pStencilAttachment = &depth_attachment;
    }
    vkCmdBeginRendering(cb_, &info);
    Mark(TraceKind::kBeginRendering, 0);
    rendering_ = true;
    rendering_count_ = p->color_count;
    rendering_depth_ = depth;
    rendering_stencil_ = p->depth_has_stencil;
    rendering_width_ = width;
    rendering_height_ = height;
    std::copy(colors, colors + 8, rendering_colors_);
    scissor_dirty_ = true;  // held inside the new render area (PrepareDraw)
  }

  bool PrepareDraw() {
    Pipeline* p = graphics_pipeline_;
    if (!p) return false;
    EnsureRendering(p);
    if (bound_graphics_ != p) {
      vkCmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline);
      bound_graphics_ = p;
      // A pipeline whose sample locations are not dynamic state overwrites them; one whose are
      // keeps those set before.
      if (!p->sample_locations) locations_dirty_ = true;
    }
    if (!BindDescriptors(graphics_, p)) return false;
    if (viewport_dirty_) {
      vkCmdSetViewport(cb_, 0, 1, &viewport_);
      viewport_dirty_ = false;
    }
    if (scissor_dirty_) {
      // Inside the render area: Vulkan leaves drawing outside it undefined, where D3D12 clips.
      VkRect2D scissor = scissor_;
      const uint32_t x = std::min(uint32_t(scissor.offset.x), rendering_width_);
      const uint32_t y = std::min(uint32_t(scissor.offset.y), rendering_height_);
      scissor.offset = {int32_t(x), int32_t(y)};
      scissor.extent.width = std::min(scissor.extent.width, rendering_width_ - x);
      scissor.extent.height = std::min(scissor.extent.height, rendering_height_ - y);
      vkCmdSetScissor(cb_, 0, 1, &scissor);
      scissor_dirty_ = false;
    }
    if (topology_dirty_) {
      vkCmdSetPrimitiveTopology(cb_, Topology(topology_));
      topology_dirty_ = false;
    }
    const int restart = p->strip_cut && IsStrip(topology_) ? 1 : 0;
    if (restart != restart_) {
      vkCmdSetPrimitiveRestartEnable(cb_, restart ? VK_TRUE : VK_FALSE);
      restart_ = restart;
    }
    if (blend_dirty_) {
      vkCmdSetBlendConstants(cb_, blend_);
      blend_dirty_ = false;
    }
    if (stencil_dirty_) {
      vkCmdSetStencilReference(cb_, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_ref_);
      stencil_dirty_ = false;
    }
    if (p->sample_locations && locations_dirty_) {
      VkSampleLocationsInfoEXT info = {VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT};
      info.sampleLocationsPerPixel = VK_SAMPLE_COUNT_2_BIT;
      info.sampleLocationGridSize = {1, 1};
      info.sampleLocationsCount = 2;
      info.pSampleLocations = locations_;
      vkCmdSetSampleLocationsEXT(cb_, &info);
      locations_dirty_ = false;
    }
    return true;
  }

  void PredicateBegin() {
    // (The device's feature, not the entry point: a loader can resolve it with the extension off.)
    if (!predicate_buffer_ || !device_->conditional_rendering()) return;
    VkConditionalRenderingBeginInfoEXT info = {VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
    info.buffer = predicate_buffer_;
    info.offset = predicate_offset_;
    info.flags = predicate_inverted_ ? VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0;
    vkCmdBeginConditionalRenderingEXT(cb_, &info);
  }
  void PredicateEnd() {
    if (predicate_buffer_ && device_->conditional_rendering()) vkCmdEndConditionalRenderingEXT(cb_);
  }

  VkDescriptorSet AllocateSet(VkDescriptorSetLayout layout) {
    VkDevice d = device_->device();
    for (;;) {
      if (pool_->descriptor_pool >= pool_->descriptor_pools.size()) {
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_SAMPLER, kSetsPerPool * 8},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSetsPerPool * 8},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetsPerPool},
            {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, kSetsPerPool * 2},
            {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, kSetsPerPool * 2},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool * 2},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kSetsPerPool * 6},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsPerPool * 2},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool},
        };
        VkDescriptorPoolCreateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets = kSetsPerPool;
        info.poolSizeCount = uint32_t(std::size(sizes));
        info.pPoolSizes = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(d, &info, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
        pool_->descriptor_pools.push_back(pool);
        device_->CountDescriptorPool();
      }
      VkDescriptorSetAllocateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
      info.descriptorPool = pool_->descriptor_pools[pool_->descriptor_pool];
      info.descriptorSetCount = 1;
      info.pSetLayouts = &layout;
      VkDescriptorSet set = VK_NULL_HANDLE;
      const VkResult r = vkAllocateDescriptorSets(d, &info, &set);
      if (r == VK_SUCCESS) return set;
      if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) return VK_NULL_HANDLE;
      ++pool_->descriptor_pool;
    }
  }

  // Upload memory for root constants (a constant buffer each, kept with the command pool).
  bool AllocateConstants(const void* data, uint32_t bytes, VkDescriptorBufferInfo* out) {
    const uint64_t alignment = std::max<uint64_t>(device_->limits().minUniformBufferOffsetAlignment, 256);
    const uint64_t size = (bytes + 255) & ~uint64_t(255);
    if (pool_->constant_chunk < pool_->constant_chunks.size() &&
        pool_->constant_offset + size > kConstantChunkBytes) {
      ++pool_->constant_chunk;
      pool_->constant_offset = 0;
    }
    if (pool_->constant_chunk >= pool_->constant_chunks.size()) {
      gfx::Ref<gfx::Resource> chunk = device_->CreateBuffer({kConstantChunkBytes, gfx::HeapType::kUpload});
      if (!chunk) return false;
      pool_->constant_chunks.push_back(std::move(chunk));
      pool_->constant_offset = 0;
    }
    Resource* chunk = Get(pool_->constant_chunks[pool_->constant_chunk].get());
    std::memcpy(chunk->mapped + pool_->constant_offset, data, bytes);
    out->buffer = chunk->buffer;
    out->offset = pool_->constant_offset;
    out->range = (bytes + 15) & ~uint32_t(15);
    pool_->constant_offset = (pool_->constant_offset + size + alignment - 1) / alignment * alignment;
    return true;
  }

  // The descriptor set of a draw or dispatch: the descriptors its slots take now, gathered; a set
  // of the same ones made earlier in this command buffer is bound again (root constant buffers and
  // constants are dynamic uniform buffers, their offsets given at the bind), else a new one is
  // written. A set made once stays at one place in descriptor memory across the draws that use
  // it, as D3D12's tables do.
  // False when the set could not be made (out of memory): the draw or dispatch is skipped, never
  // recorded without its descriptors.
  bool BindDescriptors(Root& root, Pipeline* p) {
    if (!p->set_layout || p->slots.empty()) return true;
    if (!root.dirty && root.set_for == p) return true;
    bool constants_ok = true;
    size_t elements = 0;
    for (const BindingSlot& s : p->slots) elements += s.count;
    images_.clear();
    buffers_.clear();
    texels_.clear();
    images_.reserve(elements);
    buffers_.reserve(elements);
    texels_.reserve(elements);
    writes_.clear();
    offsets_.clear();
    for (const BindingSlot& s : p->slots) {
      if (s.source == BindingSlot::Source::kStaticSampler) continue;
      VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      w.dstBinding = s.binding;
      w.descriptorCount = s.count;
      w.descriptorType = s.type;
      const Descriptor* table = nullptr;
      if (s.source == BindingSlot::Source::kTable && root.tables[s.parameter]) {
        table = reinterpret_cast<const Descriptor*>(root.tables[s.parameter]) + s.offset;
      }
      switch (s.type) {
        case VK_DESCRIPTOR_TYPE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
          w.pImageInfo = images_.data() + images_.size();
          for (uint32_t e = 0; e < s.count; ++e) {
            const Descriptor* d = table ? table + e : nullptr;
            VkDescriptorImageInfo info = {};
            // A tracked-layout image is read by shaders only in SHADER_READ_ONLY_OPTIMAL (its
            // barriers put it there for every shader-resource state).
            info.imageLayout = d && d->kind == Descriptor::Kind::kImage && d->tracked_layout
                                   ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                   : VK_IMAGE_LAYOUT_GENERAL;
            if (s.type == VK_DESCRIPTOR_TYPE_SAMPLER || s.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
              info.sampler = d && d->kind == Descriptor::Kind::kSampler ? d->sampler : device_->default_sampler();
            }
            if (s.type != VK_DESCRIPTOR_TYPE_SAMPLER && d &&
                (d->kind == Descriptor::Kind::kImage || d->kind == Descriptor::Kind::kStorageImage)) {
              info.imageView = d->view;
            }
            images_.push_back(info);
          }
          break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
          w.pTexelBufferView = texels_.data() + texels_.size();
          for (uint32_t e = 0; e < s.count; ++e) {
            const Descriptor* d = table ? table + e : nullptr;
            VkBufferView view = VK_NULL_HANDLE;
            if (d && d->kind == Descriptor::Kind::kBuffer && d->resource && d->range) {
              view = device_->BufferView(d->resource, d->format, d->offset, d->range, pool_);
            }
            texels_.push_back(view);
          }
          break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: {
          // The buffer and range in the set, the offset at the bind (a constant buffer view: up to
          // the device's largest range, less at the buffer's end).
          w.pBufferInfo = buffers_.data() + buffers_.size();
          VkDescriptorBufferInfo info = {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
          uint64_t offset = 0;
          if (s.source == BindingSlot::Source::kRootCbv) {
            if (Resource* r = device_->FindBuffer(root.cbvs[s.parameter], &offset)) {
              info = {r->buffer, 0, std::min<uint64_t>(r->size - offset, device_->limits().maxUniformBufferRange)};
            }
          } else {
            constants_ok &= AllocateConstants(root.constants[s.parameter], s.constants * sizeof(uint32_t), &info);
            offset = info.offset;
            info.offset = 0;
          }
          if (!info.buffer) {
            // Nothing bound: a range of the constants' memory, as a null descriptor would read.
            constants_ok &= AllocateConstants(kZeros, sizeof(kZeros), &info);
            offset = info.offset;
            info.offset = 0;
          }
          buffers_.push_back(info);
          offsets_.push_back(uint32_t(offset));
          break;
        }
        default: {
          w.pBufferInfo = buffers_.data() + buffers_.size();
          for (uint32_t e = 0; e < s.count; ++e) {
            VkDescriptorBufferInfo info = {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
            if (s.source == BindingSlot::Source::kRootCbv && e == 0) {
              uint64_t offset = 0;
              if (Resource* r = device_->FindBuffer(root.cbvs[s.parameter], &offset)) {
                info = {r->buffer, offset, std::min<uint64_t>(r->size - offset, device_->limits().maxUniformBufferRange)};
              }
            } else if (s.source == BindingSlot::Source::kRootConstants && e == 0) {
              constants_ok &= AllocateConstants(root.constants[s.parameter], s.constants * sizeof(uint32_t), &info);
            } else if (const Descriptor* d = table ? table + e : nullptr;
                       d && (d->kind == Descriptor::Kind::kBuffer || d->kind == Descriptor::Kind::kCbv) && d->buffer) {
              info = {d->buffer, d->offset, d->range ? d->range : VK_WHOLE_SIZE};
            }
            buffers_.push_back(info);
          }
          break;
        }
      }
      writes_.push_back(w);
    }
    if (!constants_ok) {
      static bool logged = false;
      if (!logged) REXLOG_WARN("[vulkan] no memory for draw constants: draws skipped");
      logged = true;
      return false;
    }
    // The set's contents as a key: every descriptor gathered, in order (the writes point into the
    // three arrays in slot order).
    key_.clear();
    key_.push_back(reinterpret_cast<uint64_t>(p->set_layout));
    for (const VkDescriptorImageInfo& i : images_) {
      key_.push_back(reinterpret_cast<uint64_t>(i.imageView));
      key_.push_back(reinterpret_cast<uint64_t>(i.sampler));
    }
    for (const VkDescriptorBufferInfo& b : buffers_) {
      key_.push_back(reinterpret_cast<uint64_t>(b.buffer));
      key_.push_back(b.offset);
      key_.push_back(b.range);
    }
    for (VkBufferView v : texels_) key_.push_back(reinterpret_cast<uint64_t>(v));
    const uint64_t hash = XXH3_64bits(key_.data(), key_.size() * sizeof(uint64_t));
    VkDescriptorSet set = VK_NULL_HANDLE;
    auto range = sets_.equal_range(hash);
    for (auto it = range.first; it != range.second; ++it) {
      if (it->second.key == key_) {
        set = it->second.set;
        break;
      }
    }
    if (!set) {
      set = AllocateSet(p->set_layout);
      if (!set) {
        REXLOG_WARN("[vulkan] no descriptor set");
        return false;
      }
      for (VkWriteDescriptorSet& w : writes_) w.dstSet = set;
      if (!writes_.empty()) {
        vkUpdateDescriptorSets(device_->device(), uint32_t(writes_.size()), writes_.data(), 0, nullptr);
      }
      sets_.emplace(hash, CachedSet{key_, set});
    }
    vkCmdBindDescriptorSets(cb_, p->bind_point, p->layout, 0, 1, &set, uint32_t(offsets_.size()), offsets_.data());
    root.dirty = false;
    root.set_for = p;
    return true;
  }

  Device* device_;
  Fence* fence_;
  CommandPool* pool_ = nullptr;
  VkCommandBuffer cb_ = VK_NULL_HANDLE;
  Root graphics_, compute_;
  Pipeline* graphics_pipeline_ = nullptr;
  Pipeline* compute_pipeline_ = nullptr;
  Pipeline* bound_graphics_ = nullptr;
  Pipeline* bound_compute_ = nullptr;
  Descriptor rtvs_[8];
  uint32_t rtv_count_ = 0;
  Descriptor dsv_;
  bool has_dsv_ = false;
  bool rendering_ = false;
  uint32_t rendering_count_ = 0;
  VkImageView rendering_colors_[8] = {};
  VkImageView rendering_depth_ = VK_NULL_HANDLE;
  bool rendering_stencil_ = false;
  uint32_t rendering_width_ = 0, rendering_height_ = 0;
  VkViewport viewport_ = {0, 1, 1, -1, 0, 1};
  VkRect2D scissor_ = {};
  gfx::PrimitiveTopology topology_ = gfx::PrimitiveTopology::kTriangleList;
  uint32_t stencil_ref_ = 0;
  float blend_[4] = {};
  bool viewport_dirty_ = true, scissor_dirty_ = true, topology_dirty_ = true, blend_dirty_ = true,
       stencil_dirty_ = true;
  int restart_ = -1;
  VkSampleLocationEXT locations_[2] = {{0.75f, 0.75f}, {0.25f, 0.25f}};
  bool locations_dirty_ = true;
  VkBuffer predicate_buffer_ = VK_NULL_HANDLE;
  uint64_t predicate_offset_ = 0;
  bool predicate_inverted_ = false;
  VkQueryPool trace_pool_ = VK_NULL_HANDLE;
  std::vector<std::pair<TraceKind, uint64_t>> trace_labels_;
  // BindDescriptors' scratch, and the sets made in this command buffer by their contents.
  std::vector<VkDescriptorImageInfo> images_;
  std::vector<VkDescriptorBufferInfo> buffers_;
  std::vector<VkBufferView> texels_;
  std::vector<VkWriteDescriptorSet> writes_;
  std::vector<VkImageMemoryBarrier2> image_barriers_;  // ResourceBarrier's tracked-layout transitions
  std::vector<uint32_t> offsets_;
  std::vector<uint64_t> key_;
  struct CachedSet {
    std::vector<uint64_t> key;
    VkDescriptorSet set;
  };
  std::unordered_multimap<uint64_t, CachedSet> sets_;
  static constexpr uint32_t kZeros[64] = {};
};

}  // namespace

std::unique_ptr<gfx::CommandSink> CreateSink(Device* device, Fence* fence) {
  return std::make_unique<Sink>(device, fence);
}

VkCommandBuffer NativeCommands(gfx::CommandSink& sink) { return static_cast<Sink&>(sink).Native(); }

}  // namespace renderer::vulkan
