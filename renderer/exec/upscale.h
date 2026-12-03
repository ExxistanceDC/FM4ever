// Temporal upscaling and anti-aliasing of the 3D scene with AMD FSR or
// NVIDIA DLSS. The UpscaleBackend interface is vendor-neutral; the
// backends are FSR (upscale_fsr.cpp, any GPU) and DLSS (upscale_dlss.cpp,
// GeForce RTX; taken out and back with the NVIDIA RTX SDKs LICENSE read).
//
// The scene is drawn single-sample in one piece (the game's own 1x tiling scenario, fm4
// game\scene_tiling.cpp) with a sub-pixel jitter on its camera draws (the clip correction, b5). At
// the scene's resolve the upscaler takes the scene's colour and depth and motion vectors (below,
// motion_vectors.hlsl) and writes its anti-aliased image back into the colour render target, which
// the resolve then copies as before: the post-processing and the HUD read it like the game's own.
// All of it is one CommandList::External call, recorded at the resolve and run by the worker.
//
// The motion vectors: the scene draws' own where they can (their pipelines' motion vector
// variants, pipelines.h kMotionVectorTarget, with DrawMotion's matrix: objects move with their
// World), else the camera's from the depth.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "exec/pipelines.h"
#include "exec/draw_transforms.h"
#include "gfx/command_list.h"
#include "gfx/device.h"

