#include "gfx/command_list.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace renderer::gfx {

enum class CommandList::Op : uint16_t {
  kBegin,
  kSubmit,
  kResourceBarrier,
  kSetDescriptorHeaps,
  kSetPipelineState,
  kSetComputeRootSignature,
  kSetGraphicsRootSignature,
  kSetComputeRootDescriptorTable,
  kSetGraphicsRootDescriptorTable,
  kSetComputeRoot32BitConstants,
  kSetGraphicsRoot32BitConstants,
  kSetGraphicsRootConstantBufferView,
  kDispatch,
  kDrawInstanced,
  kDrawIndexedInstanced,
  kCopyBufferRegion,
  kCopyTextureRegion,
  kIASetPrimitiveTopology,
  kIASetIndexBuffer,
  kRSSetViewports,
  kRSSetScissorRects,
  kOMSetRenderTargets,
  kOMSetStencilRef,
  kOMSetBlendFactor,
  kClearDepthStencilView,
  kClearUnorderedAccessViewUint,
  kBeginQuery,
  kEndQuery,
  kResolveQueryData,
  kSetPredication,
  kSetSamplePositions,
  kClearRenderTargetView,
  kExternal,
  // GPU profiling (SetProfiler).
  kProfileMark,
  kProfileFrame,
};

namespace {

// A chunk is handed to the worker once it holds this much, so the worker replays while the
// calling thread records (a race frame logs about a megabyte).
constexpr size_t kChunkBytes = 32 * 1024;

struct Header {
  uint16_t op;
  uint16_t reserved;
  uint32_t size;  // of the payload, a multiple of 8
};

constexpr size_t Align8(size_t n) { return (n + 7) & ~size_t(7); }

// Payloads (plain data, copied with memcpy).
struct RootTable {
  uint32_t index;
  GpuDescriptor table;
};
struct RootConstants {
  uint32_t index, count, offset;
};
struct RootCbv {
  uint32_t index;
  GpuAddress address;
};
struct DrawArgs {
  uint32_t a, b, c;
  int32_t d;
  uint32_t e;
};
struct BufferCopy {
  Resource* dest;
  uint64_t dest_offset;
  Resource* source;
  uint64_t source_offset;
  uint64_t bytes;
};
struct TextureCopy {
  TextureCopyLocation dest, source;
  uint32_t x, y, z;
  uint32_t has_box;
  Box box;
};
struct IndexBuffer {
  uint32_t has_view;
  IndexBufferView view;
};
struct RenderTargets {
  uint32_t count;
  uint32_t single, has_dsv;
  CpuDescriptor dsv;
  uint32_t handles;  // RTV handles following
};
struct ClearDepth {
  CpuDescriptor dsv;
  ClearFlags flags;
  float depth;
  uint8_t stencil;
  uint32_t rect_count;
};
struct ClearRtv {
  CpuDescriptor rtv;
  float color[4];
  uint32_t rect_count;
};
struct ClearUavUint {
  GpuDescriptor gpu;
  CpuDescriptor cpu;
  Resource* resource;
  uint32_t values[4];
  uint32_t rect_count;
};
struct Query {
  QueryHeap* heap;
  QueryType type;
  uint32_t index;
};
struct QueryResolve {
  QueryHeap* heap;
  QueryType type;
  uint32_t start, count;
  Resource* dest;
  uint64_t dest_offset;
};
struct Predication {
  Resource* buffer;
  uint64_t offset;
  PredicationOp op;
};
struct SamplePositions {
  uint32_t samples, pixels;
  uint32_t has_positions;
};

template <typename T>
T Read(const uint8_t*& p) {
  T value;
  std::memcpy(&value, p, sizeof(T));
  p += sizeof(T);
  return value;
}

// The 8-aligned array after a record's fixed part.
const uint8_t* AlignedArray(const uint8_t* p) {
  return reinterpret_cast<const uint8_t*>(Align8(reinterpret_cast<uintptr_t>(p)));
}

}  // namespace

CommandList::CommandList(std::unique_ptr<CommandSink> sink) : sink_(std::move(sink)) {}

