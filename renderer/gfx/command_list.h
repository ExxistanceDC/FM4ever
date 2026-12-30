// CommandList: what the native executor
// records GPU commands into (the gfx layer).
//
// Two parts. CommandSink is what a graphics API implements: each call recorded into its native
// command list at once (d3d12\command_list.h: an ID3D12GraphicsCommandList; Vulkan: a command
// buffer). CommandList is the same for every API and sits in front of it:
//
// Direct: each call goes to the sink at once, on the calling thread.
// Deferred: each call is written, with copies of what its pointers point to, to a log; a worker
// thread replays the log into the sink in order and does the submissions (the sink's Submit). The
// calling thread - the GPU command processor thread, where the guest's draws arrive - then no longer
// spends the driver's time inside the command list calls (about a third of its busy time in a race).
//
// What stays on the calling thread: every decision the executor makes, descriptor writes, the
// upload ring's bytes, resource creation, and the fence values (Submit takes the next one). The GPU
// reads all of those only after a submission, which the worker issues in order after replaying
// everything recorded before it. Objects a record refers to (resources, pipelines, layouts, heaps,
// CPU descriptors) must live until the submission's fence has passed, as they always had to; the
// executor releases them only then. What a render target or depth view's slot holds is read when the
// call naming it is replayed: a slot recorded calls may name is written again only after WaitReplayed.
//
// The calling thread waits for the worker (WaitSubmitted) before it waits for a fence, and before
// anything else that needs the GPU to have the work: the swap, whose texture the SDK's presenter
// uses on the same queue right after.
//
// The calls are Direct3D 12's (ID3D12GraphicsCommandList / 1), with the layer's types
// (gfx\types.h): root signatures are pipeline layouts, root descriptor tables and constants keep
// their numbering (a Vulkan sink maps them to push descriptors, dynamic uniform buffers and push
// constants).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "gfx/gpu_profiler.h"
#include "gfx/types.h"

namespace renderer::gfx {

class CommandSink {
 public:
  virtual ~CommandSink() = default;

  // Opens the native list on `pool` (which the GPU is done with) for recording.
  virtual bool Begin(CommandPool* pool) = 0;
  // Closes the list and submits it to the queue, then signals `fence_value` on the fence.
  virtual bool Submit(uint64_t fence_value) = 0;