namespace renderer::exec {

// A vendor's upscaler, driven on the recording worker (gfx::CommandList::External). The frame is
// the layer's objects; a backend is an API's (d3d12\upscale_fsr.cpp, upscale_dlss.cpp: the vendor
// SDKs take the native list and resources, d3d12\upscale_native.h).
class UpscaleBackend {
 public:
  struct Frame {
    // At render size (native anti-aliasing: the output's size too), readable by shaders
    // (NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE) with these view formats.
    gfx::Resource* color = nullptr;
    gfx::Format color_format = gfx::Format::kUnknown;
    gfx::Resource* depth = nullptr;
    gfx::Format depth_format = gfx::Format::kUnknown;
    gfx::Resource* motion = nullptr;  // R16G16_FLOAT, pixels, previous minus current, no jitter
    gfx::Resource* output = nullptr;  // UNORDERED_ACCESS, the colour's format, the output size
    uint32_t width = 0, height = 0;    // render size (colour, depth, motion)
    uint32_t output_width = 0, output_height = 0;  // the image's (equal: native anti-aliasing)
    float jitter_x = 0, jitter_y = 0;  // pixels, as the projection was offset (+x right, +y down)
    float frame_ms = 16.667f;
    bool reset = false;  // no history (a cut, the first image)
    bool depth_inverted = false;  // reverse-Z: the near plane at 1
    float near_z = 0.1f, far_z = 5000.0f, fov_y = 1.0f;  // metres, radians
    float sharpness = 0;  // FSR's own sharpener (RCAS), 0-1; 0 = off; DLSS has none
    // Transparent effects drawn without motion vectors of their own (tyre smoke, dust):
    // R8_UNORM at render size, 0-1 per pixel - FSR's reactive mask, DLSS's bias-current-colour mask
    // (trust this image there over the history). In UNORDERED_ACCESS, and left so; null: none.
    gfx::Resource* reactive = nullptr;
    // FSR's own reactive mask instead (the S test, FM4_DEBUG_REACTIVE=auto): the
    // colour before the effects (`color`'s format, readable as it); the backend generates
    // `reactive` from it and `color` first. Backends without a generator (DLSS) ignore it.
    gfx::Resource* opaque = nullptr;
  };
  virtual ~UpscaleBackend() = default;
  virtual const char* name() const = 0;
  // Records the upscale into the sink's list. False: it failed and stays off.
  virtual bool Evaluate(gfx::CommandSink& sink, const Frame& frame) = 0;
  // Jitter phases for this render / output ratio, by pixel counts (8 at 1:1).
  virtual uint32_t JitterPhases(uint64_t render_pixels, uint64_t output_pixels) const;
  // Whether it can write an image larger than the render size (the test views cannot).
  virtual bool Upscales() const { return true; }
  // Whether it failed for good (DLSS: its feature not created, or an
  // evaluation failed): SceneUpscale then turns upscaling off at the next
  // frame instead of leaving the scene drawn small and stretched. Any thread.
  virtual bool Failed() const { return false; }
};

// An FSR version the SDK offers: its id (ffx-api's version override) and name (e.g. "3.1.5").
struct FsrVersion {
  uint64_t id = 0;
  std::string name;
};
// The FSR versions the SDK can run on this device, newest first; empty without its DLLs.
std::vector<FsrVersion> FsrVersions(gfx::Device& device);
// FSR (AMD FidelityFX, ffx-api, its DLLs loaded at run time) at `version` (an FsrVersions id; 0:
// the SDK's choice, its newest): null when the DLLs or a context cannot be had (`why` says).
std::unique_ptr<UpscaleBackend> CreateFsrBackend(gfx::Device& device, uint64_t version,
                                                 std::string* why);
// FSR on a Vulkan device: the Vulkan backend's FSR 3.1 (vulkan\upscale_fsr.cpp,
// the FidelityFX SDK 1.1 compiled in), registered by the backend's devices as they start; the two
// entry points above hand Vulkan devices to it. None registered: no FSR on Vulkan.
using FsrVersionsFunction = std::vector<FsrVersion> (*)(gfx::Device& device);
using CreateFsrFunction = std::unique_ptr<UpscaleBackend> (*)(gfx::Device& device, uint64_t version,
                                                              std::string* why);
void SetVulkanFsr(FsrVersionsFunction versions, CreateFsrFunction create);
std::vector<FsrVersion> VulkanFsrVersions(gfx::Device& device);
std::unique_ptr<UpscaleBackend> CreateVulkanFsrBackend(gfx::Device& device, uint64_t version,
                                                       std::string* why);

// Where DLSS's runtime is looked for: FM4ever ships no nvngx_dlss.dll; the player's own
// is in `folder` (dlss\ in the data root, or fm4_dlss_dir; FM4ever Setup's DLSS line copies it
// there), else - with `exe_fallback` (not when fm4_dlss_dir names the folder) - one beside the exe
// (what older builds copied there; development). NGX writes its own logs into `ngx_logs`. Set
// before DlssAvailability; unset (the offline tools): the data root's dlss\, the exe folder as the
// fallback and its logs\.
void SetDlssLocation(const std::filesystem::path& folder, const std::filesystem::path& ngx_logs,
                     bool exe_fallback);

// Whether DLSS can run on this device: the player's nvngx_dlss.dll found, a GPU
// and driver NGX reports it for (GeForce RTX), and a DLSS feature created with it at startup (an
// upscaling one and a DLAA one: a DLL that cannot is not offered). `version` is the DLL's
// ("310.9.1"), of the copy NGX loaded when that is known.
struct DlssInfo {
  bool available = false;
  std::string version;  // the DLL's, when it is there
  std::string why;      // when not available
};
DlssInfo DlssAvailability(gfx::Device& device);
// A DlssAvailability about to run on another thread (off the start while UPSCALING is
// not DLSS): CreateDlssBackend waits for its verdict. Called before that thread starts; the
// DlssAvailability that follows clears it.
void DlssProbePending();
// DLSS (NVIDIA NGX, the player's nvngx_dlss.dll): null on GPUs without it (`why` says). Render
// size = output size is DLAA.
std::unique_ptr<UpscaleBackend> CreateDlssBackend(gfx::Device& device, std::string* why);

// Where DLSS's runtime is looked for now: SetDlssLocation's, else the defaults it names (the data
// root's dlss\ from the exe's folder, logs\ beside the exe, the exe folder as the fallback).
struct DlssLocation {
  std::filesystem::path folder, ngx_logs;
  bool exe_fallback = true;
};
DlssLocation CurrentDlssLocation();
// DLSS on a Vulkan device: the Vulkan backend's (vulkan\upscale_dlss.cpp, NGX's Vulkan
// API), registered by its devices as they start, as FSR's above; DlssAvailability and
// CreateDlssBackend hand Vulkan devices to it (DlssProbePending's wait included). None registered:
// no DLSS on Vulkan.
using DlssAvailabilityFunction = DlssInfo (*)(gfx::Device& device);
using CreateDlssFunction = std::unique_ptr<UpscaleBackend> (*)(gfx::Device& device, std::string* why);
void SetVulkanDlss(DlssAvailabilityFunction availability, CreateDlssFunction create);
DlssInfo VulkanDlssAvailability(gfx::Device& device);
std::unique_ptr<UpscaleBackend> CreateVulkanDlssBackend(gfx::Device& device, std::string* why);

// A depth buffer's depth as a shader reads it, for its depth stencil view format.
inline gfx::Format DepthSrvFormat(gfx::Format dsv) {
  switch (dsv) {
    case gfx::Format::kD32FloatS8X24Uint:
      return gfx::Format::kR32FloatX8X24Typeless;
    case gfx::Format::kD24UnormS8Uint:
      return gfx::Format::kR24UnormX8Typeless;
    case gfx::Format::kD32Float:
      return gfx::Format::kR32Float;
    case gfx::Format::kD16Unorm:
      return gfx::Format::kR16Unorm;
    default:
      return gfx::Format::kUnknown;
  }
}

class SceneUpscale {
 public:
  enum class Mode : uint32_t { kOff = 0, kFsr = 1, kDlss = 2 };

