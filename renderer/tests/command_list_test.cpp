// The recorded command list (gfx\command_list.h) and the slots of render target views: the worker reads a slot when
// it replays the call that names it, so one is written again only after WaitReplayed (a render target
// made again taller sent the draws recorded before it to the new resource).
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "gfx/command_list.h"

using namespace renderer::gfx;

namespace {

// Notes what the slot of each render target bind holds when the bind reaches it, slowly.
class SlotSink : public CommandSink {
 public:
  explicit SlotSink(std::vector<uint64_t>* seen) : seen_(seen) {}
  bool Begin(CommandPool*) override { return true; }
  bool Submit(uint64_t) override { return submits; }
  void ResourceBarrier(uint32_t, const Barrier*) override {}
  void SetDescriptorHeaps(uint32_t, DescriptorHeap* const*) override {}
  void SetPipelineState(Pipeline*) override {}
  void SetComputeRootSignature(PipelineLayout*) override {}
  void SetGraphicsRootSignature(PipelineLayout*) override {}
  void SetComputeRootDescriptorTable(uint32_t, GpuDescriptor) override {}
  void SetGraphicsRootDescriptorTable(uint32_t, GpuDescriptor) override {}
  void SetComputeRoot32BitConstants(uint32_t, uint32_t, const void*, uint32_t) override {}
  void SetGraphicsRoot32BitConstants(uint32_t, uint32_t, const void*, uint32_t) override {}
  void SetGraphicsRootConstantBufferView(uint32_t, GpuAddress) override {}
  void Dispatch(uint32_t, uint32_t, uint32_t) override {}
  void DrawInstanced(uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void DrawIndexedInstanced(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
  void CopyBufferRegion(Resource*, uint64_t, Resource*, uint64_t, uint64_t) override {}
  void CopyTextureRegion(const TextureCopyLocation&, uint32_t, uint32_t, uint32_t, const TextureCopyLocation&,
                         const Box*) override {}
  void IASetPrimitiveTopology(PrimitiveTopology) override {}
  void IASetIndexBuffer(const IndexBufferView*) override {}
  void RSSetViewports(uint32_t, const Viewport*) override {}
  void RSSetScissorRects(uint32_t, const Rect*) override {}
  void OMSetRenderTargets(uint32_t, const CpuDescriptor* rtvs, bool, const CpuDescriptor*) override {
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    seen_->push_back(*reinterpret_cast<const uint64_t*>(rtvs[0].ptr));
  }
  void OMSetStencilRef(uint32_t) override {}
  void OMSetBlendFactor(const float[4]) override {}
  void ClearDepthStencilView(CpuDescriptor, ClearFlags, float, uint8_t, uint32_t, const Rect*) override {}
  void ClearRenderTargetView(CpuDescriptor, const float[4], uint32_t, const Rect*) override {}
  void ClearUnorderedAccessViewUint(GpuDescriptor, CpuDescriptor, Resource*, const uint32_t[4], uint32_t,
                                    const Rect*) override {}
  void BeginQuery(QueryHeap*, QueryType, uint32_t) override {}
  void EndQuery(QueryHeap*, QueryType, uint32_t) override {}
  void ResolveQueryData(QueryHeap*, QueryType, uint32_t, uint32_t, Resource*, uint64_t) override {}
  void SetPredication(Resource*, uint64_t, PredicationOp) override {}
  void SetSamplePositions(uint32_t, uint32_t, const SamplePosition*) override {}

  bool submits = true;

 private:
  std::vector<uint64_t>* seen_;
};

}  // namespace

TEST_CASE("a view slot written again after WaitReplayed leaves the calls recorded before it their view") {
  for (const bool deferred : {false, true}) {
    std::vector<uint64_t> seen;
    CommandList list(std::make_unique<SlotSink>(&seen));
    list.SetDeferred(deferred);
    list.WaitReplayed();  // nothing recorded yet
    uint64_t slot = 0;
    const CpuDescriptor view = {uint64_t(reinterpret_cast<uintptr_t>(&slot))};
    REQUIRE(list.Begin(nullptr));
    std::vector<uint64_t> expected;
    for (uint64_t resource = 1; resource <= 20; ++resource) {
      list.WaitReplayed();
      slot = resource;
      for (uint32_t draw = 0; draw < 1 + resource % 5; ++draw) {
        list.OMSetRenderTargets(1, &view, false, nullptr);
        expected.push_back(resource);
      }
      if (resource % 7 == 0) REQUIRE(list.Submit(resource));  // the wait goes across submissions
    }
    list.WaitReplayed();
    CHECK(seen == expected);
    list.SetDeferred(false);
  }
}

TEST_CASE("WaitReplayed returns after a failed submission") {
  std::vector<uint64_t> seen;
  auto sink = std::make_unique<SlotSink>(&seen);
  sink->submits = false;
  CommandList list(std::move(sink));
  list.SetDeferred(true);
  uint64_t slot = 1;
  const CpuDescriptor view = {uint64_t(reinterpret_cast<uintptr_t>(&slot))};
  list.Submit(1);
  list.WaitReplayed();
  list.OMSetRenderTargets(1, &view, false, nullptr);
  list.WaitReplayed();
  CHECK_FALSE(list.WaitSubmitted(1));
  CHECK(seen.empty());
}