CommandList::~CommandList() { SetDeferred(false); }

void CommandList::SetDeferred(bool deferred) {
  if (deferred == deferred_) return;
  if (deferred) {
    stop_ = false;
    deferred_ = true;
    worker_ = std::thread([this] { WorkerMain(); });
    return;
  }
  if (open_ && open_->used) HandOver();
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  work_ready_.notify_all();
  if (worker_.joinable()) worker_.join();
  deferred_ = false;
}

void CommandList::CallExternal(std::shared_ptr<External> call) {
  if (!call) return;
  BeforeWork();
  if (!deferred_) {
    if (!call->Record(*sink_)) failed_ = true;
    return;
  }
  // The record holds its holder; the worker deletes it when it runs the record.
  auto* holder = new std::shared_ptr<External>(std::move(call));
  std::memcpy(Record(Op::kExternal, sizeof(holder)), &holder, sizeof(holder));
}

uint8_t* CommandList::Record(Op op, size_t size) {
  const size_t payload = Align8(size);
  const size_t need = sizeof(Header) + payload;
  if (open_ && open_->used + need > kChunkBytes && open_->used) HandOver();
  if (!open_) {
    std::lock_guard lock(mutex_);
    if (!spare_.empty()) {
      open_ = std::move(spare_.back());
      spare_.pop_back();
    }
  }
  if (!open_) {
    open_ = std::make_unique<Chunk>();
    open_->bytes.resize(kChunkBytes);
  }
  std::vector<uint8_t>& bytes = open_->bytes;
  const size_t at = open_->used;
  if (at + need > bytes.size()) bytes.resize(at + need);  // a record larger than a chunk
  open_->used = at + need;
  // FM4_DEBUG_DRAW_CPU_OLD bit 8 (test aid): zero-filled first, as vector::resize did.
  static const bool zero = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_DRAW_CPU_OLD");
    return v && (std::strtoul(v, nullptr, 0) & 8) != 0;
  }();
  if (zero) std::memset(bytes.data() + at, 0, need);
  const Header header = {uint16_t(op), 0, uint32_t(payload)};
  std::memcpy(bytes.data() + at, &header, sizeof(header));
  return bytes.data() + at + sizeof(Header);
}

void CommandList::HandOver() {
  if (!open_ || !open_->used) return;
  {
    std::lock_guard lock(mutex_);
    queue_chunks_.push_back(std::move(open_));
  }
  work_ready_.notify_one();
}

bool CommandList::Begin(CommandPool* pool) {
  recorded_pass_ = kNoPass;  // the list's first work gets its pass's timestamp
  if (!deferred_) {
    if (!sink_->Begin(pool)) return false;
    if (profiler_) direct_block_ = profiler_->Open(*sink_, direct_frame_);
    return true;
  }
  std::memcpy(Record(Op::kBegin, sizeof(pool)), &pool, sizeof(pool));
  return !failed_.load(std::memory_order_relaxed);
}

void CommandList::ProfileFrame(uint32_t frame) {
  if (!profiler_) return;
  if (!deferred_) {
    direct_frame_ = frame;
    return;
  }
  std::memcpy(Record(Op::kProfileFrame, sizeof(frame)), &frame, sizeof(frame));
}

void CommandList::BeforeWork() {
  if (!profiler_ || (uint8_t(pass_) == recorded_pass_ && pass_tag_ == recorded_tag_)) return;
  recorded_tag_ = pass_tag_;
  if (!deferred_) {
    recorded_pass_ = uint8_t(pass_);
    profiler_->Mark(direct_block_, *sink_, pass_, pass_tag_);
    return;
  }
  const uint8_t pass = uint8_t(pass_);
  uint8_t* mark = Record(Op::kProfileMark, sizeof(pass) + sizeof(pass_tag_));
  std::memcpy(mark, &pass, sizeof(pass));
  std::memcpy(mark + sizeof(pass), &pass_tag_, sizeof(pass_tag_));
  recorded_pass_ = pass;
}