  explicit SceneUpscale(gfx::Device& device) : device_(device) {}
  // Takes effect at the next frame (a backend is made on first use; a failed one turns it off).
  // `version`: FSR's (an FsrVersions id, 0 = the SDK's newest); a new one starts a new backend.
  void set_mode(Mode mode, uint64_t version = 0) {
    wanted_ = mode;
    wanted_version_ = version;
  }
  // FSR's sharpening (UpscaleBackend::Frame::sharpness, 0 = off): a dispatch parameter, so from the
  // next scene on, with the contexts kept.
  void set_sharpness(float sharpness) { sharpness_ = std::clamp(sharpness, 0.0f, 1.0f); }
  Mode mode() const { return mode_; }
  bool active() const { return mode_ != Mode::kOff; }
  const char* backend_name() const { return backend_ ? backend_->name() : "none"; }

  // At each swap: the next image's jitter; the frame's time (ms); `draws`: the frame that ended
  // (its objects and camera: where the next frame's draws were in it).
  void BeginFrame(float frame_ms, const std::vector<exec::DescribedDraw>* draws);
  // A scene draw's motion matrix: this frame's clip position to the previous image's (clip_prev
  // = motion * clip) - for car and track draws whose object the frame before drew too (by command
  // buffer and family, the nearest World), that draw's WorldViewProjection times the inverse of
  // this one's (exact per vertex, whatever projection each pass draws with: FM4's cockpit has a
  // nearer plane than the world); draws of other shaders with a matched object's WorldViewProj,
  // and skinned meshes (the driver) with the matched object nearest them (their car). False: none
  // (other draws, a new object, no frame before): the motion pass fills in camera motion from the
  // depth. Call it in draw order.
  bool DrawMotion(const exec::DescribedDraw& draw, float motion[4][4]);

  // The motion vector variants' render target (R16G16_FLOAT, pipelines.h kMotionVectorTarget), of
  // the scene render target's size, in RENDER_TARGET when idle: created as needed, cleared to "no
  // data" (-65504) by the first scene draw of each frame. Null when off.
  bool EnsureMotionTarget(uint32_t width, uint32_t height);
  gfx::Resource* motion_target() const { return motion_target_.get(); }
  gfx::CpuDescriptor motion_target_view() const { return motion_rtv_; }
  // Whether this frame's motion target still needs its clear (cleared: false from then on).
  bool TakeMotionClear() { return std::exchange(motion_clear_pending_, false); }

