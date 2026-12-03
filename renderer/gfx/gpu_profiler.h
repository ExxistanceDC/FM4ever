// GpuProfiler: GPU time per kind of work.
// The executor says what it records (CommandList::SetPass: a GpuPass); the command list takes a
// GPU timestamp where the kind of work changes - only there, so a frame gets a few hundred - and at
// the end of each command list. The time between two timestamps of a list belongs to the pass of
// the first.
//
// Off (no profiler set on the command list) nothing is recorded. Used by fpk bench and the pass CSV;
// the game does not set one otherwise.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "gfx/device.h"
#include "gfx/ref.h"
#include "gfx/types.h"

namespace renderer::gfx {

class CommandSink;

enum class GpuPass : uint8_t {
  kOther,       // nothing said (a list's work before its first pass)
  kUpload,      // guest memory copied into the shared memory
  kTextures,    // texture loads from the shared memory (untiling, the scaled textures)
  kEdramStore,  // EDRAM transfers: render target tiles into the EDRAM buffer (Edram::Dump)
  kEdramLoad,   // EDRAM transfers: tiles back into a render target ("reloads", Edram::Load)
  kResolve,     // resolve copies into the shared memory
  kClear,       // resolve clears (EDRAM)
  kSceneDraw,   // the 3D scene's draws (its surface: 7e3 colour or none, pitch 1280, depth on)
  kViewDraw,    // other 3D draws: shadow maps, the cars' reflection faces, the mirror
  kPostDraw,    // draws without depth: the post chain (motion blur, bloom, luminance, tone map)
  kHudDraw,     // draws with the HUD's shaders
  kWheel,       // REAL WHEELS: the rims' turned copies and their composite
  kReactive,    // the upscaler's reactive mask (transparent effects drawn again)
  kUpscale,     // the upscaler: motion vectors and FSR / DLSS
  kPresent,     // the frame to present: frontbuffer load, side fade, overlay
  kReadback,    // copies of resolves for guest memory (authoritative write-back)
  kCount
};
const char* GpuPassName(GpuPass pass);

// Pass tags (FM4_DEBUG_GPU_TAGS=1, test aid): a number for a label of finer
// work (a resolve's kind and size), made at its first use, for CommandList::SetPassTag. 0 = off.
bool GpuTagsOn();
// FM4_DEBUG_GPU_DRAW_TAGS=1 (test aid; turns the tags on too): every guest draw
// tagged with its shader pair (the vertex and pixel shaders' microcode hashes), so the draw passes'
// time splits by shader. A timestamp per change of pair: the split is a proxy for which shaders
// cost most, not the passes' true time.
bool GpuDrawTagsOn();
uint16_t GpuTag(const std::string& label);
// Every label so far, by number (index 0 unused). Any thread.
std::vector<std::string> GpuTagLabels();

class GpuProfiler {
 public:
  static constexpr uint32_t kBlockSlots = 4096;  // timestamps a list can take
  static constexpr uint32_t kBlocks = 256;
  static constexpr uint32_t kSlots = kBlocks * kBlockSlots;

  explicit GpuProfiler(Device& device) : device_(device), blocks_(kBlocks) {}
  // Makes the query heap and its readback buffer. False: failed (no profiling).
  bool Initialize();

  // Recording side, on the thread recording `list` (a list is recorded by one thread). Open when the
  // list is reset: `frame` the caller's frame number (CommandList::ProfileFrame). -1: no room
  // (counted).
  int Open(CommandSink& list, uint32_t frame);
  void Mark(int block, CommandSink& list, GpuPass pass, uint16_t tag = 0);
  // Before the list is closed: its last timestamp and the resolve of its timestamps; `fence` is
  // signalled once the GPU executed it.
  void Close(int block, CommandSink& list, uint64_t fence);

  // The caller's side (one thread): the lists the GPU has executed (their fence at or below
  // `completed`), as time per frame and pass.
  struct Sample {
    uint32_t frame = 0;
    GpuPass pass = GpuPass::kOther;
    uint16_t tag = 0;  // CommandList::SetPassTag
    int64_t ns = 0;
  };
  void Collect(uint64_t completed, std::vector<Sample>* out);
  uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }
  uint64_t marks() const { return marks_.load(std::memory_order_relaxed); }

 private:
  enum : int { kFree, kOpen, kClosed };
  struct Block {
    std::atomic<int> state{kFree};
    uint64_t fence = 0;
    uint32_t frame = 0;
    uint32_t used = 0;
    GpuPass passes[kBlockSlots];
    uint16_t tags[kBlockSlots];
  };
  Device& device_;
  // A timestamp query heap of kSlots, the buffer of kSlots 64-bit values they are resolved into.
  Ref<QueryHeap> heap_;
  Ref<Resource> readback_;
  const uint64_t* mapped_ = nullptr;
  double ns_per_tick_ = 0;
  std::vector<Block> blocks_;
  std::mutex mutex_;  // Open's search
  uint32_t next_ = 0;
  std::atomic<uint64_t> dropped_{0}, marks_{0};
};

}  // namespace renderer::gfx
