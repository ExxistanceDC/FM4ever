#include "exec/executor.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <tuple>

#include <fmt/format.h>
#include <xxhash.h>
#if defined(_WIN32)
#include <intrin.h>
#else
#include <x86intrin.h>

#include "app/win32_shim.h"  // QueryPerformanceCounter (fm4\src\app)
#endif

#include "exec/index_conversion.h"

#include <rex/logging.h>
#include <rex/graphics/pipeline/shader/dxbc_translator.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>

namespace renderer::exec {

using namespace rex::graphics;

namespace {

constexpr uint64_t kSharedMemorySize = 512ull << 20;
// Rings (the open list uses at most a quarter of each, a draw at most another quarter).
constexpr uint64_t kUploadSize = 256ull << 20;
constexpr uint64_t kViewRing = 196608;
constexpr uint32_t kSamplerCount = 2048;
// Submissions in flight: command allocators kept (more wait for the oldest). 16 since motion
// interpolation's replays needed more than 8 (the replays were removed).
constexpr size_t kMaxAllocators = 16;
// Shared memory in every read-only state a draw or a texture load uses it in.
constexpr gfx::ResourceState kSharedMemoryRead = gfx::ResourceState::kNonPixelShaderResource |
                                                 gfx::ResourceState::kPixelShaderResource |
                                                 gfx::ResourceState::kIndexBuffer;

uint64_t RangeKey(uint32_t address, uint32_t length) { return uint64_t(address) << 32 | length; }

using Clock = std::chrono::steady_clock;

// Nanoseconds per tick of the CPU's (invariant) time stamp counter, measured once: phases are
// timed ten times a draw, where the OS clock costs more than the work between some marks.
double g_ns_per_tick = 0;
void CalibrateTicks() {
  if (g_ns_per_tick) return;
  const Clock::time_point t0 = Clock::now();
  const uint64_t c0 = __rdtsc();
  while (Clock::now() - t0 < std::chrono::milliseconds(10)) {
  }
  const Clock::time_point t1 = Clock::now();
  const uint64_t c1 = __rdtsc();
  g_ns_per_tick = std::chrono::duration<double, std::nano>(t1 - t0).count() / double(c1 - c0);
}

// FM4_DEBUG_DRAW_CPU_OLD=<bits> (test aid): the draw path's old forms, each
// with the same results - 1: constant buffers compared with memcmp and then copied whole; 2: the
// sampler descriptions of both stages made before the reuse test; 4: the phases always timed; 16:
// the texture loop of the system constants over all 32 fetch constants. (8: gfx\command_list.cpp's
// records zero-filled.)
uint32_t DrawCpuOld() {
  static const uint32_t bits = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_DRAW_CPU_OLD");
    return v ? uint32_t(std::strtoul(v, nullptr, 0)) : 0u;
  }();
  return bits;
}

// Whether the phases are timed (Executor::SetPhaseTiming).
bool g_phase_timing = true;

// Charges the time since the previous mark to a phase. Two time stamp reads and a conversion per
// mark, ten marks a draw (3.6 % of the command thread on the PC): only while
// something reads the phases.
class PhaseClock {
 public:
  explicit PhaseClock(std::array<int64_t, Executor::kPhaseCount>& ns)
      : ns_(ns), on_(g_phase_timing || (DrawCpuOld() & 4)), last_(on_ ? __rdtsc() : 0) {}
  void Mark(Executor::Phase phase) {
    if (!on_) return;
    const uint64_t now = __rdtsc();
    ns_[phase] += int64_t(double(now - last_) * g_ns_per_tick);
    last_ = now;
  }
  // Restarts without charging (after a Flush, which times itself).
  void Skip() {
    if (on_) last_ = __rdtsc();
  }

 private:
  std::array<int64_t, Executor::kPhaseCount>& ns_;
  bool on_;
  uint64_t last_;
};

// Makes `cache` hold `source`'s `size` bytes: compared 64 bytes at a time, copied from the first
// block that differs on. True when any byte differed. One pass over the bytes where the constant
// buffers' memcmp and then memcpy made two (the 768 bytes of fetch constants
// every draw were ~6 % of the command thread on the PC).
bool CopyIfChanged(uint8_t* cache, const uint8_t* source, size_t size) {
  if (DrawCpuOld() & 1) {
    if (std::memcmp(cache, source, size) == 0) return false;
    std::memcpy(cache, source, size);
    return true;
  }
  size_t i = 0;
  for (; i + 64 <= size; i += 64) {
    const __m128i d0 = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(cache + i)),
                                     _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + i)));
    const __m128i d1 = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(cache + i + 16)),
                                     _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + i + 16)));
    const __m128i d2 = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(cache + i + 32)),
                                     _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + i + 32)));
    const __m128i d3 = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(cache + i + 48)),
                                     _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + i + 48)));
    const __m128i any = _mm_or_si128(_mm_or_si128(d0, d1), _mm_or_si128(d2, d3));
    if (_mm_movemask_epi8(_mm_cmpeq_epi8(any, _mm_setzero_si128())) != 0xFFFF) {
      std::memcpy(cache + i, source + i, size - i);
      return true;
    }
  }
  if (i < size && std::memcmp(cache + i, source + i, size - i) != 0) {
    std::memcpy(cache + i, source + i, size - i);
    return true;
  }
  return false;
}

uint32_t BytesPerPixel(gfx::Format format) {
  switch (format) {
    case gfx::Format::kR16G16B16A16Unorm:
    case gfx::Format::kR16G16B16A16Float:
    case gfx::Format::kR16G16B16A16Snorm:
    case gfx::Format::kR32G32Float:
      return 8;
    default:
      return 4;
  }
}

}  // namespace

Executor::Executor(gfx::Device& device, ResolutionScale scale, Pipelines* pipelines)
    : device_(device),
      scale_(scale),
      scaled_resolves_(device, scale),
      pipelines_(pipelines),
      textures_(device),
      edram_(device, scale) {
  // Pipelines at another raster would be translated and biased for it: make its own then.
  if (!pipelines_ || pipelines_->raster_x() != scale.raster_x() ||
      pipelines_->raster_y() != scale.raster_y()) {
    own_pipelines_ = std::make_unique<Pipelines>(device, scale.raster_x(), scale.raster_y());
    pipelines_ = own_pipelines_.get();
  }
  CalibrateTicks();
}

Executor::~Executor() {
  if (fence_) Flush();  // everything in flight done before its resources go
  // The worker replays nothing more (Flush stops early on a lost device; the records refer to
  // members destroyed after this).
  if (list_) list_->SetDeferred(false);
  if (upload_) device_.Unmap(upload_.get());
}

bool Executor::Initialize() {
  // A rational scale runs on either backend (C).
  if (!scale_.valid()) return false;
  edram_.set_releases(&releases_);  // render targets made again taller
  if (scale_.scaled()) {
    edram_.set_scaled_resolves(&scaled_resolves_);
    if (scale_.scaled_textures) textures_.set_scaled_resolves(&scaled_resolves_);
  }
  if (!textures_.Initialize()) return false;
  // Resolves written into the textures that sample them, chain mode only.
  textures_.set_unchanged(&UnchangedThunk, this);
  textures_.set_host_resolves(true);
  // A new version of a texture loads only the 32-row bands written since its last load.
  textures_.set_shared_writes(&SharedWriteStampThunk, &SharedWrittenSinceThunk, this);
  debug_verify_ = FM4_TEST_ENV("FM4_DEBUG_VERIFY_MEMORY") != nullptr;
  debug_verify_in_place_ = FM4_TEST_ENV("FM4_DEBUG_VERIFY_IN_PLACE") != nullptr;
  // Test aids: FM4_DEBUG_SAMPLE_COUNTING=1 counts samples from the start, as after the
  // game's first occlusion query (a race), so a menu scene's waits are those of a race;
  // FM4_DEBUG_SHARED_READBACK_SUBMIT=0 leaves a resolve without a copy out of SubmitBeforeWait's
  // reasons (the behaviour earlier, for comparisons).
  if (const char* v = FM4_TEST_ENV("FM4_DEBUG_SAMPLE_COUNTING"); v && std::atoi(v)) sample_counting_ = true;
  if (const char* v = FM4_TEST_ENV("FM4_DEBUG_SHARED_READBACK_SUBMIT"); v && !std::atoi(v)) {
    shared_readback_submit_ = false;
  }
  allocators_.emplace_back();
  allocators_[0].allocator = device_.CreateCommandPool();
  if (!allocators_[0].allocator) return false;
  fence_ = device_.CreateFence();
  if (!fence_) return false;
  std::unique_ptr<gfx::CommandSink> sink =
      device_.CreateCommandSink(allocators_[0].allocator.get(), fence_.get());
  if (!sink) return false;
  list_ = std::make_unique<gfx::CommandList>(std::move(sink));
  edram_.set_list(list_.get());

  // Default-heap buffers take shader writes (the shared memory: resolves, memexport's null UAV).
  auto buffer = [&](gfx::HeapType heap, uint64_t size, gfx::ResourceState state,
                    gfx::Ref<gfx::Resource>& out) {
    out = device_.CreateBuffer({size, heap, heap == gfx::HeapType::kDefault, state});
    return bool(out);
  };
  using gfx::HeapType;
  using gfx::ResourceState;
  if (!buffer(HeapType::kDefault, kSharedMemorySize, ResourceState::kCopyDest, shared_memory_) ||
      !buffer(HeapType::kUpload, kUploadSize, ResourceState::kGenericRead, upload_) ||
      !buffer(HeapType::kDefault, 64 * sizeof(uint64_t), ResourceState::kCopyDest, viz_results_) ||
      !buffer(HeapType::kReadback, kSampleSlots * sizeof(uint64_t), ResourceState::kCopyDest,
              sample_readback_) ||
      !buffer(HeapType::kReadback, 2 * kTimestampSlots * sizeof(uint64_t), ResourceState::kCopyDest,
              timestamp_readback_) ||
      !buffer(HeapType::kUpload, kClipCorrectionStride, ResourceState::kGenericRead,
              clip_correction_zeros_)) {
    return false;
  }
  // The clip correction of the frame as the game draws it: zeros.
  {
    uint8_t* zeros = device_.Map(clip_correction_zeros_.get(), true);
    if (!zeros) return false;
    std::memset(zeros, 0, kClipCorrectionStride);
    device_.Unmap(clip_correction_zeros_.get());
  }
  clip_correction_zeros_address_ = device_.GpuAddressOf(clip_correction_zeros_.get());
  shared_memory_address_ = device_.GpuAddressOf(shared_memory_.get());
  upload_address_ = device_.GpuAddressOf(upload_.get());
  viz_results_state_ = gfx::ResourceState::kCopyDest;
  viz_query_heap_ = device_.CreateQueryHeap(gfx::QueryType::kBinaryOcclusion, 64);
  sample_query_heap_ = device_.CreateQueryHeap(gfx::QueryType::kOcclusion, kSampleSlots);
  timestamp_heap_ = device_.CreateQueryHeap(gfx::QueryType::kTimestamp, 2 * kTimestampSlots);
  if (!viz_query_heap_ || !sample_query_heap_ || !timestamp_heap_) return false;
  sample_readback_mapping_ = reinterpret_cast<const uint64_t*>(device_.Map(sample_readback_.get(), true));
  if (!sample_readback_mapping_) return false;
  timestamp_mapping_ = reinterpret_cast<const uint64_t*>(device_.Map(timestamp_readback_.get(), true));
  if (!timestamp_mapping_) return false;
  if (const uint64_t frequency = device_.timestamp_frequency()) {
    ns_per_timestamp_ = 1e9 / double(frequency);
  }
  viz_test_regs_ = std::make_unique<RegisterFile>();
  shared_memory_state_ = gfx::ResourceState::kCopyDest;
  invalidated_pages_.assign(size_t(kSharedMemorySize >> kInvalidationPageShift), 0);
  invalidated_blocks_.assign(size_t(kSharedMemorySize >> kInvalidationBlockShift), 0);
  shared_written_pages_.assign(size_t(kSharedMemorySize >> kInvalidationPageShift), 0);
  shared_written_blocks_.assign(size_t(kSharedMemorySize >> kInvalidationBlockShift), 0);
  upload_mapping_ = device_.Map(upload_.get(), false);
  if (!upload_mapping_) return false;


  using gfx::DescriptorHeapType;
  view_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kViews, uint32_t(kReservedViews + kViewRing), true);
  sampler_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kSamplers, kSamplerCount, true);
  rtv_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kRenderTargets, 1, false);
  if (!view_heap_ || !sampler_heap_ || !rtv_heap_) return false;
  view_cpu_ = device_.CpuStart(view_heap_.get());
  view_gpu_ = device_.GpuStart(view_heap_.get());
  sampler_cpu_ = device_.CpuStart(sampler_heap_.get());
  sampler_gpu_ = device_.GpuStart(sampler_heap_.get());
  view_size_ = device_.DescriptorSize(DescriptorHeapType::kViews);
  sampler_size_ = device_.DescriptorSize(DescriptorHeapType::kSamplers);
  // The shared memory table (raw SRV + null UAV) in the reserved view slots.
  {
    gfx::ViewDesc srv;
    srv.format = gfx::Format::kR32Typeless;
    srv.dimension = gfx::ViewDimension::kBuffer;
    srv.elements = uint32_t(kSharedMemorySize / 4);
    srv.raw = true;
    device_.CreateShaderResourceView(shared_memory_.get(), &srv, view_cpu_);
    gfx::ViewDesc uav;
    uav.format = gfx::Format::kR32Typeless;
    uav.dimension = gfx::ViewDimension::kBuffer;
    uav.raw = true;
    device_.CreateUnorderedAccessView(nullptr, &uav, {view_cpu_.ptr + view_size_});
  }
  // A null RTV for render target slots below the highest bound one.
  const gfx::CpuDescriptor null_rtv = device_.CpuStart(rtv_heap_.get());
  gfx::ViewDesc null_desc;
  null_desc.format = gfx::Format::kR8G8B8A8Unorm;
  null_desc.dimension = gfx::ViewDimension::kTexture2D;
  device_.CreateRenderTargetView(nullptr, &null_desc, null_rtv);
  null_rtv_ = null_rtv;
  upscale_ = std::make_unique<SceneUpscale>(device_);
  return edram_.Initialize();
}

void Executor::set_upscale_mode(uint32_t mode, uint64_t fsr_version) {
  ForgetRepeat();
  if (upscale_) {
    upscale_->set_mode(SceneUpscale::Mode(std::min(mode, 2u)), fsr_version);
  }
}

void Executor::set_upscale_sharpness(float sharpness) {
  if (upscale_) upscale_->set_sharpness(sharpness);
}











void Executor::set_scene_raster(Ratio raster_x, Ratio raster_y, Pipelines* pipelines) {
  ForgetRepeat();
  // Below the scale only, and not in the replicate test mode; a rational raster (BASE
  // RESOLUTION at the screen's shape, below 1x too) where the EDRAM model maps one.
  const bool rational_ok = edram_.rational_rasters() || (raster_x.whole() && raster_y.whole());
  const bool below = raster_x && raster_y && rational_ok && pipelines && !scale_.replicate &&
                     raster_x <= scale_.x && raster_y <= scale_.y &&
                     (raster_x < scale_.x || raster_y < scale_.y);
  scene_raster_x_ = below ? raster_x : Ratio(0);
  scene_raster_y_ = below ? raster_y : Ratio(0);
  scene_pipelines_ = below ? pipelines : nullptr;
  // Textures as sharp as at the scale: a temporal upscaler's scene, drawn at fewer
  // pixels, picks its mip levels from that raster's screen derivatives - a level coarser per halving
  // - unless the LOD is biased by log2 of the ratio. The widths' ratio, as NVIDIA's DLSS guide (3.5,
  // Render XResolution / Display XResolution) and AMD's FSR guide (renderResolution /
  // displayResolution, per dimension) take it: at a scale of 3x2 with the scene at 2x2 (the 3440x1440
  // ultrawide's ULTRA QUALITY) only the width is upscaled, -0.59; 1x1 -1.59. Both guides add a
  // further -1 for sharpness and allow backing off to log2(ratio) where textures flicker: FM4's
  // 720p-era textures, made for no bias, take that end (before, the less upscaled axis:
  // no bias unless both were). Added to the fetch constant's own bias (NativeBias in NVIDIA's
  // formula), no clamp. Test aids: FM4_DEBUG_SCENE_LOD_BIAS=off no bias; =<LOD> (e.g. -1.0) that bias.
  static const std::optional<double> forced = []() -> std::optional<double> {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_SCENE_LOD_BIAS");
    if (!v || !*v) return std::nullopt;
    if (std::strcmp(v, "off") == 0) return 0.0;
    return std::strtod(v, nullptr);
  }();
  scene_lod_bias_ = 0;
  if (below) {
    const double lod = forced ? *forced : std::log2(raster_x.value_d() / scale_.x.value_d());
    scene_lod_bias_ = int32_t(std::lround(lod * 32.0));
  }
}

void Executor::BeginUpscaleFrame(float frame_ms) {
  // The frame that ended: where the next frame's objects were. Then let go.
  if (upscale_) upscale_->BeginFrame(frame_ms, &frame_draws_);
  frame_draws_.clear();
  ++jitter_generation_;
  scene_color_ = scene_depth_ = nullptr;
  scene_upscaled_ = false;
  scene_depth_pass_ = false;
  scene_depth_pass_base_ = UINT32_MAX;
}

void Executor::PacketMemory::Reset(const ir::FramePacket& packet) {
  snapshots_.clear();
  for (const ir::MemorySnapshot& s : packet.memory_snapshots) {
    snapshots_[RangeKey(s.address, s.length)].push_back(&s);
  }
}

const uint8_t* Executor::PacketMemory::Bytes(const ir::MemoryRef& ref) {
  auto it = snapshots_.find(RangeKey(ref.address, ref.length));
  if (it == snapshots_.end()) return nullptr;
  for (const ir::MemorySnapshot* s : it->second) {
    if (s->version == ref.version && s->bytes.size() >= ref.length) return s->bytes.data();
  }
  return nullptr;
}

void Executor::Begin(const ir::FramePacket& packet) {
  ForgetRepeat();
  ++input_serial_;
  ++packet_generation_;  // CheckHostResolveSpace
  // FM4_DEBUG_EDRAM_TRACE=-1 (test aid): every dump traced too (fpk render).
  if (const char* v = FM4_TEST_ENV("FM4_DEBUG_EDRAM_TRACE"); v && std::strtoll(v, nullptr, 0) == -1) {
    edram_.set_trace(true);
    textures_.set_trace(true);
  }
  repeat_verify_valid_ = false;
  packet_ = &packet;
  if (edram_.trace()) std::printf("trace: packet frame %llu\n", (unsigned long long)packet.frame);
  packet_memory_.Reset(packet);
  memory_source_ = &packet_memory_;
  ClearHudExtents();  // another dump's (range, version)s may mean other bytes
  if (viz_open_ >= 0) EndVizQuery();
  viz_event_ = 0;
}

const uint8_t* Executor::FindBytes(const DrawInput& input, ir::MemoryKind kind, uint32_t slot,
                                   const ir::MemoryRef** ref_out) {
  for (uint32_t i = 0; i < input.memory_count; ++i) {
    const ir::MemoryRef& ref = input.memory[i];
    if (ref.kind != kind || ref.slot != slot) continue;
    if (ref_out) *ref_out = &ref;
    if (!memory_source_) return nullptr;
    const uint8_t* bytes = memory_source_->Bytes(ref);
    if (bytes) memory_source_->Prepare(ref.address, ref.length);
    return bytes;
  }
  return nullptr;
}

// FM4_DEBUG_RT_RELEASE_STRESS=1 (test aid): render targets give their memory back when
// unused for two frames (frames, not seconds): their remaking is exercised all the time, and the
// images must not change.
bool Executor::RenderTargetReleaseStress() {
  static const bool stress = FM4_TEST_ENV("FM4_DEBUG_RT_RELEASE_STRESS") != nullptr;
  return stress;
}

bool Executor::LineLog() {
  static const bool log = FM4_TEST_ENV("FM4_DEBUG_LINE_LOG") != nullptr;
  return log;
}

void Executor::LogLineDraw(const DrawInput& input, uint32_t vertices, uint32_t half_width) {
  line_log_ += fmt::format(" {:016X} x{} w{}", input.vertex_shader.hash, vertices, half_width);
}

void Executor::EndFrame() {
  ForgetRepeat();
  ++input_serial_;
  if (!line_log_.empty()) {
    REXLOG_INFO("[lines] frame {}:{}", frame_number_, line_log_);
    line_log_.clear();
  }
  ++frame_number_;
  if (RenderTargetReleaseStress()) {
    edram_.set_seconds(uint32_t(frame_number_));
    std::vector<const Edram::RenderTarget*> keep = {scene_color_, scene_depth_, hdr_cover_.target};
    stats_.render_target_bytes_released += edram_.ReleaseIdle(1, keep, &releases_);
  }
  if (frame_number_ % 600 == 0) LogHudExtentStats();
  // FM4_DEBUG_EDRAM_TRACE=<n> (test aid): the n-th frame's transfers, resolves and clears printed (-1: every frame).
  static const uint64_t trace_frame = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_EDRAM_TRACE");
    return v ? std::strtoull(v, nullptr, 0) : 0ull;
  }();
  if (trace_frame) {
    static const int unbuffered = std::setvbuf(stdout, nullptr, _IONBF, 0);
    (void)unbuffered;
    const bool traced = frame_number_ == trace_frame || trace_frame == ~0ull;  // -1: every frame
    edram_.set_trace(traced);
    textures_.set_trace(traced);
    if (traced) std::printf("trace: frame %llu\n", (unsigned long long)frame_number_);
  }
}

ClipCorrection ToClipCorrection(const exec::DrawCorrection& e) {
  ClipCorrection c = {};
  std::memcpy(c.m, e.m, sizeof(c.m));
  // The depth corrected too, but far geometry keeps its NDC depth (NDC 0.9999 is 0.8-2 km away with
  // FM4's projections): a turned copy of a rim is never there.
  c.enable = kClipCorrectionApply | kClipCorrectionKeepDepth;
  c.keep_depth_from = 0.9999f;
  // A turned wheel's shading turned.
  static_assert(exec::kTurnLaneCount <= std::size(ClipCorrection{}.lane_delta));
  std::memcpy(c.lane_delta, e.lane_delta, sizeof(e.lane_delta));
  return c;
}

int Executor::AcquireAllocator() {
  // An allocator whose submission executed; a new one while there are few; else wait.
  for (;;) {
    const uint64_t completed = fence_->completed();
    for (size_t i = 0; i < allocators_.size(); ++i) {
      if (allocators_[i].fence <= completed) return int(i);
    }
    if (allocators_.size() < kMaxAllocators) {
      Allocator& added = allocators_.emplace_back();
      added.allocator = device_.CreateCommandPool();
      if (!added.allocator) {
        allocators_.pop_back();
        return -1;
      }
      return int(allocators_.size() - 1);
    }
    if (!WaitForOldestSubmission()) return -1;
  }
}

bool Executor::WaitForRingSpace() {
  RetireCompleted();
  return WaitForOldestSubmission();
}

bool Executor::BeginList() {
  if (list_open_) return true;
  RetireCompleted();
  const int free = AcquireAllocator();
  if (free < 0) return false;
  allocator_ = uint32_t(free);
  if (!list_->Begin(allocators_[allocator_].allocator.get())) return false;
  gfx::DescriptorHeap* heaps[] = {view_heap_.get(), sampler_heap_.get()};
  list_->SetDescriptorHeaps(2, heaps);
  // GPU time: a timestamp at the start and the end of each submission.
  list_->EndQuery(timestamp_heap_.get(), gfx::QueryType::kTimestamp,
                  uint32_t(2 * (timestamps_used_ % kTimestampSlots)));
  edram_.ResetSamplePositions();
  // A new list starts with nothing bound, and the space of the last list's uploads and views goes
  // back to the rings once the GPU is done with it.
  ForgetBoundState();
  for (UploadedConstants& constants : uploaded_constants_) constants.gpu = 0;
  for (SrvTable& table : srv_tables_) table.gpu = {};
  for (SamplerTableUse& use : sampler_uses_) use.gpu = {};
  list_open_ = true;
  if (sample_counting_) OpenSampleSegment();
  return true;
}

void Executor::OpenSampleSegment() {
  const uint32_t slot = uint32_t(sample_segments_ended_ % kSampleSlots);
  list_->BeginQuery(sample_query_heap_.get(), gfx::QueryType::kOcclusion, slot);
  // Host samples per guest sample, in 64ths (a rational raster's area too).
  sample_segment_area_[slot] = SampleArea64(scale_.raster_x(), scale_.raster_y());
  sample_segment_msaa_[slot] = 1;
  sample_segment_open_ = true;
}

void Executor::EndSampleSegment() {
  const uint32_t slot = uint32_t(sample_segments_ended_ % kSampleSlots);
  list_->EndQuery(sample_query_heap_.get(), gfx::QueryType::kOcclusion, slot);
  list_->ResolveQueryData(sample_query_heap_.get(), gfx::QueryType::kOcclusion, slot, 1,
                          sample_readback_.get(), slot * sizeof(uint64_t));
  ++sample_segments_ended_;
  sample_segment_open_ = false;
}

void Executor::SampleCountEvent(uint32_t address) {
  ForgetRepeat();
  ++stats_.sample_count_events;
  // The real-wheel blur's waiting composites before a query begins: counted outside it.
  if ((address & 0x20) && !wheel_pending_.empty()) FlushWheelComposites("a sample-count query");
  // The game's queries open now (HDR output's coverage draws stay out of them). D3D gives each
  // tiling band of a query a 0x40-byte block, its end record at +0x00 and its begin record at
  // +0x20 (fm4\config\xdk_d3d_symbols.toml, sub_822A7F40); the observer's end flag - a finished
  // marker in the record - is not set for every end (a race frame: begin +0x20, then +0x00
  // reported as a begin).
  if (address & 0x20) {
    ++guest_queries_open_;
  } else if (guest_queries_open_) {
    --guest_queries_open_;
  }
  // Leave room in the slot ring (the flush reads every segment ended so far).
  if (sample_segments_ended_ - sample_segments_read_ >= kSampleSlots - 2 && !Flush()) return;
  sample_counting_ = true;
  if (!BeginList()) return;
  if (sample_segment_open_) EndSampleSegment();
  sample_events_.push_back({address, sample_segments_ended_});
  if (viz_host_open_) return;  // the segment resumes after the viz query
  // The work before the event goes to the GPU now, so its count is usually readable by the end
  // of the frame (the next list opens the next segment).
  Submit();
}

void Executor::ReadSampleSegments(uint64_t segments) {
  // Rasterizing at a scale, a guest sample covers raster_x * raster_y host samples: counts go back
  // to guest units per segment, rounded, and at least 1 when any host sample passed ("anything
  // visible" must stay true; segments end at every event and submission, so the error is at most a
  // sample each). A segment's raster is its draws' (the scene's may be below the scale; segments
  // between a game's begin and end events hold only its occlusion draws, all of one raster).
  // A segment counted on a 2x or 4x target is divided by 2 more (DrawGuestOne): the Xbox 360's
  // counter gives about one per pixel at 2x (two at 4x, which the game halves itself), D3D / Vulkan
  // one per sample - the sun flare's size follows the count without a cap.
  auto read_until = [this](uint64_t until) {
    for (; sample_segments_read_ < until; ++sample_segments_read_) {
      const uint32_t slot = uint32_t(sample_segments_read_ % kSampleSlots);
      // (0: a slot no draw set, area 1.) Below 1x (a scene raster under the guest's) the area is
      // under 64 and the count grows back to guest samples.
      const uint64_t area64 = (sample_segment_area_[slot] ? sample_segment_area_[slot] : 64u) *
                              std::max<uint64_t>(sample_segment_msaa_[slot], 1);
      const uint64_t host = sample_readback_mapping_[slot];
      if (area64 % 64 == 0) {
        const uint64_t area = area64 / 64;
        sample_total_ += area == 1 || !host ? host : std::max<uint64_t>(1, (host + area / 2) / area);
      } else {
        // A rational raster: a statistic, not exact; still at least 1.
        sample_total_ += !host ? 0 : std::max<uint64_t>(1, (host * 64 + area64 / 2) / area64);
      }
    }
  };
  size_t done = 0;
  for (; done < sample_events_.size() && sample_events_[done].segments_before <= segments; ++done) {
    read_until(sample_events_[done].segments_before);
    sample_counts_.push_back({sample_events_[done].address, sample_total_});
  }
  sample_events_.erase(sample_events_.begin(), sample_events_.begin() + ptrdiff_t(done));
  read_until(segments);
}

void Executor::SetPhaseTiming(bool on) { g_phase_timing = on; }
bool Executor::PhaseTiming() { return g_phase_timing || (DrawCpuOld() & 4); }

const char* Executor::PhaseName(Phase phase) {
  static constexpr const char* kNames[kPhaseCount] = {
      "pipeline", "upload", "textures", "edram", "state", "descriptors", "submit", "resolve",
      "flush/wait"};
  return kNames[phase];
}

bool Executor::Submit() {
  if (!list_open_) return true;
  PhaseClock clock(stats_.phase_ns);
  struct Charge {
    PhaseClock& clock;
    ~Charge() { clock.Mark(kPhaseFlush); }
  } charge{clock};
  ++stats_.flushes;
  // A host query cannot span command lists: an open viz query is cut, and answers "visible".
  if (viz_host_open_) {
    list_->EndQuery(viz_query_heap_.get(), gfx::QueryType::kBinaryOcclusion, uint32_t(viz_open_));
    viz_host_open_ = false;
    viz_measured_ = false;
  }
  if (sample_segment_open_) EndSampleSegment();
  const uint32_t timestamps = uint32_t(2 * (timestamps_used_ % kTimestampSlots));
  list_->EndQuery(timestamp_heap_.get(), gfx::QueryType::kTimestamp, timestamps + 1);
  list_->ResolveQueryData(timestamp_heap_.get(), gfx::QueryType::kTimestamp, timestamps, 2,
                          timestamp_readback_.get(), timestamps * sizeof(uint64_t));
  ++timestamps_used_;
  list_open_ = false;
  shared_readback_open_ = false;
  draws_since_submit_ = 0;
  if (!list_->Submit(++fence_value_)) return false;
  allocators_[allocator_].fence = fence_value_;
  Submission& submission = in_flight_.emplace_back();
  submission.fence = fence_value_;
  submission.timestamps = timestamps;
  submission.upload_end = upload_head_;
  submission.views_end = views_head_;
  submission.sample_segments = sample_segments_ended_;
  for (auto& released : textures_.TakeReleases()) submission.releases.push_back(std::move(released));
  for (auto& released : scaled_resolves_.TakeReleases()) submission.releases.push_back(std::move(released));
  for (auto& released : releases_) submission.releases.push_back(std::move(released));
  releases_.clear();
  stats_.released += uint32_t(submission.releases.size());
  submission.externals.swap(externals_);
  upload_submitted_ = upload_head_;
  views_submitted_ = views_head_;
  RetireCompleted();
  seconds_ = uint32_t(
      std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - created_).count());
  scaled_resolves_.set_seconds(seconds_);
  if (!RenderTargetReleaseStress()) edram_.set_seconds(seconds_);
  PruneUploadedSome();
  if (seconds_ >= pruned_seconds_ + 10) {
    pruned_seconds_ = seconds_;
    PruneUnused();
  }
  return !device_.Removed();
}

bool Executor::SubmitBeforeWait(bool ring_empty) {
  const size_t why = ring_empty ? 1 : 0;
  ++stats_.waits[why];
  if (!list_open_) return true;
  // A resolve without a copy in the open list: the guest may be about to read it and
  // wait for this list - submitted whatever else is open (a viz query cut here answers "visible"; a
  // sample segment split at a scale moves a game query's count by its rounding at most, and none at
  // all outside a query: the game reads end minus begin of the running total).
  const bool keep_open =
      viz_host_open_ ||
      (sample_segment_open_ && sample_segment_area_[sample_segments_ended_ % kSampleSlots] > 64);
  if (keep_open) {
    if (!shared_readback_open_) return true;
    ++stats_.shared_readback_submissions;
  }
  ++stats_.wait_submissions[why];
  stats_.wait_draws[why] += draws_since_submit_;
  return Submit();
}

bool Executor::Flush() {
  if (!Submit()) return false;
  PhaseClock clock(stats_.phase_ns);
  if (list_ && !list_->WaitSubmitted(fence_value_)) return false;
  fence_->Wait(fence_value_);

  RetireCompleted();
  clock.Mark(kPhaseFlush);
  return !device_.Removed();
}

void Executor::RetireCompleted() {
  if (in_flight_.empty()) return;
  const uint64_t completed = fence_->completed();
  while (!in_flight_.empty() && in_flight_.front().fence <= completed) {
    const Submission& submission = in_flight_.front();
    upload_tail_ = submission.upload_end;
    views_tail_ = submission.views_end;
    ReadSampleSegments(submission.sample_segments);
    if (submission.timestamps != UINT32_MAX) {
      const uint64_t begin = timestamp_mapping_[submission.timestamps];
      const uint64_t end = timestamp_mapping_[submission.timestamps + 1];
      if (end > begin) {
        stats_.gpu_ns += int64_t(double(end - begin) * ns_per_timestamp_);
      }
    }
    in_flight_.pop_front();  // and its resources
  }
  if (debug_verify_) DebugCompare();
  if (!in_place_checks_.empty()) DebugCompareInPlace(completed);
}

// FM4_DEBUG_VERIFY_IN_PLACE (test aid): the shared memory's bytes of a part an upload
// left in place, copied at that point of the GPU's work, against the pending write-back's own copy
// (what the upload would have taken from guest memory once the copy had landed).
void Executor::DebugRecordInPlace(const MemorySource::HeldPart& part) {
  const uint32_t size = part.end - part.start;
  InPlaceCheck check;
  check.shared = ReadbackBuffer(size);
  if (!check.shared) return;
  TransitionSharedMemory(gfx::ResourceState::kCopySource);
  list_->CopyBufferRegion(check.shared.get(), 0, shared_memory_.get(), part.start, size);
  check.part = part;
  check.fence = fence_value_ + 1;  // the open list's
  in_place_checks_.push_back(std::move(check));
}

void Executor::DebugCompareInPlace(uint64_t completed) {
  std::erase_if(in_place_checks_, [&](const InPlaceCheck& check) {
    if (check.fence > completed || check.part.fence > completed) return false;
    const MemorySource::HeldPart& part = check.part;
    auto it = readbacks_.find(part.key);
    if (it == readbacks_.end() || it->second.fences[part.slot] != part.fence ||
        it->second.in_video[part.slot] || !it->second.mapped[part.slot]) {
      ++in_place_stats_.lost;  // its buffer took a later copy meanwhile
      return true;
    }
    const uint8_t* copy = it->second.mapped[part.slot] + (part.start - part.copy_address);
    const uint32_t size = part.end - part.start;
    const uint8_t* shared = device_.Map(check.shared.get(), true);
    if (!shared) return true;
    ++in_place_stats_.checked;
    in_place_stats_.bytes += size;
    if (std::memcmp(shared, copy, size) != 0) {
      ++in_place_stats_.differing;
      if (in_place_stats_.differing <= 8) {
        uint32_t first = 0;
        while (first < size && shared[first] == copy[first]) ++first;
        REXLOG_ERROR("[executor] in-place upload check: {:08X}+{:X} differs from its write-back's "
                     "copy (key {:016X} slot {}) from byte {:X}",
                     part.start, size, part.key, part.slot, first);
      }
    }
    device_.Unmap(check.shared.get());
    return true;
  });
}

bool Executor::WaitForOldestSubmission() {
  if (in_flight_.empty()) return false;
  const uint64_t fence = in_flight_.front().fence;
  if (fence_->completed() < fence) {
    PhaseClock clock(stats_.phase_ns);
    if (!list_->WaitSubmitted(fence)) return false;
    fence_->Wait(fence);
    clock.Mark(kPhaseFlush);
  }
  RetireCompleted();
  return true;
}

bool Executor::ReserveRoom(uint64_t upload, uint32_t views) {
  if (upload > kUploadSize / 4 || views > kViewRing / 4) return false;
  if (upload_head_ - upload_submitted_ + upload > kUploadSize / 4 ||
      views_head_ - views_submitted_ + views > kViewRing / 4) {
    return Submit();
  }
  return true;
}

gfx::GpuDescriptor Executor::SamplerTableFor(const gfx::SamplerDesc* descs, uint32_t count) {
  const size_t bytes = count * sizeof(gfx::SamplerDesc);
  const uint64_t hash = XXH3_64bits(descs, bytes);
  auto gpu = [this](uint32_t first) -> gfx::GpuDescriptor {
    return {sampler_gpu_.ptr + uint64_t(first) * sampler_size_};
  };
  for (auto [it, end] = sampler_tables_.equal_range(hash); it != end; ++it) {
    const SamplerTable& table = it->second;
    if (table.descs.size() == count && std::memcmp(table.descs.data(), descs, bytes) == 0) {
      return gpu(table.first);
    }
  }
  // Draw() keeps room for a table (it flushes and clears the tables when the heap is nearly full).
  SamplerTable table;
  table.descs.assign(descs, descs + count);
  table.first = samplers_used_;
  const uint64_t cpu = sampler_cpu_.ptr + uint64_t(samplers_used_) * sampler_size_;
  for (uint32_t i = 0; i < count; ++i) device_.CreateSampler(descs[i], {cpu + i * sampler_size_});
  samplers_used_ += count;
  const gfx::GpuDescriptor result = gpu(table.first);
  sampler_tables_.emplace(hash, std::move(table));
  return result;
}

DescriptorRange Executor::AllocateViews(uint32_t count) {
  // Draw() reserves room up front (ReserveRoom), so at most older submissions are waited for.
  uint64_t start = views_head_;
  if (start % kViewRing + count > kViewRing) start = (start / kViewRing + 1) * kViewRing;
  while (start + count - ViewsTail() > kViewRing && WaitForRingSpace()) {
  }
  views_head_ = start + count;
  const uint64_t index = kReservedViews + start % kViewRing;
  DescriptorRange range;
  range.cpu.ptr = view_cpu_.ptr + index * view_size_;
  range.gpu.ptr = view_gpu_.ptr + index * view_size_;
  return range;
}

uint8_t* Executor::AllocateUpload(uint64_t size, uint64_t alignment, gfx::GpuAddress* gpu,
                                  uint64_t* offset) {
  if (size > kUploadSize / 4) return nullptr;
  uint64_t start = (upload_head_ + alignment - 1) / alignment * alignment;
  if (start % kUploadSize + size > kUploadSize) start = (start / kUploadSize + 1) * kUploadSize;
  // Space the GPU may still read (older submissions) is waited for.
  while (start + size - UploadTail() > kUploadSize) {
    if (!WaitForRingSpace()) return nullptr;
  }
  upload_head_ = start + size;
  const uint64_t physical = start % kUploadSize;
  if (gpu) *gpu = upload_address_ + physical;
  if (offset) *offset = physical;
  return upload_mapping_ + physical;
}

void Executor::Transition(gfx::Resource* resource, gfx::ResourceState& current,
                          gfx::ResourceState state) {
  gfx::Transition(list_.get(), resource, current, state);
}

void Executor::TransitionSharedMemory(gfx::ResourceState state) {
  Transition(shared_memory_.get(), shared_memory_state_, state);
}

// Copies the bytes of every memory version the draw reads that the shared memory does not hold
// yet, and collects the texture versions. In chain mode, bytes this executor's resolves wrote are
// kept while the memory source reports them unchanged (only the rest of the range comes from the
// dump) - a texture written by several resolves (one per predicated tiling band) is read with
// the newest one's version.
bool Executor::UploadMemory(const DrawInput& input,
                            std::array<Textures::Versions, 32>* texture_versions) {
  debug_skipped_.clear();
  // FM4_DEBUG_WATCH_RANGE=<address>:<length> (hex, a test aid): what each draw reading
  // that range does with it (kept / uploaded / not readable), with the time.
  static const std::pair<uint32_t, uint32_t> watch = [] {
    std::pair<uint32_t, uint32_t> r{0, 0};
    if (const char* v = FM4_TEST_ENV("FM4_DEBUG_WATCH_RANGE")) std::sscanf(v, "%x:%x", &r.first, &r.second);
    return r;
  }();
  static uint32_t watch_logged = 0;
  auto log_watch = [&](const ir::MemoryRef& ref, const char* what) {
    if (!watch.second || ref.address >= watch.first + watch.second ||
        ref.address + ref.length <= watch.first || ref.length < 0x40000 || watch_logged >= 20000) {
      return;
    }
    ++watch_logged;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    REXLOG_INFO("[executor] draw {} reads {:08X}+{:X} (kind {}, slot {}) version {}: {} at qpc {}",
                input.index, ref.address, ref.length, uint32_t(ref.kind), uint32_t(ref.slot),
                ref.version, what, now.QuadPart);
  };
  for (uint32_t i = 0; i < input.memory_count; ++i) {
    const ir::MemoryRef& ref = input.memory[i];
    if (ref.kind == ir::MemoryKind::kResolveDestination) continue;
    if (ref.kind == ir::MemoryKind::kTextureBase) (*texture_versions)[ref.slot & 31].base = ref.version;
    if (ref.kind == ir::MemoryKind::kTextureMips) (*texture_versions)[ref.slot & 31].mips = ref.version;
    const uint64_t key = RangeKey(ref.address, ref.length);
    Uploaded* uploaded = uploaded_.Find(key);
    if (uploaded && uploaded->version == ref.version &&
        !InvalidatedSince(ref.address, ref.length, uploaded->stamp)) {
      uploaded->last_used = seconds_;
      if (debug_verify_) debug_skipped_.push_back(ref);
      log_watch(ref, "kept");
      continue;
    }
    const uint8_t* bytes = memory_source_ ? memory_source_->Bytes(ref) : nullptr;
    if (!bytes || uint64_t(ref.address) + ref.length > kSharedMemorySize) {
      log_watch(ref, "NOT READABLE, kept");
      continue;  // not in the dump: the shared memory keeps what it has
    }
    if (watch.second && ref.address < watch.first + watch.second &&
        ref.address + ref.length > watch.first) {
      // How much of it holds data (16 bytes sampled per 4 KB page).
      uint32_t pages = 0, filled = 0;
      for (uint32_t o = 0; o + 16 <= ref.length; o += 4096, ++pages) {
        static constexpr uint8_t kZero[16] = {};
        filled += std::memcmp(bytes + o, kZero, 16) != 0;
      }
      log_watch(ref, fmt::format("uploaded, {} of {} pages with data", filled, pages).c_str());
    }
    // The parts of the range to copy: all of it, minus what the executor's resolves wrote for this version.
    std::vector<std::pair<uint32_t, uint32_t>> parts = {{ref.address, ref.address + ref.length}};
    if (chain_) {
      for (const NativeWrite& write : native_writes_) {
        if (write.end <= ref.address || write.start >= ref.address + ref.length ||
            write.version > ref.version ||
            !memory_source_->Unchanged(write.start, write.end - write.start, write.version)) {
          continue;
        }
        std::vector<std::pair<uint32_t, uint32_t>> remaining;
        for (const auto& [start, end] : parts) {
          if (write.end <= start || write.start >= end) {
            remaining.push_back({start, end});
            continue;
          }
          if (start < write.start) remaining.push_back({start, write.start});
          if (write.end < end) remaining.push_back({write.end, end});
        }
        parts = std::move(remaining);
      }
    }
    for (const auto& [start, end] : parts) {
      // Parts whose bytes a resolve write-back's copy in video memory holds are copied
      // from there; the rest from guest memory.
      memory_source_->PrepareUpload(start, end - start, &held_parts_);
      uint32_t at = start;
      for (size_t h = 0; h <= held_parts_.size(); ++h) {
        const uint32_t guest_end = h < held_parts_.size() ? held_parts_[h].start : end;
        if (at < guest_end) {
          const uint32_t size = guest_end - at;
          gfx::GpuAddress gpu;
          uint64_t offset;
          uint8_t* data = AllocateUpload(size, 16, &gpu, &offset);
          if (!data) return false;
          std::memcpy(data, bytes + (at - ref.address), size);
          TransitionSharedMemory(gfx::ResourceState::kCopyDest);
          ++input_serial_;  // the shared memory written (Resolve's repeat test)
          list_->CopyBufferRegion(shared_memory_.get(), at, upload_.get(), offset, size);
          NoteSharedWrite(at, at + size);
          stats_.upload_bytes += size;
        }
        if (h == held_parts_.size()) break;
        const MemorySource::HeldPart& part = held_parts_[h];
        if (part.in_place) {
          stats_.in_place_upload_bytes += part.end - part.start;
          if (debug_verify_in_place_) DebugRecordInPlace(part);
          at = part.end;
          continue;
        }
        if (part.buffer) {
          // A detached video copy (DetachVideoCopy): from its own buffer, in the copy-source state
          // since; kept until the GPU has run this upload.
          TransitionSharedMemory(gfx::ResourceState::kCopyDest);
          ++input_serial_;  // the shared memory written (Resolve's repeat test)
          list_->CopyBufferRegion(shared_memory_.get(), part.start, part.buffer.get(),
                                  part.start - part.copy_address, part.end - part.start);
          NoteSharedWrite(part.start, part.end);
          releases_.push_back(part.buffer);
          ++stats_.detached_uploads;
          stats_.held_upload_bytes += part.end - part.start;
          at = part.end;
          continue;
        }
        auto it = readbacks_.find(part.key);
        ReadbackPair* rb = it != readbacks_.end() ? &it->second : nullptr;
        if (!rb || rb->fences[part.slot] != part.fence || !rb->in_video[part.slot]) {
          // The copy is gone (a bookkeeping error): the guest's bytes after all.
          static uint32_t logged = 0;
          if (logged++ < 8) {
            REXLOG_ERROR("[executor] upload of {:08X}+{:X}: the write-back copy in video memory "
                         "(key {:016X} slot {}) is gone; guest memory's bytes are used",
                         part.start, part.end - part.start, part.key, part.slot);
          }
          memory_source_->Prepare(part.start, part.end - part.start);
          const uint32_t size = part.end - part.start;
          gfx::GpuAddress gpu;
          uint64_t offset;
          uint8_t* data = AllocateUpload(size, 16, &gpu, &offset);
          if (!data) return false;
          std::memcpy(data, bytes + (part.start - ref.address), size);
          TransitionSharedMemory(gfx::ResourceState::kCopyDest);
          ++input_serial_;  // the shared memory written (Resolve's repeat test)
          list_->CopyBufferRegion(shared_memory_.get(), part.start, upload_.get(), offset, size);
          NoteSharedWrite(part.start, part.start + size);
          stats_.upload_bytes += size;
        } else {
          Transition(rb->video[part.slot].get(), rb->video_states[part.slot],
                     gfx::ResourceState::kCopySource);
          TransitionSharedMemory(gfx::ResourceState::kCopyDest);
          ++input_serial_;  // the shared memory written (Resolve's repeat test)
          list_->CopyBufferRegion(shared_memory_.get(), part.start, rb->video[part.slot].get(),
                                  part.start - part.copy_address, part.end - part.start);
          NoteSharedWrite(part.start, part.end);
          stats_.held_upload_bytes += part.end - part.start;
        }
        at = part.end;
      }
      // Scaled resolve output there no longer matches the guest bytes.
      if (scale_.scaled()) scaled_resolves_.Invalidate(start, end);
      ++stats_.uploads;
    }
    uploaded_.Insert(key) = {ref.version, invalidation_stamp_, seconds_, seconds_};
    if (debug_verify_) uploaded_debug_hash_[key] = XXH3_64bits(bytes, ref.length);
  }
  return true;
}

void Executor::DebugVerifyShared(const ir::MemoryRef& ref, bool texture_created) {
  constexpr uint64_t kReadbackSize = 96ull << 20;
  if (!ref.length || ref.length > (16u << 20) ||
      uint64_t(ref.address) + ref.length > kSharedMemorySize) {
    return;
  }
  const uint8_t* bytes = memory_source_ ? memory_source_->Bytes(ref) : nullptr;
  if (!bytes) return;
  memory_source_->Prepare(ref.address, ref.length);
  if (!debug_readback_) {
    debug_readback_ = ReadbackBuffer(kReadbackSize);
    const uint8_t* mapping = debug_readback_ ? device_.Map(debug_readback_.get(), true) : nullptr;
    if (!mapping) {
      debug_readback_.Reset();
      debug_verify_ = false;
      return;
    }
    debug_readback_mapping_ = mapping;
  }
  if (debug_readback_used_ + ref.length > kReadbackSize) return;  // until the checks in flight end
  DebugCheck& check = debug_checks_.emplace_back();
  check.fence = fence_value_ + 1;  // the open list's
  check.offset = debug_readback_used_;
  check.ref = ref;
  check.guest.assign(bytes, bytes + ref.length);
  check.texture_created = texture_created;
  for (const NativeWrite& write : native_writes_) {
    if (write.start < ref.address + ref.length && write.end > ref.address) {
      check.native_writes.push_back(write);
    }
  }
  if (const Uploaded* uploaded = uploaded_.Find(RangeKey(ref.address, ref.length))) {
    check.uploaded = *uploaded;
    if (auto it = uploaded_debug_hash_.find(RangeKey(ref.address, ref.length));
        it != uploaded_debug_hash_.end()) {
      check.uploaded_debug_hash = it->second;
    }
  }
  TransitionSharedMemory(gfx::ResourceState::kCopySource);
  list_->CopyBufferRegion(debug_readback_.get(), debug_readback_used_, shared_memory_.get(),
                          ref.address, ref.length);
  debug_readback_used_ += ref.length;
}

void Executor::DebugCompare() {
  if (debug_checks_.empty()) return;
  const uint64_t completed = fence_->completed();
  size_t done = 0;
  for (; done < debug_checks_.size() && debug_checks_[done].fence <= completed; ++done) {
    const DebugCheck& check = debug_checks_[done];
    const uint8_t* shared = debug_readback_mapping_ + check.offset;
    const uint32_t length = check.ref.length;
    ++debug_stats_[0];
    if (std::memcmp(shared, check.guest.data(), length) == 0) continue;
    // Differences inside the executor's resolves' extents are by design (the write-back of a resolve
    // repeated every frame lags a frame).
    uint32_t differing = 0, first = 0, last = 0, in_resolves = 0;
    for (uint32_t i = 0; i < length; ++i) {
      if (shared[i] == check.guest[i]) continue;
      const uint32_t address = check.ref.address + i;
      bool native = false;
      for (const NativeWrite& write : check.native_writes) {
        native |= address >= write.start && address < write.end;
      }
      if (native) {
        ++in_resolves;
        continue;
      }
      if (!differing++) first = i;
      last = i;
    }
    if (!differing) {
      ++debug_stats_[2];
      continue;
    }
    ++debug_stats_[1];
    if (debug_logged_ >= 60) continue;
    ++debug_logged_;
    const bool guest_same =
        check.uploaded_debug_hash == XXH3_64bits(check.guest.data(), length);
    std::string writes;
    for (const NativeWrite& write : check.native_writes) {
      writes += fmt::format(" [{:08X},{:08X}) v{} {}s", write.start, write.end, write.version,
                            seconds_ - write.resolved);
    }
    REXLOG_WARN("[verify] shared memory differs from guest memory: {:08X}+{} (kind {}, slot {}), "
                "version {}, uploaded {} s ago (version {}){}: {} bytes differ in +{}..+{}, {} more "
                "inside resolve extents; guest bytes {} since the upload; resolves over the range:{}",
                check.ref.address, length, uint32_t(check.ref.kind), uint32_t(check.ref.slot),
                check.ref.version, seconds_ - check.uploaded.uploaded, check.uploaded.version,
                check.texture_created ? ", a texture was created from it" : "", differing, first,
                last, in_resolves,
                check.native_writes.empty() ? (guest_same ? "unchanged" : "CHANGED")
                                            : (guest_same ? "unchanged" : "changed (or written back)"),
                writes.empty() ? " none" : writes);
  }
  debug_checks_.erase(debug_checks_.begin(), debug_checks_.begin() + ptrdiff_t(done));
  if (debug_checks_.empty()) debug_readback_used_ = 0;
}

namespace {
// The budgets and ages of what PruneUnused and PruneUploadedSome drop.
// FM4_UPLOAD_BUDGET=<ranges>,<seconds>[,<resolve destinations>,<seconds>] overrides them (a test aid).
struct PruneBudgets {
  size_t uploaded = 100000, native_writes = 512;
  uint32_t uploaded_seconds = 120, native_write_seconds = 300;
};
const PruneBudgets& Budgets() {
  static const PruneBudgets budgets = [] {
    PruneBudgets b;
    unsigned ranges = 0, seconds = 0, writes = 0, write_seconds = 0;
    const char* budget = FM4_TEST_ENV("FM4_UPLOAD_BUDGET");
    if (!budget) return b;
    const int fields = std::sscanf(budget, "%u,%u,%u,%u", &ranges, &seconds, &writes, &write_seconds);
    if (fields < 2) return b;
    b.uploaded = ranges;
    b.uploaded_seconds = seconds;
    if (fields == 4) {
      b.native_writes = writes;
      b.native_write_seconds = write_seconds;
    }
    return b;
  }();
  return budgets;
}
}  // namespace

// The uploaded ranges no draw has read for a while leave the table a slice at a submission:
// a 512th of the table each (64 KB of a session's 32 MB), so a walk over all of it takes 512
// submissions - some seconds of a race - and no submission pays for more than its slice. A
// walk starts every ten seconds while the table is over its budget (PruneUnused), as the one
// pass did. (One pass every ten seconds took 2-6 ms of the command thread on the Steam Deck)
// A dropped range is uploaded again when a draw next reads it, with the same bytes.
void Executor::PruneUploadedSome() {
  if (!uploaded_walk_) return;  // PruneUnused starts one, every ten seconds while over the budget
#if FM4EVER_DEV_TOOLS
  const auto start = Clock::now();
#endif
  const uint32_t age = Budgets().uploaded_seconds;
  const bool done = uploaded_.PruneSome(std::max<size_t>(1024, uploaded_.slots() / 512),
                                        [this, age](const Uploaded& entry) {
                                          return entry.last_used + age < seconds_;
                                        });
#if FM4EVER_DEV_TOOLS
  // Development builds: every walk, with its time (it runs on the command thread).
  const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
  uploaded_walk_ms_ += ms;
  uploaded_walk_longest_ms_ = std::max(uploaded_walk_longest_ms_, ms);
  ++uploaded_walk_slices_;
  if (done) {
    REXLOG_INFO("[executor] uploaded ranges pruned: {} -> {} in {} slices, {:.2f} ms in all, the longest {:.3f} ms",
                uploaded_walk_before_, uploaded_.size(), uploaded_walk_slices_, uploaded_walk_ms_,
                uploaded_walk_longest_ms_);
    uploaded_walk_ms_ = uploaded_walk_longest_ms_ = 0;
    uploaded_walk_slices_ = 0;
  }
#endif
  if (done) {
    uploaded_walk_ = false;
    if (debug_verify_) {
      std::erase_if(uploaded_debug_hash_,
                    [this](const auto& hash) { return !uploaded_.Find(hash.first); });
    }
  }
}

void Executor::PruneUnused() {
  if (!uploaded_walk_ && uploaded_.size() > Budgets().uploaded && seconds_ > Budgets().uploaded_seconds) {
    uploaded_walk_ = true;
    uploaded_walk_before_ = uploaded_.size();
  }
  const size_t native_write_budget = Budgets().native_writes;
  const uint32_t native_write_seconds = Budgets().native_write_seconds;
  if (native_writes_.size() > native_write_budget && seconds_ > native_write_seconds) {
    std::erase_if(native_writes_, [this, native_write_seconds](const NativeWrite& write) {
      return write.resolved + native_write_seconds < seconds_;
    });
  }
  // Scaled resolve output no resolve refreshed for 5 minutes (its textures then load at 1x).
  scaled_resolves_.Prune(300);
  // Render targets no draw has used for a while (another screen's: the paint shop's at 4K held
  // ~5 GB more than a race needs, and the race then ran short of video memory) give
  // their memory back; they are made again when next used. Not the ones this executor still
  // refers to between frames.
  if (render_target_idle_seconds_) {
    std::vector<const Edram::RenderTarget*> keep = {scene_color_, scene_depth_, hdr_cover_.target};
    for (const WheelComposite& w : wheel_pending_) {
      keep.push_back(w.color);
      keep.push_back(w.depth);
    }
    stats_.render_target_bytes_released +=
        edram_.ReleaseIdle(render_target_idle_seconds_, keep, &releases_);
  }
}

bool Executor::InvalidatedSince(uint32_t address, uint32_t length, uint64_t stamp) const {
  if (!length || uint64_t(address) + length > kSharedMemorySize) return false;
  const uint32_t first = address >> kInvalidationPageShift;
  const uint32_t last = (address + length - 1) >> kInvalidationPageShift;
  constexpr uint32_t kPagesPerBlock = 1u << (kInvalidationBlockShift - kInvalidationPageShift);
  for (uint32_t page = first; page <= last;) {
    const uint32_t block = page / kPagesPerBlock;
    const uint32_t block_last = std::min(last, (block + 1) * kPagesPerBlock - 1);
    if (invalidated_blocks_[block] > stamp) {
      for (uint32_t p = page; p <= block_last; ++p) {
        if (invalidated_pages_[p] > stamp) return true;
      }
    }
    page = block_last + 1;
  }
  return false;
}

void Executor::InvalidateUploads(uint32_t start, uint32_t end) {
  if (start >= end || end > kSharedMemorySize) return;
  ++invalidation_stamp_;
  for (uint32_t p = start >> kInvalidationPageShift; p <= (end - 1) >> kInvalidationPageShift; ++p) {
    invalidated_pages_[p] = invalidation_stamp_;
  }
  for (uint32_t b = start >> kInvalidationBlockShift; b <= (end - 1) >> kInvalidationBlockShift; ++b) {
    invalidated_blocks_[b] = invalidation_stamp_;
  }
}

void Executor::NoteSharedWrite(uint32_t start, uint32_t end) {
  if (start >= end || end > kSharedMemorySize || shared_written_pages_.empty()) return;
  const uint64_t stamp = ++shared_write_stamp_;
  for (uint32_t p = start >> kInvalidationPageShift; p <= (end - 1) >> kInvalidationPageShift; ++p) {
    shared_written_pages_[p] = stamp;
  }
  for (uint32_t b = start >> kInvalidationBlockShift; b <= (end - 1) >> kInvalidationBlockShift; ++b) {
    shared_written_blocks_[b] = stamp;
  }
}

bool Executor::SharedWrittenSinceThunk(void* self, uint32_t address, uint32_t length, uint64_t stamp) {
  const Executor& e = *static_cast<const Executor*>(self);
  // Unknown (outside the shared memory, or before it is set up): written.
  if (!length || uint64_t(address) + length > kSharedMemorySize || e.shared_written_pages_.empty()) return true;
  const uint32_t first = address >> kInvalidationPageShift;
  const uint32_t last = (address + length - 1) >> kInvalidationPageShift;
  constexpr uint32_t kPagesPerBlock = 1u << (kInvalidationBlockShift - kInvalidationPageShift);
  for (uint32_t page = first; page <= last;) {
    const uint32_t block = page / kPagesPerBlock;
    const uint32_t block_last = std::min(last, (block + 1) * kPagesPerBlock - 1);
    if (e.shared_written_blocks_[block] > stamp) {
      for (uint32_t p = page; p <= block_last; ++p) {
        if (e.shared_written_pages_[p] > stamp) return true;
      }
    }
    page = block_last + 1;
  }
  return false;
}
void Executor::Skip(size_t index) {
  ++draw_serial_;  // the next draw does not repeat the one before this
  repeat_verify_valid_ = false;
  registers_.Apply(*packet_, packet_->draws[index]);
  // Queries whose draws are skipped stay unanswered (their conditional draws render).
  while (viz_event_ < packet_->viz_queries.size() && packet_->viz_queries[viz_event_].draw <= index) {
    ++viz_event_;
  }
}

void Executor::VizQuery(uint32_t id, bool end) {
  ForgetRepeat();
  id &= 63;
  if (end) {
    if (viz_open_ == int32_t(id)) EndVizQuery();
    return;
  }
  if (viz_open_ >= 0) EndVizQuery();  // never ended
  if (!wheel_pending_.empty()) FlushWheelComposites("a viz query");  // not counted by the query
  viz_open_ = int32_t(id);
  viz_host_open_ = BeginList();
  viz_measured_ = viz_host_open_;
  if (viz_host_open_) {
    if (sample_segment_open_) EndSampleSegment();  // resumes after the viz query
    list_->BeginQuery(viz_query_heap_.get(), gfx::QueryType::kBinaryOcclusion, id);
  }
}

void Executor::EndVizQuery() {
  const uint32_t id = uint32_t(viz_open_);
  viz_open_ = -1;
  viz_answered_ &= ~(1ull << id);
  if (!BeginList()) {
    viz_host_open_ = false;
    return;
  }
  if (viz_host_open_) {
    list_->EndQuery(viz_query_heap_.get(), gfx::QueryType::kBinaryOcclusion, id);
    viz_host_open_ = false;
    if (sample_counting_ && !sample_segment_open_) OpenSampleSegment();
  }
  Transition(viz_results_.get(), viz_results_state_, gfx::ResourceState::kCopyDest);
  if (viz_measured_) {
    list_->ResolveQueryData(viz_query_heap_.get(), gfx::QueryType::kBinaryOcclusion, id, 1,
                            viz_results_.get(), id * sizeof(uint64_t));
    ++stats_.viz_queries;
  } else {
    uint64_t offset = 0;
    uint8_t* visible = AllocateUpload(sizeof(uint64_t), sizeof(uint64_t), nullptr, &offset);
    if (!visible) return;  // unanswered: its conditional draws render
    const uint64_t one = 1;
    std::memcpy(visible, &one, sizeof(one));
    list_->CopyBufferRegion(viz_results_.get(), id * sizeof(uint64_t), upload_.get(), offset,
                            sizeof(uint64_t));
    ++stats_.viz_unmeasured;
  }
  viz_answered_ |= 1ull << id;
}

// The rows a screen-space draw without a scissor reaches (the XDK's clear quads: viewport
// transform off, the 8192-row window scissor): the largest Y of its vertex positions - the first
// attribute of the vertex shader's first fetch, when it is 2-4 floats, from the recorded vertex
// buffer. Without that a clear would claim the whole EDRAM (like the SDK's
// DrawExtentEstimator, which runs the vertex shader on the CPU). UINT32_MAX when unknown.
uint32_t Executor::EstimateScreenSpaceRows(const DrawInput& input, const DxbcShader& vs,
                                           uint32_t vertex_count) {
  const RegisterFile& regs = *input.regs;
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  if (vte.vport_y_scale_ena || vte.vport_y_offset_ena || !vte.vtx_xy_fmt) return UINT32_MAX;
  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  if (initiator.source_select != xenos::SourceSelect::kAutoIndex) return UINT32_MAX;
  const auto& bindings = vs.vertex_bindings();
  if (bindings.empty() || bindings[0].attributes.empty()) return UINT32_MAX;
  const auto& binding = bindings[0];
  const auto& attribute = binding.attributes[0].fetch_instr.attributes;
  if (attribute.data_format != xenos::VertexFormat::k_32_32_FLOAT &&
      attribute.data_format != xenos::VertexFormat::k_32_32_32_FLOAT &&
      attribute.data_format != xenos::VertexFormat::k_32_32_32_32_FLOAT) {
    return UINT32_MAX;
  }
  const auto fetch = regs.GetVertexFetch(binding.fetch_constant);
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* data = FindBytes(input, ir::MemoryKind::kVertexBuffer, binding.fetch_constant, &ref);
  if (!data) return UINT32_MAX;
  float max_y = 0.0f;
  for (uint32_t v = 0; v < vertex_count; ++v) {
    const size_t dword = size_t(v) * binding.stride_words + attribute.offset + 1;
    if ((dword + 1) * 4 > ref->length) return UINT32_MAX;
    uint32_t bits;
    std::memcpy(&bits, data + dword * 4, 4);
    const float y = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
    if (!(y == y)) return UINT32_MAX;
    max_y = std::max(max_y, y);
  }
  return uint32_t(std::ceil(max_y + 0.5f));
}

namespace {
// The XDK's clear rectangle (Executor::RectDraw).
constexpr uint64_t kXdkClearVertexShader = 0x1E6883FCCDE1F688ull;
constexpr uint64_t kXdkClearPixelShader = 0xA4A965C189287B99ull;

// The bloom and luminance chain's filters (data\captures\baseline\2600 draws 2559-2588): the 4-tap
// box that takes the scene to 320x192 and that level to 64x32 (four bilinear fetches at static
// offsets of +-1 texel, a 4x4 box at the guest's resolution), and the 7-tap blurs across and down
// (static offsets of 0, +-1, +-2, +-3 texels). At a resolution scale the translator divides static
// offsets on scaled textures by the scale (draw_resolution_scaled_texture_offsets), so the box
// took 4x4 host texels of a 4N-square footprint and the blurs shrank N times: a thin bright source
// (the start clock's LEDs) filled the box, passed the bright pass's threshold the 4x4 guest
// average stays under on the 360, and glowed in a tight halo of its own. They read their textures
// at the guest's resolution instead (the 1x bytes every resolve writes, a box average of the
// scaled texels), so each computes what the 360's does, sampled finer: the 360's bloom, scaled up.
// The pause menu's and pop-ups' blurred background (data\captures\baseline\4771; survey): a copy
// of the scene blurred down, then across, 7 bilinear taps each at +-1.5, 3.5 and 5.5 pixels from
// constants. The width is kept at a scale (UV offsets), but on the 360 each tap averages two
// pixels and the taps cover 13 without gaps; at N times the taps are N times sparser and edges
// show through as horizontal ripples. Reading the 1x copy gives the 360's smooth blur; nothing
// sharp is lost, the background is a blur.
enum class GuestResolutionFilter { kNone, kBloom, kMenuBlur };
GuestResolutionFilter GuestResolutionFilterOf(uint64_t pixel_shader) {
  switch (pixel_shader) {
    case 0xBCFAE662E7F38473ull:  // bloom: 4-tap box
    case 0x1D7A35C8776E7F52ull:  // bloom: 7-tap blur across
    case 0x4C519B38C0A7FB8Bull:  // bloom: 7-tap blur down
      return GuestResolutionFilter::kBloom;
    case 0x2A8603D90CD65ECAull:  // menu blur: down
    case 0x3C7134E656BA9E0Aull:  // menu blur: across
      return GuestResolutionFilter::kMenuBlur;
    default:
      return GuestResolutionFilter::kNone;
  }
}

// FM4_DEBUG_GUEST_TEXTURES=<pixel shader hash>[,...] (test aid): draws with those pixel
// shaders also read their textures at the guest's resolution, as the bloom filters do - an effect's
// look at a resolution scale against the Xbox 360's footprint.
bool IsGuestTexturesForTest(uint64_t pixel_shader) {
  static const std::vector<uint64_t> hashes = [] {
    std::vector<uint64_t> list;
    for (const char* s = FM4_TEST_ENV("FM4_DEBUG_GUEST_TEXTURES"); s && *s;) {
      char* end = nullptr;
      const uint64_t hash = std::strtoull(s, &end, 16);
      if (end == s) break;
      list.push_back(hash);
      s = *end ? end + 1 : end;
    }
    return list;
  }();
  return std::find(hashes.begin(), hashes.end(), pixel_shader) != hashes.end();
}

// Whether a draw writes every sample, channel, depth and stencil bit wherever its geometry covers
// (Executor::RectDraw): colour unblended with every channel written, depth ALWAYS with writes,
// stencil ALWAYS / REPLACE writing all bits, no pixel kills, alpha test or sample mask, filled.
bool WritesEverything(const RegisterFile& regs, const DxbcShader* ps, const Pipelines::DrawPipeline& dp) {
  if ((regs[XE_GPU_REG_PA_SC_AA_MASK] & 0xFFFF) != 0xFFFF) return false;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().poly_mode != xenos::PolygonModeEnable::kDisabled) return false;
  if (ps && ps->kills_pixels()) return false;
  if (draw_util::DoesCoverageDependOnAlpha(regs.Get<reg::RB_COLORCONTROL>())) return false;
  const uint32_t color_mask = regs[XE_GPU_REG_RB_COLOR_MASK];
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(dp.bound_render_targets & (2u << i))) continue;
    if (((color_mask >> (4 * i)) & 0xF) != 0xF || !ps || !(ps->writes_color_targets() & (1u << i))) {
      return false;
    }
    reg::RB_BLENDCONTROL blend;
    blend.value = regs[reg::RB_BLENDCONTROL::rt_register_indices[i]];
    if (blend.color_srcblend != xenos::BlendFactor::kOne ||
        blend.color_destblend != xenos::BlendFactor::kZero ||
        blend.color_comb_fcn != xenos::BlendOp::kAdd || blend.alpha_srcblend != xenos::BlendFactor::kOne ||
        blend.alpha_destblend != xenos::BlendFactor::kZero || blend.alpha_comb_fcn != xenos::BlendOp::kAdd) {
      return false;
    }
  }
  if (dp.bound_render_targets & 1) {
    reg::RB_DEPTHCONTROL depth;
    depth.value = dp.normalized_depth_control;
    if (!depth.z_enable || !depth.z_write_enable || depth.zfunc != xenos::CompareFunction::kAlways ||
        !depth.stencil_enable || depth.stencilfunc != xenos::CompareFunction::kAlways ||
        depth.stencilzpass != xenos::StencilOp::kReplace ||
        regs.Get<reg::RB_STENCILREFMASK>().stencilwritemask != 0xFF) {
      return false;
    }
    if (depth.backface_enable) {
      reg::RB_STENCILREFMASK back;
      back.value = regs[XE_GPU_REG_RB_STENCILREFMASK_BF];
      if (depth.stencilfunc_bf != xenos::CompareFunction::kAlways ||
          depth.stencilzpass_bf != xenos::StencilOp::kReplace || back.stencilwritemask != 0xFF) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

bool Executor::RectDraw(const DrawInput& input, const DxbcShader& vs, const DxbcShader* ps,
                        const Pipelines::DrawPipeline& dp, const draw_util::ViewportInfo& viewport,
                        const draw_util::Scissor& scissor, uint32_t pitch, Ratio raster_x,
                        Ratio raster_y, Edram::Overwrite* out, bool* flat, float* z,
                        float* flat_color, gfx::Rect* host_clip) {
  *flat = false;
  *host_clip = {0, 0, INT32_MAX, INT32_MAX};
  // FM4_DEBUG_EDRAM_LOAD_ALL=1 (test aid): every tile loaded, as before.
  static const bool load_all = FM4_TEST_ENV("FM4_DEBUG_EDRAM_LOAD_ALL") != nullptr;
  if (load_all || input.wheel || input.mask_target || !dp.bound_render_targets) return false;



  const RegisterFile& regs = *input.regs;
  // One axis-aligned rectangle in screen space.
  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  if (initiator.prim_type != xenos::PrimitiveType::kRectangleList ||
      initiator.source_select != xenos::SourceSelect::kAutoIndex || initiator.num_indices != 3) {
    return false;
  }
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  if (!vte.vtx_xy_fmt || vte.vport_x_scale_ena || vte.vport_y_scale_ena || vte.vport_x_offset_ena ||
      vte.vport_y_offset_ena || regs[XE_GPU_REG_PA_SC_WINDOW_OFFSET]) {
    return false;
  }
  bool writes_everything = WritesEverything(regs, ps, dp);
  // The rectangle's corners (float positions, pixels), in host pixels.
  const auto& bindings = vs.vertex_bindings();
  if (bindings.empty() || bindings[0].attributes.empty()) return false;
  const auto& binding = bindings[0];
  const auto& attribute = binding.attributes[0].fetch_instr.attributes;
  uint32_t components = 0;
  switch (attribute.data_format) {
    case xenos::VertexFormat::k_32_32_FLOAT: components = 2; break;
    case xenos::VertexFormat::k_32_32_32_FLOAT: components = 3; break;
    case xenos::VertexFormat::k_32_32_32_32_FLOAT: components = 4; break;
    default: return false;
  }
  const auto fetch = regs.GetVertexFetch(binding.fetch_constant);
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* data = FindBytes(input, ir::MemoryKind::kVertexBuffer, binding.fetch_constant, &ref);
  if (!data) return false;
  auto read = [&](uint32_t v, uint32_t offset, uint32_t count, float* out) {
    for (uint32_t c = 0; c < count; ++c) {
      const size_t dword = size_t(v) * binding.stride_words + offset + c;
      if ((dword + 1) * 4 > ref->length) return false;
      uint32_t bits;
      std::memcpy(&bits, data + dword * 4, 4);
      out[c] = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
    }
    return true;
  };
  // The XDK's clear (vertex shader 1E6883FCCDE1F688: position = vf.xyz1, the colour at dword 3 to
  // its interpolator; pixel shader A4A965C189287B99: oC0 = that colour - fpk translate with
  // FPK_DISASM): with one colour and depth at all three corners, every sample gets that colour and
  // depth.
  *flat = input.vertex_shader.hash == kXdkClearVertexShader &&
          input.pixel_shader.hash == kXdkClearPixelShader && binding.attributes.size() >= 2 &&
          binding.attributes[1].fetch_instr.attributes.data_format ==
              xenos::VertexFormat::k_32_32_32_32_FLOAT &&
          binding.attributes[1].fetch_instr.attributes.offset == 3;
  float x[3], y[3];
  for (uint32_t v = 0; v < 3; ++v) {
    float p[3] = {0.0f, 0.0f, 0.0f};
    if (!read(v, attribute.offset, std::min(components, 3u), p)) return false;
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
    // Depth outside its range is clipped unless clipping is off (then clamped): covered or not.
    if (!regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable && !(p[2] >= 0.0f && p[2] <= 1.0f)) {
      writes_everything = false;
    }
    if (*flat) {
      float color[4];
      if (!read(v, 3, 4, color)) return false;
      if (!v) {
        *z = p[2];
        std::memcpy(flat_color, color, sizeof(color));
      } else if (std::memcmp(flat_color, color, sizeof(color)) || std::bit_cast<uint32_t>(*z) != std::bit_cast<uint32_t>(p[2])) {
        *flat = false;
      }
    }
    x[v] = (p[0] * viewport.ndc_scale[0] + viewport.ndc_offset[0] + 1.0f) * 0.5f *
               float(viewport.xy_extent[0]) + float(viewport.xy_offset[0]);
    y[v] = (1.0f - (p[1] * viewport.ndc_scale[1] + viewport.ndc_offset[1])) * 0.5f *
               float(viewport.xy_extent[1]) + float(viewport.xy_offset[1]);
  }
  // Axis-aligned: three corners, two distinct x and two distinct y.
  auto two_values = [](const float* a) {
    return (a[0] == a[1]) + (a[0] == a[2]) + (a[1] == a[2]) == 1;
  };
  if (!two_values(x) || !two_values(y)) return false;
  const float x0 = std::min({x[0], x[1], x[2]}), x1 = std::max({x[0], x[1], x[2]});
  const float y0 = std::min({y[0], y[1], y[2]}), y1 = std::max({y[0], y[1], y[2]});
  // Within the scissor: the columns the rectangle reaches at all, and the guest pixels whose host
  // pixels it covers whole (when it writes everything there).
  // (Host edges of guest edges by Host; back by Guest - the guest pixel a host pixel is in, so the
  // last guest edge at or before it - and GuestCeil, the first guest edge at or after it.)
  const float left = std::max(x0, float(raster_x.Host(scissor.offset[0])));
  float right = std::min(x1, float(raster_x.Host(scissor.offset[0] + scissor.extent[0])));
  const float top = std::max(y0, float(raster_y.Host(scissor.offset[1])));
  float bottom = std::min(y1, float(raster_y.Host(scissor.offset[1] + scissor.extent[1])));
  // The XDK's clear at a rational raster: a whole guest edge g lies at g p / q, part-way into a host
  // pixel (120 at 43/16: 322.5) - of the next guest pixel, whose block starts at Host(g). The clear ends
  // at that block's edge. A whole raster's edges are whole: nothing changes there.
  if (*flat) {
    auto block_edge = [](float edge, Ratio raster, int32_t* clip) {
      if (raster.whole() || !(edge > 0.0f)) return edge;
      const double guest = double(edge) * raster.q / raster.p;
      const double whole = std::round(guest);
      if (std::abs(guest - whole) > 1e-3 || whole > 65535.0) return edge;
      *clip = int32_t(raster.Host(uint32_t(whole)));
      return std::min(edge, float(*clip));
    };
    right = std::min(right, block_edge(x1, raster_x, &host_clip->right));
    bottom = std::min(bottom, block_edge(y1, raster_y, &host_clip->bottom));
  }
  if (!(right > left && bottom > top)) return false;
  *out = {};
  out->reach_x0 = raster_x.Guest(uint32_t(std::floor(left)));
  out->reach_x1 = raster_x.GuestCeil(uint32_t(std::ceil(right)));
  out->reach_y0 = raster_y.Guest(uint32_t(std::floor(top)));
  out->reach_y1 = raster_y.GuestCeil(uint32_t(std::ceil(bottom)));
  if (writes_everything) {
    out->x0 = raster_x.GuestCeil(uint32_t(std::ceil(left)));
    out->x1 = std::min(raster_x.Guest(uint32_t(std::floor(right))), pitch);
    out->y0 = raster_y.GuestCeil(uint32_t(std::ceil(top)));
    out->y1 = raster_y.Guest(uint32_t(std::floor(bottom)));
    if (out->x1 <= out->x0 || out->y1 <= out->y0) out->x0 = out->x1 = out->y0 = out->y1 = 0;
  }
  if (!out->y1) *flat = false;
  return true;
}

void Executor::ClearConstants(const RegisterFile& regs, const Pipelines::DrawPipeline& dp,
                              const draw_util::ViewportInfo& viewport, const uint32_t* slots,
                              size_t binding_count, float z, const float color[4],
                              Edram::Overwrite* overwrite) {
  for (size_t k = 0; k < binding_count; ++k) {
    uint32_t dword = 0;
    if (slots[k] == 4) {
      // Depth: the host's viewport maps the rectangle's z to [z_min, z_max]; exact at its ends.
      float ndc = z * viewport.ndc_scale[2] + viewport.ndc_offset[2];
      // Past an end with clipping off (the livery editor's bake clears its depth at z = -2^-28): the
      // rectangle is drawn, at that end's value or beyond it, and every transfer of the depth saturates it
      // (edram.hlsli Float32ToUnorm24, Float32To20e4) - that end's value, where the range ends at 0 or 1 there.
      // FM4_DEBUG_CLEAR_DEPTH_BEYOND=0: not noted, as before.
      static const bool beyond = [] {
        const char* v = FM4_TEST_ENV("FM4_DEBUG_CLEAR_DEPTH_BEYOND");
        return !(v && std::atoi(v) == 0);
      }();
      if (beyond && regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable) {
        if (ndc < 0.0f && viewport.z_min == 0.0f) {
          ndc = 0.0f;
        } else if (ndc > 1.0f && viewport.z_min == 0.0f && viewport.z_max == 1.0f) {
          ndc = 1.0f;
        }
      }
      if (ndc != 0.0f && ndc != 1.0f) {
        if (edram_.trace()) {
          std::printf("  clear rectangle: depth not noted (z %g -> %g, viewport z %g-%g)\n", z, ndc,
                      viewport.z_min, viewport.z_max);
        }
        continue;
      }
      const auto mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
      if (mode.poly_offset_front_enable || mode.poly_offset_back_enable || mode.poly_offset_para_enable) {
        if (edram_.trace()) std::printf("  clear rectangle: depth not noted (polygon offset)\n");
        continue;
      }
      reg::RB_DEPTHCONTROL depth;
      depth.value = dp.normalized_depth_control;
      const uint32_t stencil = regs.Get<reg::RB_STENCILREFMASK>().stencilref;
      reg::RB_STENCILREFMASK back;
      back.value = regs[XE_GPU_REG_RB_STENCILREFMASK_BF];
      if ((depth.backface_enable && back.stencilref != stencil) || (ndc != 0.0f && viewport.z_min != 0.0f)) {
        if (edram_.trace()) std::printf("  clear rectangle: depth not noted (back face stencil or z range)\n");
        continue;
      }
      const float host = ndc == 0.0f ? viewport.z_min : viewport.z_max;
      if (!Edram::PackConstantDepth(host, stencil, dp.render_target_formats[0], &dword)) {
        if (edram_.trace()) std::printf("  clear rectangle: depth value not noted (not exact)\n");
        continue;
      }
    } else {
      const uint32_t i = slots[k];
      const auto info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[i]);
      if (info.color_exp_bias) {
        if (edram_.trace()) std::printf("  clear rectangle: colour %u not noted (exponent bias %d)\n", i, int(info.color_exp_bias));
        continue;
      }
      const uint32_t storage = uint32_t(xenos::GetStorageColorFormat(
          xenos::ColorRenderTargetFormat(dp.render_target_formats[1 + i])));
      if (!Edram::PackConstantColor(color, storage, &dword)) {
        if (edram_.trace()) {
          std::printf("  clear rectangle: colour %u not noted (format %u, value %g %g %g %g not exact)\n", i, storage,
                      color[0], color[1], color[2], color[3]);
        }
        continue;
      }
    }
    overwrite->constant_mask |= 1u << k;
    overwrite->constant_values[k] = dword;
  }
}

namespace {
float HalfToFloat(uint16_t h) {
  const uint32_t sign = uint32_t(h & 0x8000) << 16;
  const uint32_t exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
  if (!exponent) return (sign ? -1.0f : 1.0f) * float(mantissa) * 0x1p-24f;
  if (exponent == 31) return std::bit_cast<float>(sign | 0x7F800000u | (mantissa << 13));
  return std::bit_cast<float>(sign | ((exponent + 112) << 23) | (mantissa << 13));
}
}  // namespace

bool Executor::DrawVertices(const DrawInput& input, std::vector<uint32_t>* vertices) {
  // The vertices the draw uses: from its index buffer (the game leaves VGT_MIN/MAX_VTX_INDX at
  // their full range), or 0..n-1 when auto-indexed; at most 1024 indices (HUD draws are small).
  const RegisterFile& regs = *input.regs;
  const uint32_t index_offset = regs.Get<reg::VGT_INDX_OFFSET>().indx_offset;
  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  const uint32_t count = std::min(uint32_t(initiator.num_indices), 1024u);
  vertices->clear();
  if (initiator.source_select != xenos::SourceSelect::kDMA) {
    for (uint32_t i = 0; i < count; ++i) vertices->push_back(i + index_offset);
    return true;
  }
  const auto dma_size = regs.Get<reg::VGT_DMA_SIZE>();
  const bool index32 = initiator.index_size == xenos::IndexFormat::kInt32;
  const xenos::Endian endian = dma_size.swap_mode;
  const ir::MemoryRef* index_ref = nullptr;
  const uint8_t* indices = FindBytes(input, ir::MemoryKind::kIndexBuffer, 0, &index_ref);
  if (!indices || count > dma_size.num_words || count * (index32 ? 4u : 2u) > index_ref->length) {
    return false;
  }
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t vertex;
    if (index32) {
      std::memcpy(&vertex, indices + i * 4, 4);
      vertex = xenos::GpuSwap(vertex, endian) & xenos::kVertexIndexMask;
    } else {
      uint16_t value;
      std::memcpy(&value, indices + i * 2, 2);
      vertex = endian == xenos::Endian::kNone ? value : __builtin_bswap16(value);
    }
    vertices->push_back(vertex + index_offset);
  }
  return true;
}

bool Executor::HudTexcoordsInside(const DrawInput& input, const DxbcShader& vs) {
  // Textured quads (CB127418E23ED204's microcode): a float2 (u, v) at dword 6 of the vertex,
  // texcoord = u * c20 + v * c21 + c23.
  const RegisterFile& regs = *input.regs;
  const auto& bindings = vs.vertex_bindings();
  if (bindings.empty()) return false;
  const auto& binding = bindings[0];
  const auto uv = std::find_if(binding.attributes.begin(), binding.attributes.end(), [](const auto& a) {
    return a.fetch_instr.attributes.offset == 6 &&
           a.fetch_instr.attributes.data_format == xenos::VertexFormat::k_32_32_FLOAT;
  });
  if (uv == binding.attributes.end()) return false;
  const auto fetch = regs.GetVertexFetch(binding.fetch_constant);
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* data = FindBytes(input, ir::MemoryKind::kVertexBuffer, binding.fetch_constant, &ref);
  std::vector<uint32_t>& vertices = hud_vertices_;
  if (!data || !DrawVertices(input, &vertices) || vertices.empty()) return false;
  auto c = [&](uint32_t row, uint32_t component) {
    return regs.Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component);
  };
  for (const uint32_t vertex : vertices) {
    const size_t dword = size_t(vertex) * binding.stride_words + 6;
    if ((dword + 2) * 4 > ref->length) return false;
    float p[2];
    for (uint32_t j = 0; j < 2; ++j) {
      uint32_t bits;
      std::memcpy(&bits, data + (dword + j) * 4, 4);
      p[j] = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
    }
    const float s = p[0] * c(20, 0) + p[1] * c(21, 0) + c(23, 0);
    const float t = p[0] * c(20, 1) + p[1] * c(21, 1) + c(23, 1);
    if (!(s >= -0.001f && s <= 1.001f && t >= -0.001f && t <= 1.001f)) return false;
  }
  return true;
}

size_t Executor::HudExtentKeyHash::operator()(const HudExtentKey& key) const {
  return size_t(XXH3_64bits(key.data(), sizeof(key)));
}

void Executor::LogHudExtentStats() {
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_EXTENT") != nullptr;
  HudExtentStats& s = hud_extent_stats_;
  if (debug && s.calls) {
    REXLOG_INFO("[hud] extents over 600 frames: {} asked, {} from shapes, {} from answers, {} worked "
                "out ({:.1f} vertices each), {} not kept; {} shapes, {} answers kept; {} cached "
                "answers differing; misses by change: shader {} vb {} ib {} index {} viewport {} "
                "linear {} translation {} new {}",
                s.calls, s.shape_hits, s.hits, s.misses,
                s.misses ? double(s.miss_vertices) / double(s.misses) : 0.0, s.uncached,
                hud_extent_shapes_.size(), hud_extent_cache_.size(), s.mismatches, s.changed[0],
                s.changed[1], s.changed[2], s.changed[3], s.changed[4], s.changed[5], s.changed[6],
                s.fresh);
  }
  s = {};
}

bool Executor::HudDrawExtent(const DrawInput& input, const DxbcShader& vs, HudPlacement placement,
                             const draw_util::Scissor& scissor, HudExtent* extent, bool clip_rows,
                             HudExtent* as_drawn) {
  const RegisterFile& regs = *input.regs;
  const auto& bindings = vs.vertex_bindings();
  if (bindings.empty() || bindings[0].attributes.empty()) return false;
  const auto& binding = bindings[0];
  const auto& attribute = binding.attributes[0].fetch_instr.attributes;
  const bool glyph = placement == HudPlacement::kGlyph;
  const bool bitmap_glyph = placement == HudPlacement::kBitmapGlyph;
  if (attribute.data_format != (glyph          ? xenos::VertexFormat::k_16_16_FLOAT
                                : bitmap_glyph ? xenos::VertexFormat::k_32_32_FLOAT
                                               : xenos::VertexFormat::k_32_32_32_FLOAT)) {
    return false;
  }
  ++hud_extent_stats_.calls;
  // The memory the answer is read from: the first reference of each kind, as FindBytes takes it.
  auto find_ref = [&](ir::MemoryKind kind, uint32_t slot) -> const ir::MemoryRef* {
    for (uint32_t i = 0; i < input.memory_count; ++i) {
      if (input.memory[i].kind == kind && input.memory[i].slot == slot) return &input.memory[i];
    }
    return nullptr;
  };
  const ir::MemoryRef* vertex_ref = find_ref(ir::MemoryKind::kVertexBuffer, binding.fetch_constant);
  if (!vertex_ref || !memory_source_) return false;  // FindBytes would find no bytes
  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  const ir::MemoryRef* index_ref = nullptr;
  if (initiator.source_select == xenos::SourceSelect::kDMA) {
    index_ref = find_ref(ir::MemoryKind::kIndexBuffer, 0);
    if (!index_ref) return false;  // DrawVertices would find no indices
  }
  HudExtentKey key{};
  {
    size_t n = 0;
    auto put = [&](uint32_t word) { key.at(n++) = word; };  // 37 words
    auto put64 = [&](uint64_t word) {
      put(uint32_t(word));
      put(uint32_t(word >> 32));
    };
    put64(input.vertex_shader.hash);
    put(uint32_t(placement));
    put(binding.fetch_constant);
    put(binding.stride_words);
    put(attribute.offset);
    put(uint32_t(attribute.data_format));
    for (uint32_t i = 0; i < 2; ++i) {
      put(regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + binding.fetch_constant * 2 + i]);
    }
    put(vertex_ref->address);
    put(vertex_ref->length);
    put64(vertex_ref->version);
    put(index_ref ? index_ref->address : 0);
    put(index_ref ? index_ref->length : 0);
    put64(index_ref ? index_ref->version : 0);
    put(regs.values[XE_GPU_REG_VGT_INDX_OFFSET]);
    put(regs.values[XE_GPU_REG_VGT_DRAW_INITIATOR]);
    put(regs.values[XE_GPU_REG_VGT_DMA_SIZE]);
    put(regs.values[XE_GPU_REG_PA_CL_VTE_CNTL]);
    put(regs.values[XE_GPU_REG_PA_CL_VPORT_XSCALE]);
    put(regs.values[XE_GPU_REG_PA_CL_VPORT_XOFFSET]);
    put(regs.values[XE_GPU_REG_PA_CL_VPORT_YSCALE]);
    put(regs.values[XE_GPU_REG_PA_CL_VPORT_YOFFSET]);
    // The constants the placement's projection reads (HudDrawExtentUncached), as (row, component):
    // the linear part (words 25-33), then the translation (34-36).
    using RC = std::pair<uint8_t, uint8_t>;
    static constexpr RC kGlyph[] = {{0, 0}, {0, 1}, {0, 3}, {1, 0}, {1, 1}, {1, 3}, {4, 0}, {0xFF, 0},
                                    {0xFF, 0}, {3, 0}, {3, 1}, {3, 3}};
    static constexpr RC kRowsC0[] = {{0, 0}, {0, 1}, {0, 2}, {1, 0}, {1, 1}, {1, 2},
                                     {3, 0}, {3, 1}, {3, 2}, {0, 3}, {1, 3}, {3, 3}};
    static constexpr RC kRows12[] = {{12, 0}, {12, 1}, {12, 3}, {13, 0}, {13, 1}, {13, 3},
                                     {14, 0}, {14, 1}, {14, 3}, {15, 0}, {15, 1}, {15, 3}};
    static constexpr RC kRowsC0Basis[] = {{0, 0}, {0, 1}, {0, 3}, {1, 0}, {1, 1}, {1, 3},
                                          {2, 0}, {2, 1}, {2, 3}, {3, 0}, {3, 1}, {3, 3}};
    static constexpr RC kBitmapGlyph[] = {{2, 0}, {2, 1}, {0xFF, 0}, {3, 0}, {3, 1}, {0xFF, 0},
                                          {5, 0}, {5, 1}, {0xFF, 0}, {2, 3}, {3, 3}, {5, 3}};
    const RC* constants = glyph                                     ? kGlyph
                          : bitmap_glyph                            ? kBitmapGlyph
                          : placement == HudPlacement::kRowsC0      ? kRowsC0
                          : placement == HudPlacement::kRowsC0Basis ? kRowsC0Basis
                                                                    : kRows12;
    for (size_t i = 0; i < 12; ++i) {
      const auto [row, component] = constants[i];
      put(row == 0xFF ? 0u : regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component]);
    }
  }
  static const bool debug = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_HUD_EXTENT");
    return v && std::strcmp(v, "2") == 0;
  }();
  HudExtentKey shape_key = key;
  for (size_t i = 0; i < 3; ++i) shape_key[kHudExtentTranslation + i] = 0;
  HudExtentAnswer answer;
  bool cached = false;
  const auto shape_it = hud_extent_shapes_.find(shape_key);
  if (shape_it != hud_extent_shapes_.end() &&
      ApplyHudExtentShape(shape_it->second, key, regs, &answer)) {
    ++hud_extent_stats_.shape_hits;
    cached = true;
  } else if (auto it = hud_extent_cache_.find(key); it != hud_extent_cache_.end()) {
    ++hud_extent_stats_.hits;
    answer = it->second;
    cached = true;
  }
  if (cached && debug) {
    // The test aid: the cache's answer against the vertices'.
    HudExtentAnswer check;
    bool read = false;
    HudExtentShape shape;
    check.known = HudDrawExtentUncached(input, vs, placement, &check.extent, &read, &shape);
    if (check.known != answer.known ||
        (check.known && std::memcmp(&check.extent, &answer.extent, sizeof(HudExtent)) != 0)) {
      if (hud_extent_stats_.mismatches++ < 8) {
        REXLOG_WARN("[hud] draw {}: the cached extent {} {:.3f}..{:.3f} x {:.3f}..{:.3f} differs "
                    "from its vertices' {} {:.3f}..{:.3f} x {:.3f}..{:.3f}",
                    input.index, answer.known, answer.extent.x0, answer.extent.x1,
                    answer.extent.y0, answer.extent.y1, check.known, check.extent.x0,
                    check.extent.x1, check.extent.y0, check.extent.y1);
      }
      answer = check;
    }
  }
  if (!cached) {
    bool read = false;
    HudExtentShape shape;
    answer.known = HudDrawExtentUncached(input, vs, placement, &answer.extent, &read, &shape);
    if (read) {
      ++hud_extent_stats_.misses;
      static const bool stats = FM4_TEST_ENV("FM4_DEBUG_HUD_EXTENT") != nullptr;
      if (stats && input.index < 16384) {
        // What changed against the draw index's last key (the test aid's report).
        if (hud_extent_last_.size() <= input.index) hud_extent_last_.resize(input.index + 1);
        HudExtentKey& last = hud_extent_last_[input.index];
        static constexpr size_t kGroups[8] = {0, 9, 13, 17, 20, 25, 34, 37};
        if (!last[0] && !last[1]) {
          ++hud_extent_stats_.fresh;
        } else {
          for (size_t g = 0; g < 7; ++g) {
            if (std::memcmp(&last[kGroups[g]], &key[kGroups[g]], (kGroups[g + 1] - kGroups[g]) * 4)) {
              ++hud_extent_stats_.changed[g];
            }
          }
        }
        last = key;
      }
      if (hud_extent_cache_.size() >= kHudExtentCacheLimit ||
          hud_extent_shapes_.size() >= kHudExtentCacheLimit) {
        ClearHudExtents();
      }
      // The shape when it gives the answer for any translation, else (or where it does not give
      // this key's) the answer for this key. A loop stopped by this translation's w leaves the
      // shape unknown (kNone): it does not replace one found before.
      HudExtentAnswer probe;
      if (shape.kind != HudExtentShape::kNone) {
        hud_extent_shapes_.insert_or_assign(shape_key, shape);
      } else {
        hud_extent_shapes_.emplace(shape_key, shape);
      }
      if (shape.kind == HudExtentShape::kNone || !ApplyHudExtentShape(shape, key, regs, &probe)) {
        hud_extent_cache_.emplace(key, answer);
      }
    } else {
      ++hud_extent_stats_.uncached;
    }
  }
  if (!answer.known) return false;
  if (as_drawn) *as_drawn = answer.extent;
  if (!clip_rows) {
    *extent = answer.extent;
    return true;
  }
  float top, bottom;
  ScissorRows(regs, scissor, &top, &bottom);
  *extent = {answer.extent.x0, answer.extent.x1, std::clamp(answer.extent.y0, top, bottom),
             std::clamp(answer.extent.y1, top, bottom)};
  return true;
}

bool Executor::HudDrawExtentUncached(const DrawInput& input, const DxbcShader& vs,
                                     HudPlacement placement, HudExtent* extent, bool* read,
                                     HudExtentShape* shape) {
  *read = false;
  *shape = {};
  const RegisterFile& regs = *input.regs;
  const auto& binding = vs.vertex_bindings()[0];
  const auto& attribute = binding.attributes[0].fetch_instr.attributes;
  const bool glyph = placement == HudPlacement::kGlyph;
  const bool bitmap_glyph = placement == HudPlacement::kBitmapGlyph;
  const auto fetch = regs.GetVertexFetch(binding.fetch_constant);
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* data = FindBytes(input, ir::MemoryKind::kVertexBuffer, binding.fetch_constant, &ref);
  if (!data) return false;
  std::vector<uint32_t>& vertices = hud_vertices_;
  if (!DrawVertices(input, &vertices)) return false;  // not kept: asked again next time
  *read = true;
  hud_extent_stats_.miss_vertices += vertices.size();
  auto c = [&](uint32_t row, uint32_t component) {
    return regs.Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component);
  };
  // NDC to guest pixels: the guest viewport (PA_CL_VPORT_*; 640 / 640 / -360 / 360 for the HUD).
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  const float sx = vte.vport_x_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE) : 1.0f;
  const float ox = vte.vport_x_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XOFFSET) : 0.0f;
  const float sy = vte.vport_y_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
  const float oy = vte.vport_y_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
  // The translation (the last column of the projection) and, per vertex, the linear part before
  // it: clip = linear + translation, summed in the order the projections always were.
  float tx, ty, tw;
  if (glyph) {
    tx = c(3, 0), ty = c(3, 1), tw = c(3, 3);
  } else if (bitmap_glyph) {
    tx = c(2, 3), ty = c(3, 3), tw = c(5, 3);
  } else if (placement == HudPlacement::kRowsC0) {
    tx = c(0, 3), ty = c(1, 3), tw = c(3, 3);
  } else if (placement == HudPlacement::kRowsC0Basis) {
    tx = c(3, 0), ty = c(3, 1), tw = c(3, 3);
  } else {
    tx = c(15, 0), ty = c(15, 1), tw = c(15, 3);
  }
  constexpr float kMax = std::numeric_limits<float>::max();
  float x0 = kMax, x1 = -kMax, y0 = kMax, y1 = -kMax;
  bool affine = true;
  float lx0 = kMax, lx1 = -kMax, ly0 = kMax, ly1 = -kMax;
  for (const uint32_t vertex : vertices) {
    const size_t dword = size_t(vertex) * binding.stride_words + attribute.offset;
    float lx, ly, lw;
    if (glyph) {
      // Text: (a, b) = the 16_16_FLOAT pair (x from bits 0-15); clip = (|b| + c4.x) * c0 + a * c1
      // + c3 (the glyph shader's microcode).
      if ((dword + 1) * 4 > ref->length) {
        shape->kind = HudExtentShape::kFails;  // whatever the translation
        return false;
      }
      uint32_t bits;
      std::memcpy(&bits, data + dword * 4, 4);
      bits = xenos::GpuSwap(bits, xenos::Endian(fetch.endian));
      const float a = HalfToFloat(uint16_t(bits)), b = HalfToFloat(uint16_t(bits >> 16));
      const float s = std::abs(b) + c(4, 0);
      lx = s * c(0, 0) + a * c(1, 0);
      ly = s * c(0, 1) + a * c(1, 1);
      lw = s * c(0, 3) + a * c(1, 3);
    } else if (bitmap_glyph) {
      // CJK text: (a, b) = the float2 at the vertex's first dword; clip = a * c.x + b * c.y + c.w
      // for rows c2 (x), c3 (y), c5 (w) (the bitmap glyph shader's dp2add microcode).
      if ((dword + 2) * 4 > ref->length) {
        shape->kind = HudExtentShape::kFails;
        return false;
      }
      float p[2];
      for (uint32_t j = 0; j < 2; ++j) {
        uint32_t bits;
        std::memcpy(&bits, data + (dword + j) * 4, 4);
        p[j] = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
      }
      lx = p[0] * c(2, 0) + p[1] * c(2, 1);
      ly = p[0] * c(3, 0) + p[1] * c(3, 1);
      lw = p[0] * c(5, 0) + p[1] * c(5, 1);
    } else {
      // Panels, quads, sprites: float3 p, clip = p.x * c12 + p.y * c13 + p.z * c14 + c15; text box
      // masks: clip = (p, 1) . c0 / c1 / c3; vinyl pictures: clip = p.x * c0 + p.y * c1 + p.z * c2
      // + c3.
      if ((dword + 3) * 4 > ref->length) {
        shape->kind = HudExtentShape::kFails;
        return false;
      }
      float p[3];
      for (uint32_t j = 0; j < 3; ++j) {
        uint32_t bits;
        std::memcpy(&bits, data + (dword + j) * 4, 4);
        p[j] = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
      }
      if (placement == HudPlacement::kRowsC0) {
        auto row = [&](uint32_t r) { return p[0] * c(r, 0) + p[1] * c(r, 1) + p[2] * c(r, 2); };
        lx = row(0);
        ly = row(1);
        lw = row(3);
      } else if (placement == HudPlacement::kRowsC0Basis) {
        lx = p[0] * c(0, 0) + p[1] * c(1, 0) + p[2] * c(2, 0);
        ly = p[0] * c(0, 1) + p[1] * c(1, 1) + p[2] * c(2, 1);
        lw = p[0] * c(0, 3) + p[1] * c(1, 3) + p[2] * c(2, 3);
      } else {
        lx = p[0] * c(12, 0) + p[1] * c(13, 0) + p[2] * c(14, 0);
        ly = p[0] * c(12, 1) + p[1] * c(13, 1) + p[2] * c(14, 1);
        lw = p[0] * c(12, 3) + p[1] * c(13, 3) + p[2] * c(14, 3);
      }
    }
    const float x = lx + tx, y = ly + ty, w = lw + tw;
    if (!(w > 0.0f)) return false;
    const float px = x / w * sx + ox, py = y / w * sy + oy;
    x0 = std::min(x0, px);
    x1 = std::max(x1, px);
    y0 = std::min(y0, py);
    y1 = std::max(y1, py);
    // An orthographic projection (no linear part in w) of finite values: the shape below.
    if (lw == 0.0f && std::isfinite(lx) && std::isfinite(ly)) {
      lx0 = std::min(lx0, lx);
      lx1 = std::max(lx1, lx);
      ly0 = std::min(ly0, ly);
      ly1 = std::max(ly1, ly);
    } else {
      affine = false;
    }
  }
  if (vertices.empty()) {
    shape->kind = HudExtentShape::kFails;
  } else if (affine) {
    *shape = {HudExtentShape::kAffine, lx0, lx1, ly0, ly1};
  }
  if (!(x0 <= x1)) return false;
  *extent = {x0, x1, y0, y1};
  return true;
}

bool Executor::ApplyHudExtentShape(const HudExtentShape& shape, const HudExtentKey& key,
                                   const RegisterFile& regs, HudExtentAnswer* answer) const {
  // A draw whose answer depends on its translation only (HudExtentShape): w is the translation's
  // for every vertex, and x / w * sx + ox after x = linear + translation is the same rounded
  // arithmetic for every vertex - each step monotonic (rising, or falling for a negative scale) -
  // so the extremes of the linear parts give exactly the loop's extremes.
  if (shape.kind == HudExtentShape::kFails) {
    answer->known = false;
    return true;
  }
  if (shape.kind != HudExtentShape::kAffine) return false;
  const float tx = std::bit_cast<float>(key[kHudExtentTranslation]);
  const float ty = std::bit_cast<float>(key[kHudExtentTranslation + 1]);
  const float tw = std::bit_cast<float>(key[kHudExtentTranslation + 2]);
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  const float sx = vte.vport_x_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE) : 1.0f;
  const float ox = vte.vport_x_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XOFFSET) : 0.0f;
  const float sy = vte.vport_y_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
  const float oy = vte.vport_y_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
  for (const float v : {tx, ty, tw, sx, ox, sy, oy}) {
    if (!std::isfinite(v)) return false;
  }
  if (sx == 0.0f || sy == 0.0f) return false;
  if (!(tw > 0.0f)) {
    // Every vertex's w is the translation's (linear part +-0): the loop stops at the first.
    answer->known = false;
    return true;
  }
  auto px = [&](float l) { return (l + tx) / tw * sx + ox; };
  auto py = [&](float l) { return (l + ty) / tw * sy + oy; };
  constexpr float kMax = std::numeric_limits<float>::max();
  const float x0 = std::min(kMax, sx > 0.0f ? px(shape.lx0) : px(shape.lx1));
  const float x1 = std::max(-kMax, sx > 0.0f ? px(shape.lx1) : px(shape.lx0));
  const float y0 = std::min(kMax, sy > 0.0f ? py(shape.ly0) : py(shape.ly1));
  const float y1 = std::max(-kMax, sy > 0.0f ? py(shape.ly1) : py(shape.ly0));
  answer->known = x0 <= x1;
  answer->extent = {x0, x1, y0, y1};
  return true;
}

void Executor::ScissorRows(const RegisterFile& regs, const draw_util::Scissor& scissor, float* top,
                           float* bottom) {
  // The scissor is in the render target's rows; a predicated tiling band draws the screen moved up
  // by the window offset (its vertices get it added: the third band of three, rows 512-720, has a
  // scissor of 0-208). Without it every band's extents were clamped into the first band's rows
  // (the mode select's labels at y 208 "inside" a picture at 110-208).
  float offset = 0.0f;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    offset = float(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset);
  }
  *top = float(scissor.offset[1]) - offset;
  *bottom = float(scissor.offset[1] + scissor.extent[1]) - offset;
}

bool Executor::FullScreenPicture(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                                 const draw_util::Scissor& scissor) {
  // A textured quad over the whole screen (the whole width, and the whole height of the scissor:
  // a predicated tiling band's) with a texture of at least 256x128: a picture.
  if (!hud.texcoords_c20) return false;
  const uint32_t size = input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 2];
  const uint32_t width = (size & 0x1FFF) + 1, height = ((size >> 13) & 0x1FFF) + 1;
  HudExtent e;
  if (width < 256 || height < 128 || !HudDrawExtent(input, vs, hud.placement, scissor, &e)) {
    return false;
  }
  float top, bottom;
  ScissorRows(*input.regs, scissor, &top, &bottom);
  return e.x0 <= 1280.0f * 0.03f && e.x1 >= 1280.0f * 0.97f && e.y0 <= top + 1.0f &&
         e.y1 >= bottom - 1.0f;
}

bool Executor::TitleTile(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                         const draw_util::Scissor& scissor, const HudExtent& e) {
  // A tile of the title layout's screens (the mode select's and Free Play's 176x372 panels): a
  // plain panel (no texture coordinates) at least 8 pixels wide, off the screen's edges, and taller
  // than a third of the screen by its vertices (a tiling band cuts the extent to its rows). The
  // title's logo is a picture; the rules beside the logo column are 1-5 pixels wide.
  if (hud.placement != HudPlacement::kRows12 || hud.texcoords_c20 || e.x0 <= 0.5f ||
      e.x1 >= 1279.5f || e.x1 - e.x0 < 8.0f) {
    return false;
  }
  HudExtent u;
  return HudDrawExtent(input, vs, hud.placement, scissor, &u, false) && u.y1 - u.y0 >= 240.0f &&
         u.y1 - u.y0 < 720.0f * 0.94f;
}

bool Executor::OnTitleTile(const HudExtent& e) const {
  // The draw's centre on a tile of this frame or the last (the bumped label may come before its
  // tile; a tiling band's tiles are kept per band, cut to its rows).
  if (!hud_title_) return false;
  const float x = (e.x0 + e.x1) * 0.5f, y = (e.y0 + e.y1) * 0.5f;
  auto on = [&](const std::vector<HudBox>& tiles) {
    for (const HudBox& b : tiles) {
      if (x >= b.x0 && x <= b.x1 && y >= b.y0 - 2.0f && y <= b.y1 + 2.0f) return true;
    }
    return false;
  };
  return on(hud_title_tiles_) || on(hud_title_tiles_last_);
}

bool Executor::TitleSlideSized(const DrawInput& input) const {
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
  return wide_art_->TitleCandidate(fetch.size_2d.width + 1, fetch.size_2d.height + 1, fetch.format);
}

int Executor::MatchWideArt(const DrawInput& input, uint64_t* original_hash) {
  if (original_hash) *original_hash = 0;
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
  if (!wide_art_->Candidate(fetch.size_2d.width + 1, fetch.size_2d.height + 1, fetch.format)) {
    return -1;
  }
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* bytes = FindBytes(input, ir::MemoryKind::kTextureBase, 0, &ref);
  if (!ref) return -1;
  return wide_art_->Match(fetch.size_2d.width + 1, fetch.size_2d.height + 1, fetch.format, *ref,
                          bytes, original_hash);
}

void Executor::NotePromptAnchor(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                                const draw_util::Scissor& scissor, const HudMap& map, bool long_key) {
  HudExtent e{};
  if (!HudDrawExtent(input, vs, hud.placement, scissor, &e, false) || e.x1 <= e.x0 || e.y1 <= e.y0) return;
  PromptAnchor a;
  a.x0 = (map.a * e.x0 + map.b) / 1280.0f;
  a.x1 = (map.a * e.x1 + map.b) / 1280.0f;
  a.y0 = (map.c * e.y0 + map.d) / 720.0f;
  a.y1 = (map.c * e.y1 + map.d) / 720.0f;
  // Only an A on the screen is the bar's (follow-up, back to the mode select in a 1549x1062 window). On the
  // way back FM4 parks its help bar just below the 16:9 screen (guest y 720, frames 63061-63120) for half a
  // second, then slides it up (63121-63155). In a taller menu (below 16:9) a part that is not sliding is cut
  // to the 16:9 screen's rows (the scissor rule in the HUD path, tall_part_free_), so the parked A is hidden
  // - but it mapped to 0.91-0.95 of the frame, inside the window, and the OPTIONS prompt and the version
  // were drawn there under no bar. Not an anchor: an A wholly past the 16:9 screen's rows in that case, or
  // wholly past the frame's in any (16:9 and wider: parked below the window, or in a letterbox's bar).
  const bool cut_to_screen = hud_tall_menu_ && !tall_part_free_;
  if (cut_to_screen ? (e.y0 >= 719.5f || e.y1 <= 0.5f) : (a.y0 >= 1.0f || a.y1 <= 0.0f)) return;
  a.frame_aspect = 16.0f / 9.0f * (hud_squeeze_ > 0.0f ? hud_squeeze_ : 1.0f);
  a.long_key = long_key;
  // The left third's map (HudAnchor's: squeezed about the title layout's left point, else the centre) for what the
  // app draws at the bar's left end. Below 16:9 the columns stay as drawn (HudAnchorRows).
  if (hud_squeeze_ > 1.001f) {
    const float k = hud_squeeze_;
    const float point = hud_title_ ? 640.0f + TitleLeftShift(k) / (k - 1.0f) : 640.0f;
    a.left_a = 1.0f / k;
    a.left_b = point * (1.0f - 1.0f / k);
  }
  PromptAnchor& b = prompt_anchor_;
  // The same quad drawn again (a tiling band's): one; else the lower one (the bar's).
  const bool same = prompt_anchor_found_ && std::abs(a.x0 - b.x0) < 0.002f && std::abs(a.y0 - b.y0) < 0.002f;
  if (!prompt_anchor_found_ || (!same && a.y0 > b.y0)) {
    b = a;
    prompt_anchor_found_ = true;
  }
}

bool Executor::SpinnerKey(const DrawInput& input) {
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
  if (fetch.format != xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16 || fetch.size_2d.width + 1 != 128 ||
      fetch.size_2d.height + 1 != 128) {
    return false;
  }
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* bytes = FindBytes(input, ir::MemoryKind::kTextureBase, 0, &ref);
  if (!ref || !bytes || !ref->length) return false;
  const auto cache_key = std::make_pair(ref->address, ref->version);
  if (auto it = spinner_key_cache_.find(cache_key); it != spinner_key_cache_.end()) return it->second;
  const uint64_t hash = XXH3_64bits(bytes, ref->length);
  const bool match = hash == kSpinnerHash;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu: a 128x128 texture at %08X (%u bytes), hash %016llX: %s\n", input.index,
                 ref->address, ref->length, (unsigned long long)hash, match ? "the spinner's" : "not the spinner's");
  }
  if (spinner_key_cache_.size() > 256) spinner_key_cache_.clear();
  spinner_key_cache_[cache_key] = match;
  return match;
}

void Executor::NoteSpinnerAnchor(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                                 const draw_util::Scissor& scissor, const HudMap& map) {
  // The spinner's shader turns its 2D vertices by c0 / c1 (HudPlacement::kCentred: no extent read), so its place is
  // the scene's: the LOADING_SPINNER element, 50 units square, centred at x 640, y 591.5 of the 16:9 screen (the 405
  // capture's frame 1100, the ring's ink x 615-664, y 567-616 in the 1280x720 frontbuffer) - through this draw's map,
  // which follows the frame's layout (squeezed about the centre in a wide frame, its rows spread in a taller one).
  HudExtent e{};
  if (!HudDrawExtent(input, vs, hud.placement, scissor, &e, false) || e.x1 <= e.x0 || e.y1 <= e.y0) {
    e.x0 = 615.0f;
    e.x1 = 665.0f;
    e.y0 = 566.5f;
    e.y1 = 616.5f;
  }
  SpinnerAnchor a;
  a.x0 = (map.a * e.x0 + map.b) / 1280.0f;
  a.x1 = (map.a * e.x1 + map.b) / 1280.0f;
  a.y0 = (map.c * e.y0 + map.d) / 720.0f;
  a.y1 = (map.c * e.y1 + map.d) / 720.0f;
  a.frame_aspect = 16.0f / 9.0f * (hud_squeeze_ > 0.0f ? hud_squeeze_ : 1.0f);
  if (a.x1 <= 0.0f || a.x0 >= 1.0f || a.y1 <= 0.0f || a.y0 >= 1.0f) return;  // not on the screen
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu: the storage screen's spinner, guest %.1f-%.1f x %.1f-%.1f, frame %.4f-%.4f x %.4f-%.4f\n",
                 input.index, e.x0, e.x1, e.y0, e.y1, a.x0, a.x1, a.y0, a.y1);
  }
  spinner_anchor_ = a;
  spinner_anchor_found_ = true;
}

void Executor::NoteTableLine(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                             const draw_util::Scissor& scissor, const HudMap& map) {
  HudExtent e{};
  if (!HudDrawExtent(input, vs, hud.placement, scissor, &e, false)) return;
  const float w = e.x1 - e.x0, h = e.y1 - e.y0;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (h > 0.0f && h <= 2.5f && w >= 300.0f && e.y1 < 360.0f && e.x0 > 20.0f) {
    table_left_ = std::min(table_left_, (map.a * e.x0 + map.b) / 1280.0f);
    if (debug) std::fprintf(stderr, "[hud]   table rule from %.4f of the frame\n", (map.a * e.x0 + map.b) / 1280.0f);
  } else if (w > 0.0f && w <= 2.5f && e.y0 <= 2.0f && e.y1 >= 400.0f && e.y1 <= 700.0f) {
    table_right_ = std::max(table_right_, (map.a * (e.x0 + e.x1) * 0.5f + map.b) / 1280.0f);
    if (debug) {
      std::fprintf(stderr, "[hud]   table divider at %.4f of the frame\n", (map.a * (e.x0 + e.x1) * 0.5f + map.b) / 1280.0f);
    }
  }
}

void Executor::DetectMenuPicture(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                                 const draw_util::Scissor& scissor) {
  if (hud_menu_picture_ || !FullScreenPicture(input, vs, hud, scissor)) return;
  const uint32_t size = input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 2];
  const uint32_t width = (size & 0x1FFF) + 1, height = ((size >> 13) & 0x1FFF) + 1;
  hud_menu_picture_ = true;
  if (!hud_menu_picture_last_) {
    REXLOG_INFO("[hud] a menu's full-screen picture (draw {}, {}x{}): the screen stays 16:9",
                input.index, width, height);
  }
  // Nothing squeezed in this frame yet: the rest of it is drawn and shown as the game drew it.
  // (Not a menu below 16:9: its pictures are zoomed to the screen's height, HudAnchorRows.)
  if (!hud_squeezed_any_ && !hud_tall_menu_) hud_squeeze_ = 1.0f;
}

std::array<float, 10> Executor::GlyphStringKey(const RegisterFile& regs, HudPlacement placement) {
  auto c = [&](uint32_t row, uint32_t component) {
    return regs.Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component);
  };
  if (placement == HudPlacement::kBitmapGlyph) {
    // The projection's rows but the x translation (a string's glyphs share them; the glyphs' own
    // places are in their vertices).
    return {c(2, 0), c(2, 1), c(3, 0), c(3, 1), c(3, 3), c(5, 0), c(5, 1), c(5, 3), c(4, 2), c(4, 3)};
  }
  return {c(0, 0), c(0, 1), c(0, 2), c(0, 3), c(1, 0), c(1, 1), c(1, 2), c(1, 3), c(3, 1), c(3, 2)};
}

bool Executor::LastGlyphContinues(HudPlacement kind, const std::array<float, 10>& key,
                                  const HudExtent& e) const {
  const LastGlyph& last = hud_last_glyph_;
  const float height = std::max(e.y1 - e.y0, 4.0f);
  return last.valid && HudGlyphSameString(last.kind, last.key, last.y0, last.y1, kind, key, e.y0, e.y1) &&
         e.x0 >= last.x0 - height && e.x0 <= last.x1 + height;
}

void Executor::StartGlyphString(HudPlacement kind, const std::array<float, 10>& key, float anchor) {
  hud_last_glyph_.valid = true;
  hud_last_glyph_.kind = kind;
  hud_last_glyph_.key = key;
  hud_last_glyph_.anchor = anchor;
}

void Executor::NoteLastGlyph(const HudExtent& e) {
  hud_last_glyph_.x0 = e.x0;
  hud_last_glyph_.x1 = e.x1;
  hud_last_glyph_.y0 = e.y0;
  hud_last_glyph_.y1 = e.y1;
}

Executor::HudMap Executor::HudAnchor(const DrawInput& input, const DxbcShader& vs,
                                     const HudShader& hud, const draw_util::ViewportInfo& viewport,
                                     const draw_util::Scissor& scissor, Ratio raster_x) {
  // The HUD area's edges as anchor points. Squeezed about P_L, guest x = 0 lands on the area's left
  // edge when the area is W presented pixels wide: P_L = (1280 k - W) / (2 (k - 1)); the right
  // edge mirrors it. W = 1280 (a 16:9 area) gives 640 for every part, the centred HUD.
  // Only for frames wider than 16:9 (k > 1.001, Draw); the guards keep it defined for any k.
  const float k = std::max(hud_squeeze_, 1.0f);
  const float width = 1280.0f * std::clamp(hud_area_, 1.0f, k);
  float left = k > 1.0f ? (1280.0f * k - width) / (2.0f * (k - 1.0f)) : 640.0f;
  float right = 1280.0f - left;
  // The title screen: its left third where TitleLeftShift puts it (squeezed about P
  // moves a part by (P - 640) (k - 1)), its right third at the right edge; no menu or stretched-
  // panel rule (its full-screen panels would centre everything).
  if (hud_title_) {
    left = 640.0f + TitleLeftShift(k) / (k - 1.0f);
    right = 1280.0f;
    // Tiling bands (upscaler off: a 2D layer is drawn once per 256-row band, moved
    // up by the window offset). Each band of the screen's layer draws the map again,
    // so the map and the popup rule start afresh with each band - else the next
    // band's parts drawn before its darkening (the button legend, the left rule)
    // were centred too. A popup is a layer of its own over the screen's (bands from
    // the top again, after a copy of the screen): the map is below all of its bands.
    int32_t band = 0;
    if (input.regs->Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
      band = input.regs->Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset;
    }
    if (band != hud_title_band_) {
      // The offsets go 0, -256, -512 down the screen; back up is the next layer.
      if (band > hud_title_band_) hud_title_picture_below_ |= hud_title_picture_any_;
      hud_title_band_ = band;
      hud_title_picture_seen_ = hud_title_picture_below_;
      hud_title_modal_ = false;
    }
  }
  auto thirds = [&](float centre) {
    return centre < 1280.0f / 3.0f ? left : centre > 1280.0f * 2.0f / 3.0f ? right : 640.0f;
  };
  auto squeeze = [k](float point) { return HudMap{1.0f / k, point * (1.0f - 1.0f / k)}; };
  // In the title layout only a popup's darkening makes a menu (below: hud_title_modal_).
  const bool menu = hud_title_ ? hud_title_modal_ : (hud_menu_ || hud_menu_last_frame_);
  // A viewport of its own (the minimap): by the viewport's centre.
  // (Narrower than the frame, Host(1280) at any scale.)
  if (viewport.xy_extent[0] < raster_x.Host(1280)) {
    return squeeze(menu ? 640.0f
                        : thirds((float(viewport.xy_offset[0]) + float(viewport.xy_extent[0]) * 0.5f) /
                                 raster_x.value()));
  }
  HudExtent e;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (hud.placement == HudPlacement::kViewport || hud.placement == HudPlacement::kCentred ||
      !HudDrawExtent(input, vs, hud.placement, scissor, &e)) {
    if (debug) std::fprintf(stderr, "[hud] draw %zu %016llX: no extent -> centre\n", input.index,
                            static_cast<unsigned long long>(hud.hash));
    return squeeze(640.0f);
  }
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu %016llX: x %.1f..%.1f y %.1f..%.1f\n", input.index,
                 static_cast<unsigned long long>(hud.hash), e.x0, e.x1, e.y0, e.y1);
  }
  // A menu over the race: the pause menu draws panels as tall as the screen (its dividers, its
  // column, a full-screen darkening; baseline capture 4771, draws 2279-2280, 2374-2385), the race
  // HUD none. From there on, and in the whole next frame (the menu's first items come before
  // them), the HUD's parts stay centred together as one 16:9 layout.
  const bool full_height = e.y0 <= 720.0f * 0.03f && e.y1 >= 720.0f * 0.97f;
  if (hud.full_width_stretches && full_height) hud_menu_ = true;
  // A panel across the whole screen (within 3% of both edges: the tooltip bar, a darkening) stays
  // stretched over the wide width.
  if (hud.full_width_stretches && e.x0 <= 1280.0f * 0.03f && e.x1 >= 1280.0f * 0.97f) {
    hud_stretched_rows_.push_back({e.y0, e.y1});
    // The title layout (the title, the mode select and its Free Play page): their
    // own full-screen panels come before their map picture; a plain full-screen
    // panel after it is a popup's darkening (PLAYER 2 SELECTION, draw 178 after
    // the map at 113), and what follows it is the popup, kept together and centred
    // as a menu. In a tiling band the extent is cut to the band's rows: as tall as
    // the screen by its vertices (upscaler off: the popup came apart again).
    bool screen_tall = full_height;
    if (hud_title_ && !screen_tall) {
      HudExtent u;
      screen_tall = HudDrawExtent(input, vs, hud.placement, scissor, &u, false) &&
                    u.y0 <= 720.0f * 0.03f && u.y1 >= 720.0f * 0.97f;
    }
    if (hud_title_ && screen_tall) {
      if (FullScreenPicture(input, vs, hud, scissor)) {
        hud_title_picture_seen_ = true;
        hud_title_picture_any_ = true;
      } else if (hud_title_picture_seen_ && !hud.texcoords_c20 && !hud_title_modal_) {
        hud_title_modal_ = true;
        if (debug) std::fprintf(stderr, "[hud] draw %zu: a popup over the title layout\n", input.index);
      }
    }
    // FM4_DEBUG_HUD_STRETCH=1: the panels stretched over a wide frame, with their first fetch
    // constant's 2D size (which screens stretch art).
    static const bool debug_stretch = FM4_TEST_ENV("FM4_DEBUG_HUD_STRETCH") != nullptr;
    static std::set<std::tuple<uint64_t, int, int, uint32_t, int>> stretch_seen;
    const uint32_t size = input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 2];
    if (debug_stretch && stretch_seen.size() < 400 &&
        stretch_seen.insert({hud.hash, int(e.y0), int(e.y1), size, int(k * 100.0f)}).second) {
      REXLOG_INFO("[hud stretch] frame draw {} {:016X}: x {:.0f}..{:.0f} y {:.0f}..{:.0f}, "
                  "tf0 {}x{}, k {:.3f}, area {:.2f}; menu scene {}, squeezed before {}, "
                  "scissor y {}+{}", input.index, hud.hash, e.x0, e.x1, e.y0, e.y1,
                  (size & 0x1FFF) + 1, ((size >> 13) & 0x1FFF) + 1, k, hud_area_, hud_menu_scene_,
                  hud_squeezed_any_, scissor.offset[1], scissor.extent[1]);
    }
    return HudMap{};
  }
  // The race HUD's button bar (the replay toolbar; hud.h ButtonBarEnd): once
  // its end (the tick or the red line, drawn first) was drawn in this frame, its parts go with the
  // end they are nearer - not centred by the band's rows (the tooltip bar's rule), which left the
  // prompts about 220 units short of their end. FM4_DEBUG_REPLAY_BAR=centred (a test aid, the
  // layout not used): the whole bar centred, its lines on to the screen's edges.
  static const bool bar_centred = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_REPLAY_BAR");
    return v && std::strcmp(v, "centred") == 0;
  }();
  const bool bar_frame = !hud_title_ && !menu;
  if (bar_frame && hud.full_width_stretches && !hud.texcoords_c20 &&
      ButtonBarEnd(e.x0, e.x1, e.y0, e.y1)) {
    hud_button_bar_ = true;
  }
  const bool in_bar = bar_frame && hud_button_bar_ && InButtonBar(e.y0, e.y1);
  float anchor = 640.0f;
  bool inside_stretched = false;
  // What is drawn within a stretched panel's rows stays centred: the tooltip's text, and the next
  // one the game keeps parked off-screen until it slides in.
  for (const auto& [top, bottom] : hud_stretched_rows_) {
    inside_stretched = inside_stretched || (e.y0 >= top - 2.0f && e.y1 <= bottom + 2.0f);
  }
  if (hud_title_) inside_stretched = false;
  // A text box's stencil mask (kRowsC0) and the glyphs drawn inside it move
  // together: otherwise the text is cut where the mask was left behind (PC
  // GRAPHICS' description box, frame 2950 draw 1000 masks draws 1001-1035).
  const HudMask* mask = nullptr;
  if (HudText(hud.placement)) {
    for (const HudMask& m : hud_masks_) {
      if (e.x0 >= m.x0 - 2.0f && e.x1 <= m.x1 + 2.0f && e.y0 >= m.y0 - 2.0f && e.y1 <= m.y1 + 2.0f) {
        mask = &m;
      }
    }
  }
  // A box drawn earlier in the frame (a panel or quad) that this draw lies inside: the smallest. Its
  // contents move with it - Free Play's tile labels with their tiles (by its own third
  // the "QUICK RACE" label went left of its centred tile).
  const HudBox* box = nullptr;
  for (const HudBox& b : hud_boxes_) {
    if (e.x0 >= b.x0 - 2.0f && e.x1 <= b.x1 + 2.0f && e.y0 >= b.y0 - 2.0f && e.y1 <= b.y1 + 2.0f &&
        (!box || (b.x1 - b.x0) * (b.y1 - b.y0) < (box->x1 - box->x0) * (box->y1 - box->y0))) {
      box = &b;
    }
  }
  if (in_bar && bar_centred) {
    anchor = 640.0f;
  } else if (in_bar && HudText(hud.placement)) {
    // A string stays in one piece (as below).
    const std::array<float, 10> key = GlyphStringKey(*input.regs, hud.placement);
    if (LastGlyphContinues(hud.placement, key, e)) {
      anchor = hud_last_glyph_.anchor;
    } else {
      anchor = ButtonBarRight(e.x0, e.x1) ? right : left;
      StartGlyphString(hud.placement, key, anchor);
    }
    NoteLastGlyph(e);
  } else if (in_bar) {
    anchor = ButtonBarRight(e.x0, e.x1) ? right : left;
  } else if (menu || inside_stretched) {
    anchor = 640.0f;
  } else if (mask) {
    anchor = mask->anchor;
  } else if (HudText(hud.placement)) {
    // Text is one glyph a draw (each string twice, shadow first): a glyph continuing the last
    // one's string (same c0, c1, c3.y, c3.z, and starting no further than a glyph's height past
    // the last one's end) gets its anchor, so a string never comes apart. Separate strings in one
    // row with one font have the same constants: Free Play's three tile labels, drawn in the
    // order of the focus, all took the first one's anchor. The CJK bitmap fonts' text
    // the same, its Latin letters (the vector font's) with it (hud.h HudGlyphSameString).
    const std::array<float, 10> key = GlyphStringKey(*input.regs, hud.placement);
    if (LastGlyphContinues(hud.placement, key, e)) {
      anchor = hud_last_glyph_.anchor;
    } else {
      anchor = box ? box->anchor : OnTitleTile(e) ? 640.0f : thirds((e.x0 + e.x1) * 0.5f);
      // A label right-aligned against a box of another third goes with that box (hud.h
      // BoxBesideLabel; the telemetry overlay's right-hand tyre labels and left-hand tab).
      if (!box && !hud_title_) {
        if (const HudBox* beside = BoxBesideLabel<HudBox>(e.x0, e.x1, e.y0, e.y1, hud_boxes_)) {
          if (debug && beside->anchor != anchor) {
            std::fprintf(stderr, "[hud]   beside the box x %.1f..%.1f: anchor %.1f\n", beside->x0,
                         beside->x1, beside->anchor);
          }
          anchor = beside->anchor;
        }
      }
      StartGlyphString(hud.placement, key, anchor);
    }
    NoteLastGlyph(e);
  } else if (hud_title_ && TitleTile(input, vs, hud, scissor, e)) {
    // The title layout's tiles stay centred, as one row (the mode
    // select's five reach into the outer thirds: by its own third PLAY
    // CAREER went left and MARKETPLACE right, back from Free Play).
    anchor = 640.0f;
    if (hud_title_tiles_.size() < 64) hud_title_tiles_.push_back({e.x0, e.x1, e.y0, e.y1, anchor});
  } else if (hud.placement == HudPlacement::kRows12 && OnTitleTile(e)) {
    // What is drawn over a tile goes with it, also when not inside it: pressing against the end of
    // the row (LEFT on PLAY CAREER, RIGHT on MARKETPLACE) bumps the highlighted label for a frame,
    // and by its own third it went a tile-width out of the row.
    anchor = 640.0f;
  } else if (box) {
    anchor = box->anchor;
  } else if (const HudBox* last = hud.placement == HudPlacement::kRows12
                                      ? LineInBox<HudBox>(e.x0, e.x1, e.y0, e.y1, hud_boxes_last_)
                                      : nullptr) {
    // A line of a box's frame drawn before the box: with the box of the frame before (hud.h
    // LineInBox, the badge toast's sides).
    anchor = last->anchor;
  } else {
    // Anything else by the third its centre is in. (Every element of the
    // race HUD lies well inside one third, so its draws agree, section 2.)
    anchor = thirds((e.x0 + e.x1) * 0.5f);
  }
  // The title's "Press A" rule runs from its text to the right edge: it follows its inner end.
  if (hud_title_ && hud.full_width_stretches) {
    if (e.x0 <= 0.5f && e.x1 > 1.0f) anchor = thirds(e.x1);
    if (e.x1 >= 1279.5f && e.x0 < 1279.0f) anchor = thirds(e.x0);
  }
  if (hud.placement == HudPlacement::kRowsC0 && hud_masks_.size() < 64) {
    hud_masks_.push_back({e.x0, e.x1, e.y0, e.y1, anchor});
  }
  // A box for what comes later inside it (above): a panel, quad or sprite on the screen, at least
  // 8 pixels each way, not touching a screen edge (those are mapped to reach the wide edge).
  if (hud.placement == HudPlacement::kRows12 && hud_boxes_.size() < 128 && e.x0 > 0.5f &&
      e.x1 < 1279.5f && e.x1 - e.x0 >= 8.0f && e.y1 - e.y0 >= 8.0f) {
    hud_boxes_.push_back({e.x0, e.x1, e.y0, e.y1, anchor});
  }
  if (debug) std::fprintf(stderr, "[hud]   anchor %.1f%s\n", anchor, menu ? " (menu)" : "");
  const HudMap map = squeeze(anchor);
  // A panel touching one screen edge (the pause menu's line from the left
  // edge to its column, the one from its button legend to the right edge)
  // reaches the wide screen's edge on that side; its inner end stays where
  // the anchor puts it. In a menu scene's 16:9 strip only one that stays
  // in place (EdgeStretchSettled): the career home's menu column slides in
  // from off-screen (its lines from x -274, its A / B button pictures),
  // and each part crossing the edge came in stretched from the wide
  // screen's edge, outside the strip (seq-4513 frames 4983 and 4986).
  if (hud.full_width_stretches) {
    const bool left = e.x0 <= 0.5f && e.x1 > 1.0f;
    const bool right = e.x1 >= 1279.5f && e.x0 < 1279.0f;
    if ((left || right) && hud_menu_scene_ && !EdgeStretchSettled(hud.hash, e.x0, e.x1, e.y0, e.y1)) {
      if (debug) std::fprintf(stderr, "[hud]   at the edge but moving: not stretched\n");
      return map;
    }
    if ((left || right) && debug) std::fprintf(stderr, "[hud]   stretched to the wide screen's edge\n");
    if (left) {
      return HudMap{(map.a * e.x1 + map.b) / e.x1, 0.0f};
    }
    if (right) {
      const float a = (1280.0f - (map.a * e.x0 + map.b)) / (1280.0f - e.x0);
      return HudMap{a, 1280.0f * (1.0f - a)};
    }
  }
  return map;
}

bool Executor::TallHudFrame() const {
  if (hud_tall_menu_) return true;
  return !hud_menu_scene_ && !title_last_frame_ && !dealer_last_frame_ && !list_last_frame_ &&
         !loading_last_frame_ && !vinyl_last_frame_ && !(dealer_keys_ & kLoadingPicture);
}

void Executor::LogTallMenu() {
  tall_logged_ = hud_tall_menu_;
  if (hud_tall_menu_) {
    REXLOG_INFO("[hud] menus below 16:9: laid out as a taller menu at {:.3f} ({})", hud_squeeze_,
                hud_menu_scene_         ? "a menu scene, its camera taller"
                : hud_tall_scene_rows_ ? "a 2D screen, its 3D view in the middle band"
                                       : "the race behind the loading screen");
  } else {
    REXLOG_INFO("[hud] menus below 16:9: no longer laid out as a taller menu");
  }
}

bool Executor::TallMenuPicture(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                               const draw_util::Scissor& scissor) {
  if (!hud.texcoords_c20) return false;
  const uint32_t size = input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 2];
  const uint32_t width = (size & 0x1FFF) + 1, height = ((size >> 13) & 0x1FFF) + 1;
  if (width < 256 || height < 128) return false;
  if (FullScreenPicture(input, vs, hud, scissor)) return true;
  // By its vertices: a tiling band cuts the extent to its rows.
  HudExtent e{};
  if (!HudDrawExtent(input, vs, hud.placement, scissor, &e, false)) return false;
  const bool full_height = e.y0 <= 720.0f * 0.03f && e.y1 >= 720.0f * 0.97f;
  const bool from_side = e.x0 <= 1280.0f * 0.03f || e.x1 >= 1280.0f * 0.97f;
  return full_height && from_side && e.x1 - e.x0 >= 1280.0f / 3.0f;
}

namespace {
// The 2D quad shaders whose microcode snaps a vertex to whole pixels (fpk translate, FPK_DISASM),
// with the row of constants that holds the snap's y, z and w: the flat panels (D32E) and the
// textured frames (73C8, the mode select's red highlight) in c254, the textured quads (CB12) in
// c255. 0: not one of them.
uint32_t HudSnapConstants(uint64_t shader) {
  switch (shader) {
    case 0xD32E316E339C510Dull:
    case 0x73C84CE3A101035Cull:
      return 254;
    case 0xCB127418E23ED204ull:
      return 255;
    default:
      return 0;
  }
}

// The host row (of the render target, before a taller frame's map) such a shader puts a vertex at
// guest row `y` (16:9 units, as HudDrawExtent gives it). The microcode snaps the position to whole
// pixels counted from the bottom, b = floor((ndc + c255.x) c0.y + cS.z) + cS.y, back to NDC as
// b c0.w + cS.w (S = HudSnapConstants); the host viewport then adds the half-pixel offset. Capture
// 2295 (the mode select), draw 147: c0 = 640 360 1/640 1/360, c254 = 0 -0.5 0.001 -1, c255.x = 1:
// a tile frame's top at row 223 lands on host row 224.0, the row the 16:9 image has its line on.
bool HudSnappedHostRow(const RegisterFile& regs, const draw_util::ViewportInfo& viewport, uint32_t snap,
                       float y, float* host) {
  auto c = [&](uint32_t row, uint32_t component) {
    return regs.Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component);
  };
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  const float sy = vte.vport_y_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
  const float oy = vte.vport_y_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
  if (sy == 0.0f || !(c(0, 1) > 0.0f) || c(0, 3) == 0.0f) return false;
  const float ndc = (y - oy) / sy;
  const float b = std::floor((ndc + c(255, 0)) * c(0, 1) + c(snap, 2)) + c(snap, 1);
  const float snapped = b * c(0, 3) + c(snap, 3);
  // NDC to host rows as Executor::RectDraw maps them.
  *host = (1.0f - (snapped * viewport.ndc_scale[1] + viewport.ndc_offset[1])) * 0.5f *
              float(viewport.xy_extent[1]) +
          float(viewport.xy_offset[1]);
  return std::isfinite(*host);
}
}  // namespace

bool Executor::HudEdgeBands(const DrawInput& input, const DxbcShader& vs,
                            const draw_util::ViewportInfo& viewport, Ratio raster_y, uint32_t snap,
                            float y0, float y1, float* top_band, float* bottom_band) {
  // The vertices as HudDrawExtentUncached reads a kRows12 draw's: float3 p, clip = p.x * c12 +
  // p.y * c13 + p.z * c14 + c15, then the guest viewport; their rows as the shader snaps them
  // (HudSnappedHostRow: the header rule's quads meet at a half row, 183.5, which lands on 184).
  const RegisterFile& regs = *input.regs;
  const auto& bindings = vs.vertex_bindings();
  if (bindings.empty() || bindings[0].attributes.empty()) return false;
  const auto& binding = bindings[0];
  const auto& attribute = binding.attributes[0].fetch_instr.attributes;
  if (attribute.data_format != xenos::VertexFormat::k_32_32_32_FLOAT) return false;
  const auto fetch = regs.GetVertexFetch(binding.fetch_constant);
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* data = FindBytes(input, ir::MemoryKind::kVertexBuffer, binding.fetch_constant, &ref);
  if (!data) return false;
  std::vector<uint32_t>& vertices = hud_vertices_;
  if (!DrawVertices(input, &vertices) || vertices.empty()) return false;
  auto c = [&](uint32_t row, uint32_t component) {
    return regs.Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component);
  };
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  const float sy = vte.vport_y_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
  const float oy = vte.vport_y_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
  // The nearest snapped vertex rows inside the extent's (host rows; a row within 0.01 of an edge's
  // is that edge's), counted in guest pixels.
  float e0, e1;
  if (!HudSnappedHostRow(regs, viewport, snap, y0, &e0) || !HudSnappedHostRow(regs, viewport, snap, y1, &e1) ||
      !(e1 > e0)) {
    return false;
  }
  const float r = std::max(raster_y, Ratio(1)).value();
  float below_top = e1, above_bottom = e0;
  for (const uint32_t vertex : vertices) {
    const size_t dword = size_t(vertex) * binding.stride_words + attribute.offset;
    if ((dword + 3) * 4 > ref->length) return false;
    float p[3];
    for (uint32_t j = 0; j < 3; ++j) {
      uint32_t bits;
      std::memcpy(&bits, data + (dword + j) * 4, 4);
      p[j] = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
    }
    const float y = p[0] * c(12, 1) + p[1] * c(13, 1) + p[2] * c(14, 1) + c(15, 1);
    const float w = p[0] * c(12, 3) + p[1] * c(13, 3) + p[2] * c(14, 3) + c(15, 3);
    if (!(w > 0.0f)) return false;
    float row;
    if (!HudSnappedHostRow(regs, viewport, snap, y / w * sy + oy, &row)) return false;
    if (row > e0 + 0.01f) below_top = std::min(below_top, row);
    if (row < e1 - 0.01f) above_bottom = std::max(above_bottom, row);
  }
  *top_band = (below_top - e0) / r;
  *bottom_band = (e1 - above_bottom) / r;
  return true;
}

Executor::HudMap Executor::HudAnchorRows(const DrawInput& input, const DxbcShader& vs,
                                         const HudShader& hud, const draw_util::ViewportInfo& viewport,
                                         const draw_util::Scissor& scissor, Ratio raster_x,
                                         Ratio raster_y) {
  // A taller frame (k < 1): its 2D layer is drawn on 16:9's grid and shown k as wide, so each part
  // is drawn k as tall about the row it keeps to (hud.h HudRowsAnchor); the columns stay. The
  // groups are HudAnchor's - a box's contents, a string, a text box's mask go with the first part.
  // HUD WIDTH 16:9 (an area of 1) and a copy of a frame's 2D layer (hud_snapshot_): the whole layer
  // about the middle, in the centred 16:9 band.
  const float k = hud_squeeze_;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  auto about = [k](float anchor) {
    const HudRowsMap m = HudRowsAbout(anchor, k);
    return HudMap{1.0f, 0.0f, m.c, m.d};
  };
  int32_t window_y = 0;
  if (input.regs->Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    window_y = input.regs->Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset;
  }
  const bool band = hud_area_ <= 1.001f || hud_snapshot_;
  // A menu over the race (HudAnchor: the pause menu's panels as tall as the screen) and the
  // telemetry overlay are one layout each: centred.
  auto together = [&] {
    return band || hud_menu_ || hud_menu_last_frame_ || hud_telemetry_ || hud_telemetry_last_frame_;
  };
  // A viewport of its own (the minimap): by the viewport's centre (screen rows: a tiling band's
  // window offset taken out).
  if (viewport.xy_extent[0] < raster_x.Host(1280)) {
    const float centre = (float(viewport.xy_offset[1]) + float(viewport.xy_extent[1]) * 0.5f) /
                             raster_y.value() -
                         float(window_y);
    return about(together() ? 360.0f : HudRowsAnchor(centre));
  }
  HudExtent e, drawn;  // `drawn`: e with its rows as drawn, not cut to the scissor's
  if (hud.placement == HudPlacement::kViewport || hud.placement == HudPlacement::kCentred ||
      !HudDrawExtent(input, vs, hud.placement, scissor, &e, true, &drawn)) {
    if (debug) std::fprintf(stderr, "[hud] draw %zu %016llX: no extent -> middle row\n", input.index,
                            static_cast<unsigned long long>(hud.hash));
    return about(360.0f);
  }
  if (debug) {
    HudExtent u{};
    const bool drawn = HudDrawExtent(input, vs, hud.placement, scissor, &u, false);
    std::fprintf(stderr, "[hud] draw %zu %016llX: x %.1f..%.1f y %.1f..%.1f (as drawn %.1f..%.1f) (window y %d)\n",
                 input.index, static_cast<unsigned long long>(hud.hash), e.x0, e.x1, e.y0, e.y1,
                 drawn ? u.y0 : -1.0f, drawn ? u.y1 : -1.0f, int(window_y));
  }
  // The race loading screen laid out as a taller menu: what keeps the next frame one once its
  // picture is gone (its fade-out; LoadingAnchor's rule, loading::LayoutNextFrame).
  if (hud_tall_loading_ && !dealer_copy_draw_) {
    HudExtent u{};
    if (HudDrawExtent(input, vs, hud.placement, scissor, &u, false)) {
      const loading::Extent x = {u.x0, u.x1, u.y0, u.y1};
      const bool flat = hud.full_width_stretches && !hud.texcoords_c20;
      const uint32_t key = hud.texcoords_c20 ? DealershipKey(input) : 0;
      const loading::Part part = loading::Classify(x, flat, key == kLoadingPicture);
      if (part == loading::Part::kBottomLine && loading::OwnBottomLine(x)) loading_line_seen_ = true;
      if (part == loading::Part::kFull) loading_full_seen_ = true;
    }
  }
  // A menu below 16:9: a full-screen picture zoomed about the screen's centre to the screen's
  // height (drawn over all of the frame's rows, shown 1/k as tall: its columns 1/k as wide), its
  // sides cropped evenly.
  if (hud_tall_menu_ && TallMenuPicture(input, vs, hud, scissor)) {
    if (debug) std::fprintf(stderr, "[hud]   a full-screen picture: zoomed to the screen's height\n");
    const float z = 1.0f / k;
    return HudMap{z, 640.0f * (1.0f - z), 1.0f, 0.0f};
  }
  // A panel as tall as the screen: a menu over the race (HudAnchor), and itself drawn as it is.
  const bool full_height = e.y0 <= 720.0f * 0.03f && e.y1 >= 720.0f * 0.97f;
  if (hud.full_width_stretches && full_height) {
    hud_menu_ = true;
    if (debug) std::fprintf(stderr, "[hud]   as tall as the screen: as drawn\n");
    return HudMap{};
  }
  if (hud.full_width_stretches && !hud.texcoords_c20 && TelemetryPageBar(e.x0, e.x1, e.y0, e.y1)) {
    if (debug && !hud_telemetry_) std::fprintf(stderr, "[hud]   the telemetry overlay\n");
    hud_telemetry_ = true;
  }
  const HudMask* mask = nullptr;
  if (HudText(hud.placement)) {
    for (const HudMask& m : hud_masks_) {
      if (e.x0 >= m.x0 - 2.0f && e.x1 <= m.x1 + 2.0f && e.y0 >= m.y0 - 2.0f && e.y1 <= m.y1 + 2.0f) {
        mask = &m;
      }
    }
  }
  const HudBox* box = nullptr;
  for (const HudBox& b : hud_boxes_) {
    if (e.x0 >= b.x0 - 2.0f && e.x1 <= b.x1 + 2.0f && e.y0 >= b.y0 - 2.0f && e.y1 <= b.y1 + 2.0f &&
        (!box || (b.x1 - b.x0) * (b.y1 - b.y0) < (box->x1 - box->x0) * (box->y1 - box->y0))) {
      box = &b;
    }
  }
  const float own = HudRowsAnchor((e.y0 + e.y1) * 0.5f);
  float anchor = own;
  if (together()) {
    anchor = 360.0f;
  } else if (mask) {
    anchor = mask->anchor;
  } else if (HudText(hud.placement)) {
    // A string in one piece (HudAnchor's rule): a glyph continuing the last one's string gets its
    // anchor.
    const std::array<float, 10> key = GlyphStringKey(*input.regs, hud.placement);
    if (LastGlyphContinues(hud.placement, key, e)) {
      anchor = hud_last_glyph_.anchor;
    } else {
      anchor = box ? box->anchor : own;
      StartGlyphString(hud.placement, key, anchor);
    }
    NoteLastGlyph(e);
  } else if (box) {
    anchor = box->anchor;
  }
  if (hud.placement == HudPlacement::kRowsC0 && hud_masks_.size() < 64) {
    hud_masks_.push_back({e.x0, e.x1, e.y0, e.y1, anchor});
  }
  // A box (HudAnchor's: at least 8 units each way, off the screen's edges) for what comes later
  // inside it; in a taller frame its anchor is a row.
  if (hud.placement == HudPlacement::kRows12 && hud_boxes_.size() < 128 && e.x0 > 0.5f &&
      e.x1 < 1279.5f && e.y0 > 0.5f && e.y1 < 719.5f && e.x1 - e.x0 >= 8.0f && e.y1 - e.y0 >= 8.0f) {
    hud_boxes_.push_back({e.x0, e.x1, e.y0, e.y1, anchor});
  }
  if (debug) std::fprintf(stderr, "[hud]   row anchor %.1f%s\n", anchor, together() ? " (together)" : "");
  HudMap map = about(anchor);
  // A bar along the top or the bottom edge (the tooltip bar, the replay bar's band) reaches it; in
  // a taller menu only a bar, not a small part sliding in at the edge (hud.h HudTallToEdge; its
  // rows as drawn, not cut to the scissor's), and during a slide only the stack's last bar, a part
  // sliding past the edge shown as drawn into the added rows (hud.h HudTallPartHistory).
  bool to_edge = hud.full_width_stretches;
  if (hud_tall_menu_) {
    const HudExtent u = drawn;
    {
      HudPartRows part = {hud.hash, u.x0, u.x1, u.y0, u.y1};
      // A part clear of both edges is mapped alike with a frame before or without (no edge to
      // reach, nothing past one): it is only kept for the next frame's history. The others are
      // looked up in an index of the frame before (hud.h HudTallIndex), built once a frame: a menu
      // draws a few thousand parts a frame, up to a thousand at an edge (the manufacturer select:
      // 3030 and 954); searching every part of the frame before for each took its frame rate on
      // the Deck from 60 to 26-30 (offline 11.2 ms recording that frame, 4.2 before the
      // slide history, 4.6 now).
      const bool clear = u.y0 > 0.5f && u.y1 < 719.5f;
      if (!clear && !tall_index_built_) {
        tall_index_.Build(tall_parts_last_);
        tall_index_built_ = true;
      }
      const HudTallHistory h = clear ? HudTallHistory{} : tall_index_.History(part, tall_parts_last_);
      part.moved = h.moved;
      if (tall_parts_.size() < 2048) tall_parts_.push_back(part);
      const bool past = u.y0 < -0.5f || u.y1 > 720.5f;
      const bool both = u.y0 <= 0.5f && u.y1 >= 719.5f;
      const bool line = u.x1 - u.x0 <= 4.0f;
      if (!h.matched || both || (line && !past)) {
        // No frame before (a screen's first frame, a capture), a column, a divider: one frame's rule.
        if (to_edge && !HudTallToEdge(u.x0, u.x1, u.y0, u.y1, !hud.texcoords_c20)) {
          to_edge = false;
          if (debug) {
            std::fprintf(stderr, "[hud]   at the edge but not a bar (y %.1f..%.1f): its map\n", u.y0, u.y1);
          }
        }
      } else {
        const bool wide = u.x1 - u.x0 >= 640.0f;
        const bool bar = hud.full_width_stretches && wide && (!hud.texcoords_c20 || !past);
        // A sliding stack is on the screen while one of its wide parts straddles the 16:9 edge (this
        // frame so far or the frame before); a part wholly past the edge shows only then - so the
        // stack leaves the added rows as it leaves the 16:9 screen, and nothing parked shows.
        if (h.moved && wide && u.y0 < 719.5f && u.y1 > 720.5f) tall_straddle_bottom_ = true;
        if (h.moved && wide && u.y0 < -0.5f && u.y1 > 0.5f) tall_straddle_top_ = true;
        const bool beyond_bottom = u.y0 >= 719.5f, beyond_top = u.y1 <= 0.5f;
        const bool attached =
            !(beyond_bottom && !tall_straddle_bottom_ && !tall_straddle_bottom_last_) &&
            !(beyond_top && !tall_straddle_top_ && !tall_straddle_top_last_);
        HudTallHistory slide = h;
        slide.moved = h.moved && attached;
        const HudTallRows rows = HudTallSlideRows({map.c, map.d}, u.y0, u.y1, bar, slide);
        to_edge = false;
        map.c = rows.map.c;
        map.d = rows.map.d;
        tall_part_free_ = rows.reaches || (slide.moved && past);
        if (debug && (rows.reaches || h.moved)) {
          std::fprintf(stderr, "[hud]   %s (y %.1f..%.1f)%s%s\n",
                       rows.reaches ? "the stack's last bar: to the edge" : "moving",
                       u.y0, u.y1, h.continued_below ? ", continued below" : "",
                       tall_part_free_ ? ", not cut at the 16:9 edge" : "");
        }
      }
    }
  }
  if (to_edge) {
    const HudRowsMap edge = HudRowsToEdge({map.c, map.d}, e.y0, e.y1);
    if (debug && (edge.c != map.c || edge.d != map.d)) {
      std::fprintf(stderr, "[hud]   at the %s edge\n", e.y0 <= 0.5f ? "top" : "bottom");
    }
    map.c = edge.c;
    map.d = edge.d;
  }
  // A 2D quad clear of the edges, one sample a pixel and a unit row under a pixel tall: a line along
  // its top or bottom edge keeps a pixel row (hud.h HudKeepEdgeRows, the mode select's
  // tile frames and red highlight at 1280x800). Rows in the screen's host rows: a tiling band's
  // window offset taken out, so every band decides alike. With MSAA such a row keeps some of its
  // samples (the FM4_DEBUG_HUD_ANCHOR log names the parts the rule would change there).
  // FM4_DEBUG_HUD_EDGE_ROWS=0 (test aid): the rule off, for before / after renders.
  static const bool edge_rows = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_HUD_EDGE_ROWS");
    return !v || std::strcmp(v, "0") != 0;
  }();
  const uint32_t snap = HudSnapConstants(hud.hash);
  const bool single_sample =
      input.regs->Get<reg::RB_SURFACE_INFO>().msaa_samples == xenos::MsaaSamples::k1X;
  if (edge_rows && snap && hud.placement == HudPlacement::kRows12 && map.c * raster_y.value() < 1.0f &&
      drawn.y0 > 0.5f && drawn.y1 < 719.5f && (single_sample || debug)) {
    const float r = raster_y.value(), band = float(window_y) * r;
    float g0, g1;
    if (HudSnappedHostRow(*input.regs, viewport, snap, drawn.y0, &g0) &&
        HudSnappedHostRow(*input.regs, viewport, snap, drawn.y1, &g1) && g1 - g0 >= r) {
      g0 -= band;
      g1 -= band;
      const float top = map.c * g0 + map.d * r, bottom = map.c * g1 + map.d * r;
      const float units = (g1 - g0) / r;
      // Its vertices are read only when an edge's unit row has no pixel (a part in ten or so).
      HudRowsSpan kept = HudKeepEdgeRows(top, bottom, units, 1.0f, 1.0f);
      float top_band = units, bottom_band = units;
      if ((kept.top != top || kept.bottom != bottom) &&
          HudEdgeBands(input, vs, viewport, raster_y, snap, drawn.y0, drawn.y1, &top_band, &bottom_band)) {
        kept = HudKeepEdgeRows(top, bottom, units, top_band, bottom_band);
      } else {
        kept = {top, bottom};
      }
      if (kept.top != top || kept.bottom != bottom) {
        if (debug) {
          std::fprintf(stderr,
                       "[hud]   edge rows %s: rows %.2f..%.2f -> %.2f..%.2f (y %.2f..%.2f, edge bands "
                       "%.2f / %.2f)\n",
                       single_sample ? "kept" : "(with MSAA) would be kept", top, bottom, kept.top,
                       kept.bottom, drawn.y0, drawn.y1, top_band, bottom_band);
        }
        if (single_sample) {
          map.c = (kept.bottom - kept.top) / (g1 - g0);
          map.d = (kept.top - map.c * g0) / r;
        }
      }
    }
  }
  return map;
}

bool Executor::EdgeStretchSettled(uint64_t shader, float x0, float x1, float y0, float y1) {
  // Whole units: a settled draw lands on the same ones every frame; a moving one does not (the
  // menu column slides by 20-40 units a frame).
  const HudEdgeDraw draw = {shader, int32_t(std::lround(x0)), int32_t(std::lround(x1)),
                            int32_t(std::lround(y0)), int32_t(std::lround(y1))};
  if (hud_edge_draws_.size() < 256) hud_edge_draws_.push_back(draw);
  // Only the end at the screen's edge has to stay: a part shrinking or growing from the edge keeps
  // its outer end and stays attached to that edge, as at 16:9. EDIT PLAYERCARD's column shade (x -2
  // to 358) narrows to the page's (-2 to 113) over about 23 frames on the way into CHANGE TITLE /
  // CHANGE BADGE; unstretched, the page's grey bands (across the whole wide frame) showed beside the
  // strip until it stopped. A slide
  // moves the outer end too (the career home's column, its A / B button pictures).
  const bool left = x0 <= 0.5f && x1 > 1.0f;
  const bool right = x1 >= 1279.5f && x0 < 1279.0f;
  return std::any_of(hud_edge_draws_last_.begin(), hud_edge_draws_last_.end(),
                     [&](const HudEdgeDraw& last) { return HudEdgeKept(draw, last, left, right); });
}

// The title screen's 16:9 layout: the 4's panels are
// 649x720 quads at x 630.5 (the black 4) and 631.5 (the photos) to the right edge; the logo is
// 503x292 centred on x 392. The wide frame spans u = +-640 k (16:9 units, 0 at the centre).
namespace {
constexpr float kTitlePanelLeft = 631.0f;  // the 4's left edge
constexpr float kTitleLogoCentre = 392.0f;
}  // namespace

void Executor::LogTitle() {
  if (hud_snapshot_ != snapshot_logged_) {
    snapshot_logged_ = hud_snapshot_;
    if (hud_snapshot_) {
      REXLOG_INFO("[hud] a copy of a wide frame over the screen (a wait popup): shown wide "
                  "(factor {:.3f})", hud_squeeze_);
    } else {
      REXLOG_INFO("[hud] the copy of a wide frame is gone");
    }
  }
  if (hud_title_ != title_logged_) {
    title_logged_ = hud_title_;
    if (hud_title_) {
      REXLOG_INFO("[hud] the title layout: wide (factor {:.3f}, panels reach {:.1f})", hud_squeeze_,
                  title_span_);
    } else {
      REXLOG_INFO("[hud] the title layout ends (factor {:.3f}; title last frame {}, menu scene {}, "
                  "picture over it {})", hud_squeeze_, title_last_frame_, hud_menu_scene_,
                  title_picture_last_);
    }
  }
}

void Executor::set_wide_art(std::vector<WideArtImage> images) {
  wide_art_ = images.empty() ? nullptr : std::make_unique<WideArt>(device_, std::move(images));
  // The title layout knows how far the panels reach from the start: the title's first frames may
  // draw the logo before any panel (the wide 4 is then where it will be, not at 16:9 for a frame).
  title_span_ = wide_art_ ? (1280.0f - kTitlePanelLeft) * wide_art_->TitleReach() : 0.0f;
}

float Executor::TitlePanelShift(float k) const {
  const float span = std::max(title_span_, 1280.0f - kTitlePanelLeft);
  // The 4's left edge: its wide images end at the right edge, but it keeps at least its 16:9
  // distance from the left edge (on screens not much wider than 16:9 its right part is cut).
  const float edge = std::max(640.0f * k - span, -640.0f * k + kTitlePanelLeft);
  return edge - (kTitlePanelLeft - 640.0f);
}

float Executor::TitleLeftShift(float k) const {
  // The logo keeps its 16:9 place between the left edge and the 4, in proportion.
  const float left_edge = -640.0f * k;
  const float panel = kTitlePanelLeft - 640.0f + TitlePanelShift(k);
  const float logo = left_edge + (panel - left_edge) * (kTitleLogoCentre / kTitlePanelLeft);
  return logo - (kTitleLogoCentre - 640.0f);
}

Executor::HudMap Executor::TitlePanelMap(const DrawInput& input, const DxbcShader& vs,
                                         const HudShader& hud, const draw_util::Scissor& scissor,
                                         int index) {
  HudExtent e;
  if (!HudDrawExtent(input, vs, hud.placement, scissor, &e) || !(e.x1 > e.x0)) return HudMap{};
  // The quad's left edge moves with the 4; its right edge goes to where the wide image ends: the
  // image continues the original (`width` texels over the quad) at the same scale.
  const float k = hud_squeeze_;
  const float reach = (e.x1 - e.x0) * (index >= 0 ? wide_art_->Reach(index) : 1.0f);
  const float shift = TitlePanelShift(k);
  const float x0 = 640.0f + (e.x0 - 640.0f + shift) / k;
  const float x1 = 640.0f + (e.x0 + reach - 640.0f + shift) / k;
  const float a = (x1 - x0) / (e.x1 - e.x0);
  return HudMap{a, x0 - a * e.x0};
}

const char* Executor::Draw(size_t index) {
  while (viz_event_ < packet_->viz_queries.size() && packet_->viz_queries[viz_event_].draw <= index) {
    const ir::VizQueryEvent& e = packet_->viz_queries[viz_event_++];
    VizQuery(e.id, e.end);
  }
  const ir::Draw& draw = packet_->draws[index];
  DrawInput input;
  input.index = index;
  wheel_draw_index_ = index;
  input.viz_query_condition = draw.viz_query_condition;
  if (draw.buffer_path != ir::kNone) {
    const ir::BufferPath& path = packet_->paths[draw.buffer_path];
    if (path.count) input.buffer = packet_->path_addresses[path.offset + path.count - 1];
  }
  input.regs = &registers_.Apply(*packet_, draw);
  auto shader = [this](uint32_t shader_index) {
    ShaderSource source;
    if (shader_index != ir::kNone) {
      const ir::ShaderRecord& record = packet_->shaders[shader_index];
      source = {record.hash, record.ucode.data(), uint32_t(record.ucode.size()), std::endian::native};
    }
    return source;
  };
  input.vertex_shader = shader(draw.vertex_shader);
  input.pixel_shader = shader(draw.pixel_shader);
  input.memory = packet_->memory_refs.data() + draw.memory_offset;
  input.memory_count = draw.memory_count;
  // The same state blocks and shaders as the draw before it: DrawRegisters::Apply left every
  // register as it was but the draw's own (RepeatDraw).
  if (index > 0) {
    const ir::Draw& before = packet_->draws[index - 1];
    input.regs_unchanged = draw.blocks == before.blocks && draw.vertex_shader == before.vertex_shader &&
                           draw.pixel_shader == before.pixel_shader;
  }
  return Draw(input);
}

Executor::RepeatMode Executor::DrawRepeatMode() {
  static const RepeatMode mode = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_DRAW_REPEAT");
    if (v && std::strcmp(v, "off") == 0) return RepeatMode::kOff;
    if (v && std::strcmp(v, "verify") == 0) return RepeatMode::kVerify;
    return RepeatMode::kOn;
  }();
  return mode;
}

void Executor::VerifyRepeatClaim(const DrawInput& input) {
  // The registers the executor reads: the context (but the draw's own) and the shader constants.
  constexpr uint32_t kRanges[3][2] = {{0x2000, 0x21F9}, {0x21FE, 0x2400}, {0x4000, 0x4928}};
  if (!repeat_verify_regs_) repeat_verify_regs_ = std::make_unique<RegisterFile>();
  uint32_t* kept = repeat_verify_regs_->values;
  const uint32_t* now = input.regs->values;
  if (input.regs_unchanged && repeat_verify_valid_) {
    ++stats_.draw_repeat_claims;
    for (const auto& [first, end] : kRanges) {
      if (std::memcmp(kept + first, now + first, (end - first) * 4) == 0) continue;
      uint32_t r = first;
      while (r < end && kept[r] == now[r]) ++r;
      if (++stats_.draw_repeat_mismatches <= 20) {
        REXLOG_WARN("[executor] draw {}: claimed unchanged, but register {:04X} is {:08X}, was {:08X}",
                    input.index, r, now[r], kept[r]);
      }
      break;
    }
  }
  for (const auto& [first, end] : kRanges) std::memcpy(kept + first, now + first, (end - first) * 4);
  repeat_verify_valid_ = true;
}

const char* Executor::Draw(const DrawInput& input) {
  ++draw_serial_;
  top_input_ = &input;
  constants_digest_ = 0;
  if (DrawRepeatMode() == RepeatMode::kVerify) VerifyRepeatClaim(input);
  const char* reason = DrawOrTest(input);
  top_input_ = nullptr;
  // Every few hundred draws the GPU gets what was recorded (not inside a viz query: a submission
  // would cut its host query).
  if (list_open_ && ++draws_since_submit_ >= draws_per_submission_ && draws_per_submission_ &&
      !viz_host_open_ && !Submit()) {
    return "device lost";
  }
  return reason;
}

const char* Executor::DrawOrTest(const DrawInput& input) {
  // FM4_DEBUG_WHEEL_B0=1 (offline checks of the real-wheel blur on a frame the game captured at
  // speed): the rim's pixel shaders get the constants of a wheel whose blur amount b is 0 - what
  // fm4_real_wheels makes the game set (c40 = 0 and c56 = (1, 0, 0, 0): the 3D spokes opaque, the
  // barrel and the flat picture clipped by alpha 0) - as the captured frame shows b = 1.
  static const bool patch_b0 = FM4_TEST_ENV("FM4_DEBUG_WHEEL_B0") != nullptr;
  if (patch_b0 && real_wheels_ && !input.wheel &&
      (input.pixel_shader.hash == 0x36DFBBD4669AF5E9ull ||
       input.pixel_shader.hash == 0xF8CDBAFAD23FD784ull ||
       input.pixel_shader.hash == 0x75B334519A1568F6ull ||
       input.pixel_shader.hash == 0x10BE203F234535A7ull)) {
    if (!wheel_patch_regs_) wheel_patch_regs_ = std::make_unique<RegisterFile>();
    RegisterFile& regs = *wheel_patch_regs_;
    std::memcpy(regs.values, input.regs->values, sizeof(regs.values));
    const float c40[4] = {0.0f, 0.0f, 0.0f, 0.0f}, c56[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    std::memcpy(&regs[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * 40], c40, sizeof(c40));
    std::memcpy(&regs[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * 56], c56, sizeof(c56));
    DrawInput patched = input;
    patched.regs = &regs;
    return DrawOrTestUnpatched(patched);
  }


















  return DrawOrTestUnpatched(input);
}

const char* Executor::DrawOrTestUnpatched(const DrawInput& input) {
  const auto viz = input.regs->Get<reg::PA_SC_VIZ_QUERY>();
  if (!(viz.viz_query_ena && viz.kill_pix_post_hi_z)) {
    const char* reason = DrawGuest(input);
    if (reason && viz.viz_query_ena && viz_open_ >= 0) viz_measured_ = false;
    // The dealership's car strip in a wide frame: a row of its tiles (or the lines
    // between them) ended with this draw; its rightmost one drawn again to the block's right edge,
    // as the game shows the empty slots of a short list (EndDealerRun).
    if (dealer_copies_) {
      const uint32_t copies = dealer_copies_;
      dealer_copies_ = 0;
      dealer_copy_draw_ = true;
      for (uint32_t i = 1; i <= copies; ++i) {
        dealer_shift_ = dealer_pitch_ * float(i);
        DrawGuest(dealer_copy_.input);
      }
      dealer_shift_ = 0.0f;
      dealer_copy_draw_ = false;
    }
    // The manufacturer select's last line between the tiles, on to the block's edge.
    if (dealer_line_copies_) {
      const uint32_t copies = dealer_line_copies_;
      dealer_line_copies_ = 0;
      dealer_copy_draw_ = true;
      for (uint32_t i = 1; i <= copies; ++i) {
        dealer_shift_ = dealer_line_pitch_ * float(i);
        DrawGuest(dealer_line_.input);
      }
      dealer_shift_ = 0.0f;
      dealer_copy_draw_ = false;
    }
    // The livery editor's layer strip: the lines between its slots on to the frame's
    // edges (EndPaintLineRun).
    if (paint_line_copies_) {
      const uint32_t copies = paint_line_copies_;
      paint_line_copies_ = 0;
      dealer_copy_draw_ = true;
      for (uint32_t i = 0; i < copies; ++i) {
        dealer_shift_ = paint_line_shifts_[i];
        DrawGuest(paint_lines_.line.input);
      }
      dealer_shift_ = 0.0f;
      dealer_copy_draw_ = false;
    }
    // CREATE VINYL GROUP's canvas grid: this draw again, whole quad widths to
    // either side, to the frame's edges (PaintAnchor).
    if (vinyl_grid_copies_) {
      const uint32_t copies = vinyl_grid_copies_;
      vinyl_grid_copies_ = 0;
      dealer_copy_draw_ = true;
      for (uint32_t i = 0; i < copies; ++i) {
        dealer_shift_ = vinyl_grid_shifts_[i];
        DrawGuest(input);
      }
      dealer_shift_ = 0.0f;
      dealer_copy_draw_ = false;
    }
    // A centred popup darkening's sides, or black beside a full-screen picture in a
    // popup (photo mode's VIEW PHOTOS and its full-size photo; DealershipAnchor).
    if (dealer_photo_sides_) {
      dealer_photo_sides_ = false;
      dealer_copy_draw_ = true;
      for (dealer_photo_side_ = 1; dealer_photo_side_ <= 2; ++dealer_photo_side_) {
        DrawGuest(dealer_dark_.input);
      }
      dealer_photo_side_ = 0;
      dealer_copy_draw_ = false;
    }
    // A race loading frame's 16:9 scene in the middle: the columns beside it
    // black (LoadingSceneComposite).
    if (loading_scene_sides_pending_) {
      loading_scene_sides_pending_ = false;
      dealer_copy_draw_ = true;
      for (loading_scene_side_ = 1; loading_scene_side_ <= 2; ++loading_scene_side_) {
        DrawGuest(loading_scene_black_.input);
      }
      loading_scene_side_ = 0;
      dealer_copy_draw_ = false;
    }
    // The race loading screen's gradient: its darkening again, with more black, in strips over
    // the background picture's left and right edges (loading::GradientStrip).
    if (loading_strips_pending_) {
      loading_strips_pending_ = false;
      dealer_copy_draw_ = true;
      RegisterFile& regs = *loading_overlay_.regs;
      const dealership::Frame f = loading::FrameFor(hud_squeeze_, loading_options_);
      for (loading_strip_side_ = 1; loading_strip_side_ <= 2; ++loading_strip_side_) {
        for (loading_strip_ = 0; loading_strip_ < kLoadingStrips; ++loading_strip_) {
          const loading::Strip s = loading::GradientStrip(f, loading_options_, kLoadingStrips,
                                                          loading_strip_, loading_strip_side_ == 2);
          if (s.alpha <= 0.002f) continue;
          const float black[4] = {0.0f, 0.0f, 0.0f, s.alpha};
          std::memcpy(&regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4], black, sizeof(black));
          DrawGuest(loading_overlay_.input);
        }
      }
      loading_strip_side_ = 0;
      loading_strip_ = 0;
      dealer_copy_draw_ = false;
    }
    // The upgrade shop's 3D box: left of it the view's ground colour, then the box's left
    // edge faded into it (copies of the label strip's quad, DealershipAnchor).
    if (dealer_ground_pending_) {
      dealer_ground_pending_ = false;
      dealer_copy_draw_ = true;
      RegisterFile& regs = *dealer_edge_.regs;
      auto depth = regs.Get<reg::RB_DEPTHCONTROL>();
      depth.z_enable = 0;
      depth.z_write_enable = 0;
      depth.stencil_enable = 0;
      regs[XE_GPU_REG_RB_DEPTHCONTROL] = depth.value;
      // The fade: two guest pixels a strip over kBoxFade units.
      const uint32_t fade_strips =
          std::max(1u, uint32_t(std::lround(kBoxFade / std::max(hud_squeeze_, 1.0f) / 2.0f)));
      for (dealer_fade_side_ = 1; dealer_fade_side_ <= 4; ++dealer_fade_side_) {
        const bool fill = dealer_fade_side_ == 1 || dealer_fade_side_ == 4;
        const uint32_t strips = fill ? 1 : fade_strips;
        for (dealer_fade_strip_ = 0; dealer_fade_strip_ < strips; ++dealer_fade_strip_) {
          float alpha = 1.0f;
          if (!fill) {
            const float t = (float(dealer_fade_strip_) + 0.5f) / float(fade_strips);
            alpha = 1.0f - t * t * (3.0f - 2.0f * t);
            if (alpha <= 0.002f) continue;
          }
          const float colour[4] = {dealer_ground_colour_[0], dealer_ground_colour_[1],
                                   dealer_ground_colour_[2], alpha};
          std::memcpy(&regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4], colour, sizeof(colour));
          DrawGuest(dealer_edge_.input);
        }
      }
      dealer_fade_side_ = 0;
      dealer_fade_strip_ = 0;
      dealer_copy_draw_ = false;
    }
    // Its ground, wider than the block: black over the sides.
    if (dealer_sides_) {
      dealer_sides_ = false;
      dealer_copy_draw_ = true;
      for (dealer_side_ = 1; dealer_side_ <= 2; ++dealer_side_) DrawGuest(dealer_black_.input);
      dealer_side_ = 0;
      dealer_copy_draw_ = false;
    }
    return reason;
  }
  // The draw only feeds the open viz query (its pixels die after the hierarchical Z test): the
  // host query counts it rendered with color, depth and stencil writes off.
  if (viz_open_ < 0) {
    const char* reason = "viz query test outside a query";
    ++stats_.skipped[reason];
    return reason;
  }
  ++stats_.viz_tests;
  RegisterFile& regs = *viz_test_regs_;
  std::memcpy(regs.values, input.regs->values, sizeof(regs.values));
  regs[XE_GPU_REG_RB_COLOR_MASK] = 0;
  auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
  depth_control.z_write_enable = 0;
  regs[XE_GPU_REG_RB_DEPTHCONTROL] = depth_control.value;
  for (const uint32_t r : {XE_GPU_REG_RB_STENCILREFMASK, XE_GPU_REG_RB_STENCILREFMASK_BF}) {
    auto mask = regs.Get<reg::RB_STENCILREFMASK>(r);
    mask.stencilwritemask = 0;
    regs[r] = mask.value;
  }
  DrawInput test = input;
  test.regs = &regs;
  test.viz_query_condition = 0;
  const char* reason = DrawGuest(test);
  if (reason) viz_measured_ = false;
  return reason;
}

bool Executor::IsTransparentEffect(const RegisterFile& regs) {
  if (regs.Get<reg::RB_MODECONTROL>().edram_mode != xenos::EdramMode::kColorDepth) return false;
  const auto depth = regs.Get<reg::RB_DEPTHCONTROL>();
  if (!depth.z_enable || depth.z_write_enable) return false;
  if (regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt != 0) return false;
  if (!(regs.Get<reg::RB_COLOR_MASK>().value & 0xF)) return false;
  const auto surface = regs.Get<reg::RB_SURFACE_INFO>();
  const auto color0 = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
  if (!SceneUpscale::IsSceneSurface(color0.color_base, uint32_t(color0.color_format),
                                    uint32_t(surface.msaa_samples), surface.surface_pitch)) {
    return false;
  }
  reg::RB_BLENDCONTROL blend;
  blend.value = regs[XE_GPU_REG_RB_BLENDCONTROL0];
  return blend.color_srcblend == xenos::BlendFactor::kOne &&
         blend.color_destblend == xenos::BlendFactor::kOneMinusSrcAlpha &&
         blend.color_comb_fcn == xenos::BlendOp::kAdd;
}

const char* Executor::DrawGuest(const DrawInput& input) {









  return DrawGuestEffects(input);
}

































































































































































































































































































































































































































































































































const char* Executor::DrawGuestEffects(const DrawInput& input) {
  // Transparent effects: FM4's tyre smoke, dust and other particles have no motion of
  // their own; the upscaler is told where they are (SceneUpscale::Reactive).
  const SceneUpscale::Reactive mode = SceneUpscale::ReactiveMode();
  // FM4_DEBUG_REACTIVE_LOG=1 (test aid): each effect draw and whether it was masked, to stderr.
  static const bool log = FM4_TEST_ENV("FM4_DEBUG_REACTIVE_LOG") != nullptr;
  if (mode == SceneUpscale::Reactive::kOff || !upscale_active() || input.wheel || input.mask_target ||
      !scene_color_ || !IsTransparentEffect(*input.regs)) {
    if (log && !input.wheel && !input.mask_target && IsTransparentEffect(*input.regs)) {
      std::fprintf(stderr, "[reactive] draw %zu: not masked (upscaler %d, scene colour %d)\n",
                   input.index, int(upscale_active()), int(scene_color_ != nullptr));
    }
    return DrawGuestOne(input);
  }
  if (mode == SceneUpscale::Reactive::kAuto) {
    // The scene before the frame's first effect, for FSR's own reactive mask.
    if (gfx::Resource* opaque =
            upscale_->EnsureOpaqueCopy(device_.TextureDescOf(scene_color_->resource.get()));
        opaque && BeginList() && upscale_->TakeOpaqueCopy()) {
      const GpuPassScope pass_scope(list_.get(), GpuPass::kReactive);
      edram_.Settle(list_.get(), *scene_color_);
      Transition(scene_color_->resource.get(), scene_color_->state, gfx::ResourceState::kCopySource);
      gfx::TextureCopyLocation dest, source;
      dest.resource = opaque;
      source.resource = scene_color_->resource.get();
      list_->CopyTextureRegion(dest, 0, 0, 0, source, nullptr);
    }
    return DrawGuestOne(input);
  }
  const char* reason = DrawGuestOne(input);
  if (log) {
    std::fprintf(stderr, "[reactive] draw %zu: %s, colour format %d, %ux%u\n", input.index,
                 reason ? reason : "drawn", scene_color_ ? int(scene_color_->draw_format) : -1,
                 scene_color_ ? scene_color_->host_width : 0, scene_color_ ? scene_color_->host_height : 0);
  }
  if (reason || !scene_color_ || scene_color_->draw_format != gfx::Format::kR16G16B16A16Float ||
      hdr_cover_.target ||
      !upscale_->EnsureMaskTarget(scene_color_->host_width, scene_color_->host_height)) {
    return reason;
  }
  // The draw again into the mask target: only its alpha, by MAX (the most opaque effect over a
  // pixel); no depth or stencil writes. Drawn and described like any guest draw.
  if (!mask_regs_) mask_regs_ = std::make_unique<RegisterFile>();
  RegisterFile& r = *mask_regs_;
  std::memcpy(r.values, input.regs->values, sizeof(r.values));
  reg::RB_BLENDCONTROL blend;
  blend.value = r[XE_GPU_REG_RB_BLENDCONTROL0];
  blend.alpha_srcblend = xenos::BlendFactor::kOne;
  blend.alpha_comb_fcn = xenos::BlendOp::kMax;
  blend.alpha_destblend = xenos::BlendFactor::kOne;
  r[XE_GPU_REG_RB_BLENDCONTROL0] = blend.value;
  r[XE_GPU_REG_RB_COLOR_MASK] = (r[XE_GPU_REG_RB_COLOR_MASK] & ~0xFu) | 0x8u;
  for (const uint32_t reference : {XE_GPU_REG_RB_STENCILREFMASK, XE_GPU_REG_RB_STENCILREFMASK_BF}) {
    auto mask = r.Get<reg::RB_STENCILREFMASK>(reference);
    mask.stencilwritemask = 0;
    r[reference] = mask.value;
  }
  const gfx::CpuDescriptor view = upscale_->mask_target_view();
  DrawInput copy = input;
  copy.regs = &r;
  copy.mask_target = &view;
  DrawGuestOne(copy);
  return nullptr;
}

const char* Executor::DrawGuestOne(const DrawInput& input) {
  ++input_serial_;  // Resolve's repeat test
  const RegisterFile& regs = *input.regs;
  auto skip = [this](const char* reason) {
    ++stats_.skipped[reason];
    return reason;
  };
  // A repeat of the plain draw before it (RepeatDraw): its memory and its draw call only.
  if (input.regs_unchanged && draw_repeat_.valid && &input == top_input_) {
    bool taken = false;
    const char* reason = RepeatDraw(input, &taken);
    if (taken) return reason;
  }
  draw_repeat_.valid = false;  // a plain draw notes itself again once drawn
  // FM4_DEBUG_GPU_DRAW_TAGS: the work before this draw's own (its render targets' loads) untagged.
  if (gfx::GpuDrawTagsOn() && list_) list_->SetPassTag(0);
  PhaseClock clock(stats_.phase_ns);
  wheel_repeat_.valid = false;  // a blur copy sets it again once drawn (RepeatWheelCopy)
  if (regs.Get<reg::RB_MODECONTROL>().edram_mode == xenos::EdramMode::kCopy) {
    last_resolve_length_ = 0;
    uint64_t upload_need = 0;
    for (uint32_t i = 0; i < input.memory_count; ++i) {
      if (input.memory[i].kind != ir::MemoryKind::kResolveDestination) {
        upload_need += input.memory[i].length + 16;
      }
    }
    if (upload_need > kUploadSize / 4) return skip("memory larger than the upload ring");
    if (!ReserveRoom(upload_need, 16)) return skip("device lost");
    clock.Skip();
    if (!BeginList()) return skip("command list");
    if (!wheel_pending_.empty()) FlushWheelComposites("a resolve");  // the real-wheel blur's
    list_->SetPass(GpuPass::kResolve);
    const char* reason = Resolve(input);
    clock.Mark(kPhaseResolve);
    if (reason) return skip(reason);
    ++stats_.resolves;
    return nullptr;
  }
  // MOTION BLUR OFF (set_game_motion_blur; before it the test aid): the
  // game's camera motion blur blurs nothing - its per-object reprojections (pixel c0-c67) made
  // identities, so every tap is the pixel's own (the draw itself stays: it is what writes the scene
  // back for the post chain; skipped, the image went black). FM4_DEBUG_GAME_MOTION_BLUR=off|on
  // overrides the setting (tests, fpk render).
  static const int blur_override = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_GAME_MOTION_BLUR");
    return !v ? -1 : std::strcmp(v, "off") == 0 ? 0 : std::strcmp(v, "on") == 0 ? 1 : -1;
  }();
  const bool no_game_blur = blur_override >= 0 ? blur_override == 0 : !game_motion_blur_;
  if (no_game_blur && input.pixel_shader.hash == exec::kGameMotionBlurPixelShader &&
      input.regs != game_blur_regs_.get()) {
    if (!game_blur_regs_) game_blur_regs_ = std::make_unique<RegisterFile>();
    std::memcpy(game_blur_regs_->values, regs.values, sizeof(regs.values));
    for (uint32_t c = 0; c < 68; ++c) {
      for (uint32_t j = 0; j < 4; ++j) {
        const float v = (c & 3) == j ? 1.0f : 0.0f;
        std::memcpy(&(*game_blur_regs_)[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * c + j], &v, 4);
      }
    }
    DrawInput identity = input;
    identity.regs = game_blur_regs_.get();
    return DrawGuest(identity);
  }
  // The road's grain with the blur off: mixed from the sharp map alone, whatever the speed.
  if (no_game_blur && input.pixel_shader.hash == exec::kRoadBlurPixelShader && input.regs != road_blur_regs_.get()) {
    if (!road_blur_regs_) road_blur_regs_ = std::make_unique<RegisterFile>();
    std::memcpy(road_blur_regs_->values, regs.values, sizeof(regs.values));
    static constexpr float kSharpOnly[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(&(*road_blur_regs_)[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * exec::kRoadBlurSharesConstant], kSharpOnly,
                sizeof(kSharpOnly));
    DrawInput sharp = input;
    sharp.regs = road_blur_regs_.get();
    return DrawGuest(sharp);
  }
  // VIGNETTE OFF (set_vignette): a tone-map variant with a
  // vignette is drawn with its strength (pixel constant vignette + 2, .w) 0. The microcode scales the
  // edge term by it and blends towards the vignette colour by the product (mad v, colour - g, g), so
  // at 0 the graded colour passes through exactly; depth of field, bloom, grading and saturation are
  // untouched, and the HDR pass beside the draw (RecordHdrToneMap) reads the same registers.
  if (!vignette_ && input.regs != vignette_regs_.get() &&
      input.vertex_shader.hash == kToneMapVertexShader) {
    for (const ToneMapShader& shader : kToneMapShaders) {
      if (shader.pixel_shader != input.pixel_shader.hash || shader.vignette < 0) continue;
      if (!vignette_regs_) vignette_regs_ = std::make_unique<RegisterFile>();
      std::memcpy(vignette_regs_->values, regs.values, sizeof(regs.values));
      const float zero = 0.0f;
      std::memcpy(&(*vignette_regs_)[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * (shader.vignette + 2) + 3],
                  &zero, 4);
      DrawInput plain = input;
      plain.regs = vignette_regs_.get();
      return DrawGuest(plain);
    }
  }


























  // Test aid (g_draw_only_black: one model part alone on black): the scene's clear quad
  // (a rectangle with depth written always, on a 1280-pitch colour target) blends to black.
  if (DrawOnlyBlack() && input.regs != clear_black_regs_.get()) {
    const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
    const auto depth = regs.Get<reg::RB_DEPTHCONTROL>();
    if (initiator.prim_type == xenos::PrimitiveType::kRectangleList &&
        initiator.source_select == xenos::SourceSelect::kAutoIndex && depth.z_enable &&
        depth.z_write_enable && depth.zfunc == xenos::CompareFunction::kAlways &&
        (regs[XE_GPU_REG_RB_COLOR_MASK] & 0xF) &&
        regs.Get<reg::RB_SURFACE_INFO>().surface_pitch >= 1280) {
      if (!clear_black_regs_) clear_black_regs_ = std::make_unique<RegisterFile>();
      std::memcpy(clear_black_regs_->values, regs.values, sizeof(regs.values));
      reg::RB_BLENDCONTROL blend;
      blend.value = (*clear_black_regs_)[XE_GPU_REG_RB_BLENDCONTROL0];
      blend.color_srcblend = blend.alpha_srcblend = xenos::BlendFactor::kZero;
      blend.color_destblend = blend.alpha_destblend = xenos::BlendFactor::kZero;
      blend.color_comb_fcn = blend.alpha_comb_fcn = xenos::BlendOp::kAdd;
      (*clear_black_regs_)[XE_GPU_REG_RB_BLENDCONTROL0] = blend.value;
      DrawInput black = input;
      black.regs = clear_black_regs_.get();
      return DrawGuestOne(black);
    }
  }
  // Test aid (g_debug_tint_shaders): a draw of a listed shader is drawn tinted - each
  // colour target written as the shader's colour times kDebugTintColour (blending: source x
  // constant, destination x 0), opaque - so the pixels it made stand out. Its pipeline is built
  // when first drawn and kept out of the pipeline store.
  if (input.regs != debug_tint_regs_.get() &&
      DebugTinted(input.vertex_shader.hash, input.pixel_shader.dwords ? input.pixel_shader.hash : 0)) {
    if (!debug_tint_regs_) debug_tint_regs_ = std::make_unique<RegisterFile>();
    RegisterFile& r = *debug_tint_regs_;
    std::memcpy(r.values, regs.values, sizeof(r.values));
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t index = reg::RB_BLENDCONTROL::rt_register_indices[i];
      reg::RB_BLENDCONTROL blend;
      blend.value = r[index];
      blend.color_srcblend = xenos::BlendFactor::kConstantColor;
      blend.color_destblend = xenos::BlendFactor::kZero;
      blend.color_comb_fcn = xenos::BlendOp::kAdd;
      blend.alpha_srcblend = xenos::BlendFactor::kOne;
      blend.alpha_destblend = xenos::BlendFactor::kZero;
      blend.alpha_comb_fcn = xenos::BlendOp::kAdd;
      r[index] = blend.value;
    }
    const uint32_t channels[3] = {XE_GPU_REG_RB_BLEND_RED, XE_GPU_REG_RB_BLEND_GREEN,
                                  XE_GPU_REG_RB_BLEND_BLUE};
    for (uint32_t c = 0; c < 3; ++c) std::memcpy(&r[channels[c]], &kDebugTintColour[c], 4);
    DrawInput tinted = input;
    tinted.regs = debug_tint_regs_.get();
    return DrawGuestOne(tinted);
  }
  // Temporal upscaling: a draw of the scene (its 7e3 colour at EDRAM 0 with depth, single
  // sample, not in screen space) takes the motion vector variant where it can; so do the real-wheel
  // blur's layer copies, with the wheel's motion (WheelPass::motion).
  bool scene_request = false;
  if (upscale_ && upscale_->active() && (!input.wheel || input.wheel->has_motion) &&



      !input.mask_target) {
    const auto color0 = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
    const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
    scene_request = SceneUpscale::IsSceneDraw(
        color0.color_base, uint32_t(color0.color_format), true,
        depth_control.z_enable || depth_control.stencil_enable,
        uint32_t(regs.Get<reg::RB_SURFACE_INFO>().msaa_samples),
        regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt != 0);
  }
  // FSR upscaling (set_scene_raster): draws on the scene's surfaces rasterize at the scene's raster
  // - its colour (EDRAM 0, 7e3, single sample, pitch 1280), or, with colour writes off, its depth
  // buffer (the scene's occlusion tests). Everything else (the mirror, the shadow maps, the HUD's
  // composite on the same depth buffer) at the scale; surfaces met at both go through the EDRAM
  // buffer. Once the upscaler has written the scene at the scale (its resolve), the draws without a
  // depth test on the same colour surface - the post chain: the replays' motion blur, the bloom and
  // luminance chain - stay at the scale too: at the scene's raster they read the scaled scene
  // texture at r/N of its texels, so a highlight a pixel or two across fell between their taps or
  // filled a whole bloom texel, blocky glows that came and went, and the
  // motion blur's image went back to the scene's raster.
  Ratio draw_raster_x = Ratio(0), draw_raster_y = Ratio(0);
  if (scene_raster_x_ && upscale_active()) {
    const auto surface = regs.Get<reg::RB_SURFACE_INFO>();
    const auto color0 = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
    const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
    const bool depth_on = depth_control.z_enable || depth_control.stencil_enable;
    const uint32_t samples = uint32_t(surface.msaa_samples);
    // FM4_DEBUG_UPSCALE_POST_AT_SCENE_RASTER=1 (test aid): the post chain at the scene's raster, as
    // earlier.
    static const bool post_at_scene = FM4_TEST_ENV("FM4_DEBUG_UPSCALE_POST_AT_SCENE_RASTER") != nullptr;
    if (scene_upscaled_ && !depth_on && !post_at_scene) {
      // The post chain, at the scale.
    } else if (SceneUpscale::IsSceneSurface(color0.color_base, uint32_t(color0.color_format), samples,
                                            surface.surface_pitch)) {
      draw_raster_x = scene_raster_x_;
      draw_raster_y = scene_raster_y_;
      if (depth_on) scene_depth_base_ = regs.Get<reg::RB_DEPTH_INFO>().depth_base;
    } else if (depth_on && !(regs.Get<reg::RB_COLOR_MASK>().value & 0xF) && samples == 0 &&
               surface.surface_pitch == 1280 &&
               regs.Get<reg::RB_DEPTH_INFO>().depth_base == scene_depth_base_) {
      draw_raster_x = scene_raster_x_;
      draw_raster_y = scene_raster_y_;
    }
  }
  Pipelines& draw_pipelines = draw_raster_x ? *scene_pipelines_ : *pipelines_;
  const Pipelines::DrawPipeline dp =
      draw_pipelines.Prepare(input.vertex_shader, input.pixel_shader, regs, scene_request, false,
                             input.wheel != nullptr, input.regs != debug_tint_regs_.get());
  clock.Mark(kPhasePipeline);
  if (!dp.pipeline) return skip(dp.skipped ? dp.skipped : "no pipeline");

  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  const bool indexed = initiator.source_select == xenos::SourceSelect::kDMA;
  // Test aid (g_draw_only_vertices): one model part alone - an indexed draw on a
  // screen-sized target (pitch 1280 or more: the main view, not a cube map face or a shadow map
  // the lighting is made from) is kept only when one of its vertex buffers holds a listed number of
  // vertices.
  if (indexed && DrawOnlyActive() && regs.Get<reg::RB_SURFACE_INFO>().surface_pitch >= 1280) {
    bool listed = false;
    for (const auto& binding : dp.vertex_shader->vertex_bindings()) {
      const ir::MemoryRef* ref = nullptr;
      FindBytes(input, ir::MemoryKind::kVertexBuffer, binding.fetch_constant, &ref);
      if (!ref || !binding.stride_words) continue;
      const uint32_t count = ref->length / (binding.stride_words * 4);
      for (int i = 0; i < kDrawOnlyCounts && !listed; ++i) {
        const uint32_t want = g_draw_only_vertices[i].load(std::memory_order_relaxed);
        if (!want) break;
        listed = count == want;
      }
    }
    if (!listed) return skip("not a listed part (test aid)");
  }
  const auto dma_size = regs.Get<reg::VGT_DMA_SIZE>();
  uint32_t vertex_count = initiator.num_indices;
  xenos::Endian index_endian = xenos::Endian::kNone;
  bool rewrite_reset = false;
  uint32_t reset_guest = 0, reset_mask_guest = 0;
  if (indexed) {
    vertex_count = std::min(vertex_count, uint32_t(dma_size.num_words));



    index_endian = dma_size.swap_mode;
    if (initiator.index_size == xenos::IndexFormat::kInt16 && index_endian != xenos::Endian::kNone &&
        index_endian != xenos::Endian::k8in16) {
      index_endian = index_endian == xenos::Endian::k8in32 ? xenos::Endian::k8in16
                                                           : xenos::Endian::kNone;
    }
    // Primitive reset (PrimitiveProcessor::Process). Compared in guest byte order: for 16-bit
    // indices it is enabled only when the reset index fits in 16 bits; 32-bit indices compare
    // their low 24 bits. The host cuts strips at all ones, so indices equal to another reset
    // index are rewritten to all ones (below).
    if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().multi_prim_ib_ena &&
        (dp.topology == gfx::PrimitiveTopology::kLineStrip ||
         dp.topology == gfx::PrimitiveTopology::kTriangleStrip)) {
      reset_guest = xenos::GpuSwap(regs.Get<reg::VGT_MULTI_PRIM_IB_RESET_INDX>().reset_indx,
                                   index_endian);
      if (initiator.index_size == xenos::IndexFormat::kInt16) {
        rewrite_reset = reset_guest < 0xFFFF;
        reset_mask_guest = 0xFFFF;
      } else {
        rewrite_reset = true;
        reset_mask_guest = xenos::GpuSwap(xenos::kVertexIndexMask, index_endian);
      }
    }
  }
  if (!vertex_count) return skip("no vertices");
  // Triangle fans and line loops have no host topology: a fan is drawn as a triangle list and a
  // loop as a strip with its first vertex again at the end, through an index buffer built for the
  // draw (the SDK's PrimitiveProcessor). An auto-indexed loop needs none: one more vertex is
  // drawn, and the vertex shader reads the closing one as vertex 0.
  const bool fan = dp.needs_index_conversion &&
                   initiator.prim_type == xenos::PrimitiveType::kTriangleFan;
  const bool loop = dp.needs_index_conversion && !fan;
  if ((fan && vertex_count < 3) || (loop && vertex_count < 2)) return skip("no vertices");

  // Reserve upload, descriptor and render target room so nothing flushes mid-draw.
  uint64_t upload_need = (2 << 20) + (indexed ? uint64_t(vertex_count) * 4 : 0) +
                         (dp.needs_index_conversion ? uint64_t(vertex_count) * 12 + 64 : 0);
  for (uint32_t i = 0; i < input.memory_count; ++i) upload_need += input.memory[i].length + 16;
  if (upload_need > kUploadSize / 4) return skip("memory larger than the upload ring");
  clock.Mark(kPhasePipeline);
  if (samplers_used_ + 64 > kSamplerCount) {
    // The sampler heap is rewritten from the start: nothing in flight may use it.
    if (!Flush()) return skip("device lost");
    sampler_tables_.clear();
    samplers_used_ = 0;
  }
  if (!ReserveRoom(upload_need, 512)) return skip("device lost");
  clock.Skip();
  if (!BeginList()) return skip("command list");

  // Guest memory, then textures (loaded from it by compute shaders).
  std::array<Textures::Versions, 32> texture_versions{};
  list_->SetPass(GpuPass::kUpload);
  if (!UploadMemory(input, &texture_versions)) return skip("upload failed");
  TransitionSharedMemory(kSharedMemoryRead);
  clock.Mark(kPhaseUpload);
  list_->SetPass(GpuPass::kTextures);
  const DxbcShader& vs = *dp.vertex_shader;
  const DxbcShader* ps = dp.pixel_shader;
  const uint32_t used_texture_mask =
      vs.GetUsedTextureMaskAfterTranslation() | (ps ? ps->GetUsedTextureMaskAfterTranslation() : 0);
  const uint32_t textures_before = textures_.stats().textures;
  CheckHostResolveSpace();
  // The bloom chain's and the menu blur's filters read their textures at the guest's resolution
  // (GuestResolutionFilterOf). Test aids, at the scale as before the fix: FM4_DEBUG_BLOOM_AT_SCALE=1
  // the bloom, FM4_DEBUG_MENU_BLUR_AT_SCALE=1 the menu blur.
  static const bool bloom_at_scale = FM4_TEST_ENV("FM4_DEBUG_BLOOM_AT_SCALE") != nullptr;
  static const bool menu_blur_at_scale = FM4_TEST_ENV("FM4_DEBUG_MENU_BLUR_AT_SCALE") != nullptr;
  bool guest_textures = false;
  if (scale_.scaled() && ps) {
    switch (GuestResolutionFilterOf(input.pixel_shader.hash)) {
      case GuestResolutionFilter::kBloom: guest_textures = !bloom_at_scale; break;
      case GuestResolutionFilter::kMenuBlur: guest_textures = !menu_blur_at_scale; break;
      case GuestResolutionFilter::kNone: break;
    }
    guest_textures = guest_textures || IsGuestTexturesForTest(input.pixel_shader.hash);
  }
  const uint32_t guest_texture_mask = guest_textures ? used_texture_mask : 0;
  textures_.Bind(list_.get(), regs, used_texture_mask, texture_versions, shared_memory_.get(),
                 &AllocateViewsThunk, this, guest_texture_mask);
  textures_.FinishLoads(list_.get());
  if (debug_verify_ && !debug_skipped_.empty()) {
    // The loads above read the shared memory as it is now.
    const bool created = textures_.stats().textures != textures_before;
    bool counted = false;
    for (const ir::MemoryRef& ref : debug_skipped_) {
      const bool texture = ref.kind == ir::MemoryKind::kTextureBase ||
                           ref.kind == ir::MemoryKind::kTextureMips;
      if (created && texture && !counted) {
        ++debug_stats_[3];
        counted = true;
      }
      if ((created && texture) || ++debug_sample_ % 251 == 0) {
        DebugVerifyShared(ref, created && texture);
      }
    }
    TransitionSharedMemory(kSharedMemoryRead);
  }
  clock.Mark(kPhaseTextures);

  // The viewport and scissor bound the rows the draw can reach.
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  const uint32_t pitch = std::max(uint32_t(surface_info.surface_pitch), 1u);
  const bool polygonal = draw_util::IsPrimitivePolygonal(regs);
  reg::RB_DEPTHCONTROL depth_control;
  depth_control.value = dp.normalized_depth_control;
  // At a resolution scale the render targets rasterize raster_x/y host pixels per guest pixel:
  // the viewport's pixel offset and extent come back as host edges of guest edges (Ratio::Host; a
  // guest pixel as a whole; its NDC scale and offset stay the guest's), the scissor is scaled here
  // the same way. The scene's surfaces may rasterize lower (FSR upscaling).
  // Host extents are compared with guest sizes through the same rounding: Host(g) for an edge at
  // the frame's origin or a size threshold, edge differences for a box anywhere (exact at any
  // scale; the plain products of a whole scale).
  const Ratio raster_x = draw_raster_x ? draw_raster_x : scale_.raster_x();
  const Ratio raster_y = draw_raster_y ? draw_raster_y : scale_.raster_y();
  // Host samples per counted guest unit (ReadSampleSegments): the raster area,
  // times 2 on a 2x or 4x target - the Xbox 360 counts about one per pixel at 2x
  // and two at 4x (-9), D3D and Vulkan every sample. In 64ths (SampleArea64).
  const uint16_t sample_area = SampleArea64(raster_x, raster_y);
  const uint8_t sample_msaa = surface_info.msaa_samples >= xenos::MsaaSamples::k2X ? 2 : 1;
  if (sample_segment_open_) {
    sample_segment_area_[sample_segments_ended_ % kSampleSlots] = sample_area;
    sample_segment_msaa_[sample_segments_ended_ % kSampleSlots] = sample_msaa;
  }
  draw_util::ViewportInfo viewport_info;
  draw_util::GetHostViewportInfoRational(regs, raster_x.p, raster_x.q, raster_y.p, raster_y.q, true,
                                         gfx::kViewportBoundsMax, gfx::kViewportBoundsMax, false,
                                         depth_control, false, true, ps && ps->writes_depth(),
                                         viewport_info);
  draw_util::Scissor scissor;  // guest pixels
  draw_util::GetScissor(regs, scissor);
  // A scene on the single-sample tiling scenario (the upscaler's, scene_tiling.cpp) that the game
  // lays out in bands: its pre-recorded command buffers bake the window scissor of an untiled
  // pass as (0, 0)-(viewport width, height), as if the viewport started at the origin. The upgrade
  // shop's 3D view is a 880x312 viewport at 115,169, and its studio was clipped to the
  // part of the view inside that box. A window offset of 0 and a scissor of exactly the viewport's
  // size at the origin, under a viewport that is not at the origin, cannot be meant: that would
  // clip the draw to the part of its own viewport nearest the screen's corner. Taken as relative
  // to the viewport.
  if (scissor.offset[0] == 0 && scissor.offset[1] == 0 && !regs[XE_GPU_REG_PA_SC_WINDOW_OFFSET] &&
      (viewport_info.xy_offset[0] || viewport_info.xy_offset[1]) &&
      raster_x.Span(viewport_info.xy_offset[0], scissor.extent[0]) == viewport_info.xy_extent[0] &&
      raster_y.Span(viewport_info.xy_offset[1], scissor.extent[1]) == viewport_info.xy_extent[1]) {
    scissor.offset[0] = raster_x.Guest(viewport_info.xy_offset[0]);
    scissor.offset[1] = raster_y.Guest(viewport_info.xy_offset[1]);
  }
  // Ultrawide HUD (set_hud_squeeze): a HUD draw on the screen is squeezed by 1/k about its anchor
  // point P (HudAnchor) - its viewport or NDC (below) and its scissor: x' = P + (x - P) / k. On the
  // screen = over the whole 1280-wide width, or into the frontbuffer's format (the minimap has a
  // viewport and scissor of its own); the same shaders also draw HUD parts into offscreen 8888
  // targets, left alone.
  const HudShader* hud = nullptr;
  if (scissor.extent[0] >= 1280 ||
      dp.render_target_formats[1] == uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10)) {
    for (const HudShader& shader : hud_shaders_) {
      if (shader.hash == input.vertex_shader.hash) hud = &shader;
    }
  }
  if (hud && g_hide_hud.load(std::memory_order_relaxed)) return skip("HUD hidden (test aid)");
  if (hud && g_hide_hud_camera.load(std::memory_order_relaxed)) return skip("HUD hidden (EXTREME CAMERA)");
  if (hud && g_photo_full_screen.load(std::memory_order_relaxed) && PhotoReticle(input)) {
    photo_reticle_in_frame_ = true;
    return skip("photo mode's reticle (its full-screen view)");
  }
  if (hud && g_photo_return.load(std::memory_order_relaxed) && PhotoReticle(input, true)) {
    photo_reticle_in_frame_ = true;
    return skip("photo mode's reticle (the HUD coming back)");
  }
  HudMap hud_map;  // x' = a * x + b in guest pixels (in a taller frame y' = c * y + d)
  tall_part_free_ = false;  // HudAnchorRows sets it for this draw
  // A full-screen picture with a wide version (set_wide_art): drawn with it in a wide frame, and
  // never the reason for a menu screen to stay 16:9.
  int wide_art = -1;
  bool title_panel = false;
  // A keyboard's long key in a help bar: its quad stretched this many times from x0.
  float prompt_stretch = 0.0f, prompt_stretch_x0 = 0.0f;
  bool prompt_stretch_alone = false;  // the only map of the draw (the frame's layout is not told of it)
  uint64_t prompt_original = 0;  // the original a textured HUD quad's texture is (WideArt::Match), 0 none
  const bool snapshot = hud && hud->placement == HudPlacement::kSnapshot;
  if (snapshot && hud_squeeze_ < 0.0f) {
    // A copy of an earlier frame, before the frame's factor is asked: as wide as that frame.
    xenos::xe_gpu_texture_fetch_t fetch;
    std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
    const auto it = wide_resolves_.find(uint32_t(fetch.base_address) << 12);
    if (it != wide_resolves_.end()) snapshot_factor_ = it->second;
  }
  DealerMap dealer_map;
  bool dealer_mapped = false;
  // A 3D view in a box (the UPGRADE / PAINT shop's car, a scene drawn through a viewport of
  // its own, 880x312 at 115,169): noted for the post draw that composites the scene into the
  // frame (DealershipComposite). Only from a draw without a tiling band's window offset:
  // with UPSCALING off the 3D view is drawn in three 256-row bands (0, -256, -512), and a
  // band's viewport is moved up by its offset and cut at the top - the second band's box
  // came out as rows 0-225, so the fill and the fades beside the box covered only its rows
  // 169-225 (the test install's F10 12368). The first band (offset 0) has the box whole.
  bool band_offset = false;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    const auto window = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    band_offset = window.window_x_offset != 0 || window.window_y_offset != 0;
  }
  if (!hud && !dealer_copy_draw_ && !band_offset && viewport_info.xy_extent[0] < raster_x.Host(1200) &&
      viewport_info.xy_extent[0] >= raster_x.Host(200) && viewport_info.xy_extent[1] >= raster_y.Host(100) &&
      regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt == 0 && dp.render_target_formats[1] !=
          uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10) &&
      (dp.bound_render_targets & 1)) {
    dealer_box_ = {float(viewport_info.xy_offset[0]) / raster_x.value(),
                   float(viewport_info.xy_offset[0] + viewport_info.xy_extent[0]) / raster_x.value(),
                   float(viewport_info.xy_offset[1]) / raster_y.value(),
                   float(viewport_info.xy_offset[1] + viewport_info.xy_extent[1]) / raster_y.value()};
    dealer_box_seen_ = true;
    // Exactly the dealership screens' view (x 115-995, y 169-481): the shop's car, a key with
    // the tile strip (its car view draws neither the garage photo nor the gradient).
    if (viewport_info.xy_offset[0] == raster_x.Host(115) && viewport_info.xy_offset[1] == raster_y.Host(169) &&
        viewport_info.xy_extent[0] == raster_x.Host(115 + 880) - raster_x.Host(115) &&
        viewport_info.xy_extent[1] == raster_y.Host(169 + 312) - raster_y.Host(169)) {
      dealer_keys_ |= kDealerBox;
    }
  }
  if (!hud && input.vertex_shader.hash == kSceneCompositeShader && dealer_box_seen_ &&
      viewport_info.xy_extent[0] >= raster_x.Host(1280)) {
    HudSqueezeOfFrame();  // the frame's kind: its first HUD draw comes after this one
    // Not in PAINT CAR's scenes: their car is full-screen (the colour picker), and
    // PAINT BODY's ground hides it anyway; the frame may still turn out to be the picker
    // (PaintFirstDraw).
    if (hud_dealer_ && hud_squeeze_ > 1.001f && !PaintSceneFrame()) {
      dealer_map = DealershipComposite();
      hud_map = dealer_map.map;
      dealer_mapped = true;
    }
  }
  // The race loading screen's fade-out over a 3D view: in a loading-layout
  // frame whose camera is 16:9, the scene's composite in the frame's 16:9 middle, black beside it
  // (LoadingSceneComposite; its black copies come through here too).
  loading_scene_squeeze_.active = false;
  if (!hud && input.vertex_shader.hash == kSceneCompositeShader &&
      (loading_last_frame_ || loading_scene_side_) && !dealer_mapped &&
      viewport_info.xy_extent[0] >= raster_x.Host(1280)) {
    HudSqueezeOfFrame();  // the frame's kind: its first HUD draw comes after this one
    static const bool scene_off = [] {
      const char* v = FM4_TEST_ENV("FM4_DEBUG_LOADING_SCENE");
      return v && std::strcmp(v, "off") == 0;
    }();
    if (hud_loading_ && hud_squeeze_ > 1.001f && hud_source_factor_ <= 1.001f && !scene_off) {
      dealer_map = LoadingSceneComposite(input);
      hud_map = dealer_map.map;
      dealer_mapped = true;
    }
  }
  // A 2D screen laid out as a taller menu (below 16:9): its 3D view (a shop's car in its
  // box, the race behind the loading screen) was drawn by a 16:9 camera; the scene's composite is
  // placed in the middle band by rows (y' = k y + 360 (1 - k)), at its 16:9 shape. Only once the
  // last frame was such a screen (HudSqueezeOfFrame asked early, as for the composites above).
  if (!hud && input.vertex_shader.hash == kSceneCompositeShader && !dealer_mapped &&
      viewport_info.xy_extent[0] >= raster_x.Host(1280) && title_squeeze_source_ &&
      (title_last_frame_ || dealer_last_frame_ || list_last_frame_ || loading_last_frame_ ||
       vinyl_last_frame_) &&
      (hud_squeeze_ >= 0.0f ? menus_tall_k_ > 0.0f : title_squeeze_source_() < 0.999f)) {
    HudSqueezeOfFrame();
    if (hud_tall_menu_ && hud_tall_scene_rows_) {
      const HudRowsMap m = HudRowsAbout(360.0f, hud_squeeze_);
      hud_map = HudMap{1.0f, 0.0f, m.c, m.d};
    }
  }
  // A popup's blurred copy of the screen in a dealership-layout frame
  // (kPopupBlurShader): the rest of its tiling band is the popup's
  // (DealershipAnchor's popup rule). FM4_DEBUG_POPUP_BLUR=off (test aid): the
  // layout before this rule and the two in DealershipAnchor that build on it.
  static const bool popup_blur_off = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_POPUP_BLUR");
    return v && std::strcmp(v, "off") == 0;
  }();
  if (!hud && input.vertex_shader.hash == kPopupBlurShader && hud_dealer_ && hud_squeeze_ > 1.001f &&
      !dealer_copy_draw_ && !popup_blur_off) {
    int32_t band = 0;
    if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
      band = regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset;
    }
    dealer_band_ = band;
    dealer_modal_ = true;
    dealer_blur_band_ = band;
    dealer_blur_seen_ = true;
    static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
    if (debug) {
      std::fprintf(stderr, "[hud] draw %zu: a popup's blurred copy of the screen (band %d)\n",
                   input.index, band);
    }
  }
  if (hud) {
    HudSqueezeOfFrame();  // the frame's factor and kind, asked at its first HUD draw
    if (!hud_first_seen_) {
      hud_first_seen_ = true;
      PaintFirstDraw(input, vs, *hud, scissor);
    }
    // The dealership screens' key pictures: the next frame is laid out as one. The
    // sprite shader's pictures (73C8...: no texture coordinate rows) only for CREATE VINYL GROUP's
    // grid; a plain panel's fetch constant 0 is whatever was bound last.
    const bool sprite = hud->placement == HudPlacement::kRows12 && !hud->full_width_stretches &&
                        !hud->texcoords_c20;
    if ((hud->texcoords_c20 || sprite) && title_squeeze_source_ && !dealer_copy_draw_) {
      uint32_t key = DealershipKey(input);
      if (sprite && key != kVinylGrid) key = 0;
      if (!sprite && key == kVinylGrid) key = 0;
      // The tile background is a key only as a slot of a tile strip: one quad per tile, one
      // tile's height (123 units). EDIT PLAYERCARD > EDIT BADGE draws it
      // once under its whole badge grid (x 115-1415, y 213-584: three rows) over My Profile's
      // garage photo, and was taken for CAR SELECT - laid out by the dealership's rules: the
      // grid's ground and its cells apart, its description split.
      // ENVIRONMENT SELECT's track picture, QUICK UPGRADE's class picture and SELECT EVENT's
      // series picture are keys only in their places: they are
      // known by their size alone.
      if (key == kDealerTile || key == kDealerTrackPicture || key == kEventPicture ||
          key == kLobbyColumn) {
        HudExtent e{};
        const bool known = HudDrawExtent(input, vs, hud->placement, scissor, &e, false);
        const dealership::Extent x = {e.x0, e.x1, e.y0, e.y1};
        if (key == kDealerTile && known && e.y1 - e.y0 > kDealerTileMaxHeight) key = 0;
        if (key == kDealerTrackPicture && !(known && dealership::ViewPicture(x))) key = 0;
        if (key == kEventPicture && !(known && dealership::EventPicture(x))) key = 0;
        if (key == kLobbyColumn && !(known && dealership::LobbyColumn(x))) key = 0;
      }
      dealer_keys_ |= key;
    }
    // The split-screen pages draw no picture of their own but the lobby's menu column,
    // which other menus share: known by the shape of some of their plain panels. Only in frames no
    // 3D scene or race widened (the race HUD's many panels are not measured).
    if (hud->full_width_stretches && !hud->texcoords_c20 && title_squeeze_source_ && !dealer_copy_draw_ &&
        ((hud_squeeze_ <= 1.001f && !(hud_squeeze_ > 0.0f && hud_squeeze_ < 0.999f)) || hud_dealer_ ||
         (hud_tall_menu_ && hud_tall_scene_rows_))) {
      HudExtent e{};
      if (HudDrawExtent(input, vs, hud->placement, scissor, &e, false)) {
        const uint32_t shape = dealership::ListPageShape({e.x0, e.x1, e.y0, e.y1});
        if (shape & 1) dealer_keys_ |= kOptionsDivider;
        if (shape & 2) dealer_keys_ |= kOptionsTickLeft;
        if (shape & 4) dealer_keys_ |= kOptionsTickRight;
        if (shape & 8) dealer_keys_ |= kLobbyBand;
        if (shape & 16) dealer_keys_ |= kLobbyDivider;
      }
    }
    if (wide_art_ && FullScreenPicture(input, vs, *hud, scissor)) {
      wide_art = MatchWideArt(input);
      // The title's map background in a wide frame (the title, its "Saving content", the mode
      // select behind it): the next frame without a 3D scene is laid out as the title too, so
      // going in and out of the title never shows a 16:9 frame.
      if (wide_art >= 0 && wide_art_->title_background(wide_art) &&
          (hud_squeeze_ > 1.001f || hud_tall_menu_) && !hud_snapshot_) {
        title_this_frame_ = true;
      }
      // Below 16:9 the same: the title's first frame laid out as a taller menu from
      // here when nothing was drawn yet at the frame's factor.
      if (wide_art >= 0 && wide_art_->title_background(wide_art) && menus_tall_k_ > 0.0f &&
          !hud_tall_menu_ && !hud_menu_scene_ && !hud_snapshot_ && !hud_squeezed_any_ &&
          std::abs(hud_squeeze_ - 1.0f) <= 0.001f) {
        hud_squeeze_ = menus_tall_k_;
        hud_area_ = 1.0f;
        hud_tall_menu_ = hud_tall_scene_rows_ = true;
        title_this_frame_ = true;
        LogTallMenu();
      }
      // The title's first frame (the frame's factor was asked before the background was
      // seen): laid out as the title from here when nothing was drawn at the frame's
      // factor yet, as the next frame would be - else its 4 shows a frame or two at its
      // 16:9 place first (4" move to the left into position for like a frame or two").
      if (wide_art >= 0 && wide_art_->title_background(wide_art) && !title_last_frame_ &&
          !title_picture_last_ && !hud_menu_scene_ && !hud_snapshot_ && !hud_squeezed_any_ &&
          hud_squeeze_ <= 1.001f && title_squeeze_source_) {
        const float title = title_squeeze_source_();
        if (title > 1.001f) {
          hud_squeeze_ = title;
          hud_title_ = true;
          title_this_frame_ = true;
          LogTitle();
        }
      }
      // Over the title, a full-screen picture with no wide version (the attract movie, which
      // plays over the title scene): the next frames stay 16:9 while it is there.
      if (wide_art < 0 && (title_last_frame_ || title_this_frame_)) {
        if (!title_picture_ && !title_picture_last_) {
          REXLOG_INFO("[hud] the title screen: a full-screen picture over it (draw {}): 16:9",
                      input.index);
        }
        title_picture_ = true;
        // (Below 16:9 it is zoomed as the title's own pictures, HudAnchorRows.)
        if (!hud_squeezed_any_ && !hud_tall_menu_) {
          hud_squeeze_ = 1.0f;
          hud_title_ = false;
        }
      }
    } else if (wide_art_ && hud->texcoords_c20) {
      // The title screen's car panels: this frame and the next are the title.
      const int match = MatchWideArt(input, &prompt_original);
      if (match >= 0 && wide_art_->kind(match) == WideArtKind::kTitlePanel) {
        wide_art = match;
        title_panel = true;
        title_this_frame_ = true;
        title_span_ = std::max(title_span_, (1280.0f - kTitlePanelLeft) * wide_art_->Reach(match));
      } else if (match >= 0 && wide_art_->kind(match) == WideArtKind::kReplacement) {
        wide_art = match;  // a replacement picture (the title's logo): at every aspect
        // A keyboard's long key in a help bar (game\prompt_keys.cpp: the bar made the room and
        // gave the icon the signal texture): its quad stretched to the key's shape from its left edge.
        HudExtent e{};
        if (wide_art_->stretch(match) && HudDrawExtent(input, vs, hud->placement, scissor, &e, false) &&
            e.x1 > e.x0 && e.y1 > e.y0) {
          prompt_stretch = wide_art_->ImageAspect(match) * (e.y1 - e.y0) / (e.x1 - e.x0);
          prompt_stretch_x0 = e.x0;
        }
        // A picture drawn by its quad's shape (HOW TO PLAY with the keyboard, its quad widened by the
        // game's scene for the layout's picture; the KEYBOARD + MOUSE page's keyboard on its lobby talk icon's quad,
        // the icon itself never drawn while that page is up, nor the quad while it is not).
        if (wide_art_->HasShaped(match)) {
          const bool known = HudDrawExtent(input, vs, hud->placement, scissor, &e, false) && e.x1 > e.x0 &&
                             e.y1 > e.y0;
          wide_art = wide_art_->Shaped(match, known ? (e.x1 - e.x0) / (e.y1 - e.y0) : 0.0f);
          if (wide_art == WideArt::kHideDraw) return skip("a keyboard picture's carrier, not shown now");
        }
      } else if (match < 0 && hud_title_ && TitleSlideSized(input)) {
        // Another slide-show photo of the title with no wide version: kept as it is, where its
        // part of the wide 4 is (TitlePanelMap at reach 1).
        title_panel = true;
      }
      // The KEYBOARD + MOUSE page's keyboard on its quad by the quad's shape and size alone, whatever
      // texture the game gives it, while the page is up.
      if (wide_art < 0 && wide_art_->HasLayoutPictures() && KeyboardPicture() >= 0) {
        HudExtent e{};
        if (HudDrawExtent(input, vs, hud->placement, scissor, &e, false) && e.x1 > e.x0 && e.y1 > e.y0) {
          wide_art = wide_art_->LayoutPicture((e.x1 - e.x0) / (e.y1 - e.y0), e.x1 - e.x0);
        }
      }
    }
    if (hud_menu_scene_ && wide_art < 0 && !hud_dealer_ && !hud_loading_ && !hud_vinyl_) {
      DetectMenuPicture(input, vs, *hud, scissor);
    }
    bool panel_mapped = false;
    // The game's toasts (hud.h ToastBox: the badge / title unlock pop-up, the saving
    // message): centred on the screen in every wide layout, as at 16:9; the layouts' runs of like
    // parts end at them as at any other draw.
    const bool toast = hud_squeeze_ > 1.001f && !snapshot && !dealer_copy_draw_ &&
                       ToastPart(input, vs, *hud, scissor);
    if (toast) {
      const float k = hud_squeeze_;
      hud_map = HudMap{1.0f / k, 640.0f * (1.0f - 1.0f / k)};
      const bool paint = hud_paint_ && !hud_menu_picture_;
      if (hud_dealer_) {
        EndDealerRun(dealership::FrameOf(k));
        EndDealerLineRun(dealership::FrameOf(k));
      } else if (!hud_loading_ && paint) {
        EndPaintLineRun(paint::FrameFor(k, paint_options_));
      }
      if (hud_dealer_ || hud_loading_ || paint) {
        dealer_map = DealerMap{};
        dealer_map.map = hud_map;
        dealer_map.clip0 = hud_map.b;
        dealer_map.clip1 = hud_map.a * 1280.0f + hud_map.b;
        dealer_mapped = true;
      }
    } else if (hud_squeeze_ > 1.001f && !snapshot && hud_dealer_) {
      dealer_map = DealershipAnchor(input, vs, *hud, viewport_info, scissor, raster_x);
      hud_map = dealer_map.map;
      dealer_mapped = true;
    } else if (hud_squeeze_ > 1.001f && !snapshot && hud_loading_) {
      dealer_map = LoadingAnchor(input, vs, *hud, scissor);
      hud_map = dealer_map.map;
      dealer_mapped = true;
    } else if (hud_squeeze_ > 1.001f && !snapshot && hud_paint_ && !hud_menu_picture_) {
      dealer_map = PaintAnchor(input, vs, *hud, scissor);
      hud_map = dealer_map.map;
      dealer_mapped = true;
    } else if (hud_squeeze_ > 1.001f && !snapshot) {
      if (title_panel) {
        hud_map = TitlePanelMap(input, vs, *hud, scissor, wide_art);
        panel_mapped = !hud_map.identity();
      }
      if (!panel_mapped) hud_map = HudAnchor(input, vs, *hud, viewport_info, scissor, raster_x);
    } else if (hud_squeeze_ > 0.0f && hud_squeeze_ < 0.999f && !snapshot && TallHudFrame()) {
      // A taller frame (below 16:9): none of the 2D layouts above takes it
      // (HudSqueezeOfFrame); its HUD is drawn k as tall about its rows, so it keeps its shape.
      hud_map = HudAnchorRows(input, vs, *hud, viewport_info, scissor, raster_x, raster_y);
    }
    // A panel's wide image only where its quad was widened for it.
    if (title_panel && !panel_mapped) wide_art = -1;
    // A long key: x' = s (x - x0) + x0 before the layout's map.
    if (prompt_stretch > 1.0f) {
      prompt_stretch_alone = hud_map.identity() && !dealer_mapped;
      hud_map.b = hud_map.a * prompt_stretch_x0 * (1.0f - prompt_stretch) + hud_map.b;
      hud_map.a *= prompt_stretch;
    }
    // A help bar's A button: its quad as the frame shows it, for the app's prompts beside the bar.
    if ((prompt_original == kPromptAHash || prompt_original == kPromptLongKeyHash) && !snapshot) {
      NotePromptAnchor(input, vs, *hud, scissor, hud_map, prompt_original == kPromptLongKeyHash);
    }
    // An options page's table lines, for GAMEPLAY's credit line.
    if (hud->hash == 0xD32E316E339C510Dull && !snapshot) NoteTableLine(input, vs, *hud, scissor, hud_map);
    // The storage screen's spinner, for the one-off re-rate's percentage in its middle.
    // (Its own shader's draw only: fetch constant 0 keeps its texture for the text drawn after it.)
    if (!snapshot && hud->placement == HudPlacement::kCentred && SpinnerKey(input)) {
      NoteSpinnerAnchor(input, vs, *hud, scissor, hud_map);
    }
  }
  // (A layout's draw kept as it is but clipped to columns - the loading screen's gradient strips -
  // goes through the same path, its scissor clipped.)
  const bool hud_squeezed = !hud_map.identity() ||
                            (dealer_mapped && (dealer_map.clip0 > 0.5f || dealer_map.clip1 < 1279.5f));
  hud_squeezed_any_ = hud_squeezed_any_ || (hud_squeezed && !prompt_stretch_alone);
  // At a resolution scale a HUD quad's edge pixels sample a quarter texel (at 2x) outside its
  // texture, where 1x samples texel centres: with the game's wrapping, bilinear filtering blends in
  // the texture's far edge - a line along the quad (the title screen's car picture at x 631, F10
  // dump frame 2118, draws 43-46). A quad whose texture coordinates stay within [0, 1] (no tiling)
  // is sampled clamped to the edge, as 1x shows it.
  const bool hud_clamp_textures = hud && hud->texcoords_c20 && (raster_x > 1 || raster_y > 1) &&
                                  HudTexcoordsInside(input, vs);
  if (hud_squeezed) {
    float left = hud_map.a * float(scissor.offset[0]) + hud_map.b;
    float right = hud_map.a * float(scissor.offset[0] + scissor.extent[0]) + hud_map.b;
    if (dealer_mapped) {
      // The dealership layout's columns: within its block (or to the screen edges). A scissor
      // over the whole screen (the ground, the bars) becomes them; the car strip's reaches the
      // block's right edge.
      if (dealer_map.widen_viewport || (scissor.offset[0] == 0 && scissor.extent[0] >= 1280)) {
        left = std::max(0.0f, dealer_map.clip0);
        right = dealer_map.clip1;
      } else {
        left = std::max(left, dealer_map.clip0);
        right = std::min(right, dealer_map.clip1);
      }
      right = std::max(left, std::min(right, 1280.0f));
    }
    if (dealer_mapped && dealer_map.round_clip) {
      left = std::round(left);
      right = std::round(right);
    }
    // A taller menu's zoomed picture (wider than the frame): within the frame's columns.
    if (hud_tall_menu_ && hud_map.a > 1.0f) right = std::min(right, 1280.0f);
    scissor.offset[0] = uint32_t(std::max(0.0f, std::floor(left)));
    scissor.extent[0] = uint32_t(std::max(0.0f, std::ceil(right) - float(scissor.offset[0])));
    if (!hud_map.rows_identity()) {
      // A taller frame's rows (y' = c y + d, screen rows). A predicated tiling band's scissor is
      // the band (its window offset, or the first band's rows from the top) and stays: each band
      // draws the whole layer again, so the mapped parts fall into the bands that hold their rows.
      float top, bottom;
      ScissorRows(regs, scissor, &top, &bottom);
      const float offset = float(scissor.offset[1]) - top;
      const bool band = regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable &&
                        (offset != 0.0f || (top <= 0.0f && bottom < 719.5f));
      if (hud_tall_menu_ && tall_part_free_ && (band || (top <= 0.5f && bottom >= 719.5f))) {
        // A taller menu's part not cut to the 16:9 screen (HudAnchorRows: the stack's last bar
        // reaching the edge, a part sliding past it): the game's whole-screen scissor, or a tiling
        // band's, stays the frame's.
      } else if (!band) {
        const float r0 = hud_map.c * top + hud_map.d, r1 = hud_map.c * bottom + hud_map.d;
        scissor.offset[1] = uint32_t(std::max(0.0f, std::floor(r0 + offset)));
        scissor.extent[1] = uint32_t(std::max(0.0f, std::ceil(r1 + offset) - float(scissor.offset[1])));
      } else if (hud_tall_menu_) {
        // A taller menu: in a band too, a part stays within the screen's rows as mapped - one
        // parked below or above the 16:9 screen (where a slide starts) stays hidden (seen in the
        // showroom's capture 1578: a "Y TOGGLE" prompt row parked under the screen).
        const float r0 = std::max(top, hud_map.d), r1 = std::min(bottom, hud_map.c * 720.0f + hud_map.d);
        const float s0 = std::max(0.0f, std::floor(r0 + offset));
        const float s1 = std::max(s0, std::ceil(r1 + offset));
        scissor.offset[1] = uint32_t(s0);
        scissor.extent[1] = uint32_t(s1 - s0);
      }
    }
    if (dealer_mapped && dealer_map.row1 > dealer_map.row0) {
      // Rows of the screen (a tiling band's window offset taken out).
      float top, bottom;
      ScissorRows(regs, scissor, &top, &bottom);
      const float offset = float(scissor.offset[1]) - top;
      const float r0 = std::max(top, dealer_map.row0), r1 = std::max(r0, std::min(bottom, dealer_map.row1));
      scissor.offset[1] = uint32_t(std::max(0.0f, std::round(r0 + offset)));
      scissor.extent[1] = uint32_t(std::max(0.0f, std::round(r1 + offset) - float(scissor.offset[1])));
    }
  }

  // Render targets, with the EDRAM tiles of those rows made current in them.
  Edram::Binding bindings[5];
  uint32_t slots[5];  // color render target index, 4 for depth
  size_t binding_count = 0;
  const uint32_t samples_log2 = uint32_t(std::countr_zero(dp.msaa_samples));
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(dp.bound_render_targets & (1u << (1 + i)))) continue;
    bindings[binding_count] = {false, dp.render_target_edram_bases[1 + i],
                               dp.render_target_formats[1 + i], samples_log2, pitch, draw_raster_x,
                               draw_raster_y};
    slots[binding_count++] = i;
  }
  if (dp.bound_render_targets & 1) {
    bindings[binding_count] = {true,          dp.render_target_edram_bases[0],
                               dp.render_target_formats[0], samples_log2, pitch, draw_raster_x,
                               draw_raster_y};
    // The real-wheel blur's depth pass writes the layer's own depth buffer, not this one.
    bindings[binding_count].writes =
        dp.writes_depth_stencil && !(input.wheel && input.wheel->kind == WheelPass::kDepth);
    slots[binding_count++] = 4;
  }
  // Guest rows (the viewport's bound back in guest pixels).
  uint32_t viewport_rows = raster_y.GuestCeil(viewport_info.xy_offset[1] + viewport_info.xy_extent[1]);
  // The host viewport is clamped to kViewportBoundsMax host pixels, from a raster of 4 rows up fewer than
  // 8192 guest rows (32767 / 4: 8191). A viewport that does not bound the draw (the XDK's clear rectangles:
  // no clipping, the largest viewport) then read as bounding it at 8191 rows - under the 8192 that hands the
  // rows to the vertices below - and the clears of the cars' shadow maps reached the EDRAM's whole height
  // instead of their 256-512 rows (square shadows at INTERNAL RESOLUTION 4x). Such a viewport's
  // rows are taken as at 1x, so every scale bounds a draw as 1x does.
  if (const uint32_t viewport_limit = raster_y.Guest(uint32_t(gfx::kViewportBoundsMax));
      viewport_limit < 8192 && viewport_rows >= viewport_limit) {
    draw_util::ViewportInfo unscaled;
    draw_util::GetHostViewportInfoRational(regs, 1, 1, 1, 1, true, gfx::kViewportBoundsMax, gfx::kViewportBoundsMax,
                                           false, depth_control, false, true, ps && ps->writes_depth(), unscaled);
    viewport_rows = unscaled.xy_offset[1] + unscaled.xy_extent[1];
  }
  uint32_t rows = std::min(scissor.offset[1] + scissor.extent[1], viewport_rows);
  const bool rows_estimated = rows >= 8192;  // from the vertices: not repeated (RepeatDraw)
  if (rows_estimated) rows = std::min(rows, EstimateScreenSpaceRows(input, vs, vertex_count));
  Edram::RenderTarget* targets[5] = {};
  if (edram_.trace()) {
    std::printf("draw %zu vs %016llX ps %016llX rts %X c0 %u/%u depth %u/%u s%u pitch %u raster %sx%s rows %u%s\n",
                input.index, (unsigned long long)input.vertex_shader.hash,
                (unsigned long long)input.pixel_shader.hash, dp.bound_render_targets,
                dp.render_target_edram_bases[1], dp.render_target_formats[1],
                dp.render_target_edram_bases[0], dp.render_target_formats[0], 1u << samples_log2,
                pitch, draw_raster_x.ToString().c_str(), draw_raster_y.ToString().c_str(), rows,
                input.wheel ? " wheel" : "");
    if (FM4_TEST_ENV("FM4_DEBUG_EDRAM_TRACE_VIEW")) {
      std::printf("  view: scissor %u,%u %ux%u viewport %d,%d %dx%d window offset %d,%d (%s)\n",
                  scissor.offset[0], scissor.offset[1], scissor.extent[0], scissor.extent[1],
                  int(viewport_info.xy_offset[0]), int(viewport_info.xy_offset[1]),
                  int(viewport_info.xy_extent[0]), int(viewport_info.xy_extent[1]),
                  int(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_x_offset),
                  int(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset),
                  regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable ? "on" : "off");
    }
  }
  // What the draw overwrites completely is not loaded first, and a clear's constant is noted (the
  // XDK's clear rectangles).
  Edram::Overwrite overwrite;
  bool rect = false;
  gfx::Rect rect_clip = {0, 0, INT32_MAX, INT32_MAX};  // a clear rectangle's block edges (RectDraw)
  if (!hud_squeezed) {
    bool flat = false;
    float flat_z = 0.0f, flat_color[4] = {};
    rect = RectDraw(input, vs, ps, dp, viewport_info, scissor, pitch, raster_x, raster_y, &overwrite,
                    &flat, &flat_z, flat_color, &rect_clip);
    if (rect && flat) {
      ClearConstants(regs, dp, viewport_info, slots, binding_count, flat_z, flat_color, &overwrite);
    } else if (rect && edram_.trace()) {
      std::printf("  clear rectangle: not one value (no constant noted)\n");
    }
  }
  // FPK_SCENE_TALLER (set_scene_taller_for_test, offline only): a taller menu scene's 3D draws -
  // a depth buffer bound, not in screen space, not a clear rectangle, over the whole frame (a
  // tiling band's viewport counted with its window offset: 1280x464 at -256, 1280x208 at -512) or
  // its quarter-size copy (320x180..192: the car's ground shadow, A18507753B3C6731, drawn without
  // the depth test and read back by screen position) - made k as tall about the middle row, as the
  // live taller camera draws them.
  bool scene_taller_quarter = false, scene_unwiden_only = false;
  float scene_taller_k = 1.0f;
  if (scene_taller_for_test_ && !hud && !hud_squeezed && !rect && !input.wheel && !input.mask_target &&
      (dp.bound_render_targets & 1) && regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt == 0) {
    const int32_t window_y = regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable
                                 ? int32_t(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset)
                                 : 0;
    const bool full_view =
        viewport_info.xy_extent[0] >= raster_x.Host(1280) &&
        int64_t(viewport_info.xy_offset[1]) + int64_t(viewport_info.xy_extent[1]) -
                int64_t(raster_y.HostSigned(window_y)) >=
            int64_t(raster_y.Host(720));
    // A quarter of the frame at the origin: 320 wide, 180-192 tall.
    const bool quarter_view = !full_view && window_y == 0 && viewport_info.xy_offset[0] == 0 &&
                              viewport_info.xy_offset[1] == 0 &&
                              viewport_info.xy_extent[0] == raster_x.Host(320) &&
                              viewport_info.xy_extent[1] >= raster_y.Host(180) &&
                              viewport_info.xy_extent[1] <= raster_y.Host(192);
    if (full_view || quarter_view) {
      const float k = HudSqueezeOfFrame();
      if (hud_tall_menu_ && hud_menu_scene_ && k > 0.0f && k < 0.999f) {
        scene_taller_k = k;
        scene_taller_quarter = quarter_view;
      } else if (hud_menu_scene_ && scene_unwiden_for_test_ > 1.001f) {
        // A 16:9 menu frame (today's 16:10 menus, for comparison): only the unwiden.
        scene_taller_k = 1.0f;
        scene_taller_quarter = quarter_view;
        scene_unwiden_only = true;
      }
    }
  }
  // The real-wheel blur's waiting composites (wheel_passes.cpp): laid over the scene
  // before a draw that is not another of its pass's - on its depth buffer, with its colour or none,
  // not in screen space - and before the transfers of another's.
  if (!wheel_pending_.empty() && !input.wheel) {
    Edram::RenderTarget *color = nullptr, *depth = nullptr;
    bool other = regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt != 0;
    for (size_t k = 0; k < binding_count; ++k) {
      if (slots[k] == 4) {
        depth = edram_.Target(bindings[k]);
      } else if (slots[k] == 0) {
        color = edram_.Target(bindings[k]);
      } else {
        other = true;
      }
    }
    if (!WheelCompositesWait(color, depth, other)) FlushWheelComposites("another pass's draw");
  }
  if (binding_count && !edram_.BindForDraw(list_.get(), &AllocateViewsThunk, this, bindings,
                                           binding_count, rows, targets, rect ? &overwrite : nullptr)) {
    return skip("render target creation");
  }
  // GPU profiling (fpk bench): what kind of draw this is.
  {
    GpuPass draw_pass = GpuPass::kViewDraw;
    const auto depth_state = regs.Get<reg::RB_DEPTHCONTROL>();
    const bool depth_on = (dp.bound_render_targets & 1) && (depth_state.z_enable || depth_state.stencil_enable);
    const uint32_t color0_format = dp.render_target_formats[1];
    if (input.wheel) {
      draw_pass = GpuPass::kWheel;
    } else if (input.mask_target) {
      draw_pass = GpuPass::kReactive;
    } else if (hud) {
      draw_pass = GpuPass::kHudDraw;
    } else if (!depth_on) {
      draw_pass = GpuPass::kPostDraw;
    } else if (pitch == 1280 && regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt == 0 &&
               (!(dp.bound_render_targets & 2) || color0_format == 3 || color0_format == 12)) {
      draw_pass = GpuPass::kSceneDraw;  // 7e3 colour (k_2_10_10_10_FLOAT and _AS_16_16_16_16) or none
    }
    list_->SetPass(draw_pass);
    // FM4_DEBUG_GPU_DRAW_TAGS (test aid): this draw's time under its shader pair.
    if (gfx::GpuDrawTagsOn()) {
      const std::pair<uint64_t, uint64_t> pair(input.vertex_shader.hash, ps ? input.pixel_shader.hash : 0);
      auto it = draw_tags_.find(pair);
      if (it == draw_tags_.end()) {
        it = draw_tags_.emplace(pair, gfx::GpuTag(fmt::format("vs {:016X} ps {:016X}", pair.first, pair.second)))
                 .first;
      }
      list_->SetPassTag(it->second);
    }
  }
  // Temporal upscaling: the scene's draws are jittered, and its render targets noted
  // for its resolve.
  bool scene_draw = false;




  if (upscale_ && upscale_->active()) {

    const bool scene_targets = SceneUpscale::IsSceneDraw(
        dp.render_target_edram_bases[1], dp.render_target_formats[1],
        (dp.bound_render_targets & 2) != 0, (dp.bound_render_targets & 1) != 0, samples_log2,
        regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt != 0);
    // Depth / stencil-only draws inside the scene's pass: the cars' depth pre-pass, which
    // their colour pass then tests GEQUAL against (the Hot Lap ghost's faces vanished in every other
    // frame), and the ground shadow's stencil box, which bounds the dark footprint drawn after it.
    // Unjittered, they disagreed with the jittered colour draws by the jitter. Test aid:
    // FM4_DEBUG_UPSCALE_DEPTH_ONLY_JITTER=off, as before.
    static const bool depth_only_jitter = [] {
      const char* v = FM4_TEST_ENV("FM4_DEBUG_UPSCALE_DEPTH_ONLY_JITTER");
      return !v || std::strcmp(v, "off") != 0;
    }();
    bool scene_depth_only = false;
    if ((dp.bound_render_targets & 1) && !(dp.bound_render_targets & ~1u)) {
      scene_depth_only = depth_only_jitter && scene_depth_pass_ && samples_log2 == 0 &&
                         dp.render_target_edram_bases[0] == scene_depth_pass_base_ &&
                         regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt == 0;
    } else if (dp.bound_render_targets & 1) {
      scene_depth_pass_ = scene_targets;
      scene_depth_pass_base_ = dp.render_target_edram_bases[0];
    }
    scene_draw = (scene_targets || scene_depth_only) && upscale_ && upscale_->active();
    if (scene_targets) {
      for (size_t k = 0; k < binding_count; ++k) {
        if (slots[k] == 0) scene_color_ = targets[k];
        if (slots[k] == 4) scene_depth_ = targets[k];
      }
      // Depth = z_min + (z_max - z_min) * (NDC z * scale + offset) (the host viewport); tallied,
      // the most drawn with is the main pass's (FM4: a few draws have the full range or none).
      const float range = viewport_info.z_max - viewport_info.z_min;
      const float depth_scale = range * viewport_info.ndc_scale[2];
      const float depth_offset = viewport_info.z_min + range * viewport_info.ndc_offset[2];
      uint32_t m = 0;
      while (m < scene_depth_mapping_count_ && (scene_depth_mappings_[m].scale != depth_scale ||
                                                scene_depth_mappings_[m].offset != depth_offset)) {
        ++m;
      }
      if (m < scene_depth_mapping_count_) {
        ++scene_depth_mappings_[m].draws;
      } else if (m < scene_depth_mappings_.size()) {
        scene_depth_mappings_[m] = {depth_scale, depth_offset, 1};
        ++scene_depth_mapping_count_;
      }
    }
  }
  // Before the transitions: a depth buffer's barriers must use the positions it is drawn with (the
  // debug layer's error #1081 otherwise), and BindForDraw's transfers may have set those of
  // another sample count.
  edram_.SetSamplePositions(list_.get(), samples_log2);
  gfx::CpuDescriptor rtvs[4];
  uint32_t rtv_count = 0;
  const gfx::CpuDescriptor* dsv = nullptr;
  for (size_t k = 0; k < binding_count; ++k) {
    Edram::RenderTarget* rt = targets[k];
    if (slots[k] == 4) {
      Transition(rt->resource.get(), rt->state, gfx::ResourceState::kDepthWrite);
      dsv = input.wheel && input.wheel->kind == WheelPass::kDepth ? &input.wheel->depth_view
                                                                  : &rt->draw_view;
      continue;
    }
    Transition(rt->resource.get(), rt->state, gfx::ResourceState::kRenderTarget);
    if (slots[k] == 0 && samples_log2 == 0) {
      last_color_base_ = dp.render_target_edram_bases[1];
      last_color_format_ = dp.render_target_formats[1];
    }
    while (rtv_count < slots[k]) rtvs[rtv_count++] = null_rtv_;
    // The real-wheel blur's layer pass draws into the wheel layer in place of colour 0.
    const bool to_layer = input.wheel && input.wheel->kind == WheelPass::kLayer && slots[k] == 0;
    // A transparent effect's mask pass draws into the upscaler's mask target.
    const bool to_mask = input.mask_target && slots[k] == 0;








    rtvs[rtv_count++] = to_layer ? input.wheel->target : to_mask ? *input.mask_target : rt->draw_view;

  }
  if (input.mask_target && upscale_->TakeMaskClear()) {
    static constexpr float kNone[4] = {};
    list_->ClearRenderTargetView(*input.mask_target, kNone, 0, nullptr);
  }
  // The motion vector variant (temporal upscaling): the motion vectors' render target of the
  // scene's size at its index, cleared to "no data" by the frame's first such draw.
  if (dp.motion) {
    gfx::CpuDescriptor motion_view = null_rtv_;
    if (scene_draw && scene_color_ &&
        upscale_->EnsureMotionTarget(scene_color_->host_width, scene_color_->host_height)) {
      motion_view = upscale_->motion_target_view();
      if (upscale_->TakeMotionClear()) {
        static constexpr float kNoData[4] = {-65504.0f, -65504.0f, 0.0f, 0.0f};
        list_->ClearRenderTargetView(motion_view, kNoData, 0, nullptr);
      }
    }
    while (rtv_count < kMotionVectorTarget) rtvs[rtv_count++] = null_rtv_;
    rtvs[kMotionVectorTarget] = motion_view;
    rtv_count = std::max(rtv_count, kMotionVectorTarget + 1);
  }
  // From here on only this draw records: what the list had bound still holds unless the texture
  // loads or EDRAM transfers above set state of their own.
  if (bound_.epoch != StateEpoch()) ForgetBoundState();
  ++reuse_.draws;
  bool same_targets = bound_.targets_set && bound_.rtv_count == rtv_count &&
                      bound_.dsv == (dsv ? dsv->ptr : 0);
  for (uint32_t i = 0; i < rtv_count && same_targets; ++i) same_targets = bound_.rtvs[i] == rtvs[i].ptr;
  if (same_targets) {
    ++reuse_.render_targets;
  } else {
    list_->OMSetRenderTargets(rtv_count, rtv_count ? rtvs : nullptr, false, dsv);
    bound_.targets_set = true;
    bound_.rtv_count = rtv_count;
    for (uint32_t i = 0; i < rtv_count; ++i) bound_.rtvs[i] = rtvs[i].ptr;
    bound_.dsv = dsv ? dsv->ptr : 0;
  }
  clock.Mark(kPhaseEdram);

  // Fixed-function state (UpdateFixedFunctionState, host render targets, 1x).
  gfx::Viewport viewport = {float(viewport_info.xy_offset[0]), float(viewport_info.xy_offset[1]),
                            float(viewport_info.xy_extent[0]), float(viewport_info.xy_extent[1]),
                            viewport_info.z_min, viewport_info.z_max};
  // A HUD draw with a viewport of its own (the minimap) is squeezed through its viewport. One with
  // the whole screen's keeps the viewport and is squeezed in NDC (system constants, below): a
  // squeezed viewport would clip it to a 16:9-wide window, cutting off what a left- or right-anchored
  // element brings along from outside it.
  const float hud_offset = hud_map.b * raster_x.value();  // b in host pixels
  // The dealership's car strip: its viewport (x 115-1279) widened to the whole frame,
  // the draw placed in NDC as a full-screen one, so its tiles reach past x 1279.
  const bool hud_widened_viewport = hud_squeezed && dealer_mapped && dealer_map.widen_viewport &&
                                    viewport_info.xy_extent[0] < raster_x.Host(1280);
  const bool hud_squeezed_by_viewport =
      hud_squeezed && !hud_widened_viewport && viewport_info.xy_extent[0] < raster_x.Host(1280);
  if (hud_widened_viewport) {
    viewport.x = 0.0f;
    viewport.width = float(raster_x.Host(1280));
  } else if (hud_squeezed_by_viewport) {
    viewport.x = hud_map.a * viewport.x + hud_offset;
    viewport.width *= hud_map.a;
  }
  // A taller frame's rows (HudAnchorRows): d in the render target's host rows - a tiling band's
  // window offset o moves the screen's row y to y + o, so y' = c y + d there is c y + d + o (1 - c).
  float hud_rows_offset = 0.0f;
  if (hud_squeezed && !hud_map.rows_identity()) {
    float window_y = 0.0f;
    if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
      window_y = float(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset);
    }
    hud_rows_offset = (hud_map.d + window_y * (1.0f - hud_map.c)) * raster_y.value();
    if (hud_squeezed_by_viewport) {
      viewport.y = hud_map.c * viewport.y + hud_rows_offset;
      viewport.height *= hud_map.c;
    }
  }
  // Compared bit for bit (as the driver gets them).
  if (bound_.viewport_set && std::memcmp(&bound_.viewport, &viewport, sizeof(viewport)) == 0) {
    ++reuse_.viewport;
  } else {
    list_->RSSetViewports(1, &viewport);
    bound_.viewport = viewport;
    bound_.viewport_set = true;
  }
  gfx::Rect scissor_rect = {int32_t(raster_x.Host(scissor.offset[0])), int32_t(raster_y.Host(scissor.offset[1])),
                            int32_t(raster_x.Host(scissor.offset[0] + scissor.extent[0])),
                            int32_t(raster_y.Host(scissor.offset[1] + scissor.extent[1]))};
  if (rect) {
    scissor_rect.right = std::min(scissor_rect.right, rect_clip.right);
    scissor_rect.bottom = std::min(scissor_rect.bottom, rect_clip.bottom);
  }
  if (input.wheel) scissor_rect = input.wheel->rect;  // the wheel's, within the draw's own
  if (bound_.scissor_set && std::memcmp(&bound_.scissor, &scissor_rect, sizeof(scissor_rect)) == 0) {
    ++reuse_.scissor;
  } else {
    list_->RSSetScissorRects(1, &scissor_rect);
    bound_.scissor = scissor_rect;
    bound_.scissor_set = true;
  }
  const std::array<float, 4> blend_factor = {regs.Get<float>(XE_GPU_REG_RB_BLEND_RED),
                                             regs.Get<float>(XE_GPU_REG_RB_BLEND_GREEN),
                                             regs.Get<float>(XE_GPU_REG_RB_BLEND_BLUE),
                                             regs.Get<float>(XE_GPU_REG_RB_BLEND_ALPHA)};
  if (!bound_.blend_set ||
      std::memcmp(bound_.blend.data(), blend_factor.data(), sizeof(blend_factor)) != 0) {
    list_->OMSetBlendFactor(blend_factor.data());
    bound_.blend = blend_factor;
    bound_.blend_set = true;
  }
  const auto mode_cntl = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  const bool back_reference = polygonal && depth_control.backface_enable && mode_cntl.cull_front &&
                              !mode_cntl.cull_back;
  const uint32_t stencil_ref = regs.Get<reg::RB_STENCILREFMASK>(back_reference
                                                                    ? XE_GPU_REG_RB_STENCILREFMASK_BF
                                                                    : XE_GPU_REG_RB_STENCILREFMASK)
                                   .stencilref;
  if (!bound_.stencil_set || bound_.stencil_ref != stencil_ref) {
    list_->OMSetStencilRef(stencil_ref);
    bound_.stencil_ref = stencil_ref;
    bound_.stencil_set = true;
  }

  // System constants (UpdateSystemConstantValues without ROV; fixed 16-bit formats in their full
  // -32...32 range, as the EDRAM model stores them bit for bit).
  DxbcShaderTranslator::SystemConstants sc;
  std::memset(&sc, 0, sizeof(sc));
  const auto clip_cntl = regs.Get<reg::PA_CL_CLIP_CNTL>();
  const auto vte_cntl = regs.Get<reg::PA_CL_VTE_CNTL>();
  const auto color_control = regs.Get<reg::RB_COLORCONTROL>();
  if (vte_cntl.vtx_xy_fmt) sc.flags |= DxbcShaderTranslator::kSysFlag_XYDividedByW;
  if (vte_cntl.vtx_z_fmt) sc.flags |= DxbcShaderTranslator::kSysFlag_ZDividedByW;
  if (vte_cntl.vtx_w0_fmt) sc.flags |= DxbcShaderTranslator::kSysFlag_WNotReciprocal;
  if (polygonal) sc.flags |= DxbcShaderTranslator::kSysFlag_PrimitivePolygonal;
  if (draw_util::IsPrimitiveLine(regs)) sc.flags |= DxbcShaderTranslator::kSysFlag_PrimitiveLine;
  if (regs.Get<reg::RB_DEPTH_INFO>().depth_format == xenos::DepthRenderTargetFormat::kD24FS8) {
    sc.flags |= DxbcShaderTranslator::kSysFlag_DepthFloat24;
  }
  const xenos::CompareFunction alpha_func =
      color_control.alpha_test_enable ? color_control.alpha_func : xenos::CompareFunction::kAlways;
  sc.flags |= uint32_t(alpha_func) << DxbcShaderTranslator::kSysFlag_AlphaPassIfLess_Shift;
  sc.tessellation_factor_range_min = regs.Get<float>(XE_GPU_REG_VGT_HOS_MIN_TESS_LEVEL) + 1.0f;
  sc.tessellation_factor_range_max = regs.Get<float>(XE_GPU_REG_VGT_HOS_MAX_TESS_LEVEL) + 1.0f;
  // The extra vertex of an auto-indexed line loop (drawn after its last) is vertex 0 again.
  sc.line_loop_closing_index = loop && !indexed ? vertex_count : 0;
  sc.vertex_index_endian = index_endian;
  sc.vertex_index_offset = regs.Get<reg::VGT_INDX_OFFSET>().indx_offset;
  sc.vertex_index_min = regs.Get<reg::VGT_MIN_VTX_INDX>().min_indx;
  sc.vertex_index_max = regs.Get<reg::VGT_MAX_VTX_INDX>().max_indx;
  if (!clip_cntl.clip_disable) {
    float* plane = sc.user_clip_planes[0];
    for (uint32_t i = 0; i < 6; ++i) {
      if (!(clip_cntl.ucp_ena & (1u << i))) continue;
      std::memcpy(plane, &regs[XE_GPU_REG_PA_CL_UCP_0_X + i * 4], 4 * sizeof(float));
      plane += 4;
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    sc.ndc_scale[i] = viewport_info.ndc_scale[i];
    sc.ndc_offset[i] = viewport_info.ndc_offset[i];
  }
  if (hud_squeezed) {
    if (hud_widened_viewport) {
      // Host x = vp.x + (ndc + 1) / 2 * vp.w in the draw's own viewport; x' = a x + b in the
      // whole frame's (0, W): ndc' = (a vp.w / W) ndc + (2 a vp.x + a vp.w + 2 b) / W - 1.
      const float a = hud_map.a;
      const float vp_x = float(viewport_info.xy_offset[0]);
      const float vp_w = float(std::max(viewport_info.xy_extent[0], 1u));
      const float frame_w = float(raster_x.Host(1280));
      const float s = a * vp_w / frame_w;
      sc.ndc_scale[0] *= s;
      sc.ndc_offset[0] = sc.ndc_offset[0] * s + (2.0f * a * vp_x + a * vp_w + 2.0f * hud_offset) / frame_w - 1.0f;
    } else if (!hud_squeezed_by_viewport) {
      // Host x = vp.x + (ndc + 1) / 2 * vp.w; for x' = a x + b: ndc' = a ndc + (a - 1) +
      // 2 ((a - 1) vp.x + b) / vp.w (b in host pixels).
      const float a = hud_map.a;
      const float vp_x = float(viewport_info.xy_offset[0]);
      const float vp_w = float(std::max(viewport_info.xy_extent[0], 1u));
      sc.ndc_scale[0] *= a;
      sc.ndc_offset[0] = sc.ndc_offset[0] * a + (a - 1.0f) + 2.0f * ((a - 1.0f) * vp_x + hud_offset) / vp_w;
      if (!hud_map.rows_identity()) {
        // Rows: host y = vp.y + (1 - ndc) / 2 * vp.h (NDC y up); for y' = c y + D (D in host
        // rows): ndc' = c ndc + (1 - c) - 2 ((c - 1) vp.y + D) / vp.h.
        const float c = hud_map.c;
        const float vp_y = float(viewport_info.xy_offset[1]);
        const float vp_h = float(std::max(viewport_info.xy_extent[1], 1u));
        sc.ndc_scale[1] *= c;
        sc.ndc_offset[1] =
            sc.ndc_offset[1] * c + (1.0f - c) - 2.0f * ((c - 1.0f) * vp_y + hud_rows_offset) / vp_h;
      }
    }
    ++stats_.hud_squeezed;
  }
  if ((scene_taller_k != 1.0f || scene_unwiden_only) && scene_unwiden_for_test_ > 1.001f) {
    // The capture's camera, widened by a, drawn back at 16:9's width: its columns a as wide about
    // the centre (x' = a x + 640 (1 - a); what fell outside 16:9's view is cut by the viewport).
    const float a = scene_unwiden_for_test_;
    if (scene_taller_quarter) {
      sc.ndc_scale[0] *= a;
      sc.ndc_offset[0] *= a;
    } else {
      const float vp_x = float(viewport_info.xy_offset[0]);
      const float vp_w = float(std::max(viewport_info.xy_extent[0], 1u));
      const float b = 640.0f * (1.0f - a) * raster_x.value();
      sc.ndc_scale[0] *= a;
      sc.ndc_offset[0] = sc.ndc_offset[0] * a + (a - 1.0f) + 2.0f * ((a - 1.0f) * vp_x + b) / vp_w;
    }
  }
  if (scene_taller_k != 1.0f && scene_taller_quarter) {
    // About the quarter view's own centre: NDC rows scaled.
    sc.ndc_scale[1] *= scene_taller_k;
    sc.ndc_offset[1] *= scene_taller_k;
  } else if (scene_taller_k != 1.0f) {
    // y' = c y + d about the frame's middle row, as HudAnchorRows' rows (a tiling band's window
    // offset o: d + o (1 - c)); ndc' = c ndc + (1 - c) - 2 ((c - 1) vp.y + D) / vp.h.
    const float c = scene_taller_k;
    float window_y = 0.0f;
    if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
      window_y = float(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset);
    }
    const float d = (360.0f * (1.0f - c) + window_y * (1.0f - c)) * raster_y.value();
    const float vp_y = float(viewport_info.xy_offset[1]);
    const float vp_h = float(std::max(viewport_info.xy_extent[1], 1u));
    sc.ndc_scale[1] *= c;
    sc.ndc_offset[1] = sc.ndc_offset[1] * c + (1.0f - c) - 2.0f * ((c - 1.0f) * vp_y + d) / vp_h;
  }
  if (initiator.prim_type == xenos::PrimitiveType::kPointList) {
    const auto minmax = regs.Get<reg::PA_SU_POINT_MINMAX>();
    const auto size = regs.Get<reg::PA_SU_POINT_SIZE>();
    sc.point_vertex_diameter_min = float(minmax.min_size) * (2.0f / 16.0f);
    sc.point_vertex_diameter_max = float(minmax.max_size) * (2.0f / 16.0f);
    sc.point_constant_diameter[0] = float(size.width) * (2.0f / 16.0f);
    sc.point_constant_diameter[1] = float(size.height) * (2.0f / 16.0f);
    // Diameters in guest pixels, the extent in host pixels.
    sc.point_screen_diameter_to_ndc_radius[0] =
        raster_x.value() / std::max(viewport_info.xy_extent[0], 1u);
    sc.point_screen_diameter_to_ndc_radius[1] =
        raster_y.value() / std::max(viewport_info.xy_extent[1], 1u);
  } else if (draw_util::IsPrimitiveLine(regs)) {
    // Lines are widened in a geometry shader (DxbcGeometryShaderType::kLineList) to the guest's
    // width - PA_SU_LINE_CNTL bits 0-15, half the width in 12.4 fixed point like a point's size
    // (8 = 1 pixel, D3D's default) - in guest pixels, so host pixels times the resolution scale
    // (the sparks, 1 pixel at 1280x720, were 1 host pixel at any scale). A width of 0
    // is taken as 1 pixel.
    const uint32_t half_width = regs[XE_GPU_REG_PA_SU_LINE_CNTL] & 0xFFFF;
    const float width = half_width ? float(half_width) * (2.0f / 16.0f) : 1.0f;
    sc.point_constant_diameter[0] = width;
    sc.point_constant_diameter[1] = width;
    sc.point_screen_diameter_to_ndc_radius[0] =
        raster_x.value() / std::max(viewport_info.xy_extent[0], 1u);
    sc.point_screen_diameter_to_ndc_radius[1] =
        raster_y.value() / std::max(viewport_info.xy_extent[1], 1u);
    if (LineLog()) LogLineDraw(input, initiator.num_indices, half_width);
  }
  auto texture_constants = [&](uint32_t i) {
    sc.texture_swizzled_signs[i >> 2] |= uint32_t(textures_.swizzled_signs(i)) << ((i & 3) * 8);
    // Textures loaded at the scale (the translator scales their static offsets and weights).
    if (textures_.is_scaled(i)) sc.textures_resolution_scaled |= 1u << i;
  };
  if (DrawCpuOld() & 16) {
    for (uint32_t i = 0; i < 32; ++i) {
      if (used_texture_mask & (1u << i)) texture_constants(i);
    }
  } else {
    // The used fetch constants only, in the same ascending order.
    for (uint32_t used = used_texture_mask; used; used &= used - 1) {
      texture_constants(uint32_t(std::countr_zero(used)));
    }
  }
  // The draw's raster for its shaders (SDK patch 0184; Pipelines): the scale and its
  // reciprocal per axis as the translator wrote them as literals before - float(p) / float(q), and
  // 1 / that - and 1 on an axis that is not scaled up.
  {
    const Ratio rasters[2] = {draw_pipelines.raster_x(), draw_pipelines.raster_y()};
    for (uint32_t axis = 0; axis < 2; ++axis) {
      const float scale = rasters[axis].p > rasters[axis].q ? rasters[axis].value() : 1.0f;
      sc.draw_resolution_scale[axis] = scale;
      sc.draw_resolution_scale_inverse[axis] = 1.0f / scale;
      sc.draw_resolution_scale[2 + axis] = sc.draw_resolution_scale_inverse[2 + axis] = 1.0f;
    }
  }
  sc.sample_count_log2[0] = surface_info.msaa_samples >= xenos::MsaaSamples::k4X ? 1 : 0;
  sc.sample_count_log2[1] = surface_info.msaa_samples >= xenos::MsaaSamples::k2X ? 1 : 0;
  sc.alpha_test_reference = regs.Get<float>(XE_GPU_REG_RB_ALPHA_REF);
  sc.alpha_to_mask =
      color_control.alpha_to_mask_enable ? (color_control.value >> 24) | (1 << 8) : 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const auto color_info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[i]);
    int32_t exp_bias = color_info.color_exp_bias;
    if (color_info.color_format == xenos::ColorRenderTargetFormat::k_16_16 ||
        color_info.color_format == xenos::ColorRenderTargetFormat::k_16_16_16_16) {
      exp_bias -= 5;  // -32...32 stored as -1...1 (full range, bit-exact with the guest's EDRAM)
    }
    // 7e3 targets are float16 on the host: clamp outputs to the guest's range (SDK patch 25).
    if (color_info.color_format == xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
        color_info.color_format ==
            xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16) {
      sc.flags |= DxbcShaderTranslator::kSysFlag_ClampColor0To7e3 << i;
    }
    sc.color_exp_bias[i] = std::bit_cast<float>(int32_t(0x3F800000 + (exp_bias << 23)));
  }

  // Constant buffers.
  // Constant buffers in the upload ring (256-byte granularity; only the padding is zeroed). Null
  // when the ring's space cannot be waited for (a lost device or a failed recording worker):
  // constants_failed is set, and the draw is skipped below before anything draws.
  bool constants_failed = false;
  auto allocate_constants = [&](uint32_t size, gfx::GpuAddress* gpu) -> uint8_t* {
    const uint32_t aligned = std::max((size + 255u) & ~255u, 256u);
    uint8_t* out =
        AllocateUpload(aligned, gfx::kConstantBufferAlignment, gpu, nullptr);
    if (!out) {
      constants_failed = true;
      *gpu = 0;
      return nullptr;
    }
    std::memset(out + size, 0, aligned - size);
    return out;
  };
  auto constants_skip = [&] { return skip(device_.Removed() ? "device lost" : "upload failed"); };
  // A constant buffer with these bytes: the one the last draw bound when its bytes are the same
  // (in the open list), else a new one. Compared where the bytes are, against the cached copy of
  // the last ones (no copy first); on a difference the cached copy takes the new bytes
  // and the upload ring (write-combined memory) gets them in one sequential copy.
  auto upload_cached = [&](UploadedConstants& cached) {
    uint8_t* out = allocate_constants(uint32_t(cached.bytes.size()), &cached.gpu);
    if (out && !cached.bytes.empty()) std::memcpy(out, cached.bytes.data(), cached.bytes.size());
    return cached.gpu;
  };
  auto constants = [&](ConstantSlot slot, const void* data, uint32_t size) {
    UploadedConstants& cached = uploaded_constants_[slot];
    ++reuse_.constants_total;
    if (cached.gpu && cached.bytes.size() == size &&
        (!size || !CopyIfChanged(cached.bytes.data(), static_cast<const uint8_t*>(data), size))) {
      ++reuse_.constants;
      return cached.gpu;
    }
    // (A buffer of the same size that differed holds the new bytes already.)
    if (!cached.gpu || cached.bytes.size() != size) {
      cached.bytes.resize(size);
      if (size) std::memcpy(cached.bytes.data(), data, size);
    }
    return upload_cached(cached);
  };
  // The float constants a shader reads, packed in register order (the translator's layout); runs
  // of consecutive registers are compared and copied at once - from the first run that differs
  // from the cached copy on.
  auto float_constants = [&](ConstantSlot slot, const Shader::ConstantRegisterMap& map,
                             uint32_t base_register) {
    UploadedConstants& cached = uploaded_constants_[slot];
    ++reuse_.constants_total;
    uint32_t count = 0;
    for (uint32_t i = 0; i < 4; ++i) count += uint32_t(std::popcount(map.float_bitmap[i]));
    bool same = cached.gpu && cached.bytes.size() == size_t(count) * 16;
    if (!same) cached.bytes.resize(size_t(count) * 16);
    uint8_t* out = cached.bytes.data();
    for (uint32_t i = 0; i < 4; ++i) {
      uint64_t bits = map.float_bitmap[i];
      while (bits) {
        const uint32_t first = uint32_t(std::countr_zero(bits));
        const uint32_t run = uint32_t(std::countr_one(bits >> first));
        const uint32_t* source = &regs[base_register + (i << 8) + (first << 2)];
        if (same) {
          same = !CopyIfChanged(out, reinterpret_cast<const uint8_t*>(source), size_t(run) * 16);
        } else {
          std::memcpy(out, source, size_t(run) * 16);
        }
        out += size_t(run) * 16;
        bits = run + first >= 64 ? 0 : bits & (~uint64_t(0) << (first + run));
      }
    }
    if (constants_digest_on_) {
      // The constants this shader reads, as uploaded (FM4_DEBUG_DRAW_DIGEST).
      uint64_t h = constants_digest_ ^ (uint64_t(slot) << 56) ^ count;
      for (size_t k = 0; k + 8 <= cached.bytes.size(); k += 8) {
        uint64_t w;
        std::memcpy(&w, cached.bytes.data() + k, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
      }
      constants_digest_ = h;
    }
    if (same) {
      ++reuse_.constants;
      return cached.gpu;
    }
    return upload_cached(cached);
  };
  // Root arguments: set unless the list has them bound already.
  auto set_cbv = [&](uint32_t parameter, gfx::GpuAddress gpu) {
    if (bound_.root[parameter] == gpu) {
      ++reuse_.root_arguments_skipped;
      return;
    }
    list_->SetGraphicsRootConstantBufferView(parameter, gpu);
    bound_.root[parameter] = gpu;
  };
  auto set_table = [&](uint32_t parameter, gfx::GpuDescriptor gpu) {
    if (bound_.root[parameter] == gpu.ptr) {
      ++reuse_.root_arguments_skipped;
      return;
    }
    list_->SetGraphicsRootDescriptorTable(parameter, gpu);
    bound_.root[parameter] = gpu.ptr;
  };
  if (bound_.root_signature == dp.root_signature) {
    ++reuse_.root_signature;
  } else {
    // Another root signature: every root argument has to be set again. The clip correction is off
    // (the scene's draws and the wheel copies set their own below).
    list_->SetGraphicsRootSignature(dp.root_signature);
    list_->SetGraphicsRootConstantBufferView(kRootClipCorrection,
                                             clip_correction_zeros_address_);
    bound_.root_signature = dp.root_signature;
    bound_.root.fill(0);
    bound_.jitter_generation = 0;
  }
  // The draw described for the upscaler (its camera, the draws' motion) and the real-wheel blur.



  const bool describe = upscale_active() || real_wheels_;

  exec::DescribedDraw described;
  if (describe) {
    const Shader::ConstantRegisterMap& map = vs.constant_register_map();
    described = exec::DescribeDraw(&regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X],
                                   map.float_bitmap, map.float_dynamic_addressing);
    described.screen_space = regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt != 0;
    described.depth_test = regs.Get<reg::RB_DEPTHCONTROL>().z_enable != 0;
    described.depth_base = regs.Get<reg::RB_DEPTH_INFO>().depth_base;
    described.viewport_area = raster_x.Guest(viewport_info.xy_extent[0]) *
                              raster_y.Guest(viewport_info.xy_extent[1]);  // guest pixels
    described.buffer = input.buffer;
    described.index = uint32_t(input.index);
    described.vertex_shader = input.vertex_shader.hash;
    described.pixel_shader = input.pixel_shader.hash;
  }
  // The real-wheel blur: a spinning rim's spokes become turned copies (wheel_passes.cpp), or the
  // draw goes on as the game made it.
  const bool wheel_candidate = real_wheels_ && !input.wheel &&
                               described.family == exec::DescribedDraw::kCar &&
                               exec::WheelBlurVertexShader(described.vertex_shader) &&
                               exec::WheelBlurPixelShader(described.pixel_shader);
  if (wheel_candidate) {
    WheelDrawContext context;
    context.viewport_info = &viewport_info;
    context.viewport = viewport;
    context.scissor = scissor_rect;
    context.scene_draw = scene_draw;
    context.rtv_count = rtv_count;
    for (size_t k = 0; k < binding_count; ++k) {
      if (slots[k] == 0) context.color = targets[k];
      if (slots[k] == 4) context.depth = targets[k];
    }
    if (TryWheelBlur(input, described, context)) {
      clock.Mark(kPhaseSubmit);
      return nullptr;
    }
  }
  // The scene's jitter in the clip correction, and a motion vector variant's motion matrix (zeros:
  // no data, the camera's filled in); the frame's other draws none. NDC per pixel of the viewport
  // (the scene's render size).
  // How a blur copy's correction is completed, for the pass's next copies (RepeatWheelCopy).
  WheelRepeat repeat;
  if (scene_draw) {
    ClipCorrection c =
        upscale_->JitterCorrection(viewport_info.xy_extent[0], viewport_info.xy_extent[1]);
    // Noted for fpk's FPK_UPSCALE_REPORT.
    described.upscale_scene = true;
    described.upscale_motion = dp.motion;
    if (input.wheel) {
      // A real-wheel blur copy: its own correction, jittered as the scene's draws are, and in the
      // layer pass the wheel's motion after its turn back.
      const ClipCorrection jitter = c;
      repeat.scene = true;
      repeat.motion = dp.motion;
      repeat.jitter = jitter;
      c = input.wheel->correction;
      std::memcpy(c.jitter, jitter.jitter, sizeof(c.jitter));
      if (dp.motion) {
        std::memcpy(c.motion, input.wheel->motion, sizeof(c.motion));
        std::memcpy(c.motion_scale, jitter.motion_scale, sizeof(c.motion_scale));
      }
    }
    auto bind = [&] {
      gfx::GpuAddress gpu = 0;
      uint8_t* out = allocate_constants(sizeof(c), &gpu);
      if (!out) return;
      std::memcpy(out, &c, sizeof(c));
      list_->SetGraphicsRootConstantBufferView(kRootClipCorrection, gpu);
    };
    if (dp.motion) {
      if (!input.wheel) upscale_->DrawMotion(described, c.motion);
      bind();
      bound_.jitter_generation = UINT64_MAX;  // this draw's own
    } else if (input.wheel) {
      bind();
      bound_.jitter_generation = UINT64_MAX;
    } else if (bound_.jitter_generation != jitter_generation_) {
      bind();
      bound_.jitter_generation = jitter_generation_;
    }
  } else if (input.wheel) {
    // A real-wheel blur copy's correction; jittered when the scene's draws are, though it writes
    // only depth (the depth pass).
    ClipCorrection c = input.wheel->correction;
    if (input.wheel->jitter && upscale_ && upscale_->active()) {
      const ClipCorrection jitter =
          upscale_->JitterCorrection(viewport_info.xy_extent[0], viewport_info.xy_extent[1]);
      std::memcpy(c.jitter, jitter.jitter, sizeof(c.jitter));
      described.upscale_scene = true;
      repeat.jittered = true;
      repeat.jitter = jitter;
    }
    gfx::GpuAddress gpu = 0;
    if (uint8_t* out = allocate_constants(sizeof(ClipCorrection), &gpu)) {
      std::memcpy(out, &c, sizeof(ClipCorrection));
      list_->SetGraphicsRootConstantBufferView(kRootClipCorrection, gpu);
    }
    bound_.jitter_generation = UINT64_MAX;
  } else if (bound_.jitter_generation != 0) {
    list_->SetGraphicsRootConstantBufferView(kRootClipCorrection,
                                             clip_correction_zeros_address_);
    bound_.jitter_generation = 0;
  }
  if (bound_.pipeline == dp.pipeline) {
    ++reuse_.pipeline;
  } else {
    list_->SetPipelineState(dp.pipeline);
    bound_.pipeline = dp.pipeline;
  }
  set_cbv(kRootSystemConstants, constants(kCbSystem, &sc, sizeof(sc)));
  set_cbv(kRootFloatConstantsVertex,
          float_constants(kCbFloatVertex, vs.constant_register_map(), XE_GPU_REG_SHADER_CONSTANT_000_X));
  set_cbv(kRootFloatConstantsPixel,
          ps ? float_constants(kCbFloatPixel, ps->constant_register_map(),
                               XE_GPU_REG_SHADER_CONSTANT_256_X)
             : constants(kCbFloatPixel, nullptr, 0));
  set_cbv(kRootBoolLoopConstants, constants(kCbBoolLoop, &regs[XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031],
                                            (8 + 32) * sizeof(uint32_t)));
  // A draw at the scene's raster below the scale (set_scene_raster): its pixel shader's
  // computed-LOD texture fetches biased by scene_lod_bias_ (fetch constant dword 4 bits 12-21, signed
  // 1/32s: the translator adds it to the LOD). Fetch constants a fetch with an explicit LOD or the
  // vertex shader also reads keep theirs.
  const uint32_t* fetch_constants = &regs[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0];
  if (draw_raster_x && scene_lod_bias_ && ps) {
    uint32_t computed = 0, other = 0;
    for (const Shader::TextureBinding& binding : ps->texture_bindings()) {
      (binding.fetch_instr.attributes.use_computed_lod ? computed : other) |= 1u << binding.fetch_constant;
    }
    for (const Shader::TextureBinding& binding : vs.texture_bindings()) other |= 1u << binding.fetch_constant;
    if (const uint32_t biased = computed & ~other) {
      std::memcpy(scene_fetch_constants_.data(), fetch_constants, sizeof(scene_fetch_constants_));
      for (uint32_t bits = biased; bits; bits &= bits - 1) {
        uint32_t& word = scene_fetch_constants_[uint32_t(std::countr_zero(bits)) * 6 + 4];
        const int32_t bias = std::clamp(int32_t(word << 10) >> 22, -512, 511);
        const int32_t sharper = std::clamp(bias + scene_lod_bias_, -512, 511);
        word = (word & ~(0x3FFu << 12)) | ((uint32_t(sharper) & 0x3FFu) << 12);
      }
      fetch_constants = scene_fetch_constants_.data();
    }
  }
  set_cbv(kRootFetchConstants, constants(kCbFetch, fetch_constants, 32 * 6 * 4));
  if (constants_failed) return constants_skip();
  clock.Mark(kPhaseState);

  // Descriptors: shared memory (the reserved raw SRV + null UAV), then the texture and sampler
  // tables in the root signature's order.
  set_table(kRootSharedMemory, view_gpu_);
  uint32_t parameter = kRootBaseCount;
  uint32_t stage = 0;  // 0 pixel, 1 vertex
  for (const DxbcShader* shader : {ps, static_cast<const DxbcShader*>(&vs)}) {
    const uint32_t s = stage++;
    if (!shader) continue;
    const auto& texture_bindings = shader->GetTextureBindingsAfterTranslation();
    if (!texture_bindings.empty()) {
      // The views' sources; the last table of this stage when they are the same.
      const size_t count = texture_bindings.size();
      SrvTable& table = srv_tables_[s];
      srv_sources_.resize(count);
      bool same = table.gpu.ptr && table.sources.size() == count;
      for (size_t i = 0; i < count; ++i) {
        srv_sources_[i] = textures_.SrvSource(texture_bindings, i);
        if (wide_art >= 0 &&
            (hud_squeeze_ > 1.001f || wide_art_->kind(wide_art) == WideArtKind::kReplacement) &&
            texture_bindings[i].fetch_constant == 0 && !texture_bindings[i].is_signed) {
          // The wide version, cropped to this frame's shape and viewed as the original is (a
          // replacement whole, in any frame).
          Textures::BoundTextureInfo original;
          if (textures_.BoundTexture(0, &original)) {
            // (A taller frame's 2D layer is 16:9's: its art too.)
            const gfx::CpuDescriptor wide = wide_art_->Srv(
                wide_art, 16.0f / 9.0f * std::max(hud_squeeze_, 1.0f), original.format,
                original.mapping);
            if (wide.ptr) srv_sources_[i] = wide;
            // A crop given up: its texture released with the next submission, and the tables
            // made before not reused (a view's place may hold another crop now).
            if (wide_art_->TakeRetired(&releases_)) {
              for (SrvTable& t : srv_tables_) t.gpu = {};
              same = false;
            }
          }
        }
        same = same && table.sources[i].ptr == srv_sources_[i].ptr;
      }
      ++reuse_.srv_tables_total;
      if (same) {
        ++reuse_.srv_tables;
      } else {
        const DescriptorRange range = AllocateViews(uint32_t(count));
        // One range of `count` views, each from a source of its own.
        device_.CopyDescriptors(range.cpu, uint32_t(count), uint32_t(count), srv_sources_.data(),
                                nullptr, gfx::DescriptorHeapType::kViews);
        table.sources.swap(srv_sources_);
        table.gpu = range.gpu;
      }
      set_table(parameter++, table.gpu);
    }
    const auto& sampler_bindings = shader->GetSamplerBindingsAfterTranslation();
    if (!sampler_bindings.empty()) {
      // The descriptions are made only when the table is (32 of them built for
      // each stage of every draw were 3.3 % of the command thread on the PC; FM4_DEBUG_DRAW_CPU_OLD
      // bit 2: before the test, as before).
      std::optional<std::array<gfx::SamplerDesc, 32>> descs;
      if (DrawCpuOld() & 2) descs.emplace();
      const uint32_t count = uint32_t(std::min<size_t>(sampler_bindings.size(), 32));
      // The samplers are built from the bindings, their fetch constants, the anisotropy setting
      // and the HUD clamp: the last table of this stage when all of these are the same.
      SamplerTableUse& use = sampler_uses_[s];
      bool same = use.gpu.ptr && use.clamp == hud_clamp_textures &&
                  use.anisotropy == textures_.anisotropy() && use.bindings.size() == count &&
                  std::memcmp(use.bindings.data(), sampler_bindings.data(),
                              count * sizeof(sampler_bindings[0])) == 0;
      for (uint32_t i = 0; i < count && same; ++i) {
        same = std::memcmp(&use.fetch_dwords[i * 6],
                           &regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 +
                                        sampler_bindings[i].fetch_constant * 6],
                           6 * sizeof(uint32_t)) == 0;
      }
      ++reuse_.sampler_tables_total;
      if (same) {
        ++reuse_.sampler_tables;
        textures_.CountReusedSamplers(use.stats);
      } else {
        const Textures::SamplerStats before = textures_.sampler_stats();
        if (!descs) descs.emplace();
        for (uint32_t i = 0; i < count; ++i) {
          (*descs)[i] = textures_.SamplerDesc(regs, sampler_bindings[i]);
          if (hud_clamp_textures) {
            (*descs)[i].address_u = (*descs)[i].address_v = gfx::kAddressClamp;
          }
        }
        const Textures::SamplerStats& after = textures_.sampler_stats();
        use.stats.bindings = after.bindings - before.bindings;
        for (size_t i = 0; i < std::size(after.requested); ++i) {
          use.stats.requested[i] = after.requested[i] - before.requested[i];
        }
        use.stats.mipmapped_linear = after.mipmapped_linear - before.mipmapped_linear;
        use.stats.raised = after.raised - before.raised;
        use.bindings.assign(sampler_bindings.begin(), sampler_bindings.begin() + count);
        use.fetch_dwords.resize(size_t(count) * 6);
        for (uint32_t i = 0; i < count; ++i) {
          std::memcpy(&use.fetch_dwords[i * 6],
                      &regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 +
                                   sampler_bindings[i].fetch_constant * 6],
                      6 * sizeof(uint32_t));
        }
        use.anisotropy = textures_.anisotropy();
        use.clamp = hud_clamp_textures;
        use.gpu = SamplerTableFor(descs->data(), count);
      }
      set_table(parameter++, use.gpu);
    }
  }
  clock.Mark(kPhaseDescriptors);

  // Draw: guest indices straight from the shared memory (the vertex shader undoes the endian
  // swap), or auto-indexed. A draw conditional on an answered viz query is predicated on it (the
  // GPU skips it when the query found nothing visible).
  const uint32_t viz_id = input.viz_query_condition & 63;
  const bool predicated = (input.viz_query_condition & 0x100) && ((viz_answered_ >> viz_id) & 1);
  // HDR output (hdr_passes.cpp): a draw into the render target of this frame's tone-map draw after
  // it - the 2D layer: HUD, menus, panels, fades, text - is drawn first into the target's shadow
  // (cleared to a marker there), with the same state but its depth and stencil read only, so the
  // shadow ends up changed exactly where the 2D layer changed the frame, whatever the scene under
  // it. A draw that writes no colour changes nothing, and the next band's tone-map draw is not
  // part of it; one that cannot be drawn so (inside a game's occlusion query, whose samples it
  // would count; with other colour targets bound; into another render target over the band's
  // EDRAM) leaves the coverage unknown if a resolve of the target follows - the frame in SDR.
  gfx::Pipeline* hdr_shadow_pipeline = nullptr;
  if (hdr_cover_.target && input.vertex_shader.hash != kToneMapVertexShader) {
    const Edram::RenderTarget& cover = *hdr_cover_.target;
    const uint32_t color_mask = regs.Get<reg::RB_COLOR_MASK>().value;
    bool tracked = false, aliased = false, others = false;
    for (size_t k = 0; k < binding_count; ++k) {
      const Edram::RenderTarget& rt = *targets[k];
      if (slots[k] == 0 && &rt == &cover) {
        tracked = (color_mask & 0xF) != 0;
        continue;
      }
      if (slots[k] != 4) others = others || ((color_mask >> (4 * slots[k])) & 0xF) != 0;
      // Its EDRAM tiles (up to the draw's rows) against the band's (the EDRAM wraps at 2048).
      const uint32_t tile_rows = rt.samples_log2 ? 8 : 16;
      const uint32_t first = rt.base, end = rt.base + rt.pitch_tiles * ((rows + tile_rows - 1) / tile_rows);
      for (const int32_t wrap : {-2048, 0, 2048}) {
        const int64_t a = int64_t(first) + wrap, b = int64_t(end) + wrap;
        aliased = aliased || (a < int64_t(hdr_cover_.edram_end) && b > int64_t(cover.base));
      }
    }
    if (aliased) {
      HdrCoverageLost(input, "a render target over the 2D layer's EDRAM");
    } else if (tracked && (others || dp.motion || rtv_count != 1)) {
      HdrCoverageLost(input, "other colour targets bound");
    } else if (tracked && guest_queries_open_) {
      HdrCoverageLost(input, "inside a game occlusion query");
    } else if (tracked) {
      hdr_shadow_pipeline =
          draw_pipelines.Prepare(input.vertex_shader, input.pixel_shader, regs, false, true).pipeline;
      if (hdr_shadow_pipeline) {
        ++hdr_cover_.draws;
      } else {
        HdrCoverageLost(input, "no pipeline");
      }
    }
  }
  // HDR output, the sun flare (hdr_passes.cpp RecordSunFlare): its draw into a 1280-wide
  // scene target goes first into the flare's shadow (cleared to black), so its own light is known
  // where the tone-map pass keeps it to what SDR shows. Not inside a game occlusion query (it would
  // count), not beside the coverage shadow (a 2D layer's draw is never the flare).
  gfx::Pipeline* flare_pipeline = nullptr;
  int32_t flare_rect[4] = {}, flare_offset[2] = {};
  if (hdr_.enabled && input.vertex_shader.hash == kSunFlareVertexShader &&
      input.pixel_shader.hash == kSunFlarePixelShader && !hdr_shadow_pipeline && !guest_queries_open_ &&
      rtv_count == 1 && pitch == 1280 && !dp.motion) {
    Edram::RenderTarget* color0 = nullptr;
    for (size_t k = 0; k < binding_count; ++k) {
      if (slots[k] == 0) color0 = targets[k];
    }
    if (color0 && !color0->depth && PrepareSunFlareShadow(*color0)) {
      flare_pipeline =
          draw_pipelines.Prepare(input.vertex_shader, input.pixel_shader, regs, false, true).pipeline;
      int32_t offset_x = 0, offset_y = 0;
      if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
        const auto window = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
        offset_x = window.window_x_offset;
        offset_y = window.window_y_offset;
      }
      const Ratio rx = color0->raster_x, ry = color0->raster_y;
      flare_rect[0] = std::max(rx.HostSigned(int32_t(scissor.offset[0])), 0);
      flare_rect[1] = std::max(ry.HostSigned(int32_t(scissor.offset[1])), 0);
      flare_rect[2] = std::min(rx.HostSigned(int32_t(scissor.offset[0] + scissor.extent[0])), int32_t(color0->host_width));
      flare_rect[3] = std::min(ry.HostSigned(int32_t(scissor.offset[1] + scissor.extent[1])), int32_t(color0->host_height));
      flare_offset[0] = rx.HostSigned(offset_x);
      flare_offset[1] = ry.HostSigned(offset_y);
    }
  }
  auto draw_call = [&](auto&& issue) {
    if (flare_pipeline) {
      list_->SetPipelineState(flare_pipeline);
      list_->OMSetRenderTargets(1, &sun_flare_.shadow.rtv, false, dsv);
      issue();
      list_->OMSetRenderTargets(rtv_count, rtvs, false, dsv);
      list_->SetPipelineState(dp.pipeline);
    }
    if (predicated) {
      Transition(viz_results_.get(), viz_results_state_, gfx::ResourceState::kPredication);
      list_->SetPredication(viz_results_.get(), viz_id * sizeof(uint64_t),
                            gfx::PredicationOp::kEqualZero);
      ++stats_.viz_predicated;
    }
    // Described for the upscaler's camera (its main view) and the objects' motion.
    if (describe) frame_draws_.push_back(std::move(described));
    if (hdr_shadow_pipeline) {
      // The shadow's draw first, with the guest draw's root constants.
      list_->SetPipelineState(hdr_shadow_pipeline);
      list_->OMSetRenderTargets(1, &hdr_cover_.shadow->rtv, false, dsv);
      issue();
      list_->OMSetRenderTargets(rtv_count, rtvs, false, dsv);
      list_->SetPipelineState(dp.pipeline);
    }
    issue();
    if (predicated) list_->SetPredication(nullptr, 0, gfx::PredicationOp::kEqualZero);
  };
  if (bound_.topology != dp.topology) {
    list_->IASetPrimitiveTopology(dp.topology);
    bound_.topology = dp.topology;
  }
  auto set_index_buffer = [&](const gfx::IndexBufferView& ibv) {
    if (bound_.index_buffer.address == ibv.address &&
        bound_.index_buffer.size == ibv.size && bound_.index_buffer.format == ibv.format) {
      ++reuse_.index_buffer;
      return;
    }
    list_->IASetIndexBuffer(&ibv);
    bound_.index_buffer = ibv;
  };
  if (loop && !indexed) {
    repeat.count = vertex_count + 1;
    draw_call([&] { list_->DrawInstanced(vertex_count + 1, 1, 0, 0); });
    ++stats_.converted_draws;
  } else if (dp.needs_index_conversion) {
    // Guest indices (in guest byte order, which the vertex shader swaps) or, auto-indexed, 0...n-1.
    const bool index32 = indexed ? initiator.index_size == xenos::IndexFormat::kInt32
                                 : vertex_count > 0xFFFF;
    const uint32_t index_bytes = index32 ? 4 : 2;
    const uint8_t* indices = nullptr;





    if (indexed) {

      const uint32_t index_base = regs[XE_GPU_REG_VGT_DMA_BASE] & ~uint32_t(index32 ? 3 : 1);
      const ir::MemoryRef* index_ref = nullptr;
      indices = FindBytes(input, ir::MemoryKind::kIndexBuffer, 0, &index_ref);
      if (!indices || index_ref->address != index_base ||
          index_ref->length < uint64_t(vertex_count) * index_bytes) {
        return skip("index buffer not recorded");
      }
    }
    // Primitive reset splits the stream into several fans / loops (compared in guest byte order;
    // 16-bit indices only match a reset index that fits them).
    exec::IndexConversion conversion;
    conversion.fan = fan;
    conversion.index32 = index32;
    const uint32_t reset_index = regs.Get<reg::VGT_MULTI_PRIM_IB_RESET_INDX>().reset_indx;
    conversion.split = indexed && regs.Get<reg::PA_SU_SC_MODE_CNTL>().multi_prim_ib_ena &&
                       (index32 || reset_index <= 0xFFFF);
    conversion.reset_value =
        xenos::GpuSwap(reset_index, index_endian) & (index32 ? ~0u : 0xFFFFu);
    conversion.reset_mask =
        index32 ? xenos::GpuSwap(xenos::kVertexIndexMask, index_endian) : 0xFFFFu;
    if (index32) conversion.reset_value &= conversion.reset_mask;

    gfx::GpuAddress gpu;
    uint8_t* out = AllocateUpload(uint64_t(exec::ConvertedIndexCapacity(vertex_count)) * index_bytes,
                                  16, &gpu, nullptr);
    if (!out) return skip("upload failed");
    const uint32_t host_count = exec::ConvertIndices(conversion, indices, vertex_count, out);
    if (!host_count) return skip("no vertices");
    gfx::IndexBufferView ibv;
    ibv.address = gpu;
    ibv.size = host_count * index_bytes;
    ibv.format = index32 ? gfx::Format::kR32Uint : gfx::Format::kR16Uint;
    set_index_buffer(ibv);
    repeat.indexed = true;
    repeat.count = host_count;
    draw_call([&] { list_->DrawIndexedInstanced(host_count, 1, 0, 0, 0); });
    ++stats_.converted_draws;
  } else if (indexed) {
    const bool index32 = initiator.index_size == xenos::IndexFormat::kInt32;
    const uint32_t index_bytes = index32 ? 4 : 2;
    const uint32_t index_base = regs[XE_GPU_REG_VGT_DMA_BASE] & ~uint32_t(index32 ? 3 : 1);
    const uint32_t size = vertex_count * index_bytes;
    if (uint64_t(index_base) + size > kSharedMemorySize) return skip("index buffer range");
    // Straight from the shared memory: all of it is one index buffer per index size, and the draw
    // starts at the guest's index base (the view stays bound from draw to draw).
    gfx::IndexBufferView ibv;
    ibv.address = shared_memory_address_;
    ibv.size = uint32_t(kSharedMemorySize);
    ibv.format = index32 ? gfx::Format::kR32Uint : gfx::Format::kR16Uint;
    uint32_t first_index = index_base / index_bytes;













    if (rewrite_reset) {
      // A copy of the recorded indices with the guest's reset index replaced by all ones.
      const ir::MemoryRef* index_ref = nullptr;
      const uint8_t* indices = FindBytes(input, ir::MemoryKind::kIndexBuffer, 0, &index_ref);
      if (!indices || index_ref->address != index_base || index_ref->length < size) {
        return skip("index buffer not recorded");
      }

      gfx::GpuAddress gpu;
      uint8_t* out = AllocateUpload(size, 16, &gpu, nullptr);
      if (!out) return skip("upload failed");
      if (rewrite_reset) {
        exec::RewriteResetIndices(indices, out, vertex_count, index32, reset_guest, reset_mask_guest);
        ++stats_.reset_rewrites;
      } else {
        std::memcpy(out, indices, size);
      }
      ibv.address = gpu;
      ibv.size = size;
      first_index = 0;
    }
    set_index_buffer(ibv);
    repeat.indexed = true;
    repeat.count = vertex_count;
    repeat.first_index = first_index;
    draw_call([&] { list_->DrawIndexedInstanced(vertex_count, 1, first_index, 0, 0); });
  } else {
    repeat.count = vertex_count;
    draw_call([&] { list_->DrawInstanced(vertex_count, 1, 0, 0); });
  }
  ++stats_.draws;
  if (flare_pipeline) RecordSunFlare(flare_rect, flare_offset);
  if (input.wheel && !predicated && !hdr_shadow_pipeline) {
    repeat.valid = true;
    repeat.pass = input.wheel;
    repeat.regs = input.regs;
    repeat.epoch = StateEpoch();
    repeat.described = describe;
    if (describe) repeat.draw = frame_draws_.back();
    wheel_repeat_ = std::move(repeat);
  }
  // HDR output (hdr_passes.cpp): a tone-map draw gets its HDR counterpart, which reads
  // the draw's colour render target.
  // (Not for the black copies beside a loading frame's composite: LoadingSceneComposite.)
  // Frame generation reads the tone-map pass's `reference` in SDR too.
  if ((hdr_.enabled || note_tonemap_ || framegen_) &&
      input.vertex_shader.hash == kToneMapVertexShader && !loading_scene_side_) {
    Edram::RenderTarget* color0 = nullptr;
    for (size_t k = 0; k < binding_count; ++k) {
      if (slots[k] == 0) color0 = targets[k];
    }
    for (const ToneMapShader& shader : kToneMapShaders) {
      if (shader.pixel_shader == input.pixel_shader.hash) {
        if (color0 && note_tonemap_ && !tonemap_inputs_.valid) {
          NoteToneMapInputs(input, vs, shader, *color0);
        }
        if (color0 && (hdr_.enabled || framegen_)) RecordHdrToneMap(input, vs, shader, *color0);
        break;
      }
    }
  }
  // The scene held while the game changes a menu's room (scene_hold.cpp): over the
  // tone-map draw's composite, before the 2D layer (and after its HDR counterpart, which it covers
  // too).
  if (input.vertex_shader.hash == kToneMapVertexShader && !loading_scene_side_ && !input.wheel) {
    Edram::RenderTarget* color0 = nullptr;
    for (size_t k = 0; k < binding_count; ++k) {
      if (slots[k] == 0) color0 = targets[k];
    }
    if (color0) SceneHoldAtToneMap(input, *color0);
  }
  // A plain draw: the next draw with the same registers may repeat it (RepeatDraw). Plain = no
  // per-draw decision below Prepare can come out otherwise for a draw that differs only in its
  // index range and count: no HUD layout or its relatives, no clear rectangle (its overwrite), no
  // REAL WHEELS candidate, no upscaler (jitter, motion, mask), no HDR coverage, no viz query, no
  // index conversion, no rectangle list (a clear's), rows not estimated from its vertices, no test
  // aid.
  if (&input == top_input_ && DrawRepeatMode() == RepeatMode::kOn && !input.wheel &&



      !input.mask_target && !hud && !dealer_mapped && !hud_squeezed && wide_art < 0 && !rect &&
      !wheel_candidate && !upscale_active() && !scene_draw && !dp.motion && !hdr_cover_.target &&
      !hdr_shadow_pipeline && !flare_pipeline && !predicated && !input.viz_query_condition &&
      !dp.needs_index_conversion && !rows_estimated && !debug_verify_ && !edram_.trace() &&
      initiator.prim_type != xenos::PrimitiveType::kRectangleList &&
      !dealer_copy_draw_ && !loading_scene_side_ && !DrawOnlyBlack() && !DrawOnlyActive() &&
      input.vertex_shader.hash != kToneMapVertexShader &&
      input.vertex_shader.hash != kSceneCompositeShader &&
      input.vertex_shader.hash != kPopupBlurShader &&
      input.pixel_shader.hash != exec::kGameMotionBlurPixelShader &&
      input.pixel_shader.hash != exec::kRoadBlurPixelShader) {
    DrawRepeat& r = draw_repeat_;
    r.valid = true;
    r.serial = draw_serial_;
    r.regs = input.regs;
    r.vertex_shader = input.vertex_shader.hash;
    r.pixel_shader = input.pixel_shader.hash;
    r.epoch = StateEpoch();
    r.fence = fence_value_;
    r.ownership = edram_.ownership_epoch();
    r.scaled_invalidations = scaled_resolves_.invalidations();
    r.initiator_low = initiator.value & 0xFFFF;
    r.dma_swap = uint32_t(dma_size.swap_mode);
    r.memory.clear();
    for (uint32_t i = 0; i < input.memory_count; ++i) {
      if (input.memory[i].kind != ir::MemoryKind::kIndexBuffer) r.memory.push_back(input.memory[i]);
    }
    r.rewrite_reset = rewrite_reset;
    r.reset_guest = reset_guest;
    r.reset_mask_guest = reset_mask_guest;
    r.index_endian = index_endian;
    r.sample_area = sample_area;
    r.sample_msaa = sample_msaa;
    r.pass = list_->pass();
    r.described = describe;
    if (describe) r.draw = frame_draws_.back();
  }
  clock.Mark(kPhaseSubmit);
  return nullptr;
}

const char* Executor::RepeatDraw(const DrawInput& input, bool* taken) {
  *taken = false;
  const DrawRepeat& r = draw_repeat_;
  const RegisterFile& regs = *input.regs;



  const bool describe = upscale_active() || real_wheels_;

  if (r.serial + 1 != draw_serial_ || r.regs != input.regs || !list_open_ ||
      r.vertex_shader != input.vertex_shader.hash || r.pixel_shader != input.pixel_shader.hash ||
      input.viz_query_condition || r.epoch != StateEpoch() || r.fence != fence_value_ ||
      r.ownership != edram_.ownership_epoch() ||
      r.scaled_invalidations != scaled_resolves_.invalidations() || upscale_active() ||
      hdr_cover_.target || r.described != describe) {
    return nullptr;
  }
  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  const auto dma_size = regs.Get<reg::VGT_DMA_SIZE>();
  if ((initiator.value & 0xFFFF) != r.initiator_low || uint32_t(dma_size.swap_mode) != r.dma_swap) {
    return nullptr;
  }
  // The same memory versions but the index buffer's (textures, vertices, everything bound stays).
  size_t k = 0;
  for (uint32_t i = 0; i < input.memory_count; ++i) {
    if (input.memory[i].kind == ir::MemoryKind::kIndexBuffer) continue;
    if (k >= r.memory.size() || !(input.memory[i] == r.memory[k])) return nullptr;
    ++k;
  }
  if (k != r.memory.size()) return nullptr;
  const bool indexed = initiator.source_select == xenos::SourceSelect::kDMA;
  uint32_t vertex_count = initiator.num_indices;
  if (indexed) vertex_count = std::min(vertex_count, uint32_t(dma_size.num_words));
  if (!vertex_count) return nullptr;  // the full way says why
  uint64_t upload_need = (2 << 20) + (indexed ? uint64_t(vertex_count) * 4 : 0);
  for (uint32_t i = 0; i < input.memory_count; ++i) upload_need += input.memory[i].length + 16;
  if (upload_need > kUploadSize / 4) return nullptr;
  PhaseClock clock(stats_.phase_ns);
  // A submission now would leave nothing bound: then the full way.
  if (!ReserveRoom(upload_need, 512) || !list_open_ || r.fence != fence_value_) return nullptr;
  clock.Skip();
  auto skip = [this, taken](const char* reason) {
    *taken = true;
    ++stats_.skipped[reason];
    return reason;
  };
  wheel_repeat_.valid = false;
  std::array<Textures::Versions, 32> texture_versions{};
  list_->SetPass(GpuPass::kUpload);
  if (!UploadMemory(input, &texture_versions)) return skip("upload failed");
  TransitionSharedMemory(kSharedMemoryRead);
  clock.Mark(kPhaseUpload);
  // The upload left every texture's scaled bytes and the bound state as they were: else the full
  // way (the memory is in place now).
  if (r.scaled_invalidations != scaled_resolves_.invalidations() || r.epoch != StateEpoch()) {
    return nullptr;
  }
  list_->SetPass(r.pass);
  if (sample_segment_open_) {
    sample_segment_area_[sample_segments_ended_ % kSampleSlots] = r.sample_area;
    sample_segment_msaa_[sample_segments_ended_ % kSampleSlots] = r.sample_msaa;
  }
  // Described for the upscaler's camera and REAL WHEELS as the draw it repeats, with its own place.
  auto describe_draw = [&] {
    if (!describe) return;
    exec::DescribedDraw described = r.draw;
    described.buffer = input.buffer;
    described.index = uint32_t(input.index);
    frame_draws_.push_back(std::move(described));
  };
  if (indexed) {
    const bool index32 = initiator.index_size == xenos::IndexFormat::kInt32;
    const uint32_t index_bytes = index32 ? 4 : 2;
    const uint32_t index_base = regs[XE_GPU_REG_VGT_DMA_BASE] & ~uint32_t(index32 ? 3 : 1);
    const uint32_t size = vertex_count * index_bytes;
    if (uint64_t(index_base) + size > kSharedMemorySize) return skip("index buffer range");
    gfx::IndexBufferView ibv;
    ibv.address = shared_memory_address_;
    ibv.size = uint32_t(kSharedMemorySize);
    ibv.format = index32 ? gfx::Format::kR32Uint : gfx::Format::kR16Uint;
    uint32_t first_index = index_base / index_bytes;
    if (r.rewrite_reset) {
      const ir::MemoryRef* index_ref = nullptr;
      const uint8_t* indices = FindBytes(input, ir::MemoryKind::kIndexBuffer, 0, &index_ref);
      if (!indices || index_ref->address != index_base || index_ref->length < size) {
        return skip("index buffer not recorded");
      }
      gfx::GpuAddress gpu;
      uint8_t* out = AllocateUpload(size, 16, &gpu, nullptr);
      if (!out) return skip("upload failed");
      exec::RewriteResetIndices(indices, out, vertex_count, index32, r.reset_guest, r.reset_mask_guest);
      ibv.address = gpu;
      ibv.size = size;
      first_index = 0;
      ++stats_.reset_rewrites;
    }
    if (bound_.index_buffer.address == ibv.address &&
        bound_.index_buffer.size == ibv.size && bound_.index_buffer.format == ibv.format) {
      ++reuse_.index_buffer;
    } else {
      list_->IASetIndexBuffer(&ibv);
      bound_.index_buffer = ibv;
    }
    describe_draw();
    list_->DrawIndexedInstanced(vertex_count, 1, first_index, 0, 0);
  } else {
    describe_draw();
    list_->DrawInstanced(vertex_count, 1, 0, 0);
  }
  ++stats_.draws;
  ++stats_.draw_repeats;
  draw_repeat_.serial = draw_serial_;  // the next draw may repeat it again
  *taken = true;
  clock.Mark(kPhaseSubmit);
  return nullptr;
}

// A resolve's destination as a texture over it sees it: RB_COPY_DEST_BASE, the
// pitch, the copy's texels. A 2D destination of 4-byte texels only. The SDK's adjusted base is
// RB_COPY_DEST_BASE moved by whole 32x32 macro tiles (draw_util::GetResolveInfo, 4 KB each at 32bpp,
// row-major at the pitch), the copy's offset in that tile in copy_dest_coordinate_info.
bool Executor::HostResolveDestination(const RegisterFile& regs, const draw_util::ResolveInfo& info,
                                      uint64_t version, bool scaled,
                                      Textures::ResolveDestination* out) {
  const auto& dest = info.copy_dest_info;
  if (dest.copy_dest_array) return false;
  const FormatInfo* format = FormatInfo::Get(xenos::TextureFormat(dest.copy_dest_format));
  if (!format || format->block_width != 1 || format->block_height != 1 || format->bytes_per_block() != 4) {
    return false;
  }
  const uint32_t base = regs[XE_GPU_REG_RB_COPY_DEST_BASE] & 0x1FFFFFFF;
  const uint32_t adjusted = info.copy_dest_base & 0x1FFFFFFF;
  const uint32_t pitch = info.copy_dest_coordinate_info.pitch_aligned_div_32;
  if (!pitch || adjusted < base || ((adjusted - base) & 0xFFF)) return false;
  const uint32_t macro = (adjusted - base) >> 12;
  out->base = base;
  out->pitch_div_32 = pitch;
  out->origin_x = (macro % pitch) * 32;
  out->origin_y = (macro / pitch) * 32;
  out->x0 = out->origin_x + (uint32_t(info.copy_dest_coordinate_info.offset_x_div_8) << 3);
  out->y0 = out->origin_y + (uint32_t(info.copy_dest_coordinate_info.offset_y_div_8) << 3);
  out->x1 = out->x0 + (uint32_t(info.coordinate_info.width_div_8) << 3);
  out->y1 = out->y0 + (info.height_div_8 << 3);
  out->extent_start = info.copy_dest_extent_start & 0x1FFFFFFF;
  out->extent_length = info.copy_dest_extent_length;
  out->version = version;
  out->scaled = scaled;
  return true;
}

// The resolves written into textures are matched with later binds by memory version:
// only within one version space - the same memory source, and for a dump's own source (offline, one frame
// a packet: fpk render, its --repeat and FPK_PREV) the same Begin. Another space's versions may mean other
// bytes, so what was written is forgotten (the textures load as before until resolves write them again).
void Executor::CheckHostResolveSpace() {
  if (memory_source_ == host_source_ &&
      (memory_source_ != &packet_memory_ || packet_generation_ == host_generation_)) {
    return;
  }
  host_source_ = memory_source_;
  host_generation_ = packet_generation_;
  textures_.ForgetHostWrites();
  // A dump rendered again or after another (fpk render --repeat, FPK_PREV) binds the versions it already
  // made: what such a bind gets depends on what the texture cache kept from before, which resolves
  // written into textures would change. From a dump's second Begin on, the textures load as before.
  if (memory_source_ == &packet_memory_ && packet_generation_ > 1) textures_.set_host_resolves(false);
}
// An EDRAM resolve (draw_util::GetResolveInfo semantics), performed by the EDRAM model: the copy
// into the shared memory, then the clears.
const char* Executor::Resolve(const DrawInput& input) {
  const RegisterFile& regs = *input.regs;
  // The rectangle's vertices and the destination version, recorded with the resolve; and the
  // destination as it was before, when listed (authoritative rendering).
  uint64_t dest_version = 0;
  for (uint32_t i = 0; i < input.memory_count; ++i) {
    const ir::MemoryRef& ref = input.memory[i];
    if (ref.kind == ir::MemoryKind::kResolveDestination) dest_version = ref.version;
    if (ref.kind == ir::MemoryKind::kVertexBuffer && ref.slot == kDestinationBeforeSlot) {
      DrawInput before;
      before.regs = input.regs;
      before.memory = &ref;
      before.memory_count = 1;
      std::array<Textures::Versions, 32> unused{};
      const GpuPassScope pass_scope(list_.get(), GpuPass::kUpload);
      if (!UploadMemory(before, &unused)) return "destination upload";
    }
  }
  const ir::MemoryRef* vertex_ref = nullptr;
  const uint8_t* vertices = FindBytes(input, ir::MemoryKind::kVertexBuffer, 0, &vertex_ref);
  if (!vertices || vertex_ref->length < 3 * 2 * sizeof(float)) {
    return "resolve rectangle not recorded";
  }
  draw_util::ResolveInfo info;
  std::memset(&info, 0, sizeof(info));  // compared whole (Edram::Resolve's repeat test)
  // 16-bit fixed formats are in their full range in the EDRAM model: no exponent adjustment. The
  // resolution scale only goes into coordinate_info (the scaled shaders read it) and the
  // half-pixel fill flag; rectangle and destination stay in guest units. Both are the N layout's
  // (scale.h; the half-pixel fill on N is checked at a fractional scale B5).
  if (!draw_util::GetResolveInfo(regs, vertices, scale_.layout_x(), scale_.layout_y(), false, false, info)) {
    return "resolve info";
  }
  // At a scale the SDK's shaders fill the first sx / 2 columns and sy / 2 rows
  // of the rectangle with the first covered one (the half-pixel gap
  // D3D9-convention drawing leaves at the screen's origin). A later predicated
  // tiling band has that gap at its top too: the menus' bands (window offset
  // -256 and -512) left their first host row stale, a seam across the screen
  // at y 512 and 1024 at scale 2 (PC GRAPHICS page). So every rectangle is
  // filled; the race frames' band rows come out the same either way.
  if (!info.coordinate_info.width_div_8 || !info.height_div_8) return "empty resolve";

































































  // Temporal upscaling: the scene's resolve copies the upscaler's image, written into
  // the scene's colour render target first - at the first resolve after scene draws (the pre-race
  // frames resolve the scene twice: the second copies the image already there).
  if (upscale_ && upscale_->active() && !info.IsCopyingDepth() && scene_color_ && scene_depth_ &&
      scene_depth_mapping_count_) {
    const auto& color = info.color_edram_info;
    const uint32_t width = uint32_t(info.coordinate_info.width_div_8) << 3;
    const uint32_t height = info.height_div_8 << 3;
    if (SceneUpscale::IsSceneResolve(info.color_original_base, color.format,
                                     uint32_t(color.msaa_samples), width, height) &&
        ReserveRoom(0, SceneUpscale::kSceneViews) && BeginList()) {
      const DescriptorRange views = AllocateViews(SceneUpscale::kSceneViews);
      edram_.Settle(list_.get(), *scene_color_);
      edram_.Settle(list_.get(), *scene_depth_);
      SceneUpscale::Scene scene = {};
      scene.color = scene_color_->resource.get();
      scene.color_format = scene_color_->draw_format;
      scene.color_state = scene_color_->state;
      scene.depth = scene_depth_->resource.get();
      scene.depth_format = DepthSrvFormat(scene_depth_->draw_format);
      scene.depth_state = scene_depth_->state;
      scene.width = scene_color_->raster_x.Host(width);
      scene.height = scene_color_->raster_y.Host(height);
      scene.output_width = scale_.raster_x().Host(width);
      scene.output_height = scale_.raster_y().Host(height);
      // FSR upscaling (the scene drawn below the scale): its image goes into the colour surface's
      // render target at the scale, which then takes the surface's tiles over for the resolve (and
      // what follows) to read.
      Edram::RenderTarget* output_target = nullptr;
      if (scene.width != scene.output_width || scene.height != scene.output_height) {
        const uint32_t pitch_pixels =
            (scene_color_->pitch_tiles >> uint32_t(scene_color_->is_64bpp)) * 80;
        const Edram::Binding binding = {false, scene_color_->base, scene_color_->format, 0,
                                        pitch_pixels, 0, 0};
        output_target = edram_.Target(binding, list_.get(), height);  // TakeOver's rows below
        if (output_target) {
          scene.output_target = output_target->resource.get();
          scene.output_target_state = output_target->state;
        }
      }
      uint32_t most = 0;
      for (uint32_t m = 0; m < scene_depth_mapping_count_; ++m) {
        if (scene_depth_mappings_[m].draws > most) {
          most = scene_depth_mappings_[m].draws;
          scene.depth_scale = scene_depth_mappings_[m].scale;
          scene.depth_offset = scene_depth_mappings_[m].offset;
        }
      }
      scene_depth_mapping_count_ = 0;
      scene.draws = &frame_draws_;
      scene.heap = view_heap_.get();
      scene.views_gpu = views.gpu;
      scene.views_cpu = views.cpu;
      scene.view_size = view_size_;
      if (auto call = upscale_->SceneCall(scene)) {
        const GpuPassScope pass_scope(list_.get(), GpuPass::kUpscale);
        externals_.push_back(call);  // until the GPU has run it (externals_)
        list_->CallExternal(std::move(call));
        if (output_target) {
          edram_.TakeOver(*output_target, height);
          scene_upscaled_ = true;
        }
        // It bound heaps and a pipeline of its own.
        gfx::DescriptorHeap* heaps[] = {view_heap_.get(), sampler_heap_.get()};
        list_->SetDescriptorHeaps(2, heaps);
        ForgetBoundState();
      }
    }
  }
  // The texture that samples the destination, written by the copy too
  // (textures.h ResolveDestination): chain mode, a 2D 32bpp destination.
  Textures::ResolveDestination host_destination;
  Textures::HostTexture host_texture;
  bool host_target = false;
  CheckHostResolveSpace();
  if (chain_ && textures_.host_resolves() && info.copy_dest_extent_length &&
      HostResolveDestination(regs, info, dest_version, scale_.scaled(), &host_destination)) {
    textures_.NoteResolveDestination(host_destination);
    // Not a signed 16-bit clamp's (it rewrites the bytes after the copy).
    host_target = !info.clamp_signed_integer_16 && textures_.HostTarget(host_destination, &host_texture);
  }
  bool host_written = false;
  // The packet before this one was a resolve, and nothing since uploaded memory, ran the upscaler or
  // ended a frame: Edram::Resolve may leave out a copy identical to that one's.




  const bool repeat_ok = input_serial_ == last_resolve_serial_ + 1 && !(upscale_ && upscale_->active());

  last_resolve_serial_ = 0;
  // A rational scale counts the destination's blocks from its texture's origin:
  // the copy's adjusted base is RB_COPY_DEST_BASE moved by whole 32x32-block macro tiles, row-major
  // at the pitch (2D destinations; 0 otherwise).
  if (!scale_.whole()) {
    uint32_t origin = 0;
    const auto& dest = info.copy_dest_info;
    const FormatInfo* format = FormatInfo::Get(xenos::TextureFormat(dest.copy_dest_format));
    const uint32_t base = regs[XE_GPU_REG_RB_COPY_DEST_BASE] & 0x1FFFFFFF;
    const uint32_t adjusted = info.copy_dest_base & 0x1FFFFFFF;
    const uint32_t pitch = info.copy_dest_coordinate_info.pitch_aligned_div_32;
    if (!dest.copy_dest_array && format && format->bytes_per_block() && pitch && adjusted >= base) {
      const uint32_t macro_bytes = 1024u * format->bytes_per_block();
      if ((adjusted - base) % macro_bytes == 0) {
        const uint32_t macro = (adjusted - base) / macro_bytes;
        origin = ((macro % pitch) * 32) | (((macro / pitch) * 32) << 16);
      }
    }
    edram_.set_resolve_dest_origin(origin);
  }
  if (!edram_.Resolve(list_.get(), &AllocateViewsThunk, this, info, shared_memory_.get(),
                      shared_memory_state_, host_target ? &host_texture : nullptr, &host_written,
                      repeat_ok)) {
    return "resolve failed";
  }
  last_resolve_serial_ = input_serial_;
  // The copy wrote its extent of the shared memory (the texture cache's partial reloads).
  if (info.copy_dest_extent_length) {
    const uint32_t written = info.copy_dest_extent_start & 0x1FFFFFFF;
    NoteSharedWrite(written, uint32_t(std::min<uint64_t>(uint64_t(written) + info.copy_dest_extent_length,
                                                         kSharedMemorySize)));
  }
  if (host_written) textures_.Produced(host_texture, host_destination);

  // HDR output: a copy of the 2D layer's render target holds the coverage drawn so far.
  if (!info.IsCopyingDepth() && info.copy_dest_extent_length) {
    HdrCoverageAtResolve(info.color_original_base);
  }
  const uint32_t extent_start = info.copy_dest_extent_start & 0x1FFFFFFF;
  const uint32_t extent_end = extent_start + info.copy_dest_extent_length;
  if (!info.copy_dest_extent_length || extent_end > kSharedMemorySize) return nullptr;
  last_resolve_start_ = extent_start;
  last_resolve_length_ = info.copy_dest_extent_length;
  // A full frame resolved in a wide frame (its factor known by now): a later copy of it shows the
  // squeezed image (HudPlacement::kSnapshot). So does one in a taller frame (below 16:9).
  if (!info.IsCopyingDepth() && (uint32_t(info.coordinate_info.width_div_8) << 3) == 1280 &&
      (info.height_div_8 << 3) == 720) {
    const uint32_t dest = info.copy_dest_base & 0x1FFFFFFF;
    if (hud_squeeze_ > 1.001f || (hud_squeeze_ > 0.0f && hud_squeeze_ < 0.999f)) {
      if (wide_resolves_.size() >= 64) wide_resolves_.clear();
      wide_resolves_[dest] = hud_squeeze_;
    } else {
      wide_resolves_.erase(dest);
    }
  }
  // The shared memory now holds the executor's bytes there: in chain mode later reads of this version keep
  // them; otherwise the dump's bytes are uploaded again when next read.
  InvalidateUploads(extent_start, extent_end);
  if (chain_) {
    // An earlier resolve's range this one covers only in part keeps the rest: the shared memory
    // there still holds that resolve's bytes. Erasing the whole record made the next read of the
    // range upload guest memory over the rest - whatever write-back had landed there, a frame old
    // or older, and at 1x (the scaled pages invalidated). Seen in the menus: the
    // backdrop resolved whole (1280x720 at 1B0E1000), then the UI's first band resolved over its
    // top 256 rows; the second and third bands' copies of the backdrop then took their rows from
    // guest memory, and the screen below row 256 flickered between two brightnesses.
    const size_t count = native_writes_.size();
    for (size_t i = 0; i < count; ++i) {
      const NativeWrite w = native_writes_[i];
      if (w.start >= extent_end || w.end <= extent_start) continue;
      // The part before this one's start (or empty), then the part after its end.
      native_writes_[i].end = std::max(w.start, extent_start);
      if (w.end > extent_end) native_writes_.push_back({extent_end, w.end, w.version, w.resolved});
    }
    std::erase_if(native_writes_, [](const NativeWrite& w) { return w.end <= w.start; });
    native_writes_.push_back({extent_start, extent_end, dest_version, seconds_});
  }
  if (!capture_resolves_) return nullptr;
  // What was written, for comparison with Xenos after the flush.
  PendingResolve pending;
  ResolveOutput& out = pending.output;
  const auto& dest = info.copy_dest_info;
  out.draw = input.index;
  out.extent_start = extent_start;
  out.extent_length = info.copy_dest_extent_length;
  out.version = dest_version;
  out.dest_base = info.copy_dest_base & 0x1FFFFFFF;
  out.dest_offset_x = uint32_t(info.copy_dest_coordinate_info.offset_x_div_8) << 3;
  out.dest_offset_y = uint32_t(info.copy_dest_coordinate_info.offset_y_div_8) << 3;
  out.dest_pitch = uint32_t(info.copy_dest_coordinate_info.pitch_aligned_div_32) << 5;
  out.width = uint32_t(info.coordinate_info.width_div_8) << 3;
  out.height = info.height_div_8 << 3;
  out.dest_format = uint32_t(dest.copy_dest_format);
  out.dest_endian = uint32_t(dest.copy_dest_endian);
  out.depth = info.IsCopyingDepth();
  pending.readback = ReadbackBuffer(out.extent_length);
  if (pending.readback) {
    TransitionSharedMemory(gfx::ResourceState::kCopySource);
    list_->CopyBufferRegion(pending.readback.get(), 0, shared_memory_.get(), extent_start,
                            out.extent_length);
  }
  resolves_.push_back(std::move(pending));
  return nullptr;
}
std::vector<Executor::ResolveOutput> Executor::TakeResolves() {
  Flush();
  std::vector<ResolveOutput> outputs;
  for (PendingResolve& pending : resolves_) {
    if (pending.readback) {
      if (const uint8_t* mapped = device_.Map(pending.readback.get(), true)) {
        pending.output.bytes.assign(mapped, mapped + pending.output.extent_length);
        device_.Unmap(pending.readback.get());
      }
    }
    outputs.push_back(std::move(pending.output));
  }
  resolves_.clear();
  return outputs;
}
bool Executor::PrepareSwapTexture(const RegisterFile& regs, const ir::MemoryRef& frontbuffer,
                                  Textures::BoundTextureInfo* out) {
  ForgetRepeat();
  ++input_serial_;
  if (!ReserveRoom(uint64_t(frontbuffer.length) + 16, 16) || !BeginList()) return false;
  const GpuPassScope pass_scope(list_.get(), GpuPass::kPresent);
  // Like a texture a draw reads: the executor's resolve output while unchanged, else the guest's bytes (a
  // frontbuffer the CPU filled).
  DrawInput input;
  input.regs = &regs;
  input.memory = &frontbuffer;
  input.memory_count = 1;
  std::array<Textures::Versions, 32> versions{};
  if (!UploadMemory(input, &versions)) return false;
  TransitionSharedMemory(kSharedMemoryRead);
  CheckHostResolveSpace();
  textures_.Bind(list_.get(), regs, 1u, versions, shared_memory_.get(), &AllocateViewsThunk, this);
  textures_.FinishLoads(list_.get());
  return textures_.BoundTexture(0, out);
}

// FadeSwapSides and DrawOverlayText: present_passes.cpp.

bool Executor::WaitForWriteback(uint64_t fence_value, uint32_t site) {
  if (fence_value <= fence_->completed()) return WaitForFence(fence_value);
  const auto start = Clock::now();
  const bool ok = WaitForFence(fence_value);
  ++stats_.writeback_waits[site];
  stats_.writeback_wait_ns[site] += (Clock::now() - start).count();
  return ok;
}

bool Executor::WaitForFence(uint64_t fence_value) {
  if (fence_value > fence_value_ && !Submit()) return false;  // the open list's
  if (fence_->completed() < fence_value) {
    PhaseClock clock(stats_.phase_ns);
    if (!list_->WaitSubmitted(fence_value)) return false;
    fence_->Wait(fence_value);
    clock.Mark(kPhaseFlush);
  }
  RetireCompleted();
  return true;
}

bool Executor::EnsureReadbackBuffer(ReadbackPair& rb, uint32_t slot, uint32_t size, bool video) {
  if ((video ? rb.video_sizes[slot] : rb.sizes[slot]) >= size) return true;
  // Replace a buffer too small (after its last copy is done).
  if (!WaitForWriteback(rb.fences[slot], 1)) return false;
  if (rb.in_video[slot] == video) rb.fences[slot] = 0;
  const uint64_t bytes = (uint64_t(size) + 0xFFFF) & ~uint64_t(0xFFFF);
  if (video) {
    // Uploads recorded since may still read it: released with the next submission.
    if (rb.video[slot]) releases_.push_back(std::move(rb.video[slot]));
    rb.video[slot].Reset();
    rb.video_sizes[slot] = 0;
    rb.video[slot] = device_.CreateBuffer({bytes, gfx::HeapType::kDefault, false, gfx::ResourceState::kCommon});
    if (!rb.video[slot]) return false;
    rb.video_states[slot] = gfx::ResourceState::kCommon;
    rb.video_sizes[slot] = uint32_t(bytes);
    return true;
  }
  rb.mapped[slot] = nullptr;
  rb.buffers[slot].Reset();
  rb.sizes[slot] = 0;
  rb.buffers[slot] = ReadbackBuffer(bytes);
  if (rb.buffers[slot]) rb.mapped[slot] = device_.Map(rb.buffers[slot].get(), true);
  if (!rb.mapped[slot]) {
    rb.buffers[slot].Reset();
    return false;
  }
  rb.sizes[slot] = uint32_t(bytes);
  return true;
}

int Executor::RecordReadbackCopy(uint64_t key, bool video) {
  const uint32_t start = last_resolve_start_, size = last_resolve_length_;
  ReadbackPair& rb = readbacks_[key];
  const uint32_t write = rb.current;
  if (!EnsureReadbackBuffer(rb, write, size, video)) return -1;
  if (!BeginList()) return -1;
  const GpuPassScope pass_scope(list_.get(), GpuPass::kReadback);
  TransitionSharedMemory(gfx::ResourceState::kCopySource);
  if (video) {
    // Within video memory: no transfer to the CPU's memory.
    Transition(rb.video[write].get(), rb.video_states[write], gfx::ResourceState::kCopyDest);
    list_->CopyBufferRegion(rb.video[write].get(), 0, shared_memory_.get(), start, size);
    ++stats_.video_copies;
    stats_.video_copy_bytes += size;
  } else {
    list_->CopyBufferRegion(rb.buffers[write].get(), 0, shared_memory_.get(), start, size);
    ++stats_.readbacks;
    stats_.readback_bytes += size;
  }
  rb.in_video[write] = video;
  rb.fences[write] = fence_value_ + 1;  // signalled by the flush submitting the open list
  rb.current = (write + 1) % kReadbackSlots;
  return int(write);
}

bool Executor::ReadbackResolveLate(uint64_t key, LateReadback* out, bool video) {
  if (!last_resolve_length_) return false;
  const int slot = RecordReadbackCopy(key, video);
  if (slot < 0) return false;
  const ReadbackPair& rb = readbacks_[key];
  *out = {key,
          uint32_t(slot),
          last_resolve_start_,
          last_resolve_length_,
          video,
          rb.fences[slot],
          video ? nullptr : rb.mapped[slot],
          video ? rb.video[slot] : rb.buffers[slot],
          fence_};
  return true;
}

bool Executor::SharedReadback(uint64_t key, LateReadback* out) {
  if (!last_resolve_length_) return false;
  if (list_open_ && shared_readback_submit_) shared_readback_open_ = true;  // SubmitBeforeWait
  *out = {key,
          kNoSlot,
          last_resolve_start_,
          last_resolve_length_,
          true,
          // The resolve is in the open list when there is one: done at that list's fence, not the
          // last one submitted (as RecordReadbackCopy's).
          list_open_ ? fence_value_ + 1 : fence_value_,
          nullptr,
          shared_memory_,
          fence_,
          true};
  return true;
}
const uint8_t* Executor::LateReadbackBytes(const LateReadback& r, bool* gone) {
  *gone = true;
  auto it = readbacks_.find(r.key);
  if (it == readbacks_.end() || it->second.fences[r.slot] != r.fence ||
      it->second.in_video[r.slot] != r.video) {
    return nullptr;
  }
  *gone = false;
  if (r.video || fence_->completed() < r.fence) return nullptr;
  return it->second.mapped[r.slot];
}

bool Executor::ReadbackPrevious(uint64_t key, LateReadback* out) {
  if (!last_resolve_length_) return false;
  auto it = readbacks_.find(key);
  if (it == readbacks_.end()) return false;
  const ReadbackPair& rb = it->second;
  const uint32_t write = rb.current, size = last_resolve_length_;
  // As a delayed ReadbackResolve picks (the slot about to be written is not a candidate).
  const uint64_t completed = fence_->completed();
  uint32_t newest = write, newest_done = write;
  for (uint32_t slot = 0; slot < kReadbackSlots; ++slot) {
    const uint32_t slot_size = rb.in_video[slot] ? rb.video_sizes[slot] : rb.sizes[slot];
    if (slot == write || !rb.fences[slot] || slot_size < size) continue;
    if (newest == write || rb.fences[slot] > rb.fences[newest]) newest = slot;
    if (rb.fences[slot] <= completed &&
        (newest_done == write || rb.fences[slot] > rb.fences[newest_done])) {
      newest_done = slot;
    }
  }
  const uint32_t read = newest_done != write ? newest_done : newest;
  if (read == write) return false;
  const bool video = rb.in_video[read];
  *out = {key,
          read,
          last_resolve_start_,
          size,
          video,
          rb.fences[read],
          video ? nullptr : rb.mapped[read],
          video ? rb.video[read] : rb.buffers[read],
          fence_};
  return true;
}

bool Executor::DetachVideoCopy(uint64_t key, uint32_t slot) {
  auto it = readbacks_.find(key);
  if (it == readbacks_.end() || slot >= kReadbackSlots) return false;
  ReadbackPair& rb = it->second;
  if (!rb.in_video[slot] || !rb.video[slot] || !BeginList()) return false;
  // From now on only read (uploads, the snapshot reader): after the copy recorded into it.
  Transition(rb.video[slot].get(), rb.video_states[slot], gfx::ResourceState::kCopySource);
  // The copy into it may still run: released with the next submission (the write-back holding it,
  // and every upload from it, keep it longer).
  releases_.push_back(std::move(rb.video[slot]));
  rb.video[slot].Reset();
  rb.video_sizes[slot] = 0;
  rb.video_states[slot] = gfx::ResourceState::kCommon;
  rb.fences[slot] = 0;
  rb.in_video[slot] = false;
  ++stats_.video_copies_detached;
  return true;
}

const uint8_t* Executor::ReadbackWait(const LateReadback& r) {
  if (r.video || !WaitForWriteback(r.fence, 0)) return nullptr;
  bool gone = false;
  const uint8_t* bytes = LateReadbackBytes(r, &gone);
  if (!bytes) return nullptr;
  ++stats_.readbacks;
  stats_.readback_bytes += r.length;
  return bytes;
}

const uint8_t* Executor::ReadbackResolve(uint64_t key, bool delayed, uint32_t* address,
                                         uint32_t* length) {
  if (!last_resolve_length_) return nullptr;
  const uint32_t start = last_resolve_start_, size = last_resolve_length_;
  *address = start;
  *length = size;
  ReadbackPair& rb = readbacks_[key];
  const uint32_t write = rb.current;
  if (!EnsureReadbackBuffer(rb, write, size, false)) return nullptr;
  if (!BeginList()) return nullptr;
  TransitionSharedMemory(gfx::ResourceState::kCopySource);
  list_->CopyBufferRegion(rb.buffers[write].get(), 0, shared_memory_.get(), start, size);
  rb.in_video[write] = false;
  rb.fences[write] = fence_value_ + 1;  // signalled by the flush submitting the open list
  rb.current = (write + 1) % kReadbackSlots;
  // Delayed: the newest earlier copy the GPU has executed; else the newest earlier one (waited
  // for); else, and when exact, this one (waited for). Copies in video memory are not candidates
  // (ReadbackPrevious takes them).
  uint32_t read = write;
  if (delayed) {
    const uint64_t completed = fence_->completed();
    uint32_t newest = write, newest_done = write;
    for (uint32_t slot = 0; slot < kReadbackSlots; ++slot) {
      if (slot == write || !rb.fences[slot] || rb.in_video[slot] || rb.sizes[slot] < size) continue;
      if (newest == write || rb.fences[slot] > rb.fences[newest]) newest = slot;
      if (rb.fences[slot] <= completed &&
          (newest_done == write || rb.fences[slot] > rb.fences[newest_done])) {
        newest_done = slot;
      }
    }
    read = newest_done != write ? newest_done : newest;
  }
  if (!WaitForWriteback(rb.fences[read], 2)) return nullptr;
  ++stats_.readbacks;
  if (read == write) ++stats_.readback_waits;
  stats_.readback_bytes += size;
  return rb.mapped[read];
}

void Executor::ReleaseReadback(uint64_t key) {
  auto it = readbacks_.find(key);
  if (it == readbacks_.end()) return;
  uint64_t last_fence = 0;
  for (uint64_t fence : it->second.fences) last_fence = std::max(last_fence, fence);  // every slot
  if (!WaitForWriteback(last_fence, 3)) return;
  // Video copies: uploads recorded since may still read them (released with the next submission).
  for (auto& video : it->second.video) {
    if (video) releases_.push_back(std::move(video));
  }
  readbacks_.erase(it);
}

bool Executor::ReadSharedMemory(uint32_t address, uint32_t length, std::vector<uint8_t>* out) {
  if (!length || uint64_t(address) + length > kSharedMemorySize || !BeginList()) return false;
  const gfx::Ref<gfx::Resource> readback = ReadbackBuffer(length);
  if (!readback) return false;
  TransitionSharedMemory(gfx::ResourceState::kCopySource);
  list_->CopyBufferRegion(readback.get(), 0, shared_memory_.get(), address, length);
  if (!Flush()) return false;
  const uint8_t* mapped = device_.Map(readback.get(), true);
  if (!mapped) return false;
  out->assign(mapped, mapped + length);
  device_.Unmap(readback.get());
  return true;
}
bool Executor::ReadBoundTexture(uint32_t slot, Image* out) {
  Textures::BoundTextureInfo info;
  return textures_.BoundTexture(slot, &info) && info.resource && ReadTexture(info.resource, out);
}

bool Executor::ReadSubresource0(gfx::Resource* resource, gfx::ResourceState* state,
                                gfx::ResourceState after, Image* out) {
  const gfx::TextureDesc desc = device_.TextureDescOf(resource);
  gfx::SubresourceFootprint footprint;
  const uint64_t total = device_.CopyableFootprints(desc, 0, 1, 0, &footprint);
  const gfx::Ref<gfx::Resource> readback = ReadbackBuffer(total);
  if (!readback) return false;
  Transition(resource, *state, gfx::ResourceState::kCopySource);
  gfx::TextureCopyLocation source, dest;
  source.resource = resource;  // subresource 0 (of a depth buffer: the depth plane)
  dest.resource = readback.get();
  dest.type = gfx::TextureCopyLocation::Type::kPlacedFootprint;
  dest.offset = footprint.offset;
  dest.footprint = footprint.footprint;
  list_->CopyTextureRegion(dest, 0, 0, 0, source, nullptr);
  Transition(resource, *state, after);
  if (!Flush()) return false;
  const uint8_t* mapped = device_.Map(readback.get(), true);
  if (!mapped) return false;
  const size_t row_size = size_t(footprint.row_bytes);
  out->width = desc.width;
  out->height = desc.height;
  out->format = footprint.footprint.format;
  out->bytes_per_pixel = uint32_t(row_size / std::max<uint32_t>(desc.width, 1));
  out->pixels.resize(row_size * footprint.rows);
  for (uint32_t y = 0; y < footprint.rows; ++y) {
    std::memcpy(&out->pixels[y * row_size], mapped + size_t(y) * footprint.footprint.row_pitch, row_size);
  }
  device_.Unmap(readback.get());
  return true;
}

bool Executor::ReadTexture(gfx::Resource* resource, Image* out) {
  if (!resource || !BeginList()) return false;
  // Loaded textures are in the shader resource states between draws.
  gfx::ResourceState state = gfx::ResourceState::kAllShaderResource;
  return ReadSubresource0(resource, &state, state, out);
}

bool Executor::ReadDepth(uint32_t edram_base, uint32_t depth_format, Image* out) {
  Edram::RenderTarget* rt = edram_.Find(true, edram_base, depth_format, 0);
  if (!rt || !BeginList()) return false;
  edram_.Settle(list_.get(), *rt);
  return ReadSubresource0(rt->resource.get(), &rt->state, gfx::ResourceState::kCopySource, out);
}
uint32_t Executor::DebugEdramRoundTrip(const Edram::Binding& binding, uint32_t rows,
                                       const std::vector<uint8_t>& pattern,
                                       std::vector<uint8_t>* out) {
  const uint32_t bytes = edram_.buffer_bytes();
  if (pattern.size() != bytes || !BeginList()) return 0;
  const gfx::Ref<gfx::Resource> upload =
      device_.CreateBuffer({bytes, gfx::HeapType::kUpload, false, gfx::ResourceState::kGenericRead});
  const gfx::Ref<gfx::Resource> readback = ReadbackBuffer(bytes);
  if (!upload || !readback) return 0;
  uint8_t* mapped = device_.Map(upload.get(), false);
  if (!mapped) return 0;
  std::memcpy(mapped, pattern.data(), bytes);
  device_.Unmap(upload.get());
  const uint32_t tiles = edram_.DebugRoundTrip(list_.get(), &AllocateViewsThunk, this, binding, rows,
                                               upload.get(), readback.get());
  if (!Flush() || !tiles) return 0;
  const uint8_t* read = device_.Map(readback.get(), true);
  if (!read) return 0;
  out->assign(read, read + bytes);
  device_.Unmap(readback.get());
  return tiles;
}

bool Executor::DebugScaledVerifyResult(uint32_t* textures, uint32_t result[4]) {
  gfx::Resource* source = textures_.debug_verify_result();
  if (!source || !BeginList()) return false;
  const gfx::Ref<gfx::Resource> readback = ReadbackBuffer(16);
  if (!readback) return false;
  gfx::ResourceState state = gfx::ResourceState::kUnorderedAccess;
  Transition(source, state, gfx::ResourceState::kCopySource);
  list_->CopyBufferRegion(readback.get(), 0, source, 0, 16);
  Transition(source, state, gfx::ResourceState::kUnorderedAccess);
  if (!Flush()) return false;
  const uint8_t* mapped = device_.Map(readback.get(), true);
  if (!mapped) return false;
  std::memcpy(result, mapped, 16);
  device_.Unmap(readback.get());
  *textures = textures_.debug_verified_textures();
  return true;
}

bool Executor::ReadColor(uint32_t edram_base, uint32_t color_format, Image* out) {
  const auto storage =
      uint32_t(xenos::GetStorageColorFormat(xenos::ColorRenderTargetFormat(color_format)));
  Edram::RenderTarget* rt = edram_.Find(false, edram_base, storage, 0);
  if (!rt) return false;
  if (!BeginList()) return false;
  edram_.Settle(list_.get(), *rt);
  const uint32_t bpp = BytesPerPixel(rt->draw_format);
  const uint32_t row_pitch = (rt->host_width * bpp + gfx::kTextureDataPitch - 1) &
                             ~(gfx::kTextureDataPitch - 1);
  const gfx::Ref<gfx::Resource> readback = ReadbackBuffer(uint64_t(row_pitch) * rt->host_height);
  if (!readback) return false;
  Transition(rt->resource.get(), rt->state, gfx::ResourceState::kCopySource);
  gfx::TextureCopyLocation source, dest;
  source.resource = rt->resource.get();
  dest.resource = readback.get();
  dest.type = gfx::TextureCopyLocation::Type::kPlacedFootprint;
  dest.footprint = {rt->draw_format, rt->host_width, rt->host_height, 1, row_pitch};
  list_->CopyTextureRegion(dest, 0, 0, 0, source, nullptr);
  if (!Flush()) return false;
  const uint8_t* mapped = device_.Map(readback.get(), true);
  if (!mapped) return false;
  out->width = rt->host_width;
  out->height = rt->host_height;
  out->format = rt->draw_format;
  out->bytes_per_pixel = bpp;
  out->pixels.resize(size_t(rt->host_width) * rt->host_height * bpp);
  for (uint32_t y = 0; y < rt->host_height; ++y) {
    std::memcpy(&out->pixels[size_t(y) * rt->host_width * bpp], mapped + size_t(y) * row_pitch,
                size_t(rt->host_width) * bpp);
  }
  device_.Unmap(readback.get());
  return true;
}

// The layout tag's only definition (executor.h): for the Executor this file was compiled with.
template <std::size_t Size>
const char ExecutorLayoutTag<Size>::value = 0;
template struct ExecutorLayoutTag<sizeof(Executor)>;

}  // namespace renderer::exec
