#include "exec/upscale.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include "gfx/command_list.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#include <rex/logging.h>

namespace renderer::exec {

namespace shaders {
#include "motion_show_cs.h"
#include "motion_show_cs_spv.h"
#include "motion_vectors_cs.h"
#include "motion_vectors_cs_spv.h"
}  // namespace shaders

namespace {

using gfx::Barrier;
using gfx::Format;
using gfx::ResourceState;

constexpr ResourceState kShaderRead = ResourceState::kAllShaderResource;

// The radical inverse of `index` in `base` (the Halton sequence).
float Halton(uint32_t index, uint32_t base) {
  float f = 1.0f, r = 0.0f;
  while (index > 0) {
    f /= float(base);
    r += f * float(index % base);
    index /= base;
  }
  return r;
}

Barrier Transition(gfx::Resource* resource, ResourceState before, ResourceState after) {
  return Barrier::Transition(resource, before, after);
}

// The motion pass's constants (motion_vectors.hlsl).
struct MotionConstants {
  float reproject_x[4], reproject_y[4], reproject_w[4];
  float size[2];
  float jitter_ndc[2];
  float depth_to_ndc[2];
  float drawn;  // 1: the drawn motion vectors (t1) where they have data
  float mask;   // 1: the transparent effects' mask (t2) into the reactive mask (u2)
};
static_assert(sizeof(MotionConstants) == 20 * sizeof(float));

// The vendor SDK calls one at a time. A backend is made on the GPU thread
// (EnsureBackend), evaluated on the recording worker (Call::Record) and destroyed where its last
// owner lets go: the executor's thread, when it retires the submission that ran its last call
// (Executor::externals_). Quick switches have two backends alive at once - DLSS and FSR, or two FSR
// versions - one made or destroyed while the other records.
std::mutex& BackendMutex() {
  static std::mutex mutex;
  return mutex;
}

std::shared_ptr<UpscaleBackend> Shared(std::unique_ptr<UpscaleBackend> backend) {
  if (!backend) return nullptr;
  return std::shared_ptr<UpscaleBackend>(backend.release(), [](UpscaleBackend* b) {
    std::lock_guard lock(BackendMutex());
    delete b;
  });
}

// A compute layout: 32-bit constants (b0) and one table of `srvs` shader resource views (from t0)
// and `uavs` unordered access views (from u0).
gfx::Ref<gfx::PipelineLayout> ComputeLayout(gfx::Device& device, uint32_t constants, uint32_t srvs,
                                            uint32_t uavs) {
  const gfx::DescriptorRange ranges[2] = {{gfx::DescriptorRangeType::kSrv, srvs, 0, 0, 0},
                                          {gfx::DescriptorRangeType::kUav, uavs, 0, 0, srvs}};
  gfx::LayoutParameter parameters[2];
  parameters[0].type = gfx::LayoutParameterType::kConstants;
  parameters[0].values = constants;
  parameters[1].ranges = ranges;
  parameters[1].range_count = 2;
  gfx::PipelineLayoutDesc desc;
  desc.parameters = parameters;
  desc.parameter_count = 2;
  return device.CreatePipelineLayout(desc);
}

}  // namespace

namespace {
std::atomic<FsrVersionsFunction> g_vulkan_fsr_versions{nullptr};
std::atomic<CreateFsrFunction> g_vulkan_fsr_create{nullptr};
}  // namespace

void SetVulkanFsr(FsrVersionsFunction versions, CreateFsrFunction create) {
  g_vulkan_fsr_versions.store(versions);
  g_vulkan_fsr_create.store(create);
}

std::vector<FsrVersion> VulkanFsrVersions(gfx::Device& device) {
  const FsrVersionsFunction versions = g_vulkan_fsr_versions.load();
  return versions ? versions(device) : std::vector<FsrVersion>{};
}

std::unique_ptr<UpscaleBackend> CreateVulkanFsrBackend(gfx::Device& device, uint64_t version,
                                                       std::string* why) {
  const CreateFsrFunction create = g_vulkan_fsr_create.load();
  if (!create) {
    if (why) *why = "not in this build on Vulkan";
    return nullptr;
  }
  return create(device, version, why);
}

namespace {
std::atomic<DlssAvailabilityFunction> g_vulkan_dlss_availability{nullptr};
std::atomic<CreateDlssFunction> g_vulkan_dlss_create{nullptr};
}  // namespace

void SetVulkanDlss(DlssAvailabilityFunction availability, CreateDlssFunction create) {
  g_vulkan_dlss_availability.store(availability);
  g_vulkan_dlss_create.store(create);
}

DlssInfo VulkanDlssAvailability(gfx::Device& device) {
  const DlssAvailabilityFunction availability = g_vulkan_dlss_availability.load();
  if (availability) return availability(device);
  DlssInfo info;
  info.why = "not in this build on Vulkan (built without the DLSS SDK's Vulkan files, Tools\\dlss)";
  return info;
}

std::unique_ptr<UpscaleBackend> CreateVulkanDlssBackend(gfx::Device& device, std::string* why) {
  const CreateDlssFunction create = g_vulkan_dlss_create.load();
  if (!create) {
    if (why) *why = "not in this build on Vulkan";
    return nullptr;
  }
  return create(device, why);
}

uint32_t UpscaleBackend::JitterPhases(uint64_t render_pixels, uint64_t output_pixels) const {
  const double area_ratio = render_pixels ? double(output_pixels) / double(render_pixels) : 1.0;
  return uint32_t(std::ceil(8.0 * area_ratio));
}

namespace {

// FM4_DEBUG_UPSCALE_COPY=1 (test aid): the "upscaler" copies the scene as it was drawn - the
// jitter, the motion pass and the write-back without a vendor SDK.
class CopyBackend : public UpscaleBackend {
 public:
  const char* name() const override { return "copy (test)"; }
  bool Upscales() const override { return false; }
  bool Evaluate(gfx::CommandSink& sink, const Frame& f) override {
    const Barrier to[2] = {Transition(f.color, kShaderRead, ResourceState::kCopySource),
                           Transition(f.output, ResourceState::kUnorderedAccess, ResourceState::kCopyDest)};
    sink.ResourceBarrier(2, to);
    gfx::TextureCopyLocation dest, source;
    dest.resource = f.output;
    source.resource = f.color;
    const gfx::Box box = {0, 0, 0, f.width, f.height, 1};
    sink.CopyTextureRegion(dest, 0, 0, 0, source, &box);
    const Barrier back[2] = {Transition(f.color, ResourceState::kCopySource, kShaderRead),
                             Transition(f.output, ResourceState::kCopyDest, ResourceState::kUnorderedAccess)};
    sink.ResourceBarrier(2, back);
    return true;
  }
};

// FM4_DEBUG_UPSCALE_MOTION=1 (test aid): the scene tinted by its motion vectors
// (motion_vectors.hlsl show), with views in a small heap of its own.
class MotionViewBackend : public UpscaleBackend {
 public:
  explicit MotionViewBackend(gfx::Device& device) : device_(device) {}
  const char* name() const override { return "motion vectors (test)"; }
  bool Upscales() const override { return false; }
  bool Evaluate(gfx::CommandSink& sink, const Frame& f) override {
    if (!Ready()) return false;
    // Three views per call in a ring the GPU is long done with when it comes round.
    const uint32_t slot = (next_++ % kSlots) * 3;
    const gfx::CpuDescriptor cpu = device_.CpuStart(heap_.get());
    const gfx::GpuDescriptor gpu = device_.GpuStart(heap_.get());
    auto at = [&](uint32_t i) { return gfx::CpuDescriptor{cpu.ptr + uint64_t(slot + i) * size_}; };
    gfx::ViewDesc srv;
    srv.mip_levels = 1;
    srv.format = f.color_format;
    device_.CreateShaderResourceView(f.color, &srv, at(0));
    srv.format = Format::kR16G16Float;
    device_.CreateShaderResourceView(f.motion, &srv, at(1));
    gfx::ViewDesc uav;
    uav.format = f.color_format;
    device_.CreateUnorderedAccessView(f.output, &uav, at(2));
    MotionConstants c = {};
    c.size[0] = float(f.width);
    c.size[1] = float(f.height);
    gfx::DescriptorHeap* heaps[] = {heap_.get()};
    sink.SetDescriptorHeaps(1, heaps);
    sink.SetComputeRootSignature(root_signature_.get());
    sink.SetPipelineState(pipeline_.get());
    sink.SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
    sink.SetComputeRootDescriptorTable(1, {gpu.ptr + uint64_t(slot) * size_});
    sink.Dispatch((f.width + 7) / 8, (f.height + 7) / 8, 1);
    return true;
  }