bool CommandList::Submit(uint64_t fence_value) {
  if (!deferred_) {
    if (direct_block_ >= 0) {
      profiler_->Close(direct_block_, *sink_, fence_value);
      direct_block_ = -1;
    }
    if (!sink_->Submit(fence_value)) return false;
    submitted_.store(fence_value, std::memory_order_release);
    return true;
  }
  std::memcpy(Record(Op::kSubmit, sizeof(fence_value)), &fence_value, sizeof(fence_value));
  HandOver();
  return !failed_.load(std::memory_order_relaxed);
}

bool CommandList::WaitSubmitted(uint64_t fence_value) {
  if (submitted_.load(std::memory_order_acquire) >= fence_value) return !failed_;
  if (!deferred_) return !failed_;
  std::unique_lock lock(mutex_);
  submitted_cv_.wait(lock, [&] {
    return submitted_.load(std::memory_order_acquire) >= fence_value || failed_.load();
  });
  return !failed_;
}

void CommandList::WaitReplayed() {
  if (!deferred_) return;
  HandOver();
  std::unique_lock lock(mutex_);
  replayed_cv_.wait(lock, [&] { return queue_chunks_.empty() && !replaying_; });
}

void CommandList::WorkerMain() {
  for (;;) {
    std::unique_ptr<Chunk> chunk;
    {
      std::unique_lock lock(mutex_);
      work_ready_.wait(lock, [&] { return stop_ || !queue_chunks_.empty(); });
      if (queue_chunks_.empty()) return;  // stopping, everything replayed
      chunk = std::move(queue_chunks_.front());
      queue_chunks_.pop_front();
      replaying_ = true;
    }
    const auto start = std::chrono::steady_clock::now();
    if (!failed_ && !Replay(*chunk)) {
      failed_ = true;
      std::lock_guard lock(mutex_);
      submitted_cv_.notify_all();
    }
    worker_ns_.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() - start)
                                      .count()),
                         std::memory_order_relaxed);
    chunk->used = 0;
    std::lock_guard lock(mutex_);
    spare_.push_back(std::move(chunk));
    replaying_ = false;
    if (queue_chunks_.empty()) replayed_cv_.notify_all();
  }
}