  virtual void ResourceBarrier(uint32_t count, const Barrier* barriers) = 0;
  virtual void SetDescriptorHeaps(uint32_t count, DescriptorHeap* const* heaps) = 0;
  virtual void SetPipelineState(Pipeline* pipeline) = 0;
  virtual void SetComputeRootSignature(PipelineLayout* layout) = 0;
  virtual void SetGraphicsRootSignature(PipelineLayout* layout) = 0;
  virtual void SetComputeRootDescriptorTable(uint32_t index, GpuDescriptor table) = 0;
  virtual void SetGraphicsRootDescriptorTable(uint32_t index, GpuDescriptor table) = 0;
  virtual void SetComputeRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                            uint32_t offset) = 0;
  virtual void SetGraphicsRoot32BitConstants(uint32_t index, uint32_t count, const void* data,
                                             uint32_t offset) = 0;
  virtual void SetGraphicsRootConstantBufferView(uint32_t index, GpuAddress address) = 0;
  virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;
  virtual void DrawInstanced(uint32_t vertices, uint32_t instances, uint32_t first_vertex,
                             uint32_t first_instance) = 0;
  virtual void DrawIndexedInstanced(uint32_t indices, uint32_t instances, uint32_t first_index,
                                    int32_t base_vertex, uint32_t first_instance) = 0;
  virtual void CopyBufferRegion(Resource* dest, uint64_t dest_offset, Resource* source,
                                uint64_t source_offset, uint64_t bytes) = 0;
  // `box` null: the whole source.
  virtual void CopyTextureRegion(const TextureCopyLocation& dest, uint32_t x, uint32_t y, uint32_t z,
                                 const TextureCopyLocation& source, const Box* box) = 0;
  virtual void IASetPrimitiveTopology(PrimitiveTopology topology) = 0;
  // Null: no index buffer.
  virtual void IASetIndexBuffer(const IndexBufferView* view) = 0;
  virtual void RSSetViewports(uint32_t count, const Viewport* viewports) = 0;
  virtual void RSSetScissorRects(uint32_t count, const Rect* rects) = 0;
  // `single`: rtvs is one descriptor followed by count - 1 more in its heap; dsv null: none.
  virtual void OMSetRenderTargets(uint32_t count, const CpuDescriptor* rtvs, bool single,
                                  const CpuDescriptor* dsv) = 0;
  virtual void OMSetStencilRef(uint32_t ref) = 0;
  virtual void OMSetBlendFactor(const float factor[4]) = 0;
  virtual void ClearDepthStencilView(CpuDescriptor dsv, ClearFlags flags, float depth,
                                     uint8_t stencil, uint32_t rect_count, const Rect* rects) = 0;
  virtual void ClearRenderTargetView(CpuDescriptor rtv, const float color[4], uint32_t rect_count,
                                     const Rect* rects) = 0;
  virtual void ClearUnorderedAccessViewUint(GpuDescriptor gpu, CpuDescriptor cpu, Resource* resource,
                                            const uint32_t values[4], uint32_t rect_count,
                                            const Rect* rects) = 0;
  virtual void BeginQuery(QueryHeap* heap, QueryType type, uint32_t index) = 0;
  virtual void EndQuery(QueryHeap* heap, QueryType type, uint32_t index) = 0;
  virtual void ResolveQueryData(QueryHeap* heap, QueryType type, uint32_t start, uint32_t count,
                                Resource* dest, uint64_t dest_offset) = 0;
  // Buffer null: predication off.
  virtual void SetPredication(Resource* buffer, uint64_t offset, PredicationOp op) = 0;
  // Null positions: the standard ones.
  virtual void SetSamplePositions(uint32_t samples_per_pixel, uint32_t pixels,
                                  const SamplePosition* positions) = 0;
};

class CommandList {
 public:
  explicit CommandList(std::unique_ptr<CommandSink> sink);
  virtual ~CommandList();
  CommandList(const CommandList&) = delete;
  CommandList& operator=(const CommandList&) = delete;

  CommandSink& sink() { return *sink_; }

  // Starts (true) or stops the worker. Stopping waits until everything recorded is submitted.
  void SetDeferred(bool deferred);
  bool deferred() const { return deferred_; }

  // Opens the list on `pool` (which the GPU is done with) for recording.
  bool Begin(CommandPool* pool);
  // Closes the list and submits it, signalling `fence_value` on the fence after it.
  bool Submit(uint64_t fence_value);
  // Waits until the submission signalling `fence_value` has been handed to the queue (at once in
  // direct mode). False if the worker failed (a submission call failed: the device is lost).
  bool WaitSubmitted(uint64_t fence_value);
  // Waits until every call recorded so far is in the native list (at once in direct mode), submitted
  // or not: a CPU descriptor slot they name can then hold another view.
  void WaitReplayed();
  // The worker's time spent replaying and submitting, in ns, since the last call.
  uint64_t TakeWorkerNs() { return worker_ns_.exchange(0, std::memory_order_relaxed); }

  // A vendor SDK call that records into the native command list itself (FSR, DLSS; it
  // reaches the native list through the sink, d3d12::NativeList). It runs where it was
  // recorded: at once in direct mode, on the worker in deferred mode. It binds descriptor
  // heaps and state of its own: the caller records SetDescriptorHeaps after it, and binds
  // again. The list lets go of the call once recorded, before the GPU runs it: the caller
  // keeps it (and what it uses) until the submission's fence has passed, as for any object.
  struct External {
    virtual ~External() = default;
    // False: a call failed.
    virtual bool Record(CommandSink& sink) = 0;
  };
  void CallExternal(std::shared_ptr<External> call);