 private:
  static constexpr uint32_t kSlots = 16;
  bool Ready() {
    if (pipeline_) return true;
    if (failed_) return false;
    failed_ = true;
    heap_ = device_.CreateDescriptorHeap(gfx::DescriptorHeapType::kViews, kSlots * 3, true);
    if (!heap_) return false;
    size_ = device_.DescriptorSize(gfx::DescriptorHeapType::kViews);
    root_signature_ = ComputeLayout(device_, sizeof(MotionConstants) / 4, 2, 1);
    if (!root_signature_) return false;
    pipeline_ = device_.CreateComputePipeline(root_signature_.get(),
                                              FM4_OWN_SHADER(motion_show_cs));
    if (!pipeline_) return false;
    failed_ = false;
    return true;
  }
  gfx::Device& device_;
  gfx::Ref<gfx::DescriptorHeap> heap_;
  gfx::Ref<gfx::PipelineLayout> root_signature_;
  gfx::Ref<gfx::Pipeline> pipeline_;
  uint32_t size_ = 0, next_ = 0;
  bool failed_ = false;
};

}  // namespace

// The upscale of the frame's image, recorded at the scene's resolve and run by the worker.
// Everything it touches is back in its state afterwards.
class SceneUpscale::Call : public gfx::CommandList::External {
 public:
  bool Record(gfx::CommandSink& sink) override {
    const MotionConstants& c = constants;
    UpscaleBackend::Frame f = frame;
    Barrier to_read[5] = {Transition(color.get(), color_state, kShaderRead),
                          Transition(depth.get(), depth_state, ResourceState::kDepthRead | kShaderRead)};
    uint32_t barriers = 2;
    if (drawn) to_read[barriers++] = Transition(drawn.get(), ResourceState::kRenderTarget, kShaderRead);
    if (mask) to_read[barriers++] = Transition(mask.get(), ResourceState::kRenderTarget, kShaderRead);
    if (opaque) to_read[barriers++] = Transition(opaque.get(), ResourceState::kCopyDest, kShaderRead);
    sink.ResourceBarrier(barriers, to_read);
    // Motion vectors and the depth copy.
    sink.SetDescriptorHeaps(1, &heap);
    sink.SetComputeRootSignature(motion_root_signature.get());
    sink.SetPipelineState(motion_pipeline.get());
    sink.SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
    sink.SetComputeRootDescriptorTable(1, views);
    sink.Dispatch((frame.width + 7) / 8, (frame.height + 7) / 8, 1);
    const Barrier motion_read[2] = {
        Transition(motion.get(), ResourceState::kUnorderedAccess, kShaderRead),
        Transition(depth_copy.get(), ResourceState::kUnorderedAccess, kShaderRead)};
    sink.ResourceBarrier(2, motion_read);
    // The upscaler, into the output texture.
    f.color = color.get();
    f.depth = depth_copy.get();
    f.depth_format = Format::kR32Float;
    f.motion = motion.get();
    f.output = output.get();
    f.reactive = (mask || opaque) ? reactive.get() : nullptr;
    f.opaque = opaque.get();
    if (f.reactive) {
      // The motion pass wrote it (kMask); the backend reads it, or writes it first (kAuto).
      const Barrier uav = Barrier::Uav(f.reactive);
      sink.ResourceBarrier(1, &uav);
    }
    bool evaluated = false;
    {
      std::lock_guard lock(BackendMutex());
      evaluated = backend->Evaluate(sink, f);
    }
    // Its image into the colour render target, or the larger one it goes to when upscaling (unless
    // it failed: the scene stays as drawn).
    gfx::Resource* dest_rt = target ? target.get() : color.get();
    const ResourceState dest_state = target ? target_state : color_state;
    const Barrier copy[4] = {
        Transition(output.get(), ResourceState::kUnorderedAccess, ResourceState::kCopySource),
        Transition(depth.get(), ResourceState::kDepthRead | kShaderRead, depth_state),
        Transition(color.get(), kShaderRead, target ? color_state : ResourceState::kCopyDest),
        Transition(dest_rt, dest_state, ResourceState::kCopyDest)};
    if (evaluated) {
      sink.ResourceBarrier(target ? 4 : 3, copy);
      gfx::TextureCopyLocation dest, source;
      dest.resource = dest_rt;
      source.resource = output.get();
      const gfx::Box box = {0, 0, 0, frame.output_width, frame.output_height, 1};
      sink.CopyTextureRegion(dest, 0, 0, 0, source, &box);
      const Barrier back[2] = {
          Transition(dest_rt, ResourceState::kCopyDest, dest_state),
          Transition(output.get(), ResourceState::kCopySource, ResourceState::kUnorderedAccess)};
      sink.ResourceBarrier(2, back);
    } else {
      const Barrier back[2] = {Transition(color.get(), kShaderRead, color_state), copy[1]};
      sink.ResourceBarrier(2, back);
    }
    Barrier motion_back[5] = {
        Transition(motion.get(), kShaderRead, ResourceState::kUnorderedAccess),
        Transition(depth_copy.get(), kShaderRead, ResourceState::kUnorderedAccess)};
    uint32_t back_count = 2;
    if (drawn) motion_back[back_count++] = Transition(drawn.get(), kShaderRead, ResourceState::kRenderTarget);
    if (mask) motion_back[back_count++] = Transition(mask.get(), kShaderRead, ResourceState::kRenderTarget);
    if (opaque) motion_back[back_count++] = Transition(opaque.get(), kShaderRead, ResourceState::kCopyDest);
    sink.ResourceBarrier(back_count, motion_back);
    if (!evaluated && !failed_logged) {
      failed_logged = true;
      REXLOG_WARN("[upscale] {} failed; the scene stays as drawn", backend->name());
    }
    return true;
  }