  // Transparent effects: FM4 draws tyre smoke, dust and other particles as premultiplied
  // over-blended billboards (ONE, INV_SRC_ALPHA) that test depth and write none (frame 3760 of the
  // opening race, draw 731: vertex shader 9F4729F25624FB87, pixel 59371DD872E33420, 200 particles in
  // one draw). They have no motion of their own (the road's or the wall's behind them is written),
  // so the upscaler's history smears them. How they reach the upscaler:
  //   kMask (the fix): each such draw again into the mask target, its alpha by MAX - the reactive /
  //     bias-current-colour mask (R8, from the mask's alpha in the motion pass);
  //   kAuto (the S test, FSR only): the scene copied before the frame's first such draw, FSR's own
  //     reactive mask generated from it and the final scene;
  //   kOff: none, as before.
  // FM4_DEBUG_REACTIVE=off|auto|mask (default mask).
  enum class Reactive : uint8_t { kOff, kAuto, kMask };
  static Reactive ReactiveMode();
  // The mask target (R16G16B16A16_FLOAT, the scene draws' colour format, of the scene render
  // target's size; RENDER_TARGET when idle), cleared to 0 by the frame's first mask draw. False when
  // off.
  bool EnsureMaskTarget(uint32_t width, uint32_t height);
  gfx::CpuDescriptor mask_target_view() const { return mask_rtv_; }
  bool TakeMaskClear() { return std::exchange(mask_clear_pending_, false); }
  // kAuto: the texture the scene is copied into before the frame's first effect (the scene render
  // target's description; COPY_DEST when idle).
  gfx::Resource* EnsureOpaqueCopy(const gfx::TextureDesc& scene);
  bool TakeOpaqueCopy() { return std::exchange(opaque_copy_pending_, false); }
  // Whether a draw with these targets is a scene draw (jittered): the 7e3 colour at EDRAM 0 with a
  // depth buffer, single sample, not in screen space.
  static bool IsSceneDraw(uint32_t color_base, uint32_t color_format, bool has_color,
                          bool has_depth, uint32_t samples_log2, bool screen_space);
  // The scene draws' clip correction (the jitter) at this render size.
  ClipCorrection JitterCorrection(uint32_t width, uint32_t height) const;
  // Whether a colour surface is the scene's: EDRAM 0, 7e3 (or 7e3 as 16-bit), single sample, pitch
  // 1280 (the game's 1x tiling scenario; FSR upscaling draws it below the scale).
  static bool IsSceneSurface(uint32_t base, uint32_t format, uint32_t samples_log2, uint32_t pitch) {
    return base == 0 && (format == 3 || format == 12) && samples_log2 == 0 && pitch == 1280;
  }
  // Whether a colour resolve is the scene's: EDRAM 0, 7e3, 1x, 1280x720.
  static bool IsSceneResolve(uint32_t base, uint32_t format, uint32_t samples_log2, uint32_t width,
                             uint32_t height);

  // The call the executor records at the scene's resolve. `color` and `depth` are the scene's
  // render targets (in `color_state`, `depth_state`, left so); views: kSceneViews shader-visible
  // descriptors of `heap` (gpu / cpu) for the motion pass. Null when off or failed.
  static constexpr uint32_t kSceneViews = 6;
  struct Scene {
    gfx::Resource* color;
    gfx::Format color_format;
    gfx::ResourceState color_state;
    gfx::Resource* depth;
    gfx::Format depth_format;
    gfx::ResourceState depth_state;
    uint32_t width, height;  // render size: the scene's render targets' pixels
    // Output size (FSR upscaling: larger than the render size) and where the image goes: null, the
    // colour render target itself (native anti-aliasing, the sizes equal); else a render target of
    // the colour's format at least the output size (in output_target_state, left so).
    uint32_t output_width, output_height;
    gfx::Resource* output_target;
    gfx::ResourceState output_target_state;
    // The depth buffer's value for NDC depth z: depth_scale * z + depth_offset (the scene's
    // viewport; FM4's is reverse-Z, a scale below 0).
    float depth_scale, depth_offset;
    // The frame's draws so far (their main view: the camera).
    const std::vector<exec::DescribedDraw>* draws;
    gfx::DescriptorHeap* heap;
    gfx::GpuDescriptor views_gpu;
    gfx::CpuDescriptor views_cpu;
    uint32_t view_size;
  };
  std::shared_ptr<gfx::CommandList::External> SceneCall(const Scene& scene);

  // The frame's upscaled scene (frame generation, framegen_passes.cpp): its depth copy
  // and motion vectors (render size; UNORDERED_ACCESS when idle, written by the frame's scene call),
  // their depth mapping, the camera and whether the image had no history. `valid` from the scene
  // call to the next BeginFrame.
  struct LastScene {
    bool valid = false;
    gfx::Ref<gfx::Resource> depth, motion;
    uint32_t width = 0, height = 0;
    float depth_to_ndc[2] = {1.0f, 0.0f};
    float jitter_x = 0, jitter_y = 0;  // pixels, as UpscaleBackend::Frame's
    bool has_camera = false, reset = true;
    exec::Mat4 vp, previous_vp;
    double lens[3] = {};  // vertical field of view (radians), near and far (metres)
  };
  const LastScene& last_scene() const { return last_scene_; }