  // The command calls (CommandSink's).
  void ResourceBarrier(uint32_t count, const Barrier* barriers);
  void SetDescriptorHeaps(uint32_t count, DescriptorHeap* const* heaps);
  void SetPipelineState(Pipeline* pipeline);
  void SetComputeRootSignature(PipelineLayout* layout);
  void SetGraphicsRootSignature(PipelineLayout* layout);
  void SetComputeRootDescriptorTable(uint32_t index, GpuDescriptor table);
  void SetGraphicsRootDescriptorTable(uint32_t index, GpuDescriptor table);
  void SetComputeRoot32BitConstants(uint32_t index, uint32_t count, const void* data, uint32_t offset);
  void SetGraphicsRoot32BitConstants(uint32_t index, uint32_t count, const void* data, uint32_t offset);
  void SetGraphicsRootConstantBufferView(uint32_t index, GpuAddress address);
  void Dispatch(uint32_t x, uint32_t y, uint32_t z);
  void DrawInstanced(uint32_t vertices, uint32_t instances, uint32_t first_vertex,
                     uint32_t first_instance);
  void DrawIndexedInstanced(uint32_t indices, uint32_t instances, uint32_t first_index,
                            int32_t base_vertex, uint32_t first_instance);
  void CopyBufferRegion(Resource* dest, uint64_t dest_offset, Resource* source, uint64_t source_offset,
                        uint64_t bytes);
  void CopyTextureRegion(const TextureCopyLocation& dest, uint32_t x, uint32_t y, uint32_t z,
                         const TextureCopyLocation& source, const Box* box);
  void IASetPrimitiveTopology(PrimitiveTopology topology);
  void IASetIndexBuffer(const IndexBufferView* view);
  void RSSetViewports(uint32_t count, const Viewport* viewports);
  void RSSetScissorRects(uint32_t count, const Rect* rects);
  void OMSetRenderTargets(uint32_t count, const CpuDescriptor* rtvs, bool single,
                          const CpuDescriptor* dsv);
  void OMSetStencilRef(uint32_t ref);
  void OMSetBlendFactor(const float factor[4]);
  void ClearDepthStencilView(CpuDescriptor dsv, ClearFlags flags, float depth, uint8_t stencil,
                             uint32_t rect_count, const Rect* rects);
  void ClearRenderTargetView(CpuDescriptor rtv, const float color[4], uint32_t rect_count,
                             const Rect* rects);
  void ClearUnorderedAccessViewUint(GpuDescriptor gpu, CpuDescriptor cpu, Resource* resource,
                                    const uint32_t values[4], uint32_t rect_count, const Rect* rects);
  void BeginQuery(QueryHeap* heap, QueryType type, uint32_t index);
  void EndQuery(QueryHeap* heap, QueryType type, uint32_t index);
  void ResolveQueryData(QueryHeap* heap, QueryType type, uint32_t start, uint32_t count,
                        Resource* dest, uint64_t dest_offset);
  void SetPredication(Resource* buffer, uint64_t offset, PredicationOp op);
  void SetSamplePositions(uint32_t samples_per_pixel, uint32_t pixels,
                          const SamplePosition* positions);

  // GPU profiling (gpu_profiler.h). With a profiler set, every list gets a
  // timestamp where the pass of the work recorded into it changes (taken before the first work of
  // the new pass: barriers and state count with the work after them), and at its end. SetProfiler
  // between frames, with nothing recorded since the last submission; null = off (the default:
  // nothing is recorded). ProfileFrame numbers the lists that begin after it.
  void SetProfiler(GpuProfiler* profiler) { profiler_ = profiler; }
  void SetPass(GpuPass pass) { pass_ = pass; }
  GpuPass pass() const { return pass_; }
  // A finer label of the work within its pass (GpuTag, FM4_DEBUG_GPU_TAGS; 0 none): a change of
  // it takes a timestamp too.
  void SetPassTag(uint16_t tag) { pass_tag_ = tag; }
  uint16_t pass_tag() const { return pass_tag_; }
  void ProfileFrame(uint32_t frame);