  std::shared_ptr<UpscaleBackend> backend;
  gfx::Ref<gfx::Resource> color, depth, motion, depth_copy, output;
  gfx::Ref<gfx::Resource> drawn;  // the draws' motion vectors (RENDER_TARGET when idle); may be null
  // Transparent effects: kMask's mask target (RENDER_TARGET when idle) or kAuto's copy
  // of the scene before them (COPY_DEST when idle), when this image drew any; the reactive mask
  // (UNORDERED_ACCESS).
  gfx::Ref<gfx::Resource> mask, opaque, reactive;
  // Upscaling: the render target the image goes into (in target_state), else null (into color).
  gfx::Ref<gfx::Resource> target;
  ResourceState target_state = ResourceState::kCommon;
  ResourceState color_state = ResourceState::kCommon;
  ResourceState depth_state = ResourceState::kCommon;
  gfx::Ref<gfx::PipelineLayout> motion_root_signature;
  gfx::Ref<gfx::Pipeline> motion_pipeline;
  gfx::DescriptorHeap* heap = nullptr;
  gfx::GpuDescriptor views{};
  MotionConstants constants{};
  UpscaleBackend::Frame frame;
  bool failed_logged = false;
};

namespace {

uint64_t ObjectKey(uint32_t buffer, uint32_t family) { return uint64_t(buffer) << 8 | family; }

}  // namespace

void SceneUpscale::BeginFrame(float frame_ms, const std::vector<exec::DescribedDraw>* draws) {
  if (backend_ && backend_->Failed()) {
    // A backend that failed for good (DLSS with a DLL that could not create or run its
    // feature): upscaling off, the scene drawn at full size from this frame on, rather than
    // left small and stretched. The setting stays; the next start probes the DLL again.
    REXLOG_WARN("[upscale] {} failed: upscaling off", backend_->name());
    wanted_ = Mode::kOff;
  }
  if (wanted_ != mode_ || wanted_version_ != version_) {
    mode_ = wanted_;
    version_ = wanted_version_;
    backend_.reset();
    has_previous_ = false;
    if (mode_ != Mode::kOff && !EnsureBackend()) mode_ = wanted_ = Mode::kOff;
  }
  has_index_ = false;
  // The objects' lists emptied but kept, not freed and made again every frame (an empty list finds
  // nothing, as a missing one); dropped whole once many command buffers have come and gone.
  if (index_.size() > 4096) {
    index_.clear();
  } else {
    for (auto& [key, list] : index_) list.clear();
  }
  skinned_index_.clear();
  moved_.clear();
  by_transform_.clear();
  last_scene_.valid = false;
  if (!active()) return;
  frame_ms_ = std::clamp(frame_ms, 4.0f, 100.0f);
  motion_clear_pending_ = true;
  mask_clear_pending_ = true;
  opaque_copy_pending_ = true;
  // The frame that ended: its camera, and its car and track objects of the main view (on the main
  // depth buffer), for DrawMotion.
  uint32_t main_depth = ~0u;
  exec::Mat4 vp;
  if (draws && exec::MainViewProjection(*draws, &vp, &main_depth)) {
    has_index_ = true;
    for (const exec::DescribedDraw& d : *draws) {
      if (d.family == exec::DescribedDraw::kOther || d.screen_space || !d.depth_test ||
          d.depth_base != main_depth) {
        continue;
      }
      // Skinned meshes (the driver) come from another command buffer each frame.
      (d.skinned ? skinned_index_ : index_[ObjectKey(d.buffer, d.family)])
          .push_back({d.world, d.wvp});
    }
  }
  // Halton (2, 3) over the backend's phases (more when upscaling: the last scene's ratio), centred
  // on the pixel.
  const uint32_t phases =
      std::max(1u, backend_ ? backend_->JitterPhases(render_pixels_, display_pixels_) : 8u);
  phase_ = (phase_ + 1) % phases;
  jitter_x_ = Halton(phase_ + 1, 2) - 0.5f;
  jitter_y_ = Halton(phase_ + 1, 3) - 0.5f;
}

bool SceneUpscale::DrawMotion(const exec::DescribedDraw& d, float motion[4][4]) {
  // The shadow under a car (exec::GroundShadowDraw) is a darkening of the road: the
  // road's own motion from the depth, as for any shadow moving over it. Its draws' registers would
  // otherwise share a stale key's motion (the box and the blob: the last object to set c128-c131).
  if (!has_index_ || d.screen_space || exec::GroundShadowDraw(d)) {
    ++stats_.unknown;
    return false;
  }
  auto store = [motion](const exec::Mat4& m) {
    for (int i = 0; i < 4; ++i) {
      for (int j = 0; j < 4; ++j) motion[i][j] = float(m.m[i][j]);
    }
  };
  auto distance2 = [](const exec::Mat4& a, const exec::Mat4& b) {
    double distance = 0.0;
    for (int i = 0; i < 3; ++i) {
      const double delta = a.m[i][3] - b.m[i][3];
      distance += delta * delta;
    }
    return distance;
  };
  // A car or track draw: its object in the frame before - the same command buffer and family, the
  // nearest within 20 m (the World's translation). A skinned mesh (the driver, its command buffer
  // another each frame): the nearest skinned mesh within 2 m (cars are further apart; its World
  // moves with the car, 1.4 m a frame at 300 km/h) - its root, the bones' own motion is not had.
  uint64_t* miss = &stats_.unknown;
  if (d.family != exec::DescribedDraw::kOther) {
    const PreviousDraw* previous = nullptr;
    miss = &stats_.new_object;
    const std::vector<PreviousDraw>* candidates = &skinned_index_;
    double best = 2.0 * 2.0;
    if (!d.skinned) {
      auto it = index_.find(ObjectKey(d.buffer, d.family));
      candidates = it != index_.end() ? &it->second : nullptr;
      best = 20.0 * 20.0;
    }
    if (candidates && !candidates->empty()) {
      for (const PreviousDraw& p : *candidates) {
        const double distance = distance2(p.world, d.world);
        if (distance < best) {
          best = distance;
          previous = &p;
        }
      }
      miss = &stats_.too_far;
    }
    exec::Mat4 inverse_wvp;
    if (previous && exec::Invert(d.wvp, &inverse_wvp)) {
      // The same vertex then and now: clip_prev = WVP_prev * v, clip = WVP * v.
      const exec::Mat4 m = previous->wvp * inverse_wvp;
      store(m);
      moved_.push_back({d.world, m});
      const uint64_t key = d.transform_key[d.family == exec::DescribedDraw::kCar ? 0 : 1];
      if (key) by_transform_.try_emplace(key, m);
      ++stats_.matched;
      return true;
    }
  }
  // Another shader with a matched object's WorldViewProj (its later passes): its motion.
  for (const uint64_t key : d.transform_key) {
    auto it = key ? by_transform_.find(key) : by_transform_.end();
    if (it == by_transform_.end()) continue;
    store(it->second);
    ++stats_.shared;
    return true;
  }
  // A skinned mesh without a match rides with the nearest matched object within 2 m (its car; the
  // driver's World is 0.4 m from it) - drawn in the same view, so the car's motion matrix is its.
  if (d.skinned) {
    const MovedDraw* carrier = nullptr;
    double nearest = 2.0 * 2.0;
    for (const MovedDraw& moved : moved_) {
      const double distance = distance2(moved.world, d.world);
      if (distance <= nearest) {
        nearest = distance;
        carrier = &moved;
      }
    }
    if (carrier) {
      store(carrier->motion);
      ++stats_.shared;
      return true;
    }
  }
  ++*miss;
  return false;
}

bool SceneUpscale::EnsureMotionTarget(uint32_t width, uint32_t height) {
  if (!active()) return false;
  if (motion_target_ && motion_target_width_ == width && motion_target_height_ == height) {
    return true;
  }
  using gfx::DescriptorHeapType;
  if (!rtv_heap_) {
    // Two views, alternating on a new size (a recorded draw may not have read the old one yet).
    rtv_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kRenderTargets, 2, false);
    if (!rtv_heap_) return false;
  }
  gfx::TextureDesc desc;
  desc.format = Format::kR16G16Float;
  desc.width = width;
  desc.height = height;
  desc.usage = gfx::kTextureRenderTarget;
  gfx::ClearValue clear;
  clear.format = Format::kR16G16Float;
  clear.color[0] = clear.color[1] = -65504.0f;
  gfx::Ref<gfx::Resource> target = device_.CreateTexture(desc, ResourceState::kRenderTarget, &clear);
  if (!target) return false;
  const uint64_t start = device_.CpuStart(rtv_heap_.get()).ptr;
  const uint32_t slot = motion_rtv_.ptr == start ? 1 : 0;
  motion_rtv_ = {start + uint64_t(slot) * device_.DescriptorSize(DescriptorHeapType::kRenderTargets)};
  device_.CreateRenderTargetView(target.get(), nullptr, motion_rtv_);
  motion_target_ = std::move(target);  // the old one lives on in the calls that use it
  motion_target_width_ = width;
  motion_target_height_ = height;
  motion_clear_pending_ = true;
  return true;
}