  struct Stats {
    uint64_t calls = 0, resets = 0, failures = 0, no_camera = 0;
    // DrawMotion: matched to the frame before's object; given a matched object's motion (another
    // pass of it, the driver with the car); no such object (buffer and family); too far from it;
    // other draws (no World) or no frame before.
    uint64_t matched = 0, shared = 0, new_object = 0, too_far = 0, unknown = 0;
    uint64_t reactive = 0;  // scenes with transparent effects marked
  };
  Stats TakeStats() { return std::exchange(stats_, {}); }

 private:
  class Call;
  bool EnsureBackend();
  bool EnsureTextures(uint32_t width, uint32_t height, uint32_t output_width, uint32_t output_height,
                      gfx::Format color_format);
  bool EnsureMotionPass();

  gfx::Device& device_;
  Mode wanted_ = Mode::kOff, mode_ = Mode::kOff;
  uint64_t wanted_version_ = 0, version_ = 0;
  float sharpness_ = 0;
  std::shared_ptr<UpscaleBackend> backend_;
  // The jitter of the image being recorded (pixels) and its phase.
  uint32_t phase_ = 0;
  float jitter_x_ = 0, jitter_y_ = 0;
  float frame_ms_ = 16.667f;
  // The previous image's camera, for the motion vectors.
  bool has_previous_ = false;
  exec::Mat4 previous_vp_;
  // The frame before's car and track draws of its main view, by (command buffer, family): their
  // World and WorldViewProjection (DrawMotion).
  struct PreviousDraw {
    exec::Mat4 world, wvp;
  };
  bool has_index_ = false;
  std::unordered_map<uint64_t, std::vector<PreviousDraw>> index_;
  std::vector<PreviousDraw> skinned_index_;  // its skinned meshes (the drivers)
  // This frame's draws matched so far: their World and motion matrix (skinned meshes ride with
  // them), and their motion by their WorldViewProj's registers (DescribedDraw::transform_key:
  // other shaders' passes of the object).
  struct MovedDraw {
    exec::Mat4 world, motion;
  };
  std::vector<MovedDraw> moved_;
  std::unordered_map<uint64_t, exec::Mat4> by_transform_;
  // The motion vectors' render target.
  gfx::Ref<gfx::Resource> motion_target_;
  gfx::Ref<gfx::DescriptorHeap> rtv_heap_;
  gfx::CpuDescriptor motion_rtv_{};
  uint32_t motion_target_width_ = 0, motion_target_height_ = 0;
  bool motion_clear_pending_ = true;
  // The transparent effects' mask target, and kAuto's copy of the scene before them.
  gfx::Ref<gfx::Resource> mask_target_, opaque_copy_;
  gfx::Ref<gfx::DescriptorHeap> mask_rtv_heap_;
  gfx::CpuDescriptor mask_rtv_{};
  uint32_t mask_target_width_ = 0, mask_target_height_ = 0;
  bool mask_clear_pending_ = true, opaque_copy_pending_ = true;
  // Render-size textures: the motion vectors, the depth as R32_FLOAT, the reactive mask (R8);
  // output-size: the upscaler's output.
  gfx::Ref<gfx::Resource> motion_, depth_copy_, reactive_, output_;
  uint32_t texture_width_ = 0, texture_height_ = 0, output_width_ = 0, output_height_ = 0;
  // The last scene's render and output widths (the jitter's phase count follows their ratio).
  uint64_t render_pixels_ = 1, display_pixels_ = 1;
  gfx::Format output_format_ = gfx::Format::kUnknown;
  gfx::Ref<gfx::PipelineLayout> motion_root_signature_;
  gfx::Ref<gfx::Pipeline> motion_pipeline_;
  bool motion_failed_ = false;
  Stats stats_;
  LastScene last_scene_;
};

}  // namespace renderer::exec