 private:
  enum class Op : uint16_t;
  // Before a call that makes the GPU work: the pass's timestamp, if it changed.
  void BeforeWork();
  GpuProfiler* profiler_ = nullptr;
  GpuPass pass_ = GpuPass::kOther;
  static constexpr uint8_t kNoPass = 0xFF;
  uint8_t recorded_pass_ = kNoPass;  // the last pass marked in the open list (calling thread)
  uint16_t pass_tag_ = 0, recorded_tag_ = 0;
  int direct_block_ = -1;            // direct mode: the open list's profile
  uint32_t direct_frame_ = 0;
  // Worker: the open list's profile, the frame number of the lists beginning now.
  int worker_block_ = -1;
  uint32_t worker_frame_ = 0;
  struct Chunk {
    // The records are bytes[0, used); the vector only grows (a chunk is reused), so a record is
    // not zero-filled before it is written.
    std::vector<uint8_t> bytes;
    size_t used = 0;
  };
  // Appends a record (deferred): its header and `size` bytes of payload, returned to fill in.
  uint8_t* Record(Op op, size_t size);
  // Hands the open chunk to the worker.
  void HandOver();
  void WorkerMain();
  // Replays one chunk into the sink; false if a submission failed.
  bool Replay(const Chunk& chunk);

  std::unique_ptr<CommandSink> sink_;
  bool deferred_ = false;

  // The chunk being recorded (calling thread), the chunks handed over (oldest first) and spare
  // ones, under mutex_.
  std::unique_ptr<Chunk> open_;
  std::mutex mutex_;
  std::condition_variable work_ready_, submitted_cv_, replayed_cv_;
  std::deque<std::unique_ptr<Chunk>> queue_chunks_;
  std::vector<std::unique_ptr<Chunk>> spare_;
  bool stop_ = false;
  bool replaying_ = false;  // the worker has a chunk out of queue_chunks_
  std::atomic<uint64_t> submitted_{0};  // the last fence value handed to the queue
  std::atomic<bool> failed_{false};
  std::atomic<uint64_t> worker_ns_{0};
  std::thread worker_;
};

// A transition of every subresource of `resource` from the state the caller tracks for it
// (`current`, updated) to `state`; nothing when it is in that state already.
inline void Transition(CommandList* list, Resource* resource, ResourceState& current,
                       ResourceState state) {
  if (current == state) return;
  const Barrier barrier = Barrier::Transition(resource, current, state);
  list->ResourceBarrier(1, &barrier);
  current = state;
}

// The GPU pass of what is recorded while it lives; the one before it again after (profiling,
// CommandList::SetPass).
class GpuPassScope {
 public:
  GpuPassScope(CommandList* list, GpuPass pass) : list_(list), saved_(list->pass()) {
    list->SetPass(pass);
  }
  ~GpuPassScope() { list_->SetPass(saved_); }
  GpuPassScope(const GpuPassScope&) = delete;
  GpuPassScope& operator=(const GpuPassScope&) = delete;

 private:
  CommandList* list_;
  GpuPass saved_;
};

// The pass tag (CommandList::SetPassTag) while it lives; the one before it again after.
class GpuPassTagScope {
 public:
  GpuPassTagScope(CommandList* list, uint16_t tag) : list_(list), saved_(list->pass_tag()) {
    list->SetPassTag(tag);
  }
  ~GpuPassTagScope() { list_->SetPassTag(saved_); }
  GpuPassTagScope(const GpuPassTagScope&) = delete;
  GpuPassTagScope& operator=(const GpuPassTagScope&) = delete;

 private:
  CommandList* list_;
  uint16_t saved_;
};

}  // namespace renderer::gfx