SceneUpscale::Reactive SceneUpscale::ReactiveMode() {
  static const Reactive mode = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_REACTIVE");
    if (v && std::strcmp(v, "off") == 0) return Reactive::kOff;
    if (v && std::strcmp(v, "auto") == 0) return Reactive::kAuto;
    return Reactive::kMask;
  }();
  // FM4_DEBUG_REACTIVE=alternate (test aid): kMask for two seconds, kOff for the next two, and so
  // on - before / after in one run.
  static const bool alternate = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_REACTIVE");
    return v && std::strcmp(v, "alternate") == 0;
  }();
  if (alternate) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::steady_clock::now().time_since_epoch()).count();
    const Reactive now = (seconds / 2) % 2 ? Reactive::kOff : Reactive::kMask;
    static Reactive last = Reactive::kAuto;
    if (now != last) {
      last = now;
      REXLOG_INFO("[upscale] transparent effects' mask {}" FM4_TEST_NOTE(" (FM4_DEBUG_REACTIVE=alternate)"),
                  now == Reactive::kMask ? "on" : "off");
    }
    return now;
  }
  return mode;
}

bool SceneUpscale::EnsureMaskTarget(uint32_t width, uint32_t height) {
  if (!active() || ReactiveMode() != Reactive::kMask) return false;
  if (mask_target_ && mask_target_width_ == width && mask_target_height_ == height) return true;
  using gfx::DescriptorHeapType;
  if (!mask_rtv_heap_) {
    // Two views, alternating on a new size (as the motion target's).
    mask_rtv_heap_ = device_.CreateDescriptorHeap(DescriptorHeapType::kRenderTargets, 2, false);
    if (!mask_rtv_heap_) return false;
  }
  gfx::TextureDesc desc;
  desc.format = Format::kR16G16B16A16Float;
  desc.width = width;
  desc.height = height;
  desc.usage = gfx::kTextureRenderTarget;
  gfx::ClearValue clear;
  clear.format = Format::kR16G16B16A16Float;
  gfx::Ref<gfx::Resource> target = device_.CreateTexture(desc, ResourceState::kRenderTarget, &clear);
  if (!target) return false;
  const uint64_t start = device_.CpuStart(mask_rtv_heap_.get()).ptr;
  const uint32_t slot = mask_rtv_.ptr == start ? 1 : 0;
  mask_rtv_ = {start + uint64_t(slot) * device_.DescriptorSize(DescriptorHeapType::kRenderTargets)};
  device_.CreateRenderTargetView(target.get(), nullptr, mask_rtv_);
  mask_target_ = std::move(target);  // the old one lives on in the calls that use it
  mask_target_width_ = width;
  mask_target_height_ = height;
  mask_clear_pending_ = true;
  return true;
}