bool CommandList::Replay(const Chunk& chunk) {
  CommandSink& s = *sink_;
  const uint8_t* p = chunk.bytes.data();
  const uint8_t* end = chunk.bytes.data() + chunk.used;
  while (p < end) {
    const Header header = Read<Header>(p);
    const uint8_t* next = p + header.size;
    switch (Op(header.op)) {
      case Op::kBegin: {
        if (!s.Begin(Read<CommandPool*>(p))) return false;
        if (profiler_) worker_block_ = profiler_->Open(s, worker_frame_);
        break;
      }
      case Op::kSubmit: {
        const uint64_t value = Read<uint64_t>(p);
        if (profiler_) {
          profiler_->Close(worker_block_, s, value);
          worker_block_ = -1;
        }
        if (!s.Submit(value)) return false;
        submitted_.store(value, std::memory_order_release);
        {
          std::lock_guard lock(mutex_);
        }
        submitted_cv_.notify_all();
        break;
      }
      case Op::kProfileMark: {
        const GpuPass pass = GpuPass(Read<uint8_t>(p));
        const uint16_t tag = Read<uint16_t>(p);
        if (profiler_) profiler_->Mark(worker_block_, s, pass, tag);
        break;
      }
      case Op::kProfileFrame:
        worker_frame_ = Read<uint32_t>(p);
        break;
      case Op::kExternal: {
        auto* holder = Read<std::shared_ptr<External>*>(p);
        const bool recorded = (*holder)->Record(s);
        delete holder;
        if (!recorded) return false;
        break;
      }
      case Op::kResourceBarrier: {
        const uint32_t count = Read<uint32_t>(p);
        s.ResourceBarrier(count, reinterpret_cast<const Barrier*>(AlignedArray(p)));
        break;
      }
      case Op::kSetDescriptorHeaps: {
        const uint32_t count = Read<uint32_t>(p);
        s.SetDescriptorHeaps(count, reinterpret_cast<DescriptorHeap* const*>(AlignedArray(p)));
        break;
      }
      case Op::kSetPipelineState:
        s.SetPipelineState(Read<Pipeline*>(p));
        break;
      case Op::kSetComputeRootSignature:
        s.SetComputeRootSignature(Read<PipelineLayout*>(p));
        break;
      case Op::kSetGraphicsRootSignature:
        s.SetGraphicsRootSignature(Read<PipelineLayout*>(p));
        break;
      case Op::kSetComputeRootDescriptorTable: {
        const RootTable t = Read<RootTable>(p);
        s.SetComputeRootDescriptorTable(t.index, t.table);
        break;
      }
      case Op::kSetGraphicsRootDescriptorTable: {
        const RootTable t = Read<RootTable>(p);
        s.SetGraphicsRootDescriptorTable(t.index, t.table);
        break;
      }
      case Op::kSetComputeRoot32BitConstants: {
        const RootConstants c = Read<RootConstants>(p);
        s.SetComputeRoot32BitConstants(c.index, c.count, p, c.offset);
        break;
      }
      case Op::kSetGraphicsRoot32BitConstants: {
        const RootConstants c = Read<RootConstants>(p);
        s.SetGraphicsRoot32BitConstants(c.index, c.count, p, c.offset);
        break;
      }
      case Op::kSetGraphicsRootConstantBufferView: {
        const RootCbv c = Read<RootCbv>(p);
        s.SetGraphicsRootConstantBufferView(c.index, c.address);
        break;
      }
      case Op::kDispatch: {
        const DrawArgs a = Read<DrawArgs>(p);
        s.Dispatch(a.a, a.b, a.c);
        break;
      }
      case Op::kDrawInstanced: {
        const DrawArgs a = Read<DrawArgs>(p);
        s.DrawInstanced(a.a, a.b, a.c, uint32_t(a.d));
        break;
      }
      case Op::kDrawIndexedInstanced: {
        const DrawArgs a = Read<DrawArgs>(p);
        s.DrawIndexedInstanced(a.a, a.b, a.c, a.d, a.e);
        break;
      }
      case Op::kCopyBufferRegion: {
        const BufferCopy c = Read<BufferCopy>(p);
        s.CopyBufferRegion(c.dest, c.dest_offset, c.source, c.source_offset, c.bytes);
        break;
      }
      case Op::kCopyTextureRegion: {
        const TextureCopy c = Read<TextureCopy>(p);
        s.CopyTextureRegion(c.dest, c.x, c.y, c.z, c.source, c.has_box ? &c.box : nullptr);
        break;
      }
      case Op::kIASetPrimitiveTopology:
        s.IASetPrimitiveTopology(Read<PrimitiveTopology>(p));
        break;
      case Op::kIASetIndexBuffer: {
        const IndexBuffer b = Read<IndexBuffer>(p);
        s.IASetIndexBuffer(b.has_view ? &b.view : nullptr);
        break;
      }
      case Op::kRSSetViewports: {
        const uint32_t count = Read<uint32_t>(p);
        s.RSSetViewports(count, reinterpret_cast<const Viewport*>(AlignedArray(p)));
        break;
      }
      case Op::kRSSetScissorRects: {
        const uint32_t count = Read<uint32_t>(p);
        s.RSSetScissorRects(count, reinterpret_cast<const Rect*>(AlignedArray(p)));
        break;
      }
      case Op::kOMSetRenderTargets: {
        const RenderTargets t = Read<RenderTargets>(p);
        s.OMSetRenderTargets(t.count,
                             t.handles ? reinterpret_cast<const CpuDescriptor*>(AlignedArray(p)) : nullptr,
                             t.single != 0, t.has_dsv ? &t.dsv : nullptr);
        break;
      }
      case Op::kOMSetStencilRef:
        s.OMSetStencilRef(Read<uint32_t>(p));
        break;
      case Op::kOMSetBlendFactor: {
        float factor[4];
        std::memcpy(factor, p, sizeof(factor));
        s.OMSetBlendFactor(factor);
        break;
      }
      case Op::kClearDepthStencilView: {
        const ClearDepth c = Read<ClearDepth>(p);
        s.ClearDepthStencilView(c.dsv, c.flags, c.depth, c.stencil, c.rect_count,
                                c.rect_count ? reinterpret_cast<const Rect*>(AlignedArray(p)) : nullptr);
        break;
      }
      case Op::kClearRenderTargetView: {
        const ClearRtv c = Read<ClearRtv>(p);
        s.ClearRenderTargetView(c.rtv, c.color, c.rect_count,
                                c.rect_count ? reinterpret_cast<const Rect*>(AlignedArray(p)) : nullptr);
        break;
      }
      case Op::kClearUnorderedAccessViewUint: {
        const ClearUavUint c = Read<ClearUavUint>(p);
        s.ClearUnorderedAccessViewUint(
            c.gpu, c.cpu, c.resource, c.values, c.rect_count,
            c.rect_count ? reinterpret_cast<const Rect*>(AlignedArray(p)) : nullptr);
        break;
      }
      case Op::kBeginQuery: {
        const Query q = Read<Query>(p);
        s.BeginQuery(q.heap, q.type, q.index);
        break;
      }
      case Op::kEndQuery: {
        const Query q = Read<Query>(p);
        s.EndQuery(q.heap, q.type, q.index);
        break;
      }
      case Op::kResolveQueryData: {
        const QueryResolve r = Read<QueryResolve>(p);
        s.ResolveQueryData(r.heap, r.type, r.start, r.count, r.dest, r.dest_offset);
        break;
      }
      case Op::kSetPredication: {
        const Predication pr = Read<Predication>(p);
        s.SetPredication(pr.buffer, pr.offset, pr.op);
        break;
      }
      case Op::kSetSamplePositions: {
        const SamplePositions sp = Read<SamplePositions>(p);
        s.SetSamplePositions(
            sp.samples, sp.pixels,
            sp.has_positions ? reinterpret_cast<const SamplePosition*>(AlignedArray(p)) : nullptr);
        break;
      }
    }
    p = next;
  }
  return true;
}