gfx::Resource* SceneUpscale::EnsureOpaqueCopy(const gfx::TextureDesc& scene) {
  if (!active() || ReactiveMode() != Reactive::kAuto) return nullptr;
  if (opaque_copy_) {
    const gfx::TextureDesc have = device_.TextureDescOf(opaque_copy_.get());
    if (have.width == scene.width && have.height == scene.height && have.format == scene.format) {
      return opaque_copy_.get();
    }
  }
  gfx::TextureDesc desc = scene;
  desc.usage = 0;
  desc.mip_levels = 1;
  desc.samples = 1;
  gfx::Ref<gfx::Resource> copy = device_.CreateTexture(desc, ResourceState::kCopyDest);
  if (!copy) return nullptr;
  opaque_copy_ = std::move(copy);
  return opaque_copy_.get();
}

bool SceneUpscale::IsSceneDraw(uint32_t color_base, uint32_t color_format, bool has_color,
                               bool has_depth, uint32_t samples_log2, bool screen_space) {
  // k_2_10_10_10_FLOAT (3) and its _AS_16_16_16_16 (12): the scene's HDR colour.
  return has_color && has_depth && !screen_space && samples_log2 == 0 && color_base == 0 &&
         (color_format == 3 || color_format == 12);
}

ClipCorrection SceneUpscale::JitterCorrection(uint32_t width, uint32_t height) const {
  // The frame as the game draws it (no correction), its host NDC position offset by the jitter
  // (x += 2 jx / width: right; y -= 2 jy / height: NDC up, pixels down) and motion vectors in
  // pixels of this viewport.
  ClipCorrection c = {};
  c.jitter[0] = width ? 2.0f * jitter_x_ / float(width) : 0.0f;
  c.jitter[1] = height ? -2.0f * jitter_y_ / float(height) : 0.0f;
  c.motion_scale[0] = 0.5f * float(width);
  c.motion_scale[1] = -0.5f * float(height);
  return c;
}

bool SceneUpscale::IsSceneResolve(uint32_t base, uint32_t format, uint32_t samples_log2,
                                  uint32_t width, uint32_t height) {
  return base == 0 && (format == 3 || format == 12) && samples_log2 == 0 && width == 1280 &&
         height == 720;
}

bool SceneUpscale::EnsureBackend() {
  if (backend_) return true;
  std::string why;
  if (FM4_TEST_ENV("FM4_DEBUG_UPSCALE_COPY")) {
    backend_ = std::make_shared<CopyBackend>();
    REXLOG_INFO("[upscale] {} on", backend_->name());
    return true;
  }
  if (FM4_TEST_ENV("FM4_DEBUG_UPSCALE_MOTION")) {
    backend_ = std::make_shared<MotionViewBackend>(device_);
    REXLOG_INFO("[upscale] {} on", backend_->name());
    return true;
  }
  if (mode_ == Mode::kOff) return false;
  const bool dlss = mode_ == Mode::kDlss;
  std::unique_ptr<UpscaleBackend> made;
  {
    std::lock_guard lock(BackendMutex());
    made = dlss ? CreateDlssBackend(device_, &why) : CreateFsrBackend(device_, version_, &why);
    if (!made && dlss) {
      // DLSS asked for on a GPU without it (a config from another PC): FSR runs on any - the
      // scene is single-sample already, and would otherwise stay without anti-aliasing.
      REXLOG_WARN("[upscale] DLSS unavailable: {}", why);
      made = CreateFsrBackend(device_, version_, &why);
      if (made) mode_ = wanted_ = Mode::kFsr;
    }
  }
  backend_ = Shared(std::move(made));
  if (!backend_) {
    REXLOG_WARN("[upscale] {} unavailable: {}", mode_ == Mode::kDlss ? "DLSS" : "FSR", why);
    return false;
  }
  REXLOG_INFO("[upscale] {} on", backend_->name());
  return true;
}