// Records with a fixed part and a trailing array: the array starts 8-aligned after the fixed part.
namespace {
template <typename Fixed>
size_t WithArray(size_t array_bytes) {
  return Align8(sizeof(Fixed)) + array_bytes;
}
template <typename Fixed>
uint8_t* ArrayAt(uint8_t* payload) {
  return payload + Align8(sizeof(Fixed));
}
}  // namespace

void CommandList::ResourceBarrier(uint32_t count, const Barrier* barriers) {
  if (!deferred_) return sink_->ResourceBarrier(count, barriers);
  const size_t bytes = count * sizeof(Barrier);
  uint8_t* p = Record(Op::kResourceBarrier, WithArray<uint32_t>(bytes));
  std::memcpy(p, &count, sizeof(count));
  std::memcpy(ArrayAt<uint32_t>(p), barriers, bytes);
}

void CommandList::SetDescriptorHeaps(uint32_t count, DescriptorHeap* const* heaps) {
  if (!deferred_) return sink_->SetDescriptorHeaps(count, heaps);
  const size_t bytes = count * sizeof(DescriptorHeap*);
  uint8_t* p = Record(Op::kSetDescriptorHeaps, WithArray<uint32_t>(bytes));
  std::memcpy(p, &count, sizeof(count));
  std::memcpy(ArrayAt<uint32_t>(p), heaps, bytes);
}

void CommandList::SetPipelineState(Pipeline* pipeline) {
  if (!deferred_) return sink_->SetPipelineState(pipeline);
  std::memcpy(Record(Op::kSetPipelineState, sizeof(pipeline)), &pipeline, sizeof(pipeline));
}

void CommandList::SetComputeRootSignature(PipelineLayout* layout) {
  if (!deferred_) return sink_->SetComputeRootSignature(layout);
  std::memcpy(Record(Op::kSetComputeRootSignature, sizeof(layout)), &layout, sizeof(layout));
}