bool SceneUpscale::EnsureTextures(uint32_t width, uint32_t height, uint32_t output_width,
                                  uint32_t output_height, gfx::Format color_format) {
  if (motion_ && texture_width_ == width && texture_height_ == height &&
      output_width_ == output_width && output_height_ == output_height &&
      output_format_ == color_format) {
    return true;
  }
  // Older ones live on in the calls that use them.
  motion_.Reset();
  depth_copy_.Reset();
  reactive_.Reset();
  output_.Reset();
  auto create = [&](Format format, gfx::Ref<gfx::Resource>* out, bool output_size = false) {
    gfx::TextureDesc desc;
    desc.width = output_size ? output_width : width;
    desc.height = output_size ? output_height : height;
    desc.format = format;
    desc.usage = gfx::kTextureShaderWrite;
    *out = device_.CreateTexture(desc, ResourceState::kUnorderedAccess);
    return bool(*out);
  };
  if (!create(Format::kR16G16Float, &motion_) || !create(Format::kR32Float, &depth_copy_) ||
      !create(Format::kR8Unorm, &reactive_) || !create(color_format, &output_, true)) {
    motion_.Reset();
    depth_copy_.Reset();
    reactive_.Reset();
    output_.Reset();
    return false;
  }
  texture_width_ = width;
  texture_height_ = height;
  output_width_ = output_width;
  output_height_ = output_height;
  output_format_ = color_format;
  return true;
}

bool SceneUpscale::EnsureMotionPass() {
  if (motion_pipeline_) return true;
  if (motion_failed_) return false;
  // t0-t2: depth, drawn vectors, effects' mask; u0-u2: motion, depth copy, reactive mask.
  static_assert(kSceneViews == 6);
  motion_root_signature_ = ComputeLayout(device_, sizeof(MotionConstants) / 4, 3, 3);
  if (!motion_root_signature_) {
    motion_failed_ = true;
    return false;
  }
  motion_pipeline_ = device_.CreateComputePipeline(
      motion_root_signature_.get(), FM4_OWN_SHADER(motion_vectors_cs));
  if (!motion_pipeline_) {
    motion_failed_ = true;
    return false;
  }
  return true;
}