void CommandList::SetGraphicsRootSignature(PipelineLayout* layout) {
  if (!deferred_) return sink_->SetGraphicsRootSignature(layout);
  std::memcpy(Record(Op::kSetGraphicsRootSignature, sizeof(layout)), &layout, sizeof(layout));
}

void CommandList::SetComputeRootDescriptorTable(uint32_t index, GpuDescriptor table) {
  if (!deferred_) return sink_->SetComputeRootDescriptorTable(index, table);
  const RootTable t = {index, table};
  std::memcpy(Record(Op::kSetComputeRootDescriptorTable, sizeof(t)), &t, sizeof(t));
}

void CommandList::SetGraphicsRootDescriptorTable(uint32_t index, GpuDescriptor table) {
  if (!deferred_) return sink_->SetGraphicsRootDescriptorTable(index, table);
  const RootTable t = {index, table};
  std::memcpy(Record(Op::kSetGraphicsRootDescriptorTable, sizeof(t)), &t, sizeof(t));
}

void CommandList::SetComputeRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                               uint32_t offset) {
  if (!deferred_) return sink_->SetComputeRoot32BitConstants(index, count, data, offset);
  const RootConstants c = {index, count, offset};
  uint8_t* p = Record(Op::kSetComputeRoot32BitConstants, sizeof(c) + count * 4);
  std::memcpy(p, &c, sizeof(c));
  std::memcpy(p + sizeof(c), data, count * 4);
}

void CommandList::SetGraphicsRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                                uint32_t offset) {
  if (!deferred_) return sink_->SetGraphicsRoot32BitConstants(index, count, data, offset);
  const RootConstants c = {index, count, offset};
  uint8_t* p = Record(Op::kSetGraphicsRoot32BitConstants, sizeof(c) + count * 4);
  std::memcpy(p, &c, sizeof(c));
  std::memcpy(p + sizeof(c), data, count * 4);
}

void CommandList::SetGraphicsRootConstantBufferView(uint32_t index, GpuAddress address) {
  if (!deferred_) return sink_->SetGraphicsRootConstantBufferView(index, address);
  const RootCbv c = {index, address};
  std::memcpy(Record(Op::kSetGraphicsRootConstantBufferView, sizeof(c)), &c, sizeof(c));
}

void CommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
  BeforeWork();
  if (!deferred_) return sink_->Dispatch(x, y, z);
  const DrawArgs a = {x, y, z, 0, 0};
  std::memcpy(Record(Op::kDispatch, sizeof(a)), &a, sizeof(a));
}

void CommandList::DrawInstanced(uint32_t vertices, uint32_t instances, uint32_t first_vertex,
                                uint32_t first_instance) {
  BeforeWork();
  if (!deferred_) return sink_->DrawInstanced(vertices, instances, first_vertex, first_instance);
  const DrawArgs a = {vertices, instances, first_vertex, int32_t(first_instance), 0};
  std::memcpy(Record(Op::kDrawInstanced, sizeof(a)), &a, sizeof(a));
}

void CommandList::DrawIndexedInstanced(uint32_t indices, uint32_t instances, uint32_t first_index,
                                       int32_t base_vertex, uint32_t first_instance) {
  BeforeWork();
  if (!deferred_) {
    return sink_->DrawIndexedInstanced(indices, instances, first_index, base_vertex, first_instance);
  }
  const DrawArgs a = {indices, instances, first_index, base_vertex, first_instance};
  std::memcpy(Record(Op::kDrawIndexedInstanced, sizeof(a)), &a, sizeof(a));
}

void CommandList::CopyBufferRegion(Resource* dest, uint64_t dest_offset, Resource* source,
                                   uint64_t source_offset, uint64_t bytes) {
  BeforeWork();
  if (!deferred_) return sink_->CopyBufferRegion(dest, dest_offset, source, source_offset, bytes);
  const BufferCopy c = {dest, dest_offset, source, source_offset, bytes};
  std::memcpy(Record(Op::kCopyBufferRegion, sizeof(c)), &c, sizeof(c));
}

void CommandList::CopyTextureRegion(const TextureCopyLocation& dest, uint32_t x, uint32_t y,
                                    uint32_t z, const TextureCopyLocation& source, const Box* box) {
  BeforeWork();
  if (!deferred_) return sink_->CopyTextureRegion(dest, x, y, z, source, box);
  TextureCopy c = {dest, source, x, y, z, box != nullptr, {}};
  if (box) c.box = *box;
  std::memcpy(Record(Op::kCopyTextureRegion, sizeof(c)), &c, sizeof(c));
}

void CommandList::IASetPrimitiveTopology(PrimitiveTopology topology) {
  if (!deferred_) return sink_->IASetPrimitiveTopology(topology);
  std::memcpy(Record(Op::kIASetPrimitiveTopology, sizeof(topology)), &topology, sizeof(topology));
}

void CommandList::IASetIndexBuffer(const IndexBufferView* view) {
  if (!deferred_) return sink_->IASetIndexBuffer(view);
  IndexBuffer b = {view != nullptr, {}};
  if (view) b.view = *view;
  std::memcpy(Record(Op::kIASetIndexBuffer, sizeof(b)), &b, sizeof(b));
}

void CommandList::RSSetViewports(uint32_t count, const Viewport* viewports) {
  if (!deferred_) return sink_->RSSetViewports(count, viewports);
  const size_t bytes = count * sizeof(Viewport);
  uint8_t* p = Record(Op::kRSSetViewports, WithArray<uint32_t>(bytes));
  std::memcpy(p, &count, sizeof(count));
  std::memcpy(ArrayAt<uint32_t>(p), viewports, bytes);
}

void CommandList::RSSetScissorRects(uint32_t count, const Rect* rects) {
  if (!deferred_) return sink_->RSSetScissorRects(count, rects);
  const size_t bytes = count * sizeof(Rect);
  uint8_t* p = Record(Op::kRSSetScissorRects, WithArray<uint32_t>(bytes));
  std::memcpy(p, &count, sizeof(count));
  std::memcpy(ArrayAt<uint32_t>(p), rects, bytes);
}

void CommandList::OMSetRenderTargets(uint32_t count, const CpuDescriptor* rtvs, bool single,
                                     const CpuDescriptor* dsv) {
  if (!deferred_) return sink_->OMSetRenderTargets(count, rtvs, single, dsv);
  RenderTargets t = {count, single, dsv != nullptr, {}, 0};
  if (dsv) t.dsv = *dsv;
  t.handles = rtvs && count ? (single ? 1u : count) : 0u;
  const size_t bytes = t.handles * sizeof(CpuDescriptor);
  uint8_t* p = Record(Op::kOMSetRenderTargets, WithArray<RenderTargets>(bytes));
  std::memcpy(p, &t, sizeof(t));
  if (bytes) std::memcpy(ArrayAt<RenderTargets>(p), rtvs, bytes);
}

void CommandList::OMSetStencilRef(uint32_t ref) {
  if (!deferred_) return sink_->OMSetStencilRef(ref);
  std::memcpy(Record(Op::kOMSetStencilRef, sizeof(ref)), &ref, sizeof(ref));
}

void CommandList::OMSetBlendFactor(const float factor[4]) {
  if (!deferred_) return sink_->OMSetBlendFactor(factor);
  std::memcpy(Record(Op::kOMSetBlendFactor, 4 * sizeof(float)), factor, 4 * sizeof(float));
}

void CommandList::ClearDepthStencilView(CpuDescriptor dsv, ClearFlags flags, float depth,
                                        uint8_t stencil, uint32_t rect_count, const Rect* rects) {
  BeforeWork();
  if (!deferred_) return sink_->ClearDepthStencilView(dsv, flags, depth, stencil, rect_count, rects);
  const ClearDepth c = {dsv, flags, depth, stencil, rects ? rect_count : 0};
  const size_t bytes = c.rect_count * sizeof(Rect);
  uint8_t* p = Record(Op::kClearDepthStencilView, WithArray<ClearDepth>(bytes));
  std::memcpy(p, &c, sizeof(c));
  if (bytes) std::memcpy(ArrayAt<ClearDepth>(p), rects, bytes);
}