std::shared_ptr<gfx::CommandList::External> SceneUpscale::SceneCall(const Scene& scene) {
  if (!active() || !backend_) return nullptr;
  // Upscaling needs the larger render target to write into (and a backend that upscales: the test
  // views do not).
  const uint32_t output_width = scene.output_width ? scene.output_width : scene.width;
  const uint32_t output_height = scene.output_height ? scene.output_height : scene.height;
  const bool upscaling = output_width != scene.width || output_height != scene.height;
  if (upscaling && (!scene.output_target || !backend_->Upscales())) return nullptr;
  if (!EnsureMotionPass() ||
      !EnsureTextures(scene.width, scene.height, output_width, output_height, scene.color_format)) {
    ++stats_.failures;
    return nullptr;
  }
  render_pixels_ = uint64_t(scene.width) * scene.height;
  display_pixels_ = uint64_t(output_width) * output_height;
  auto call = std::make_shared<Call>();
  call->backend = backend_;
  call->color = gfx::Ref<gfx::Resource>(scene.color);
  call->depth = gfx::Ref<gfx::Resource>(scene.depth);
  call->color_state = scene.color_state;
  call->depth_state = scene.depth_state;
  if (upscaling) {
    call->target = gfx::Ref<gfx::Resource>(scene.output_target);
    call->target_state = scene.output_target_state;
  }
  call->motion = motion_;
  call->depth_copy = depth_copy_;
  call->output = output_;
  call->motion_root_signature = motion_root_signature_;
  call->motion_pipeline = motion_pipeline_;
  call->heap = scene.heap;
  call->views = scene.views_gpu;
  // The draws' motion vectors when this frame's scene drew them (its first draw cleared them).
  const bool drawn = motion_target_ && !motion_clear_pending_;
  if (drawn) call->drawn = motion_target_;
  // Transparent effects drawn this frame: kMask's mask (its first draw cleared it), or
  // kAuto's copy of the scene before them.
  const bool masked = mask_target_ && !mask_clear_pending_ && ReactiveMode() == Reactive::kMask &&
                      mask_target_width_ >= scene.width && mask_target_height_ >= scene.height;
  if (masked) call->mask = mask_target_;
  if (opaque_copy_ && !opaque_copy_pending_ && ReactiveMode() == Reactive::kAuto) {
    call->opaque = opaque_copy_;
  }
  call->reactive = reactive_;
  if (masked || call->opaque) ++stats_.reactive;
  // The views: the depth, the drawn vectors and the effects' mask (t0-t2), the motion vectors, the
  // depth copy and the reactive mask (u0-u2).
  auto view = [&](uint32_t i) { return gfx::CpuDescriptor{scene.views_cpu.ptr + uint64_t(i) * scene.view_size}; };
  gfx::ViewDesc srv;
  srv.format = scene.depth_format;
  srv.mip_levels = 1;
  device_.CreateShaderResourceView(scene.depth, &srv, view(0));
  srv.format = Format::kR16G16Float;
  device_.CreateShaderResourceView(drawn ? motion_target_.get() : nullptr, &srv, view(1));
  srv.format = Format::kR16G16B16A16Float;
  device_.CreateShaderResourceView(masked ? mask_target_.get() : nullptr, &srv, view(2));
  gfx::ViewDesc uav;
  uav.format = Format::kR16G16Float;
  device_.CreateUnorderedAccessView(motion_.get(), &uav, view(3));
  uav.format = Format::kR32Float;
  device_.CreateUnorderedAccessView(depth_copy_.get(), &uav, view(4));
  uav.format = Format::kR8Unorm;
  device_.CreateUnorderedAccessView(reactive_.get(), &uav, view(5));

  // The camera: this image's main view and the previous one's (no history without both).
  UpscaleBackend::Frame& f = call->frame;
  f.color_format = scene.color_format;
  f.width = scene.width;
  f.height = scene.height;
  f.output_width = output_width;
  f.output_height = output_height;
  f.jitter_x = jitter_x_;
  f.jitter_y = jitter_y_;
  f.frame_ms = frame_ms_;
  f.sharpness = sharpness_;
  exec::Mat4 vp, inverse;
  double lens[3] = {};
  const bool has_camera = scene.draws && exec::MainViewProjection(*scene.draws, &vp, nullptr, lens) &&
                          exec::Invert(vp, &inverse);
  exec::Mat4 reproject;
  for (int i = 0; i < 4; ++i) reproject.m[i][i] = 1.0;
  LastScene& last = last_scene_;
  last.previous_vp = previous_vp_;
  if (has_camera) {
    f.fov_y = float(lens[0]);
    f.near_z = float(lens[1]);
    f.far_z = float(lens[2]);
    if (has_previous_) reproject = previous_vp_ * inverse;
  } else {
    ++stats_.no_camera;
  }
  f.reset = !has_camera || !has_previous_;
  last.valid = true;
  last.depth = depth_copy_;
  last.motion = motion_;
  last.width = scene.width;
  last.height = scene.height;
  last.jitter_x = jitter_x_;
  last.jitter_y = jitter_y_;
  last.has_camera = has_camera;
  last.reset = f.reset;
  last.vp = vp;
  std::copy(lens, lens + 3, last.lens);
  if (f.reset) ++stats_.resets;
  has_previous_ = has_camera;
  if (has_camera) previous_vp_ = vp;
  MotionConstants& c = call->constants;
  for (int j = 0; j < 4; ++j) {
    c.reproject_x[j] = float(reproject.m[0][j]);
    c.reproject_y[j] = float(reproject.m[1][j]);
    c.reproject_w[j] = float(reproject.m[3][j]);
  }
  c.size[0] = float(scene.width);
  c.size[1] = float(scene.height);
  c.jitter_ndc[0] = 2.0f * jitter_x_ / float(scene.width);
  c.jitter_ndc[1] = -2.0f * jitter_y_ / float(scene.height);
  const float scale = scene.depth_scale != 0.0f ? scene.depth_scale : 1.0f;
  c.depth_to_ndc[0] = 1.0f / scale;
  c.depth_to_ndc[1] = -scene.depth_offset / scale;
  last.depth_to_ndc[0] = c.depth_to_ndc[0];
  last.depth_to_ndc[1] = c.depth_to_ndc[1];
  c.drawn = drawn ? 1.0f : 0.0f;
  c.mask = masked ? 1.0f : 0.0f;
  f.depth_inverted = scale < 0.0f;
  ++stats_.calls;
  return call;
}

}  // namespace renderer::exec