void CommandList::ClearRenderTargetView(CpuDescriptor rtv, const float color[4], uint32_t rect_count,
                                        const Rect* rects) {
  BeforeWork();
  if (!deferred_) return sink_->ClearRenderTargetView(rtv, color, rect_count, rects);
  ClearRtv c = {rtv, {}, rects ? rect_count : 0};
  std::memcpy(c.color, color, sizeof(c.color));
  const size_t bytes = c.rect_count * sizeof(Rect);
  uint8_t* p = Record(Op::kClearRenderTargetView, WithArray<ClearRtv>(bytes));
  std::memcpy(p, &c, sizeof(c));
  if (bytes) std::memcpy(ArrayAt<ClearRtv>(p), rects, bytes);
}

void CommandList::ClearUnorderedAccessViewUint(GpuDescriptor gpu, CpuDescriptor cpu,
                                               Resource* resource, const uint32_t values[4],
                                               uint32_t rect_count, const Rect* rects) {
  BeforeWork();
  if (!deferred_) {
    return sink_->ClearUnorderedAccessViewUint(gpu, cpu, resource, values, rect_count, rects);
  }
  ClearUavUint c = {gpu, cpu, resource, {}, rects ? rect_count : 0};
  std::memcpy(c.values, values, sizeof(c.values));
  const size_t bytes = c.rect_count * sizeof(Rect);
  uint8_t* p = Record(Op::kClearUnorderedAccessViewUint, WithArray<ClearUavUint>(bytes));
  std::memcpy(p, &c, sizeof(c));
  if (bytes) std::memcpy(ArrayAt<ClearUavUint>(p), rects, bytes);
}

void CommandList::BeginQuery(QueryHeap* heap, QueryType type, uint32_t index) {
  if (!deferred_) return sink_->BeginQuery(heap, type, index);
  const Query q = {heap, type, index};
  std::memcpy(Record(Op::kBeginQuery, sizeof(q)), &q, sizeof(q));
}

void CommandList::EndQuery(QueryHeap* heap, QueryType type, uint32_t index) {
  if (!deferred_) return sink_->EndQuery(heap, type, index);
  const Query q = {heap, type, index};
  std::memcpy(Record(Op::kEndQuery, sizeof(q)), &q, sizeof(q));
}

void CommandList::ResolveQueryData(QueryHeap* heap, QueryType type, uint32_t start, uint32_t count,
                                   Resource* dest, uint64_t dest_offset) {
  if (!deferred_) return sink_->ResolveQueryData(heap, type, start, count, dest, dest_offset);
  const QueryResolve r = {heap, type, start, count, dest, dest_offset};
  std::memcpy(Record(Op::kResolveQueryData, sizeof(r)), &r, sizeof(r));
}

void CommandList::SetPredication(Resource* buffer, uint64_t offset, PredicationOp op) {
  if (!deferred_) return sink_->SetPredication(buffer, offset, op);
  const Predication pr = {buffer, offset, op};
  std::memcpy(Record(Op::kSetPredication, sizeof(pr)), &pr, sizeof(pr));
}

void CommandList::SetSamplePositions(uint32_t samples_per_pixel, uint32_t pixels,
                                     const SamplePosition* positions) {
  if (!deferred_) return sink_->SetSamplePositions(samples_per_pixel, pixels, positions);
  const SamplePositions s = {samples_per_pixel, pixels, positions != nullptr};
  const size_t bytes = positions ? samples_per_pixel * pixels * sizeof(SamplePosition) : 0;
  uint8_t* p = Record(Op::kSetSamplePositions, WithArray<SamplePositions>(bytes));
  std::memcpy(p, &s, sizeof(s));
  if (bytes) std::memcpy(ArrayAt<SamplePositions>(p), positions, bytes);
}

}  // namespace renderer::gfx
