// Executor: renders recorded or live draws with Direct3D 12 (native executor). A draw
// is its register file, its shaders and the guest memory it reads (with versions);
// the bytes come from a MemorySource - a dump's snapshots (fpk) or guest memory in
// the running game - into a 512 MB shared memory buffer version by version; textures,
// constants and fixed-function state follow the SDK's D3D12 backend (BSD-3,
// Xenia-derived: command_processor.cpp IssueDraw, UpdateFixedFunctionState,
// UpdateSystemConstantValues and UpdateBindings on the host render target path).
//
// Render targets, EDRAM ownership, resolves and resolve clears are the Edram model's
// (exec\edram.h). By default later draws read what Xenos resolved (the packet's snapshots), so
// every pass renders from Xenos's inputs; in chain mode they read this executor's resolves.
#pragma once

#include <algorithm>
#include <cmath>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "exec/dealership_layout.h"
#include "exec/loading_layout.h"
#include "exec/paint_layout.h"
#include "exec/edram.h"
#include "exec/uploaded_table.h"
#include "exec/hdr.h"
#include "exec/hud.h"
#include "exec/overlay_font.h"
#include "exec/scene_hold.h"
#include "exec/pipelines.h"
#include "exec/textures.h"
#include "exec/framegen.h"



#include "exec/upscale.h"
#include "exec/wide_art.h"
#include "exec/draw_registers.h"
#include "exec/draw_transforms.h"
#include "gfx/command_list.h"
#include "gfx/device.h"
#include "ir/frame_packet.h"

namespace renderer::exec {

using gfx::GpuPass;
using gfx::GpuPassName;
using gfx::GpuPassScope;
using gfx::GpuProfiler;

// Where the bytes of a memory version a draw reads come from.
class MemorySource {
 public:
  virtual ~MemorySource() = default;
  // [ref.address, + ref.length) as of ref.version, or null when unavailable.
  virtual const uint8_t* Bytes(const ir::MemoryRef& ref) = 0;
  // Whether nothing but the resolve that produced `version` has written [address, + length)
  // since (chain mode keeps the executor's own resolve output while this holds). A dump is one
  // frame, in which the game does not write over resolve destinations: true by default.
  virtual bool Unchanged(uint32_t address, uint32_t length, uint64_t version) { return true; }
  // Before the executor reads [address, + length) of what Bytes returned: guest memory's own
  // bytes there are made current (a resolve's write-back still to come lands first).
  virtual void Prepare(uint32_t address, uint32_t length) {}
  // A part of a range whose current bytes only a resolve write-back's copy in video
  // memory holds: the key and slot of the copy (Executor::ReadbackResolveLate with
  // `video`), its fence, and the address the copy starts at. `in_place`: the copy
  // is one in a readback buffer the GPU has not made yet, taken from the shared
  // memory, which still holds those bytes (any later write there would have taken
  // the part over): nothing is copied, and nothing waits for the copy.
  struct HeldPart {
    uint32_t start = 0, end = 0;
    uint64_t key = 0;
    uint32_t slot = 0;
    uint64_t fence = 0;
    uint32_t copy_address = 0;
    bool in_place = false;
    // A copy no longer in its key's slot (Executor::DetachVideoCopy): its own
    // buffer, copied from as it is (the executor keeps it until the GPU has run the upload).
    gfx::Ref<gfx::Resource> buffer;
  };
  // Before the executor uploads [address, + length): like Prepare, except for the parts listed in
  // `held` (ascending, not overlapping), whose bytes the executor copies from video memory instead
  // of reading them here. Guest memory's bytes outside them are current.
  virtual void PrepareUpload(uint32_t address, uint32_t length, std::vector<HeldPart>* held) {
    held->clear();
    Prepare(address, length);
  }
};

// A copy of a rim draw in the real-wheel blur (wheel_passes.cpp): drawn like the guest's
// draw, turned back about the axle by its correction. kLayer: into the wheel layer, depth-tested
// against the scene (no depth writes), blended to sum the squares of the colours and the coverage
// (shaders\wheel_composite.hlsl); kDepth: only the depth the guest's draw writes, into the layer's
// own depth buffer (depth_view) - never the scene's.
struct WheelPass {
  enum Kind : uint8_t { kLayer, kDepth } kind = kLayer;
  gfx::Rect rect = {};   // host pixels: the pass's scissor
  ClipCorrection correction = {};
  gfx::CpuDescriptor target = {};      // kLayer: the layer's render target view
  gfx::CpuDescriptor depth_view = {};  // kDepth: the layer's depth stencil view
  bool jitter = false;  // the pass is drawn jittered, as the temporal upscaler's scene is
  // Temporal upscaling, kLayer: the copy's motion vectors - its guest clip position to where this
  // copy of the rim was in the previous image (ClipCorrection::motion): the wheel's own motion, turn
  // included, after the copy's turn back. The blurred rim turns with the wheel, so the upscaler
  // follows it there (without them the swept disc kept what was under it: the camera's motion or
  // none, and the upscaler blended a rim from elsewhere into it).
  bool has_motion = false;
  float motion[4][4] = {};
};

// A draw (or resolve) to execute.
struct DrawInput {
  size_t index = 0;  // position in the frame, for reports
  const rex::graphics::RegisterFile* regs = nullptr;
  ShaderSource vertex_shader, pixel_shader;
  const ir::MemoryRef* memory = nullptr;  // the guest memory it reads (and a resolve writes)
  uint32_t memory_count = 0;
  // PM4_DRAW_INDX's viz query token (ir::Draw::viz_query_condition).
  uint32_t viz_query_condition = 0;
  // The indirect buffer the draw came from (0: the ring buffer): an object's identity within a
  // frame, for the upscaler's motion and the real-wheel blur's matches.
  uint32_t buffer = 0;
  // Set for a pass of the real-wheel blur (the draw is one of a rim's copies).
  const WheelPass* wheel = nullptr;
  // Set for a transparent effect's draw again into the upscaler's
  // mask target (SceneUpscale::Reactive::kMask): colour 0 goes there.
  const gfx::CpuDescriptor* mask_target = nullptr;










  // The caller vouches that `regs` holds the same values as for the previous DrawInput it passed to
  // Draw, all but the draw's own registers (VGT_DRAW_INITIATOR, VGT_DMA_BASE, VGT_DMA_SIZE): the
  // SDK wrote no other register in between (GpuDrawInfo::registers_unchanged), or a dump's draw has
  // the same state blocks as the one before it. Such a draw may take the repeat path (RepeatDraw).
  bool regs_unchanged = false;
};

// A draw kept to be drawn again later in the frame: its registers and its guest memory list copied
// (the caller's are reused for the next draw), `input` pointing at the copies.
struct KeptDraw {
  DrawInput input;
  std::unique_ptr<rex::graphics::RegisterFile> regs;
  std::vector<ir::MemoryRef> memory;
  void Keep(const DrawInput& from);
};

// A ClipCorrection from a real-wheel blur copy's correction (set per draw).
ClipCorrection ToClipCorrection(const exec::DrawCorrection& correction);

class Executor {
 public:
  // `scale`: the resolution scale (scale.h), fixed for the executor's life. `pipelines`: shared
  // pipelines at the scale's raster (scale.raster_x/y), kept by the caller beyond this executor
  // (PipelineCache: a new executor at the same scale finds its pipelines built); null: the
  // executor makes its own.
  explicit Executor(gfx::Device& device, ResolutionScale scale = {}, Pipelines* pipelines = nullptr);
  ~Executor();
  bool Initialize();
  const ResolutionScale& scale() const { return scale_; }

  // Whether later draws read what the executor's own resolves wrote (the native chain) rather than
  // the bytes Xenos resolved (then every pass renders from Xenos's inputs). Set before Begin.
  void set_chain(bool chain) { chain_ = chain; }
  void set_memory_source(MemorySource* source) {
    if (source != memory_source_) ClearHudExtents();
    memory_source_ = source;
  }
  // Whether resolves keep a readback of what they wrote (TakeResolves; offline comparison).
  void set_capture_resolves(bool capture) { capture_resolves_ = capture; }
  // The draws after which the open list is submitted (0 = only when needed).
  void set_draws_per_submission(uint32_t draws) { draws_per_submission_ = draws; }
  // Deferred recording: the Direct3D 12 command list calls are replayed and submitted
  // by a worker thread instead of being made on the calling thread. Set after Initialize, between
  // frames.
  void set_deferred_recording(bool deferred) { list_->SetDeferred(deferred); }
  bool deferred_recording() const { return list_->deferred(); }
  // Waits until everything submitted so far has been handed to the queue (deferred: by the
  // worker); before anything else uses the queue for this work - the presenter's swap.
  bool WaitSubmitted() { return list_->WaitSubmitted(fence_value_); }
  // The worker's time replaying and submitting since the last call (deferred), in ns.
  uint64_t TakeWorkerNs() { return list_->TakeWorkerNs(); }
  // A frame ended (after its swap's work): frames are counted (FM4_DEBUG_EDRAM_TRACE).
  void EndFrame();
  // GPU time per pass (gpu_profiler.h; fpk bench): timestamps where the kind of
  // work changes. Set between frames (null: off, the default). ProfileFrame numbers the work
  // recorded from now on.
  void set_profiler(GpuProfiler* profiler) {
    Submit();
    list_->SetProfiler(profiler);
  }
  void ProfileFrame(uint32_t frame) { list_->ProfileFrame(frame); }
  // The fence value the last submission signals, and the fence (profiles are read up to it).
  uint64_t last_fence_value() const { return fence_value_; }
  uint64_t completed_fence_value() const { return fence_->completed(); }
  // The same, or a value read a moment ago (gfx::Fence::completed_recent): for per-draw polling.
  uint64_t completed_fence_value_recent() const { return fence_->completed_recent(); }
  // Temporal upscaling of the scene (upscale.h): 0 off, 1 FSR, 2 DLSS; from the next frame. It
  // engages only on a single-sample scene (the game's 1x tiling scenario). `fsr_version`: an
  // FsrVersions id, 0 = the SDK's newest.
  void set_upscale_mode(uint32_t mode, uint64_t fsr_version = 0);
  // FSR's sharpening, 0-1 (0 = off, the default); from the next scene.
  void set_upscale_sharpness(float sharpness);
  // FSR upscaling: the scene's surfaces (its 7e3 colour at EDRAM 0 and its depth, pitch 1280,
  // single sample) rasterize at `raster_x` x `raster_y` host pixels per guest pixel - below the
  // resolution scale on at least one axis, above it on none - with `pipelines` (built at that
  // raster), and FSR writes the scene at the resolution scale. 0 (or not below the scale): the scene
  // at the scale (native anti-aliasing). From the next draw.
  // (Whole rasters: a fractional scene raster is)
  void set_scene_raster(Ratio raster_x, Ratio raster_y, Pipelines* pipelines);
  Ratio scene_raster_x() const { return scene_raster_x_; }
  Ratio scene_raster_y() const { return scene_raster_y_; }
  // At each swap (after EndFrame): the next frame's jitter; `frame_ms` the game's frame time.
  void BeginUpscaleFrame(float frame_ms);
  const char* upscale_name() const { return upscale_ ? upscale_->backend_name() : "none"; }
  bool upscale_active() const { return upscale_ && upscale_->active(); }
  SceneUpscale::Stats TakeUpscaleStats() { return upscale_ ? upscale_->TakeStats() : SceneUpscale::Stats{}; }
  // The real-wheel blur (wheel_passes.cpp): a spinning rim's
  // spokes are drawn as several copies turned back about the axle over the wheel's turn in a game
  // frame, and averaged. From the next draw.
  void set_real_wheels(bool on) { real_wheels_ = on; }
  bool real_wheels() const { return real_wheels_; }











  // The frame being recorded's draws as described so far (exec\draw_transforms.h: the upscaler's
  // camera and objects; reports, debugging).
  const std::vector<exec::DescribedDraw>& frame_draws() const { return frame_draws_; }
  // Anisotropic filtering enhancement (Textures::set_anisotropy; 0 = the game's own).
  void set_anisotropy(uint32_t max) {
    ForgetRepeat();
    textures_.set_anisotropy(max);
  }
  // The game's motion blurs (PC GRAPHICS > MOTION BLUR), both kinds:
  // off, the full-screen pass of the replay cameras (exec::kGameMotionBlurPixelShader) is drawn with identity
  // reprojections, so it copies the scene unblurred, and the pass that mixes the road's grain
  // (exec::kRoadBlurPixelShader) with the sharp map's share 1 and the smeared ones' 0, as the game itself draws it
  // standing still. true = the Xbox 360. From the next draw; the game redraws the road's grain and its mipmaps over
  // four frames.
  void set_game_motion_blur(bool on) {
    ForgetRepeat();
    game_motion_blur_ = on;
  }
  bool game_motion_blur() const { return game_motion_blur_; }
  // The game's vignette (ENHANCEMENTS > PRE-RACE VIGNETTE,
  // which the live renderer applies to the pre-race scene's frames only): off, the tone-map variants
  // that darken the screen's edges (exec\hdr.h, kToneMapShaders with a vignette) are drawn with the
  // vignette's strength 0, which leaves every other part of the composite as it was. true = the
  // Xbox 360. From the next draw.
  void set_vignette(bool on) {
    ForgetRepeat();
    vignette_ = on;
  }
  bool vignette() const { return vignette_; }
  // Anamorphic ultrawide: the frame's 3D views are squeezed horizontally by `factor` (the game's
  // widened camera) and shown that much wider, so the HUD - draws with the HUD's vertex shaders on
  // the screen - is drawn squeezed by the same factor and keeps its proportions. Each HUD draw is
  // squeezed about an anchor point: the left part of the HUD keeps
  // its 16:9 distance from the left edge of the HUD area, the right part from its right edge, the
  // rest stays centred; a panel across the whole width stays stretched. 1 = off.
  // The factor is asked once per frame (BeginHudFrame starts one), at its first HUD draw on the
  // screen: by then the game has set up the frame's camera.
  void set_hud_squeeze_source(std::function<float()> source) { hud_squeeze_source_ = std::move(source); }
  void set_hud_squeeze(float factor) {
    hud_squeeze_source_ = [factor] { return factor; };
  }
  // How much wider than 16:9 the HUD area may be (1 = the centred 16:9 strip; it never exceeds the
  // frame's factor, so a large value = the whole screen). A source is asked with the factor, once
  // per frame (a menu's 3D scene keeps its 2D layer in the 16:9 strip).
  void set_hud_area(float factor) {
    hud_area_ = factor;
    hud_area_source_ = nullptr;
  }
  void set_hud_area_source(std::function<float()> source) { hud_area_source_ = std::move(source); }
  // Whether the frame has a menu's 3D scene, widened or not (asked with the factor). Its 2D layer
  // may bring a full-screen picture (a textured quad across the whole screen, its texture at least
  // 256x128), which covers the scene and would be stretched - the title menu's background with its
  // world map (art is not stretched). menu_picture_in_frame says so at the
  // swap (the game then keeps the screen's camera at 16:9); a wide frame with nothing squeezed yet
  // is shown at 16:9 at once.
  void set_menu_scene_source(std::function<bool()> source) { menu_scene_source_ = std::move(source); }
  // Wider versions of full-screen pictures (exec\wide_art.h), drawn instead of the originals in
  // frames wider than 16:9.
  void set_wide_art(std::vector<WideArtImage> images);
  // The title screen wide. A frame after one that drew the title's car panels (wide art
  // of the title-panel kind) is the title: it has no 3D scene, so the camera's factor is 1, and it
  // gets this source's factor instead (1 keeps it 16:9, pillarboxed, as before). Its 2D layer is
  // then laid out by TitleAnchor / TitlePanelMap: the background's wide art over the whole frame,
  // the car panels' wide images reaching the right edge, the logo and the "Press A" row moved
  // left with the room they get.
  void set_title_squeeze_source(std::function<float()> source) {
    title_squeeze_source_ = std::move(source);
  }
  // fpk (FPK_HUD_TITLE): the frame is recorded as one after a title-layout frame, its panels'
  // wide images `span` guest pixels long (the game's art: 1017.5) - offline, without the wide art.
  void ContinueTitleForTest(float span) {
    title_last_frame_ = true;
    title_span_ = span;
  }
  // The dealership screens wide (exec\dealership_layout.h, dealership.cpp): a frame after
  // one that drew the car strip's tile background together with the garage photo or the
  // manufacturer gradient (known by their texture hashes, not by a frame heuristic) is
  // CAR SELECT, MY CARS or the manufacturer select. With no 3D scene it gets the title's source's
  // factor (the menus' factor) and is laid out by DealershipAnchor. fpk (FPK_HUD_DEALERSHIP): the
  // frame is recorded as one after a dealership frame.
  void ContinueDealershipForTest() { dealer_last_frame_ = true; }
  // fpk (FPK_PREV): whether the frame just rendered makes the next a dealership frame.
  bool dealership_follows() const { return dealer_last_frame_; }
  // fpk (FPK_PREV): what the frame just rendered makes of the next (asked after BeginHudFrame), and
  // that again for a frame after another BeginHudFrame - the dealership layout, SELECT EVENT's
  // places in it, CREATE VINYL GROUP's layout.
  struct FollowsForTest {
    bool dealer = false, event = false, vinyl = false, list = false, lobby = false;
  };
  FollowsForTest follows_for_test() const {
    return {dealer_last_frame_, event_last_frame_, vinyl_last_frame_, list_last_frame_,
            list_lobby_last_};
  }
  void ContinueForTest(const FollowsForTest& f) {
    dealer_last_frame_ = dealer_last_frame_ || f.dealer;
    event_last_frame_ = f.event;
    vinyl_last_frame_ = f.vinyl;
    list_last_frame_ = f.list;
    list_lobby_last_ = f.lobby;
  }
  void set_dealership_options(const dealership::Options& options) { dealer_options_ = options; }
  // The race loading screen wide (exec\loading_layout.h, loading.cpp): a frame after one
  // that drew its background picture (by its texture hash) gets the menus' factor and is laid out
  // by LoadingAnchor; so does one after a loading frame that drew the screen's bottom line and a
  // full-screen panel (its fade-out once the picture is gone, loading::LayoutNextFrame). fpk
  // (FPK_HUD_LOADING): the frame is recorded as one after a loading frame.
  void ContinueLoadingForTest() { loading_last_frame_ = true; }
  void set_loading_options(const loading::Options& options) { loading_options_ = options; }
  // At the swap: the frame was laid out as the race loading screen (its sides are its own, not to
  // be faded with the loading screens' sides).
  bool loading_layout_in_frame() const { return hud_loading_ || hud_tall_loading_; }
  // fpk (FPK_SCENE_TALLER, a test aid): a menu scene's capture holds the camera it was taken with,
  // not the taller one a screen below 16:9 gets live; with this set, a taller menu frame's 3D
  // scene draws are made k as tall about the middle row (the projection a camera k as tall gives,
  // though culled and detailed for the capture's camera), so offline images show the live layout.
  // `unwiden` (above 1): the capture's camera was widened by it (taken on a wide screen); its scene
  // is drawn back at 16:9's width.
  void set_scene_taller_for_test(bool on, float unwiden = 1.0f) {
    scene_taller_for_test_ = on;
    scene_unwiden_for_test_ = unwiden;
  }
  // PAINT's colour picker wide (exec\paint_layout.h, paint.cpp): a menu-scene frame
  // whose camera is the paint section's (asked with the factor) is laid out by PaintAnchor, unless
  // a 2D layout above (the dealership screens: PAINT CAR's part pages) takes it. fpk
  // (FPK_HUD_PAINT): every frame is one.
  void set_paint_scene_source(std::function<bool()> source) { paint_scene_source_ = std::move(source); }
  void set_paint_options(const paint::Options& options) { paint_options_ = options; }
  // The scene held while the game changes a menu's room (exec\scene_hold.h): `source` is
  // asked once per frame at its first tone-map draw, `report` told the frame's state and every
  // measurement (command processor thread). Unset: nothing of it runs.
  void set_scene_hold_source(std::function<SceneHoldRequest()> source,
                             std::function<void(const SceneHoldReport&)> report) {
    scene_hold_.source = std::move(source);
    scene_hold_.report = std::move(report);
    StartSceneHoldPasses();
  }
  bool menu_picture_in_frame() const { return hud_menu_picture_; }
  // Whether the frame is a menu's 3D scene (valid once HudSqueezeOfFrame has been asked).
  bool menu_scene_in_frame() const { return hud_menu_scene_; }
  void BeginHudFrame() {
    // The frame just drawn's help-bar A button, for the app; with the options table's edges.
    const bool table = table_left_ < table_right_ && table_left_ > 0.0f;
    prompt_anchor_.table_left = table ? table_left_ : 0.0f;
    prompt_anchor_.table_right = table ? table_right_ : 0.0f;
    PublishPromptAnchor(prompt_anchor_found_ ? &prompt_anchor_ : nullptr,
                        spinner_anchor_found_ ? &spinner_anchor_ : nullptr);  // and the storage screen's spinner
    prompt_anchor_found_ = false;
    spinner_anchor_found_ = false;
    table_left_ = 2.0f;
    table_right_ = -1.0f;
    ForgetRepeat();
    scene_hold_.new_frame = true;
    LogPaintFrame();
    EndWheelFrame();
    guest_queries_open_ = 0;  // a game's query does not outlive its frame
    hud_squeeze_ = -1.0f;
    hud_squeezed_any_ = false;
    hud_menu_picture_last_ = hud_menu_picture_;
    hud_menu_picture_ = false;
    hud_stretched_rows_.clear();
    hud_masks_.clear();
    hud_boxes_last_.swap(hud_boxes_);
    hud_boxes_.clear();
    PhotoReturnFrame();
    toast_panels_.clear();
    toast_last_ = toast_now_;
    toast_rect_last_ = toast_rect_;
    toast_now_ = false;
    toast_open_ = false;
    toast_band_ = 0;
    hud_title_tiles_last_.swap(hud_title_tiles_);
    hud_edge_draws_last_.swap(hud_edge_draws_);
    hud_edge_draws_.clear();
    // A taller menu's parts (HudAnchorRows): kept from the frame before only when it was one.
    tall_parts_last_.swap(tall_parts_);
    tall_parts_.clear();
    tall_index_built_ = false;
    tall_part_free_ = false;
    tall_straddle_bottom_last_ = tall_straddle_bottom_;
    tall_straddle_top_last_ = tall_straddle_top_;
    tall_straddle_bottom_ = tall_straddle_top_ = false;
    hud_title_tiles_.clear();
    hud_last_glyph_ = {};
    hud_menu_last_frame_ = hud_menu_;
    hud_menu_ = false;
    hud_telemetry_last_frame_ = hud_telemetry_;
    hud_telemetry_ = false;
    hud_button_bar_ = false;
    hud_title_picture_seen_ = false;
    hud_title_modal_ = false;
    hud_title_band_ = 0;
    hud_title_picture_any_ = false;
    hud_title_picture_below_ = false;
    title_last_frame_ = title_this_frame_;
    title_this_frame_ = false;
    title_picture_last_ = title_picture_;
    title_picture_ = false;
    hud_title_ = false;
    hud_snapshot_ = false;
    snapshot_factor_ = 0.0f;
    event_last_frame_ = (dealer_keys_ & kEventCell) &&
                        ((dealer_keys_ & kEventPicture) || hud_event_);
    // A dealership-layout frame that drew the strip's tiles keeps the next frame one
    // too: ENVIRONMENT SELECT's track picture is missing for 2-3 frames at each step
    // through the tracks, and so are the key pictures between TRACK SELECT and it (the
    // layout ended for ~25 ms at every press). The layouts that take over from one
    // (PAINT CAR's pages: PaintFirstDraw) end it. The split-screen pages: the lobby's
    // menu column with its list's header band and its panel's divider, or GAME
    // OPTIONS' shape (its DESCRIPTION divider and both header ticks). (Below 16:9 the
    // same continuations, the frame laid out as a taller menu: tall_dealer_ ...)
    event_last_frame_ = event_last_frame_ ||
                        ((dealer_keys_ & kEventCell) && tall_event_);
    list_lobby_last_ = (dealer_keys_ & kLobbyShape) == kLobbyShape;
    list_last_frame_ = list_lobby_last_ || (dealer_keys_ & kOptionsShape) == kOptionsShape;
    dealer_last_frame_ = ((dealer_keys_ & kDealerTile) &&
                          ((dealer_keys_ & (kDealerBackdrop | kDealerSpan | kDealerBox |
                                            kDealerTrackPicture)) ||
                           hud_dealer_ && !hud_list_ || tall_dealer_)) ||
                         event_last_frame_;
    // CREATE VINYL GROUP: its grid, or - after one of its frames - its layer strip's tiles (a frame
    // without the grid on the way in, live).
    vinyl_last_frame_ = (dealer_keys_ & kVinylGrid) ||
                        ((hud_vinyl_ || tall_vinyl_) && (dealer_keys_ & kDealerTile));
    hud_event_ = false;
    hud_list_ = false;
    hud_list_lobby_ = false;
    hud_vinyl_ = false;
    vinyl_grid_copies_ = 0;
    loading_last_frame_ = loading::LayoutNextFrame((dealer_keys_ & kLoadingPicture) != 0,
                                                   hud_loading_ || hud_tall_loading_,
                                                   loading_line_seen_, loading_full_seen_);
    loading_line_seen_ = loading_full_seen_ = false;
    hud_tall_menu_ = hud_tall_scene_rows_ = hud_tall_loading_ = false;
    tall_dealer_ = tall_event_ = tall_vinyl_ = false;
    menus_tall_k_ = 0.0f;
    loading_scene_sides_pending_ = false;
    hud_loading_ = false;
    hud_paint_ = false;
    hud_first_seen_ = false;
    paint_camera_ = false;
    paint_first_known_ = paint_first_flat_ = paint_switched_ = false;
    paint_row_last0_ = paint_row0_;
    paint_row_last1_ = paint_row1_;
    paint_row0_ = paint_row1_ = 0.0f;
    paint_lines_.line.count = 0;
    paint_line_copies_ = 0;
    dealer_dark_seen_ = false;
    dealer_photo_sides_ = false;
    dealer_blur_seen_ = false;
    dealer_keys_ = 0;
    dealer_panel_last_ = dealer_panel_;
    dealer_panel_ = false;
    hud_dealer_ = false;
    dealer_glyph_ = {};
    dealer_run_.count = 0;
    dealer_lines_.count = 0;
    dealer_strip_pitch_ = 0.0f;
    dealer_modal_ = false;
    dealer_band_ = 0;
    dealer_box_seen_ = false;
    dealer_ground_wanted_ = false;
    dealer_edge_seen_ = false;
  }
  // The factor of this frame (asked now if no HUD draw asked yet).
  float HudSqueezeOfFrame() {
    if (hud_squeeze_ < 0.0f) {
      hud_squeeze_ = hud_squeeze_source_ ? hud_squeeze_source_() : 1.0f;
      hud_source_factor_ = hud_squeeze_;
      if (hud_area_source_) hud_area_ = hud_area_source_();
      hud_menu_scene_ = menu_scene_source_ && menu_scene_source_();
      paint_camera_ = paint_scene_source_ && paint_scene_source_();
      // A taller frame (below 16:9): only a race view's camera makes one, and it keeps
      // its shape - none of the 2D layouts below takes it (each would show it at 16:9, its 3D view
      // squashed: the race HUD's panels can look like a split-screen page's, and a loading screen
      // comes up while its rows still fade to black).
      bool tall = hud_squeeze_ > 0.0f && hud_squeeze_ < 0.999f;
      // Menus below 16:9: laid out as the pause menu is
      // over a taller race (HudAnchorRows, hud_tall_menu_). Only when the menus' factor is below
      // 16:9's, so a 16:9 or wider frame never comes here.
      if (title_squeeze_source_) {
        const float menus = title_squeeze_source_();
        if (menus > 0.0f && menus < 0.999f) menus_tall_k_ = menus;
      }
      if (menus_tall_k_ > 0.0f) {
        const bool screen_2d = (title_last_frame_ || dealer_last_frame_ || list_last_frame_ ||
                                loading_last_frame_ || vinyl_last_frame_);
        if (tall && hud_menu_scene_) {
          // A menu's 3D scene drawn by its camera made taller (aspect.cpp, sub_824BBF20's hook).
          hud_tall_menu_ = true;
        } else if (tall && loading_last_frame_) {
          // The race's taller view behind the loading screen (its fade-out after the hand-over).
          hud_tall_menu_ = hud_tall_loading_ = true;
        } else if (!tall && screen_2d) {
          // A 2D screen the wide layouts take (the title, the shops, the split-screen pages, the
          // race loading screen, CREATE VINYL GROUP): the menus' factor; a 3D view in it, drawn by
          // a 16:9 camera, is placed in the middle band (its scene composite by rows).
          hud_squeeze_ = menus_tall_k_;
          tall = true;
          hud_tall_menu_ = hud_tall_scene_rows_ = true;
          hud_tall_loading_ = loading_last_frame_;
          tall_dealer_ = dealer_last_frame_;
          tall_event_ = event_last_frame_;
          tall_vinyl_ = vinyl_last_frame_;
        }
        if (hud_tall_menu_) hud_area_ = 1.0f;
      }
      if (hud_tall_menu_ != tall_logged_) LogTallMenu();
      // The title screen (set_title_squeeze_source): no 3D scene widened the frame.
      if (!tall && title_last_frame_ && !title_picture_last_ && !hud_menu_scene_ &&
          hud_squeeze_ <= 1.001f && title_squeeze_source_) {
        hud_squeeze_ = std::max(1.0f, title_squeeze_source_());
        hud_title_ = hud_squeeze_ > 1.001f;
      }
      // The dealership screens (ContinueDealershipForTest): no 3D scene widens the frame - except
      // while the menu scene they are entered from (or left for) still renders under the fade:
      // those frames are dealership frames too (else they got the menus' 16:9 strip, alternating
      // with the wide layout for a second or two: the player's seam at x 335).
      if (!tall && dealer_last_frame_ && !hud_title_ && (hud_squeeze_ <= 1.001f || hud_menu_scene_) &&
          title_squeeze_source_) {
        hud_squeeze_ = std::max(hud_squeeze_, std::max(1.0f, title_squeeze_source_()));
        hud_dealer_ = hud_squeeze_ > 1.001f;
        hud_event_ = hud_dealer_ && event_last_frame_;
      }
      // The split-screen pages: 2D pages, never
      // a frame a 3D menu scene widened (its
      // garage menu, was taken by a looser key).
      if (!tall && list_last_frame_ && !hud_title_ && !hud_dealer_ && !hud_menu_scene_ &&
          hud_squeeze_ <= 1.001f && title_squeeze_source_) {
        hud_squeeze_ = std::max(1.0f, title_squeeze_source_());
        hud_dealer_ = hud_squeeze_ > 1.001f;
        hud_list_ = hud_dealer_;
        hud_list_lobby_ = hud_list_ && list_lobby_last_;
      }
      // The race loading screen (ContinueLoadingForTest): the race camera behind it stays 16:9.
      // Only a frame after one that drew its picture, not every frame while the game's loading
      // screen is up: on a long load (the ported Sidewinder) the race's flyover runs before the
      // screen is dismissed, and it was shown wide and stretched, then popped to 16:9 at the
      // dismissal.
      if (!tall && loading_last_frame_ && !hud_title_ && !hud_dealer_ && title_squeeze_source_) {
        hud_squeeze_ = std::max(hud_squeeze_, std::max(1.0f, title_squeeze_source_()));
        hud_loading_ = hud_squeeze_ > 1.001f;
      }
      // CREATE VINYL GROUP: a 2D screen, no 3D scene widens it.
      if (!tall && vinyl_last_frame_ && !hud_title_ && !hud_dealer_ && !hud_loading_ &&
          title_squeeze_source_) {
        hud_squeeze_ = std::max(hud_squeeze_, std::max(1.0f, title_squeeze_source_()));
        hud_vinyl_ = hud_squeeze_ > 1.001f;
      }
      // PAINT's colour picker: the paint section's camera widened the frame.
      hud_paint_ = (hud_menu_scene_ && hud_squeeze_ > 1.001f && !hud_title_ && !hud_dealer_ &&
                    !hud_loading_ && paint_camera_) ||
                   hud_vinyl_;
      // A copy of a wide frame drawn over the whole screen (HudPlacement::kSnapshot: the wait
      // popup, "Saving content" after the title): shown as wide, its 2D layer in the 16:9 strip.
      // A copy of a taller frame (below 16:9) drawn in a 16:9 one is shown as tall.
      if ((!tall && hud_squeeze_ <= 1.001f && snapshot_factor_ > 1.001f) ||
          (std::abs(hud_squeeze_ - 1.0f) <= 0.001f && snapshot_factor_ > 0.0f &&
           snapshot_factor_ < 0.999f)) {
        hud_squeeze_ = snapshot_factor_;
        hud_area_ = 1.0f;
        hud_snapshot_ = true;
        hud_title_ = false;
        hud_dealer_ = false;
        hud_event_ = false;
        hud_list_ = false;
        hud_list_lobby_ = false;
        hud_loading_ = false;
        hud_paint_ = false;
        hud_vinyl_ = false;
      }
      if (hud_title_ != title_logged_ || hud_snapshot_ != snapshot_logged_) LogTitle();
      if (hud_dealer_ != dealer_logged_ || (hud_dealer_ && hud_event_ != event_logged_) ||
          (hud_dealer_ && hud_list_ != list_logged_)) {
        LogDealership();
      }
      if (hud_loading_ != loading_logged_) LogLoading();
      if ((hud_paint_ && !hud_vinyl_) != paint_logged_) LogPaint();
      if (hud_vinyl_ != vinyl_logged_) LogVinylGroup();
    }
    return hud_squeeze_;
  }
  void set_hud_shaders(std::vector<HudShader> shaders) { hud_shaders_ = std::move(shaders); }

  // Records a draw; resolves and draws that cannot be rendered return the reason.
  const char* Draw(const DrawInput& input);
  // PM4_VIZ_QUERY: begins or ends viz query `id` (0-63). The query is a host occlusion query
  // around the draws between begin and end; draws that only feed it (PA_SC_VIZ_QUERY
  // kill_pix_post_hi_z) render without writes. Its answer stays on the GPU: draws conditional on
  // it are predicated. A query the host could not measure (a flush cut it, or a draw feeding it
  // was skipped) answers "visible", as the Xenos plugin does.
  void VizQuery(uint32_t id, bool end);

  // PM4_EVENT_WRITE_ZPD (D3D occlusion queries): the GPU's running sample counters are due at
  // `address` once the work before the event is done. From the first event on, the executor
  // counts the samples its draws pass depth and stencil (a host occlusion query split at every
  // event and command list), and hands each event's running total out once the submission that
  // executed it has completed. The work up to the event is submitted right away, so it usually has
  // by the end of the frame.
  void SampleCountEvent(uint32_t address);
  struct SampleCounts {
    uint32_t address = 0;
    uint64_t samples = 0;  // running total at the event
  };
  std::vector<SampleCounts> TakeSampleCounts() { return std::move(sample_counts_); }
  // The running total of the segments read so far; a replacement executor (a new resolution
  // scale) continues from it, so a query spanning the change never counts backwards.
  uint64_t sample_total() const { return sample_total_; }
  void set_sample_total(uint64_t total) { sample_total_ = total; }

  // Dumps: executing a FramePacket (its snapshots are the memory source).
  void Begin(const ir::FramePacket& packet);
  // Records draw `index` of the packet. Registers are rebuilt for every draw passed in, so draws
  // must be passed in order.
  const char* Draw(size_t index);
  // Applies draw `index`'s registers without rendering it (for draws before a rendered range).
  void Skip(size_t index);
  // Submits everything recorded so far without waiting (the GPU works while recording goes on;
  // up to a few submissions are in flight). Sample counts of the submissions that completed
  // become available (TakeSampleCounts).
  bool Submit();
  // The command processor is about to sleep (`ring_empty`: for more packets, else
  // in a WAIT_REG_MEM): Submit, unless that would change a result - inside a viz query (a submission
  // cuts its host query, which then answers "visible") or with a sample-count segment open at a
  // resolution scale (each segment's count is rounded back to guest samples on its own). Always when
  // the open list holds a resolve written back without a copy (SharedReadback): a guest thread that
  // reads its range waits for this list, and nothing else would submit it while the guest waits
  // (photo mode's FOCUS reads the scene's depth on the game's render thread; the game
  // froze). False if the device is lost.
  bool SubmitBeforeWait(bool ring_empty);
  // Submits and waits until the GPU executed everything (readbacks are then complete).
  bool Flush();

  // A color render target's contents (1x only): host format and tightly packed rows.
  struct Image {
    uint32_t width = 0, height = 0;
    gfx::Format format = gfx::Format::kUnknown;
    uint32_t bytes_per_pixel = 0;
    std::vector<uint8_t> pixels;
  };
  // Reads back the color render target at an EDRAM base with a guest color format (flushes).
  bool ReadColor(uint32_t edram_base, uint32_t color_format, Image* out);
  // Test aid (fpk edramtest, Edram::DebugRoundTrip): the EDRAM buffer after `pattern` (of
  // edram().buffer_bytes()) went through a render target's first `rows` rows and back; returns
  // the tiles tested (0 on failure). Flushes.
  uint32_t DebugEdramRoundTrip(const Edram::Binding& binding, uint32_t rows,
                               const std::vector<uint8_t>& pattern, std::vector<uint8_t>* out);
  // Test aid (FM4_DEBUG_VERIFY_SCALED): scaled texture loads checked so far against 1x loads, and
  // the result words (mismatching texels; first one's x | y << 16, slice | level << 16, bits that
  // differ in red). Flushes. False when the check is off.
  bool DebugScaledVerifyResult(uint32_t* textures, uint32_t result[4]);
  // Reads back mip 0 of the texture bound to a fetch slot by the last draw (flushes; debugging).
  bool ReadBoundTexture(uint32_t slot, Image* out);
  // The same for any texture in the shader resource states (e.g. the frame to present after
  // FadeSwapSides / DrawOverlayText); Image::format is the resource's format.
  bool ReadTexture(gfx::Resource* resource, Image* out);
  // Reads back subresource 0 of a texture in `*state` (flushes; `after`: its state then).
  bool ReadSubresource0(gfx::Resource* resource, gfx::ResourceState* state, gfx::ResourceState after,
                        Image* out);
  // Reads back the depth plane of the 1x depth render target at an EDRAM base (host values:
  // float for D24FS8, as 32-bit words; flushes; debugging).
  bool ReadDepth(uint32_t edram_base, uint32_t depth_format, Image* out);
  // The color render target 0 of the last rendered draw that wrote one (guest EDRAM base and
  // color format); false before any.
  bool last_color_target(uint32_t* edram_base, uint32_t* color_format) const {
    *edram_base = last_color_base_;
    *color_format = last_color_format_;
    return last_color_base_ != UINT32_MAX;
  }

  // A resolve the executor performed: where and what it wrote, and (after a flush) the bytes of
  // the destination extent, for comparison with what Xenos resolved.
  struct ResolveOutput {
    size_t draw = 0;
    uint32_t extent_start = 0, extent_length = 0;
    uint64_t version = 0;
    uint32_t dest_base = 0, dest_offset_x = 0, dest_offset_y = 0, dest_pitch = 0;
    uint32_t width = 0, height = 0, dest_format = 0, dest_endian = 0;
    bool depth = false;
    std::vector<uint8_t> bytes;
  };
  // Resolves performed since the last call (flushes first).
  std::vector<ResolveOutput> TakeResolves();
  // A copy of the shared memory's [address, + length) as the executor left it (flushes).
  bool ReadSharedMemory(uint32_t address, uint32_t length, std::vector<uint8_t>* out);

  // Authoritative rendering (the executor renders for the guest, not beside Xenos): a resolve's
  // input may list its destination as it was before the resolve - kind kVertexBuffer, this slot -
  // which is uploaded first (where the shared memory does not hold the executor's own output of that version
  // already), so the destination extent written back is the guest's outside the resolved
  // rectangle, as with the SDK's readback (RequestRange before the resolve).
  static constexpr uint8_t kDestinationBeforeSlot = 0xFF;
  // The guest-visible bytes of the last resolve's destination extent (`*address`, `*length`):
  // records a copy of it into a readback buffer pair kept per `key` (a destination and its pass in
  // the frame). Delayed: returns the previous copy under the key (the copy is a frame or more old,
  // as the SDK's "fast" readback); otherwise, or when there is no previous copy, flushes, waits and
  // returns this one. Null if the last draw was no resolve with a destination. Valid until the next
  // call with the same key.
  const uint8_t* ReadbackResolve(uint64_t key, bool delayed, uint32_t* address, uint32_t* length);
  // Frees ReadbackResolve's buffers of a key no longer resolved (after their copies are done).
  void ReleaseReadback(uint64_t key);
  // Like ReadbackResolve without waiting: the copy of the last resolve's destination extent goes to
  // the key's next buffer, to be written back once the GPU has made it (LateReadbackBytes: null
  // while it has not; `gone` once a later copy took its buffer).
  // `bytes`, `buffer` and `fence_object`: the copy's mapped buffer (kept alive by `buffer`) and the
  // fence it completes on, for reading it from another thread (its bytes are this copy's until the
  // key's next copy into the same slot: ReadbackNextSlot).
  // `video`: the copy goes to a buffer in video memory instead, which only the GPU
  // reads (`bytes` null): uploads take it from there (MemorySource::PrepareUpload), the CPU through
  // a SnapshotReader.
  struct LateReadback {
    uint64_t key = 0;
    uint32_t slot = 0, address = 0, length = 0;
    bool video = false;
    uint64_t fence = 0;
    const uint8_t* bytes = nullptr;
    gfx::Ref<gfx::Resource> buffer;
    std::shared_ptr<gfx::Fence> fence_object;
    // (SharedReadback): no copy - `buffer` is the shared memory, the bytes at
    // `address` in it (video, slot kNoSlot).
    bool shared = false;
  };
  static constexpr uint32_t kNoSlot = UINT32_MAX;
  bool ReadbackResolveLate(uint64_t key, LateReadback* out, bool video = false);
  // A write-back of the last resolve's destination without a copy: the shared
  // memory itself, read from there if anything ever asks for the bytes (after the GPU passed the
  // last submission, fence). Nothing is recorded.
  bool SharedReadback(uint64_t key, LateReadback* out);
  // The key's copies made so far are no previous copy any more (ReadbackPrevious and a delayed
  // ReadbackResolve pass them over); nothing waits, the buffers stay for its next copies.
  void ForgetReadbackCopies(uint64_t key) {
    if (auto it = readbacks_.find(key); it != readbacks_.end()) {
      for (uint64_t& fence : it->second.fences) fence = 0;
    }
  }
  const uint8_t* LateReadbackBytes(const LateReadback& r, bool* gone);
  // The copy a delayed ReadbackResolve would return for the last resolve, before the
  // next one is recorded: the newest earlier copy under the key the GPU has executed, else the
  // newest earlier one. False when there is none. Nothing is recorded or waited for.
  bool ReadbackPrevious(uint64_t key, LateReadback* out);
  // The bytes of a copy in a readback buffer (ReadbackPrevious, not `video`), once the GPU has made
  // it (waited for; null if a later copy took its buffer or the device failed).
  const uint8_t* ReadbackWait(const LateReadback& r);
  // The last fence value handed to a submission (a copy with a fence up to it can be waited for
  // from another thread).
  uint64_t submitted_fence_value() const { return fence_value_; }
  // Waits until the GPU passed `fence_value` (submitted already); false if the device failed.
  bool WaitForGpu(uint64_t fence_value) { return WaitForFence(fence_value); }
  // What a MemorySource::PrepareUpload lists, as a function (fpk bench emulates the game's).
  using HeldPartsSource =
      std::function<void(uint32_t begin, uint32_t end, std::vector<MemorySource::HeldPart>* held)>;
  // Whether a viz query's host query is open in the current list: a submission now would cut it
  // (it answers "visible", and its conditional draws render).
  bool viz_query_open() const { return viz_host_open_; }
  // The slot the key's next readback copy goes to (its buffer is overwritten then).
  // The key's video copy in slot stands apart from its buffers from now on:
  // the slot gets a new buffer for its next copy instead of the copy being read into the CPU's
  // reach first (a wait for the GPU). The copy keeps its buffer through the write-back that holds
  // it (LateReadback::buffer); uploads take it from there (HeldPart::buffer). False: no video copy
  // in the slot, or the device failed.
  bool DetachVideoCopy(uint64_t key, uint32_t slot);
  uint32_t ReadbackNextSlot(uint64_t key) const {
    auto it = readbacks_.find(key);
    return it == readbacks_.end() ? 0 : it->second.current;
  }

  // Records the load of the frontbuffer the guest presents (texture fetch 0 of `regs`; its base
  // level is `frontbuffer`, a kTextureBase slot 0 reference) for presentation: the texture is
  // readable by shaders once the next Flush executes.
  bool PrepareSwapTexture(const rex::graphics::RegisterFile& regs, const ir::MemoryRef& frontbuffer,
                          Textures::BoundTextureInfo* out);
  // Ultrawide side fade: a copy of the swap texture `in` with its columns outside the centred
  // `keep` fraction of the width multiplied by `visibility`, for presentation (the swap texture is
  // a cached texture later draws may sample). Recorded into the open list after
  // PrepareSwapTexture; false = present `in` as it is.
  // `hudless`: the frame generation's HUD-less copy of the frame (a copy of its own).
  // `rows`: the rows outside the centred `keep` fraction of the height instead (a taller frame's
  // rows above and below its 16:9 band).
  bool FadeSwapSides(const Textures::BoundTextureInfo& in, float keep, float visibility,
                     Textures::BoundTextureInfo* out, bool hudless = false, bool rows = false);
  // At unequal resolution scales the frame's columns are not its shape's (3840 for 3440): a copy of
  // the frame to present at the shape's width and the same height, the guest frame's shape times
  // `frame_wide`, the factor the frame is widened by. False = nothing to do: equal scales, whose
  // frames the presenter stretches as they are, or a frame already in its shape. Recorded after
  // FadeSwapSides, before DrawOverlayText (the text is drawn at the size shown); shown at its
  // PresentStretch. `hudless`: as FadeSwapSides.
  bool ResampleToShape(const Textures::BoundTextureInfo& in, float frame_wide,
                       Textures::BoundTextureInfo* out, bool hudless = false);
  // How much wider than the texture the presenter shows a frame widened by `frame_wide` (below 1:
  // narrower, a taller frame shown at its shape).
  // (Whole scales; a fractional scale of the shape rule shows the texture as it is, B5.)
  float PresentStretch(float frame_wide) const {
    return scale_.x == scale_.y && (frame_wide > 1.001f || (frame_wide > 0.0f && frame_wide < 0.999f))
               ? frame_wide
               : 1.0f;
  }
  // The performance overlay: a copy of the frame to present `in` with up to two lines of text
  // right-aligned in its top-right corner over a darkened backing (the first line larger; digits
  // white, letters grey, '^' / '~' marks and group gaps as exec\overlay_font.h says; Inter
  // SemiBold rasterized at the size shown), sized by the frame's height. `stretch`: how
  // much wider the presenter shows the frame (an anamorphic ultrawide frame), so the glyphs keep
  // their shape. `output_aspect`: the window's shape (width / height; 0 = the frame's own) - a frame
  // shown with bars in it is copied into one of the window's shape, black around it, so the text
  // sits in the window's corner; the presenter is then given the copy's shape.
  // Recorded after PrepareSwapTexture and FadeSwapSides; false = present `in` as it is.
  bool DrawOverlayText(const Textures::BoundTextureInfo& in, const std::vector<std::string>& lines,
                       float stretch, float output_aspect, Textures::BoundTextureInfo* out);
  // The in-game guide's backdrop (shaders\backdrop_blur.hlsl): a copy of the frame to present blurred
  // (a Gaussian at a quarter of its size, `radius` the blur's reach as a share of the frame's height: two sigmas)
  // and darkened by `dim`, mixed with the frame by `strength` (0..1, the fade). Recorded after DrawOverlayText (the
  // performance read-out blurs with the frame), before the HDR encoding; false = present `in` as it is (strength
  // 0, or a pass failed).
  bool BlurBackdrop(const Textures::BoundTextureInfo& in, float strength, float radius, float dim,
                    Textures::BoundTextureInfo* out);

  // HDR output (exec\hdr.h). Set between frames; off (the default) changes nothing.
  // On, each tone-map draw is followed by its HDR counterpart (RecordHdrToneMap).
  void set_hdr(const HdrOutput& hdr) {
    ForgetRepeat();
    hdr_ = hdr;
    if (!hdr.enabled) {
      hdr_cover_.target = nullptr;
      hdr_cover_failed_ = false;
    }
  }
  const HdrOutput& hdr() const { return hdr_; }
  // The gamma ramp the presenter puts the SDR frontbuffer through (HdrLinearTable*): the SDR part
  // of the HDR picture looks as the SDR frame does. The identity until set.
  void set_hdr_linear_table(const HdrLinearTable& table) { hdr_linear_ = table; }
  // At the swap, after PrepareSwapTexture: the frame to present as an HDR picture (16-bit float,
  // display-linear BT.709, 1 = the paper white) from the frontbuffer `in` and this frame's
  // tone-map passes; the side fade and the overlay can go over it. Then EncodeHdr: the HDR10 signal
  // for the presenter (R10G10B10A2, BT.2020 PQ, red in the lowest bits; GpuSwapSource::hdr10).
  bool ComposeHdr(const Textures::BoundTextureInfo& in, Textures::BoundTextureInfo* out);
  // `hudless`: the frame generation's HUD-less copy (a copy of its own).
  bool EncodeHdr(const Textures::BoundTextureInfo& in, Textures::BoundTextureInfo* out,
                 bool hudless = false);

  // Frame generation (exec\framegen.h). On: the tone-map passes
  // run without HDR too (the HUD-less copy reads their `reference`; the 2D layer's coverage only
  // with HDR). Set between frames.
  void set_frame_generation(bool on) {
    ForgetRepeat();
    framegen_ = on;
  }
  bool frame_generation() const { return framegen_; }
  // At the swap, after PrepareSwapTexture and before ComposeHdr: the frame `in` without its HUD and
  // menus, from this frame's tone-map passes - SDR: the frontbuffer's 10-bit codes (R10G10B10A2,
  // the default channel order; the presenter's gamma ramp still to come); `hdr`: the HDR picture
  // ComposeHdr would make with no 2D layer (EncodeHdr next). False: none (no tone-map pass).
  bool FrameGenHudless(const Textures::BoundTextureInfo& in, bool hdr,
                       Textures::BoundTextureInfo* out);
  // Without HDR (no ComposeHdr): the frame's tone-map passes end here.
  void EndFrameGenToneMaps();
  // The frame's scene depth, motion vectors and camera in the screen's orientation (FrameGenInputs),
  // recorded after its upscaled scene; false when the frame has none (no upscaled scene with a
  // camera, or no tone-map draw mapping it to the screen).
  bool MakeFrameGenInputs(FrameGenInputs* out);
  // Tone-map passes recorded since the last ComposeHdr (fpk, logs), and the host-pixel rectangle
  // (x0, y0, x1, y1) the last frame's passes covered.
  uint32_t hdr_tonemaps() const { return hdr_tonemaps_; }
  const std::array<int32_t, 4>& hdr_rect() const { return hdr_rect_; }
  // Test aid (fpk FPK_HDR_MARKER): after each tone-map pass, the game's
  // render target there is cleared to kHdrMarker - the frontbuffer then differs from the marker
  // exactly where a 2D draw changed it, whatever the scene under it.
  static constexpr float kHdrMarker[4] = {1.0f, 0.0f, 1.0f, 1.0f};
  void set_hdr_debug_marker(bool marker) { hdr_debug_marker_ = marker; }
  // Test aid: the last tone-map passes' results (16-bit float HDR scene, 10-bit SDR reference,
  // 8-bit 2D layer coverage).
  gfx::Resource* hdr_scene_texture() const { return hdr_scene_.get(); }
  gfx::Resource* hdr_reference_texture() const { return hdr_reference_.get(); }
  gfx::Resource* hdr_coverage_texture() const { return hdr_coverage_.get(); }
  // Panorama capture (fpk scene): what the frame's first tone-map draw reads - the HDR
  // scene before the tone map, its exposure measurement - and how: the quad's mapping of a screen
  // host pixel p to the scene's coordinate ((p + 0.5) * uv_map.xy + uv_map.zw), the scene fetch's
  // exponent adjustment, the constants of the exposure and the curve (hdr_tonemap.hlsl names
  // them). Noted while set_note_tonemap_inputs is on; the textures stay valid until the frame's
  // textures change (read them right after the flush).
  struct ToneMapInputs {
    bool valid = false;
    size_t draw = 0;
    uint64_t pixel_shader = 0;
    Textures::BoundTextureInfo scene, exposure;
    float uv_map[4] = {};
    float scene_adjust = 1.0f;
    float vs_c2[4] = {}, vs_c3[4] = {}, vs_c4[4] = {}, vs_c5[4] = {}, vs_c6[4] = {}, vs_c255[4] = {};
    float hable_ab[4] = {}, hable_c[4] = {};
    int32_t rect[4] = {};  // the screen rectangle the draw covers, guest pixels
  };
  void set_note_tonemap_inputs(bool on) {
    note_tonemap_ = on;
    tonemap_inputs_ = {};
  }
  const ToneMapInputs& tonemap_inputs() const { return tonemap_inputs_; }
  // Frames ComposeHdr showed in SDR because their 2D layer's coverage was not known, and the last
  // draw that made it so (HdrCoverageLost).
  uint64_t hdr_coverage_lost_frames() const { return hdr_cover_lost_frames_; }
  const std::string& hdr_coverage_lost_reason() const { return hdr_cover_lost_reason_; }

  // How often DrawGuest found state or data already in place in the open list (calls and uploads
  // left out); counted per draw.
  struct Reuse {
    uint64_t draws = 0;
    uint64_t pipeline = 0, root_signature = 0, render_targets = 0, viewport = 0, scissor = 0;
    uint64_t constants = 0, constants_total = 0;  // constant buffers reused / bound
    uint64_t srv_tables = 0, srv_tables_total = 0, sampler_tables = 0, sampler_tables_total = 0;
    uint64_t index_buffer = 0, root_arguments_skipped = 0;
  };
  const Reuse& reuse() const { return reuse_; }
  void ResetReuse() { reuse_ = {}; }

  // CPU time per phase of recording (and in Flush, submission and the wait for the GPU).
  enum Phase {
    kPhasePipeline,     // Pipelines::Prepare
    kPhaseUpload,       // guest memory into the shared memory
    kPhaseTextures,     // texture binding and loads
    kPhaseEdram,        // render target binding (EDRAM tile transfers)
    kPhaseState,        // fixed-function state, system and float constants
    kPhaseDescriptors,  // SRV/sampler tables
    kPhaseSubmit,       // index buffer and the draw call
    kPhaseResolve,
    kPhaseFlush,
    kPhaseCount
  };
  struct Stats {
    uint32_t draws = 0, resolves = 0, uploads = 0, reset_rewrites = 0, flushes = 0;
    // SubmitBeforeWait, [0] the stream's waits, [1] an empty ring: the calls, the
    // submissions they made, and the draws those submitted.
    std::array<uint32_t, 2> waits{}, wait_submissions{}, wait_draws{};
    // Of those submissions, the ones only a resolve without a copy in the open list made.
    uint32_t shared_readback_submissions = 0;
    uint32_t converted_draws = 0;  // triangle fans and line loops
    uint32_t hud_squeezed = 0;     // HUD draws squeezed for an ultrawide frame
    // Viz queries answered on the GPU / answered "visible" unmeasured; draws that only fed one;
    // draws predicated on one.
    uint32_t viz_queries = 0, viz_unmeasured = 0, viz_tests = 0, viz_predicated = 0;
    uint32_t sample_count_events = 0;
    // ReadbackResolve calls, the ones that waited for this copy, and bytes copied.
    uint32_t readbacks = 0, readback_waits = 0;
    uint64_t upload_bytes = 0, readback_bytes = 0;
    // Copies kept in video memory, and upload bytes taken from such copies.
    uint32_t video_copies = 0;
    uint32_t video_copies_detached = 0, detached_uploads = 0;  // DetachVideoCopy, uploads from them
    uint64_t video_copy_bytes = 0, held_upload_bytes = 0;
    // Upload bytes left as the shared memory holds them: a pending write-back's copy not made yet
    // (MemorySource::HeldPart::in_place).
    uint64_t in_place_upload_bytes = 0;
    // Resources released with submissions (freed once the GPU is done with them).
    uint32_t released = 0;
    // REAL WHEELS' blur copies drawn again with their own correction (RepeatWheelCopy).
    uint32_t wheel_repeats = 0;
    // Guest draws drawn as the draw before them with their own index range (RepeatDraw), and
    // the repeat claims FM4_DEBUG_DRAW_REPEAT=verify checked, and found false.
    uint32_t draw_repeats = 0, draw_repeat_claims = 0, draw_repeat_mismatches = 0;
    // The write-backs' waits for the GPU (WaitForWriteback): for a previous copy in a readback
    // buffer, a buffer to replace, an exact copy, a key's buffers to free.
    std::array<uint32_t, 4> writeback_waits{};
    std::array<int64_t, 4> writeback_wait_ns{};
    // Render target memory let go while unused (Edram::ReleaseIdle).
    uint64_t render_target_bytes_released = 0;
    // GPU time of the submissions that completed (timestamps at their start and end).
    int64_t gpu_ns = 0;
    std::map<std::string, uint32_t> skipped;
    std::array<int64_t, kPhaseCount> phase_ns{};
  };
  static const char* PhaseName(Phase phase);
  // Whether Stats::phase_ns is timed (every executor of the process; on by default). The game turns
  // it off unless the pass CSV or FM4_DEBUG_PHASE_TIMING asks for the phases.
  static void SetPhaseTiming(bool on);
  static bool PhaseTiming();
  // FM4_DEBUG_DRAW_DIGEST (test aid): a digest of the float constants the last Draw's shaders
  // read (as uploaded, both stages), so a comparison of the game's computed values sees only what a draw uses.
  void SetConstantsDigest(bool on) { constants_digest_on_ = on; }
  uint64_t ConstantsDigest() const { return constants_digest_; }
  // What the executor holds now (for watching growth over a long session).
  struct Resources {
    size_t uploaded_ranges = 0, native_writes = 0, readback_keys = 0, submissions_in_flight = 0,
           allocators = 0;
    // FM4_DEBUG_VERIFY_MEMORY: ranges compared, differing, differing only inside resolve extents;
    // textures created from bytes uploaded earlier.
    uint64_t verify_checks = 0, verify_mismatches = 0, verify_resolve_differences = 0,
             verify_textures_from_old_uploads = 0;
  };
  // Asks the cache for the line UploadMemory reads first for the range [address, address + length),
  // ahead of the draw; no other effect.
  void PrefetchUpload(uint32_t address, uint32_t length) const {
    uploaded_.Prefetch(uint64_t(address) << 32 | length);
  }
  Resources resources() const {
    return {uploaded_.size(),   native_writes_.size(),   readbacks_.size(),
            in_flight_.size(),   allocators_.size(),      debug_stats_[0],
            debug_stats_[1],     debug_stats_[2],         debug_stats_[3]};
  }
  // Video memory the executor holds besides textures and pipelines, in bytes (the report's).
  struct MemoryUse {
    uint64_t render_targets = 0, load_scratch = 0, scaled_resolves = 0, writeback_video = 0,
             writeback_readback = 0;
  };
  MemoryUse memory_use() const {
    MemoryUse m;
    m.render_targets = edram_.RenderTargetBytes();
    m.load_scratch = textures_.scratch_arena_size();
    m.scaled_resolves = scaled_resolves_.bytes();
    for (const auto& [key, rb] : readbacks_) {
      for (uint32_t s = 0; s < kReadbackSlots; ++s) {
        m.writeback_video += rb.video_sizes[s];
        m.writeback_readback += rb.sizes[s];
      }
    }
    return m;
  }
  // Render targets unused for this many seconds give their memory back (0: kept).
  void set_render_target_idle_seconds(uint32_t seconds) { render_target_idle_seconds_ = seconds; }
  void set_load_scratch_growth(bool grow) { textures_.set_scratch_growth(grow); }
  void ResetStats() { stats_ = {}; }
  const Stats& stats() const { return stats_; }
  const Pipelines& pipelines() const { return *pipelines_; }
  const Textures& textures() const { return textures_; }
  const ScaledResolves& scaled_resolves() const { return scaled_resolves_; }
  const Edram& edram() const { return edram_; }

 private:
  // Memory the executor's resolves wrote: [start, end) holds the executor's bytes for this version.
  struct NativeWrite {
    uint32_t start, end;
    uint64_t version;
    uint32_t resolved = 0;  // seconds_ at the resolve
  };
  struct PendingResolve {
    ResolveOutput output;
    gfx::Ref<gfx::Resource> readback;
  };

  bool BeginList();
  // A command allocator the GPU is done with (waits if needed); -1 on failure.
  int AcquireAllocator();
  // Makes room for `upload` bytes and `views` descriptors in the open list: submits it first when
  // it already holds a quarter of either ring.
  bool ReserveRoom(uint64_t upload, uint32_t views);
  uint64_t frame_number_ = 0;  // frames ended (EndFrame)
  // The guest draws of the frame being recorded, described (exec\draw_transforms.h) for the
  // upscaler's camera and motion and the real-wheel blur.
  std::vector<exec::DescribedDraw> frame_draws_;
  uint64_t UploadTail() const { return upload_tail_; }
  uint64_t ViewsTail() const { return views_tail_; }
  // Waits for ring space: for the oldest submission.
  bool WaitForRingSpace();
  // Frees what completed submissions kept in use (ring space, allocators, resources) and reads
  // their sample counts.
  void RetireCompleted();
  // Waits for the oldest submission in flight (false when none is).
  bool WaitForOldestSubmission();
  // Draw without the periodic submission: a guest draw, or a draw feeding a viz query.
  const char* DrawOrTest(const DrawInput& input);
  const char* DrawOrTestUnpatched(const DrawInput& input);
  // A guest draw, and for a transparent effect of the scene (IsTransparentEffect) what the
  // upscaler needs of it: its draw again into the mask target, or the scene copied
  // before the frame's first one.
  const char* DrawGuest(const DrawInput& input);
  const char* DrawGuestEffects(const DrawInput& input);
  const char* DrawGuestOne(const DrawInput& input);
  // Whether a draw is one of the scene's transparent effects: premultiplied over-blended (ONE,
  // INV_SRC_ALPHA) onto the scene's colour, depth-tested without depth writes (the tyre smoke).
  static bool IsTransparentEffect(const rex::graphics::RegisterFile& regs);
  // The mask pass's registers (SceneUpscale::Reactive::kMask).
  std::unique_ptr<rex::graphics::RegisterFile> mask_regs_;
  // Ends the open viz query: its host query's answer (or "visible") into viz_results_.
  void EndVizQuery();
  // Sample counting segments: one host occlusion query each, resolved into sample_readback_.
  void OpenSampleSegment();
  void EndSampleSegment();
  // Once the first `segments` segments are readable: the running totals of the events they
  // cover into sample_counts_.
  void ReadSampleSegments(uint64_t segments);
  DescriptorRange AllocateViews(uint32_t count);
  static DescriptorRange AllocateViewsThunk(void* self, uint32_t count) {
    return static_cast<Executor*>(self)->AllocateViews(count);
  }
  // Allocates upload memory (flushes when the ring is full); null if the request can never fit.
  uint8_t* AllocateUpload(uint64_t size, uint64_t alignment, gfx::GpuAddress* gpu,
                          uint64_t* offset);
  bool UploadMemory(const DrawInput& input, std::array<Textures::Versions, 32>* texture_versions);
  const char* Resolve(const DrawInput& input);
  // Raised by every packet, upload, frame start and end and swap: a resolve one
  // after the last resolve's (last_resolve_serial_; 0: none) followed it with nothing in between.
  uint64_t input_serial_ = 0, last_resolve_serial_ = 0;
  // A resolve's destination for the textures it is written into (false: not a
  // 2D destination of 4-byte texels); MemorySource::Unchanged for them.
  static bool HostResolveDestination(const rex::graphics::RegisterFile& regs,
                                     const rex::graphics::draw_util::ResolveInfo& info, uint64_t version,
                                     bool scaled, Textures::ResolveDestination* out);
  void CheckHostResolveSpace();
  MemorySource* host_source_ = nullptr;
  uint64_t packet_generation_ = 0, host_generation_ = 0;
  static bool UnchangedThunk(void* self, uint32_t address, uint32_t length, uint64_t version) {
    MemorySource* source = static_cast<Executor*>(self)->memory_source_;
    return source && source->Unchanged(address, length, version);
  }
  uint32_t EstimateScreenSpaceRows(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                                   uint32_t vertex_count);
  // A draw of one axis-aligned screen-space rectangle (the XDK's clears): the guest
  // pixel columns it reaches (Edram::Overwrite's reach), and where it writes everything - colour
  // unblended with every channel, depth ALWAYS with writes, stencil ALWAYS / REPLACE writing all
  // bits, no pixel kills, alpha test or sample mask, filled - the guest pixels it covers whole
  // (its x0 ... y1), so nothing there needs loading first. False: not such a draw. `flat`: whether
  // it is the XDK's clear writing one colour (`flat_color`) and depth (vertex `z`) everywhere.
  // `host_clip`: for such a clear at a rational raster, the host edges of its right and bottom guest
  // edges where those are whole guest pixels (else INT32_MAX): the draw's scissor ends there, so the
  // clear ends with its last guest pixel's block instead of part-way into the next one's first host
  // pixel (half its samples on a 4x target, and the tile column beyond reached for it).
  bool RectDraw(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                const rex::graphics::DxbcShader* ps, const Pipelines::DrawPipeline& dp,
                const rex::graphics::draw_util::ViewportInfo& viewport,
                const rex::graphics::draw_util::Scissor& scissor, uint32_t pitch, Ratio raster_x,
                Ratio raster_y, Edram::Overwrite* out, bool* flat, float* z, float* flat_color, gfx::Rect* host_clip);
  // The EDRAM dwords the XDK's clear writes into the bound render
  // targets (RectDraw's flat colour and depth): into `overwrite`'s
  // constants where the host's conversion of them is exact.
  void ClearConstants(const rex::graphics::RegisterFile& regs, const Pipelines::DrawPipeline& dp,
                      const rex::graphics::draw_util::ViewportInfo& viewport, const uint32_t* slots,
                      size_t binding_count, float z, const float color[4],
                      Edram::Overwrite* overwrite);
  // The bytes of the first memory reference of a kind (and slot) the draw lists, or null.
  const uint8_t* FindBytes(const DrawInput& input, ir::MemoryKind kind, uint32_t slot,
                           const ir::MemoryRef** ref_out = nullptr);
  // Forgets what the shared memory holds in [start, end) (it was overwritten).
  void InvalidateUploads(uint32_t start, uint32_t end);
  void TransitionSharedMemory(gfx::ResourceState state);
  // A buffer of the readback heap, in the copy destination state (null: failed).
  gfx::Ref<gfx::Resource> ReadbackBuffer(uint64_t size) {
    return device_.CreateBuffer({size, gfx::HeapType::kReadback, false, gfx::ResourceState::kCopyDest});
  }
  void Transition(gfx::Resource* resource, gfx::ResourceState& current, gfx::ResourceState state);

  gfx::Device& device_;
  ResolutionScale scale_;
  ScaledResolves scaled_resolves_;  // what resolves wrote at the scale (unused at scale 1)
  std::unique_ptr<Pipelines> own_pipelines_;  // when none were passed in
  Pipelines* pipelines_ = nullptr;
  Textures textures_;
  exec::DrawRegisters registers_;
  const ir::FramePacket* packet_ = nullptr;

  // Command pools, each free once the fence of the submission that used it passed.
  struct Allocator {
    gfx::Ref<gfx::CommandPool> allocator;
    uint64_t fence = 0;
  };
  std::vector<Allocator> allocators_;
  uint32_t allocator_ = 0;  // the open list's
  std::shared_ptr<gfx::Fence> fence_;  // shared with the write-backs' readers (LateReadback)
  // What the executor records into: the native list at once, or a worker replaying a log of the
  // calls (set_deferred_recording). Destroyed before the fence.
  std::unique_ptr<gfx::CommandList> list_;
  uint64_t fence_value_ = 0;  // the last submission's
  bool list_open_ = false;
  uint32_t draws_since_submit_ = 0, draws_per_submission_ = 400;
  // Submissions the GPU may still be executing, oldest first: the ring positions their
  // allocations end at, the sample segments ended before them, and resources they use that the
  // executor no longer holds (texture load scratch, retired textures), and the vendor SDK calls
  // recorded into them (externals_).
  struct Submission {
    uint64_t fence = 0;
    uint64_t upload_end = 0, views_end = 0;
    uint64_t sample_segments = 0;
    uint32_t timestamps = 0;  // its start and end timestamps' first query index
    std::vector<gfx::Ref<gfx::Resource>> releases;
    std::vector<std::shared_ptr<gfx::CommandList::External>> externals;
  };
  std::deque<Submission> in_flight_;
  // GPU timing (Stats::gpu_ns): a timestamp pair per submission, slot n % kTimestampSlots.
  static constexpr uint32_t kTimestampSlots = 1024;
  gfx::Ref<gfx::QueryHeap> timestamp_heap_;
  gfx::Ref<gfx::Resource> timestamp_readback_;
  const uint64_t* timestamp_mapping_ = nullptr;
  uint64_t timestamps_used_ = 0;
  double ns_per_timestamp_ = 0.0;

  gfx::Ref<gfx::Resource> shared_memory_;
  gfx::GpuAddress shared_memory_address_ = 0;
  gfx::ResourceState shared_memory_state_ = gfx::ResourceState::kCopyDest;
  // The version uploaded for each (address, length) range, and the invalidation stamp then. A
  // resolve overwriting shared memory stamps its 4 KB pages (and their 256 KB blocks, the newest
  // stamp of their pages): a range with a newer stamp in any of its pages is uploaded again (a
  // live session holds many thousands of ranges; a resolve must not scan them).
  using Uploaded = exec::Uploaded;
  using UploadedTable = exec::UploadedTable;
  UploadedTable uploaded_;
  // A prune of it under way (PruneUploadedSome: a slice at each submission), and for the
  // development build's log line the walk's start size, time and slices.
  bool uploaded_walk_ = false;
  size_t uploaded_walk_before_ = 0;
  double uploaded_walk_ms_ = 0, uploaded_walk_longest_ms_ = 0;
  uint32_t uploaded_walk_slices_ = 0;
  // FM4_DEBUG_VERIFY_MEMORY: the hash of the guest bytes at each range's upload (debug_verify_ only).
  std::unordered_map<uint64_t, uint64_t> uploaded_debug_hash_;
  // FM4_DEBUG_GPU_DRAW_TAGS: the tag of each shader pair (vertex, pixel microcode hash) drawn.
  std::map<std::pair<uint64_t, uint64_t>, uint16_t> draw_tags_;
  // FM4_DEBUG_VERIFY_MEMORY (a test aid): ranges a draw reads without an upload - the shared
  // memory is assumed to hold their version - are read back and compared with guest memory: all
  // the texture ranges of a draw that created a texture, and a sample of the rest. A difference
  // outside the executor's resolves' extents is a bookkeeping error here (or a guest write the memory
  // versions missed, when the guest bytes no longer hash as they did at the upload).
  struct DebugCheck {
    uint64_t fence = 0, offset = 0;
    ir::MemoryRef ref;
    std::vector<uint8_t> guest;
    std::vector<NativeWrite> native_writes;  // overlapping the range
    Uploaded uploaded;
    uint64_t uploaded_debug_hash = 0;  // of the guest bytes at the range's upload
    bool texture_created = false;
  };
  bool debug_verify_ = false;
  // FM4_DEBUG_VERIFY_IN_PLACE (a test aid): each part an upload left in place is
  // checked against its write-back's copy once the GPU has made both (DebugCompareInPlace).
  struct InPlaceCheck {
    MemorySource::HeldPart part;
    gfx::Ref<gfx::Resource> shared;  // the shared memory's bytes at the upload
    uint64_t fence = 0;
  };
  void DebugRecordInPlace(const MemorySource::HeldPart& part);
  void DebugCompareInPlace(uint64_t completed);
  bool debug_verify_in_place_ = false;
  std::vector<InPlaceCheck> in_place_checks_;

 public:
  struct InPlaceStats {
    uint64_t checked = 0, differing = 0, lost = 0, bytes = 0;
  };
  const InPlaceStats& in_place_stats() const { return in_place_stats_; }

 private:
  InPlaceStats in_place_stats_;
  gfx::Ref<gfx::Resource> debug_readback_;
  const uint8_t* debug_readback_mapping_ = nullptr;
  uint64_t debug_readback_used_ = 0;
  std::vector<DebugCheck> debug_checks_;
  std::vector<ir::MemoryRef> debug_skipped_;  // the last UploadMemory's ranges already uploaded
  uint64_t debug_sample_ = 0;
  uint64_t debug_stats_[4] = {};  // Resources::verify_*
  uint32_t debug_logged_ = 0;
  void DebugVerifyShared(const ir::MemoryRef& ref, bool texture_created);
  void DebugCompare();
  // Seconds since the executor was created, at the last submission; ranges and resolve
  // destinations nothing used for minutes are forgotten once there are many (a forgotten range is
  // uploaded again when next read).
  uint32_t seconds_ = 0, pruned_seconds_ = 0;
  std::chrono::steady_clock::time_point created_ = std::chrono::steady_clock::now();
  void PruneUnused();
  void PruneUploadedSome();
  static constexpr uint32_t kInvalidationPageShift = 12, kInvalidationBlockShift = 18;
  std::vector<uint64_t> invalidated_pages_, invalidated_blocks_;
  uint64_t invalidation_stamp_ = 0;
  bool InvalidatedSince(uint32_t address, uint32_t length, uint64_t stamp) const;
  // Every write this executor records into the shared memory (an upload's copy, a
  // resolve), stamped by page and by block, for the texture cache's partial reloads
  // (Textures::set_shared_writes). Stamps start at 1.
  std::vector<uint64_t> shared_written_pages_, shared_written_blocks_;
  uint64_t shared_write_stamp_ = 1;
  void NoteSharedWrite(uint32_t start, uint32_t end);
  static uint64_t SharedWriteStampThunk(void* self) { return static_cast<Executor*>(self)->shared_write_stamp_; }
  static bool SharedWrittenSinceThunk(void* self, uint32_t address, uint32_t length, uint64_t stamp);
  MemorySource* memory_source_ = nullptr;
  // A dump's snapshots by (range, version), as the memory source for Begin/Draw(index).
  class PacketMemory : public MemorySource {
   public:
    void Reset(const ir::FramePacket& packet);
    const uint8_t* Bytes(const ir::MemoryRef& ref) override;

   private:
    std::unordered_map<uint64_t, std::vector<const ir::MemorySnapshot*>> snapshots_;
  };
  PacketMemory packet_memory_;

  // The upload buffer and the shader-visible view heap are rings: positions only grow (the
  // offset is the position modulo the ring size); space before the tail is free - the GPU is done
  // with it - and the open list allocated [*_submitted_, *_head_).
  gfx::Ref<gfx::Resource> upload_;
  gfx::GpuAddress upload_address_ = 0;
  uint8_t* upload_mapping_ = nullptr;
  uint64_t upload_head_ = 0, upload_submitted_ = 0, upload_tail_ = 0;
  // The clip correction (kRootClipCorrection) of draws as the game draws them: zeros.
  gfx::Ref<gfx::Resource> clip_correction_zeros_;
  gfx::GpuAddress clip_correction_zeros_address_ = 0;

  gfx::Ref<gfx::DescriptorHeap> view_heap_, sampler_heap_;
  gfx::CpuDescriptor view_cpu_, sampler_cpu_;  // their starts
  gfx::GpuDescriptor view_gpu_, sampler_gpu_;
  // View heap slots 0-1: the shared memory SRV and a null UAV (the table every draw binds); the
  // ring follows.
  static constexpr uint32_t kReservedViews = 2;
  uint64_t views_head_ = 0, views_submitted_ = 0, views_tail_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t view_size_ = 0, sampler_size_ = 0;
  // Sampler tables by their descriptions: written into the sampler heap once and reused by every
  // draw that needs the same list (the heap holds 2048 samplers; a frame has few distinct
  // tables). Cleared, after a flush, when the heap is full.
  struct SamplerTable {
    std::vector<gfx::SamplerDesc> descs;
    uint32_t first = 0;
  };
  std::unordered_multimap<uint64_t, SamplerTable> sampler_tables_;
  gfx::GpuDescriptor SamplerTableFor(const gfx::SamplerDesc* descs, uint32_t count);
  gfx::Ref<gfx::DescriptorHeap> rtv_heap_;  // the null RTV
  gfx::CpuDescriptor null_rtv_{};

  Edram edram_;
  bool chain_ = false;
  bool capture_resolves_ = true;
  float hud_squeeze_ = -1.0f;  // this frame's, -1 = not asked yet
  float hud_area_ = 1.0f;
  std::function<float()> hud_squeeze_source_, hud_area_source_;
  std::function<bool()> menu_scene_source_;
  std::unique_ptr<WideArt> wide_art_;
  // The title screen (set_title_squeeze_source): its car panels were drawn in this / the last
  // frame; this frame is laid out as the title; how far the panels' wide images reach (16:9 guest
  // pixels from the panels' left edge, the widest seen).
  std::function<float()> title_squeeze_source_;
  bool title_this_frame_ = false, title_last_frame_ = false, hud_title_ = false;
  bool title_logged_ = false, snapshot_logged_ = false;  // the states last logged (LogTitle)
  // A full-screen picture without wide art over the title (the attract movie): this / last frame.
  bool title_picture_ = false, title_picture_last_ = false;
  void LogTitle();
  // Full-frame (1280x720) colour resolves made in wide frames: destination address -> the
  // frame's factor. A later full-screen copy of one (HudPlacement::kSnapshot) gives its frame
  // that factor (snapshot_factor_, hud_snapshot_).
  std::map<uint32_t, float> wide_resolves_;
  float snapshot_factor_ = 0.0f;
  bool hud_snapshot_ = false;
  float title_span_ = 0.0f;
  // The dealership screens (ContinueDealershipForTest, DealershipAnchor): the key textures this
  // frame drew; the last frame was one; this frame is laid out as one; the state last logged.
  static constexpr uint32_t kDealerTile = 1, kDealerBackdrop = 2, kDealerSpan = 4;
  static constexpr uint32_t kDealerBox = 16;  // the shop's 3D car in the view
  // ENVIRONMENT SELECT's track picture over the view, or QUICK UPGRADE's class
  // picture there: a key with the tile.
  static constexpr uint32_t kDealerTrackPicture = 32;
  // SELECT EVENT: its series picture in the right-hand panel and its event
  // grid's cells. Both make the next frame a SELECT EVENT frame (the dealership layout with
  // dealership::kSelectEventGeometry); after one, the cells alone do (the series picture is the
  // series' own and may be missing for a frame while it loads).
  static constexpr uint32_t kEventPicture = 64, kEventCell = 128;
  // CREATE VINYL GROUP's canvas grid: the next frame is laid out by the paint
  // layout (PaintAnchor, hud_vinyl_) at the menus' factor.
  static constexpr uint32_t kVinylGrid = 256;
  // The split-screen pages (dealership::ClassifyListPage): SPLIT-SCREEN LOBBY's menu
  // column picture (kLobbyColumn; shared with the pause menu, My Profile, VIEW PHOTOS) with its
  // list's header band and its panel's divider (kLobbyShape); GAME OPTIONS' shape (kOptionsShape:
  // its DESCRIPTION divider and its header's two ticks); all in one frame
  // (dealership::ListPageShape). The next frame is laid out with the pages' places (the
  // dealership layout, hud_list_; the lobby's geometry after the lobby, hud_list_lobby_). The
  // state last logged.
  static constexpr uint32_t kOptionsDivider = 512, kOptionsTickLeft = 1024, kOptionsTickRight = 2048;
  static constexpr uint32_t kOptionsShape = kOptionsDivider | kOptionsTickLeft | kOptionsTickRight;
  static constexpr uint32_t kLobbyColumn = 4096, kLobbyBand = 8192, kLobbyDivider = 16384;
  static constexpr uint32_t kLobbyShape = kLobbyColumn | kLobbyBand | kLobbyDivider;
  bool list_last_frame_ = false, list_lobby_last_ = false, hud_list_ = false, hud_list_lobby_ = false;
  bool list_logged_ = false;
  // The tallest tile background that counts as a strip's slot (one tile is 123 units tall).
  static constexpr float kDealerTileMaxHeight = 130.0f;
  uint32_t dealer_keys_ = 0;
  bool dealer_last_frame_ = false, hud_dealer_ = false, dealer_logged_ = false;
  // SELECT EVENT: the last frame drew its keys; this frame is laid out as it (with hud_dealer_).
  bool event_last_frame_ = false, hud_event_ = false, event_logged_ = false;
  // CREATE VINYL GROUP: the last frame drew its canvas grid; this frame is laid out as it (with
  // hud_paint_); the state last logged. The grid's quad drawn again either side, a whole number of
  // its widths away, as far as the frame's edges (vinyl_grid_copies_ due after its draw, moved by
  // vinyl_grid_shifts_).
  bool vinyl_last_frame_ = false, hud_vinyl_ = false, vinyl_logged_ = false;
  static constexpr uint32_t kVinylGridCopies = 8;
  float vinyl_grid_shifts_[kVinylGridCopies] = {};
  uint32_t vinyl_grid_copies_ = 0;
  void LogVinylGroup();
  // The dealership layout's screen geometry this frame (SELECT EVENT's or the others').
  const dealership::Geometry& DealerGeometry() const {
    return hud_event_ ? dealership::kSelectEventGeometry : dealership::kDealershipGeometry;
  }
  // MY CARS' stats panel at the right of the big view: drawn this / the last frame.
  bool dealer_panel_ = false, dealer_panel_last_ = false;
  // The race loading screen (ContinueLoadingForTest, LoadingAnchor): its picture was drawn in the
  // last frame; this frame is laid out as it; the state last logged.
  static constexpr uint32_t kLoadingPicture = 8;
  bool loading_last_frame_ = false, hud_loading_ = false;
  bool loading_logged_ = false;
  // A loading-layout frame drew the screen's own bottom line / a plain full-screen panel: with both
  // the next frame is one too, the picture gone (loading::LayoutNextFrame).
  bool loading_line_seen_ = false, loading_full_seen_ = false;
  loading::Options loading_options_;
  // Its gradient: the darkening over the picture (a 95 % black full-screen panel) drawn again as
  // strips of more black over the picture's edges (DrawOrTestUnpatched, loading_overlay_; the
  // strip being drawn: side 1 left, 2 right, 0 none).
  bool loading_strips_pending_ = false;
  uint32_t loading_strip_side_ = 0, loading_strip_ = 0;
  static constexpr uint32_t kLoadingStrips = 64;
  // Its fade-out over a 3D view behind it (RUN BENCHMARK's replay): the view's
  // camera is 16:9 behind the loading screen, so in a loading-layout frame whose own factor (the
  // camera's, hud_source_factor_) is 1 the scene's composite is placed in the frame's 16:9 middle
  // and the columns beside it drawn black (copies of the composite blending to black,
  // loading_scene_black_; the side being drawn: 1 left, 2 right, 0 none) - as the frames after the
  // layout show it, pillarboxed, until the sides fade in. Its HDR pass is placed with it
  // (loading_scene_squeeze_).
  float hud_source_factor_ = 1.0f;  // this frame's factor from hud_squeeze_source_ (its camera's)
  bool loading_scene_sides_pending_ = false;
  uint32_t loading_scene_side_ = 0;
  KeptDraw loading_scene_black_;  // the composite, its registers with blending to black
  struct SceneSqueeze {
    bool active = false;
    float a = 1.0f, b = 0.0f;  // x' = a x + b, guest pixels
    int32_t x0 = 0, x1 = 1280;  // the columns it covers, guest pixels
  } loading_scene_squeeze_;
  void LogLoading();
  // PAINT's colour picker (set_paint_scene_source, PaintAnchor): this frame is laid out as it; the
  // state last logged; the tab bar's rows this frame and the last (row1 <= row0: not seen).
  std::function<bool()> paint_scene_source_;
  bool hud_paint_ = false, paint_logged_ = false;
  paint::Options paint_options_;
  float paint_row0_ = 0.0f, paint_row1_ = 0.0f, paint_row_last0_ = 0.0f, paint_row_last1_ = 0.0f;
  bool hud_first_seen_ = false;  // this frame's first HUD draw was seen (PaintFirstDraw)
  void LogPaint();
  // The frame is a menu scene with PAINT CAR's camera (asked once its kind is known).
  bool PaintSceneFrame() const { return hud_menu_scene_ && paint_camera_; }
  bool paint_camera_ = false;  // this frame: PAINT CAR's camera (asked with the factor)
  // FM4_DEBUG_PAINT_FRAMES=1 (test aid): one log line per frame in or around PAINT CAR's screens -
  // the frame's kind, the last frame's dealership pictures, its first HUD draw.
  float paint_first_[4] = {};  // x0, x1, y0, y1
  bool paint_first_known_ = false, paint_first_flat_ = false, paint_switched_ = false;
  void LogPaintFrame();
  // At a frame's first HUD draw: a PAINT CAR frame taken by the dealership layout (the last frame
  // drew PAINT BODY's pictures) that does not start as PAINT BODY does is the colour picker's
  // first frame, and is laid out as it (one frame of the picker in PAINT BODY's layout).
  void PaintFirstDraw(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                      const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor);
  // A 3D view in a box this frame (the UPGRADE / PAINT shop's car, a scene drawn through
  // a viewport of its own): its columns (guest pixels). The post draw compositing the scene into
  // the frame (kSceneCompositeShader, the same as the dealership screens' empty one) is then placed
  // unstretched, the box centred in the view (DealershipComposite).
  struct { float x0 = 0.0f, x1 = 0.0f, y0 = 0.0f, y1 = 0.0f; } dealer_box_;
  bool dealer_box_seen_ = false;
  // The view's ground (a frame mesh with a hole at the box) placed with the box, unstretched, so its
  // hole sits on the box (DealershipComposite asks for it, DealershipAnchor finds the ground); left
  // of it a fill in the ground's colour, then the box's two edges faded into it: strips of a flat
  // quad (the label strip's, dealer_edge_), opaque at the box's edge to clear inside (kBoxFade units).
  bool dealer_ground_wanted_ = false, dealer_ground_pending_ = false;
  bool dealer_edge_seen_ = false;
  float dealer_ground_shift_ = 0.0f, dealer_ground_clip0_ = 0.0f, dealer_ground_clip1_ = 0.0f;
  float dealer_hole1_ = 0.0f;  // the ground's stretched hole's right edge (block units)
  float dealer_ground_colour_[4] = {};
  uint32_t dealer_fade_side_ = 0, dealer_fade_strip_ = 0;
  static constexpr float kBoxFade = 200.0f;  // the loading screen's 300 over 1280, over the box's 880
  static constexpr uint64_t kSceneCompositeShader = 0x50FDB5D3AB1CC2D8ull;
  // This tiling band so far (its window offset): a popup's full-screen darkening was drawn; what
  // follows is the popup.
  bool dealer_modal_ = false;
  int32_t dealer_band_ = 0;
  dealership::Options dealer_options_;
  // The strip's empty tiles: a row of like draws in the strip at a tile's pitch (the nine tile
  // backgrounds, the lines between tiles) goes on to the block's right edge as copies of its
  // rightmost one (DrawOrTestUnpatched draws them after the draw that ends the row), each moved by
  // dealer_shift_ (16:9 units).
  struct DealerRun : KeptDraw {  // the rightmost one kept
    uint64_t shader = 0;
    uint32_t key = 0;
    int32_t width = 0, height = 0, top = 0;
    uint32_t count = 0;
    float min_x0 = 0.0f, max_x0 = 0.0f;
  };
  DealerRun dealer_run_, dealer_copy_;  // the row being drawn; the one to copy now
  float dealer_shift_ = 0.0f, dealer_pitch_ = 0.0f;
  uint32_t dealer_copies_ = 0;
  // The manufacturer select's lines between the tiles, drawn outside the strip's viewport with other
  // draws between them: the game's last one copied on at the pitch of the strip's last
  // row of tiles this frame (dealership::LineCopies).
  float dealer_strip_pitch_ = 0.0f;
  DealerRun dealer_line_;
  float dealer_line_pitch_ = 0.0f;
  uint32_t dealer_line_copies_ = 0;
  // QUICK UPGRADE's lines between its class tiles: drawn one after another outside the
  // strip's viewport, its tiles one quad (no row of tiles gives a pitch). The run being drawn (its
  // lines' x, the rightmost kept); at its end, evenly spaced, the rightmost is copied on to the
  // block's right edge as the manufacturer select's (dealer_line_, dealership::LineRunPitch).
  static constexpr uint32_t kDealerLineRun = 16;
  DealerRun dealer_lines_;
  float dealer_lines_x0_[kDealerLineRun] = {};
  void EndDealerLineRun(const dealership::Frame& frame);
  // Wider than the block with the ground kept in it: the ground drawn again in black over the
  // sides (nothing else covers them: the guest frame's memory there is stale), dealer_side_ 1 the
  // left, 2 the right one; dealer_sides_ asks for it after the ground's draw.
  DealerRun dealer_black_;
  DealerRun loading_overlay_;  // the race loading screen's darkening, for its gradient
  DealerRun dealer_edge_;      // the label strip's quad, for the upgrade shop's fill and fade
  // The livery editor's layer strip in the paint layout (paint::StripLineShifts): the
  // run of lines between its slots being drawn (its first line kept in `line`, the pitch from its
  // first two lines, whether every step since kept it), and the shifts of that line's copies, due
  // after the draw that ended the run.
  struct PaintLineRun {
    static constexpr uint32_t kMaxLines = 32;
    DealerRun line;
    float first_x0 = 0.0f, last_x0 = 0.0f, pitch = 0.0f;
    float xs[kMaxLines] = {};  // each line's x0, in the order drawn
  };
  PaintLineRun paint_lines_;
  // Photo mode's VIEW PHOTOS over a dealership-layout screen. The popup's darkening of
  // the band it was drawn in (`dealer_dark_band_`): drawn again over each side when it is kept
  // centred, and in black beside a full-screen picture drawn after it (dealer_photo_sides_: due
  // after that draw; dealer_photo_side_ 1 the left, 2 the right side, the centred part at u
  // dealer_photo_x0_ .. x1_).
  DealerRun dealer_dark_;
  int32_t dealer_dark_band_ = 0;
  bool dealer_dark_seen_ = false, dealer_photo_sides_ = false;
  uint32_t dealer_photo_side_ = 0;
  float dealer_photo_x0_ = 0.0f, dealer_photo_x1_ = 0.0f;
  // A popup's blurred copy of the screen behind it (vertex shader 2C53..., over the screen's 1280x720
  // copy) starts each tiling band of the popup's layer; the popup's parts drawn before its darkening
  // in that band (VIEW PHOTOS' photo strip and its line)
  // are the popup's too.
  static constexpr uint64_t kPopupBlurShader = 0x2C53E1A563484076ull;
  bool dealer_blur_seen_ = false;  // this frame, in tiling band dealer_blur_band_
  int32_t dealer_blur_band_ = 0;
  static constexpr uint32_t kPaintLineCopies = 32;
  float paint_line_shifts_[kPaintLineCopies] = {};
  uint32_t paint_line_copies_ = 0;
  void EndPaintLineRun(const dealership::Frame& frame);
  bool dealer_sides_ = false;
  uint32_t dealer_side_ = 0;
  bool dealer_copy_draw_ = false;  // drawing one of the copies above
  // Ends the row being drawn: its copies are due (dealer_copy_, dealer_copies_) when it reaches
  // short of the block's right edge.
  void EndDealerRun(const dealership::Frame& frame);
  // The last glyph's string: its constants, where it ended, where the string started.
  struct DealerGlyph {
    bool valid = false;
    HudPlacement kind = HudPlacement::kGlyph;
    std::array<float, 10> key{};
    float x1 = 0.0f, string_x0 = 0.0f;
    float y0 = 0.0f, y1 = 0.0f;  // the last glyph's rows
  } dealer_glyph_;
  // Texture (address, version) -> its key bit (0: none), hashed once.
  std::map<std::pair<uint32_t, uint64_t>, uint32_t> dealer_key_cache_;
  uint32_t DealershipKey(const DrawInput& input);
  void LogDealership();
  bool hud_menu_scene_ = false;    // this frame: a menu's 3D scene
  bool hud_squeezed_any_ = false;  // this frame: a HUD draw was squeezed already
  bool hud_menu_picture_ = false, hud_menu_picture_last_ = false;  // a full-screen picture: this / last frame
  std::vector<HudShader> hud_shaders_;
  // This frame's HUD so far: the rows (guest pixels) of panels left stretched, and the last glyph
  // draw's string (its c0, c1, c3.y, c3.z) with the anchor it got.
  std::vector<std::pair<float, float>> hud_stretched_rows_;
  // This frame's text box masks (HudPlacement::kRowsC0): where (guest pixels) and their anchor.
  struct HudMask {
    float x0, x1, y0, y1, anchor;
  };
  std::vector<HudMask> hud_masks_;
  // This frame's boxes (panels, quads and sprites placed by rows c12-c15): where (guest pixels) and
  // their anchor. A later draw inside one takes its anchor (Free Play's tile labels).
  // The last frame's too: a line inside one (a box's frame, drawn before the box) takes its anchor
  // (the badge toast's sides).
  struct HudBox {
    float x0, x1, y0, y1, anchor;
  };
  std::vector<HudBox> hud_boxes_, hud_boxes_last_;
  // The game's toasts (hud.h ToastBox): this frame's plain panels (for the one holding
  // a toast's picture), the toast's box this frame and the last, whether its parts have begun in
  // this tiling band.
  bool ToastPart(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                 const rex::graphics::draw_util::Scissor& scissor);
  bool ToastKey(const DrawInput& input);
  // Photo mode's focus reticle: a HUD draw of UI4\HUD\Photomode_Focus_Reticle (dealership.cpp);
  // `exact`: its texture's bytes checked too (the overlay drawn around it).
  bool PhotoReticle(const DrawInput& input, bool exact = false);
  // hud.h g_photo_return at a frame's end: cleared after a whole frame without the reticle (dealership.cpp).
  void PhotoReturnFrame();
  bool photo_reticle_in_frame_ = false;
  uint32_t photo_return_frames_ = 0;
  std::map<std::pair<uint32_t, uint64_t>, bool> photo_reticle_cache_;
  std::vector<HudRect> toast_panels_;
  bool toast_now_ = false, toast_last_ = false, toast_open_ = false;
  HudRect toast_rect_{}, toast_rect_last_{};
  int32_t toast_band_ = 0;
  std::map<std::pair<uint32_t, uint64_t>, bool> toast_key_cache_;
  // The title layout's tiles (TitleTile) in this frame / the last: what is drawn over one stays
  // with it (the label bumped at the end of the mode select's row).
  std::vector<HudBox> hud_title_tiles_, hud_title_tiles_last_;
  // A menu scene's draws touching a screen edge, this frame and the last (shader, extent in whole
  // 16:9 units): one is stretched to the wide screen's edge only when it was drawn with the same
  // end at that edge (and the same rows) the frame before - not while it slides (the
  // career home's menu sliding in, its rows and A / B button pictures stretched from the screen's
  // edge), but while it narrows or widens from the edge (fault 14). EdgeStretchSettled, HudEdgeKept.
  std::vector<HudEdgeDraw> hud_edge_draws_, hud_edge_draws_last_;
  // A taller menu's 2D parts this frame and the frame before (their rows as drawn), so a slide is
  // told apart from a layout at rest (hud.h HudTallPartHistory); and whether the draw being mapped
  // is not cut to the 16:9 screen's rows (the stack's last bar reaching the edge, a part sliding
  // past it).
  std::vector<HudPartRows> tall_parts_, tall_parts_last_;
  HudTallIndex tall_index_;  // of tall_parts_last_, built at this frame's first part at an edge
  bool tall_index_built_ = false;
  bool tall_part_free_ = false;
  // A sliding wide part straddled the 16:9 bottom / top edge this frame so far, the frame before.
  bool tall_straddle_bottom_ = false, tall_straddle_top_ = false;
  bool tall_straddle_bottom_last_ = false, tall_straddle_top_last_ = false;
  bool EdgeStretchSettled(uint64_t shader, float x0, float x1, float y0, float y1);
  // A menu over the race (the pause menu): a HUD panel as tall as the screen was drawn in this
  // frame so far / in the last frame. A menu's parts stay together, centred.
  bool hud_menu_ = false, hud_menu_last_frame_ = false;
  // The telemetry overlay's page bar (hud.h TelemetryPageBar) was drawn in this frame so far / in
  // the last frame: in a taller frame the overlay stays together, centred (HudAnchorRows).
  bool hud_telemetry_ = false, hud_telemetry_last_frame_ = false;
  // The race HUD's button bar (the replay toolbar): its end was drawn in this
  // frame; the parts in its rows go with its nearer end (hud.h ButtonBarRight).
  bool hud_button_bar_ = false;
  // The title layout: this frame drew a full-screen picture (the map) so far; a plain
  // full-screen panel after it (a popup's darkening) was drawn - the rest is centred, a menu. Both
  // per tiling band (hud_title_band_: the band's window offset), as each band draws them again;
  // the map drawn in this frame at all / in an earlier layer of bands (a popup's layer is over it).
  bool hud_title_picture_seen_ = false, hud_title_modal_ = false;
  bool hud_title_picture_any_ = false, hud_title_picture_below_ = false;
  int32_t hud_title_band_ = 0;
  struct LastGlyph {
    bool valid = false;
    HudPlacement kind = HudPlacement::kGlyph;  // the string's first glyph's shader, with its key
    std::array<float, 10> key{};
    float anchor = 640.0f;
    float x0 = 0.0f, x1 = 0.0f;  // where the last glyph was (guest pixels)
    float y0 = 0.0f, y1 = 0.0f;
  } hud_last_glyph_;
  // A glyph's font constants, which a string's glyphs share (HudAnchor's string rule): the vector
  // font's c0, c1, c3.y, c3.z; the bitmap font's (kBitmapGlyph) c2.x, c2.y, c3.x, c3.y, c3.w, c5.
  static std::array<float, 10> GlyphStringKey(const rex::graphics::RegisterFile& regs, HudPlacement placement);
  // The vertices a draw uses (its index buffer's or 0..n-1; at most 1024 indices); false =
  // unreadable.
  bool DrawVertices(const DrawInput& input, std::vector<uint32_t>* vertices);
  // A textured HUD quad's texture coordinates all lie in [0, 1] (no tiling): at a resolution scale
  // its textures are sampled clamped to the edge (see DrawGuest).
  bool HudTexcoordsInside(const DrawInput& input, const rex::graphics::DxbcShader& vs);
  // A HUD draw's 16:9 extent in guest pixels (x unclipped, y within the scissor); false = unknown.
  struct HudExtent {
    float x0, x1, y0, y1;
  };
  // The string rule on hud_last_glyph_: whether a glyph (`kind`, `key`, extent `e`) continues the
  // last one's string (its font, starting no further than a glyph's height past the last one's
  // end); a new string from this glyph; where this glyph was.
  bool LastGlyphContinues(HudPlacement kind, const std::array<float, 10>& key, const HudExtent& e) const;
  void StartGlyphString(HudPlacement kind, const std::array<float, 10>& key, float anchor);
  void NoteLastGlyph(const HudExtent& e);
  // `clip_rows` false: y as the draw has it (not clipped to the scissor's rows, a tiling band's).
  // `as_drawn`: also the extent with y as the draw has it, from the same lookup.
  bool HudDrawExtent(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                     HudPlacement placement, const rex::graphics::draw_util::Scissor& scissor,
                     HudExtent* extent, bool clip_rows = true, HudExtent* as_drawn = nullptr);
  // What a draw's extent is apart from its projection's translation (the manufacturer
  // select's history text scrolls by its glyph draws' translation alone, some 700 draws of ~470
  // vertices a frame): kFails - unknown whatever the translation; kAffine - an orthographic
  // projection (no linear part in w) of finite values, whose extent follows from the extremes of
  // the vertices' linear parts (ApplyHudExtentShape); kNone - neither, worked out per translation.
  struct HudExtentShape {
    enum Kind : uint8_t { kNone, kFails, kAffine } kind = kNone;
    float lx0 = 0.0f, lx1 = 0.0f, ly0 = 0.0f, ly1 = 0.0f;
  };
  // HudDrawExtent worked out from the draw's vertices (unclipped), and its shape. `read`: whether
  // the vertex and index bytes were there to read (only then are the answers kept).
  bool HudDrawExtentUncached(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                             HudPlacement placement, HudExtent* extent, bool* read,
                             HudExtentShape* shape);
  // HudDrawExtent's answers (unclipped) by everything they are worked out from (the
  // dealership layout asks for every HUD draw's extent, and the manufacturer select draws about
  // 3,200 a frame, the same ones frame after frame): the vertex shader and its first binding (fetch
  // constant, stride, attribute offset and format), the placement, the vertex fetch constant, the
  // vertex and index buffers' (address, length, version) - equal means equal bytes (capture\
  // memory_tracker.h), so a rewritten buffer is a new key -, the index registers (VGT_INDX_OFFSET,
  // VGT_DRAW_INITIATOR, VGT_DMA_SIZE), the viewport transform (PA_CL_VTE_CNTL, PA_CL_VPORT_*) and
  // the constants the placement's projection reads (a glyph's c0 / c1 / c3 x, y, w and c4.x; a
  // text box mask's c0 / c1 / c3; the rest's c12-c15 x, y, w). Cleared when it grows past
  // kHudExtentCacheLimit and when the memory source changes (a dump's versions are its own).
  static constexpr size_t kHudExtentKeyWords = 40;
  static constexpr size_t kHudExtentTranslation = 34;  // the key's translation words (3)
  static constexpr size_t kHudExtentCacheLimit = 16384;
  using HudExtentKey = std::array<uint32_t, kHudExtentKeyWords>;
  struct HudExtentKeyHash {
    size_t operator()(const HudExtentKey& key) const;
  };
  struct HudExtentAnswer {
    bool known = false;
    HudExtent extent{};
  };
  std::unordered_map<HudExtentKey, HudExtentAnswer, HudExtentKeyHash> hud_extent_cache_;
  // The shapes, by the key without its translation words (zero).
  std::unordered_map<HudExtentKey, HudExtentShape, HudExtentKeyHash> hud_extent_shapes_;
  // The answer for this key's translation from a kFails / kAffine shape; false: the shape (or
  // the translation or viewport) does not give it.
  bool ApplyHudExtentShape(const HudExtentShape& shape, const HudExtentKey& key,
                           const rex::graphics::RegisterFile& regs, HudExtentAnswer* answer) const;
  void ClearHudExtents() {
    hud_extent_cache_.clear();
    hud_extent_shapes_.clear();
  }
  // FM4_DEBUG_HUD_EXTENT=1 (a test aid): a [hud] line of the counts below every 600 frames; =2
  // also checks every answer from the cache against the vertices (as slow as no cache).
  struct HudExtentStats {
    uint64_t calls = 0, hits = 0, shape_hits = 0, misses = 0, miss_vertices = 0, uncached = 0;
    uint64_t mismatches = 0;
    // Misses by what changed against the last key of the same draw index (the key's word groups:
    // shader and fetch, vertex buffer, index buffer, index registers, viewport, linear constants,
    // translation constants), and misses with no key there.
    uint64_t changed[7] = {}, fresh = 0;
  } hud_extent_stats_;
  std::vector<HudExtentKey> hud_extent_last_;  // FM4_DEBUG_HUD_EXTENT: by draw index
  void LogHudExtentStats();
  // The scissor's rows on the screen (a tiling band's window offset taken out), guest pixels.
  static void ScissorRows(const rex::graphics::RegisterFile& regs,
                          const rex::graphics::draw_util::Scissor& scissor, float* top, float* bottom);
  // The title layout, in the presented frame's 16:9 units (guest pixels as a 16:9
  // frame shows them, 0 at the centre; the wide frame spans +-640 k). The 4's left edge (x 631
  // in the game's 16:9 layout) goes where the panels' wide images, title_span_ long, end at the
  // right edge - but never nearer the left edge than in 16:9; the left third (the logo, the "Press
  // A" row) keeps the logo's place between the left edge and the 4 (x 392 of 631 in 16:9). Each
  // returns how far it moves the 16:9 layout's part (0 at 16:9).
  float TitlePanelShift(float k) const;
  float TitleLeftShift(float k) const;
  // Where a HUD draw goes in the squeezed frame, in guest x: x' = a * x + b. Squeezed about its
  // anchor P (640 = centred, the HUD area's left or right edge for the parts of the HUD that belong
  // there): a = 1 / k, b = P (1 - 1 / k). Left stretched across the screen: a = 1, b = 0. A panel
  // touching one screen edge reaches the wide screen's edge with its anchored inner end in place.
  // In a taller frame (below 16:9) the rows have their map too, y' = c y + d
  // (HudAnchorRows), the columns staying as drawn.
  struct HudMap {
    float a = 1.0f, b = 0.0f;
    float c = 1.0f, d = 0.0f;
    bool identity() const { return a == 1.0f && b == 0.0f && rows_identity(); }
    bool rows_identity() const { return c == 1.0f && d == 0.0f; }
  };
  HudMap HudAnchor(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                   const rex::graphics::draw_util::ViewportInfo& viewport,
                   const rex::graphics::draw_util::Scissor& scissor, Ratio raster_x);
  // A HUD draw of a taller frame: k as tall about the top, the middle or the bottom (hud.h
  // HudRowsAnchor), by HudAnchor's rules for what goes together (a box's contents, a string, a
  // text box's mask, a menu over the race), the telemetry overlay kept together.
  HudMap HudAnchorRows(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                       const rex::graphics::draw_util::ViewportInfo& viewport,
                       const rex::graphics::draw_util::Scissor& scissor, Ratio raster_x,
                       Ratio raster_y);
  // A 2D quad draw's (placement kRows12) rows at its top and bottom edges, as its shader snaps them
  // (`snap`: the row of the snap's constants, executor.cpp HudSnapConstants): how many guest pixels
  // the next vertex row lies from each edge (its height when there is none) - 1 for a frame of
  // 1-unit lines (hud.h HudKeepEdgeRows). False when its vertices cannot be read.
  bool HudEdgeBands(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                    const rex::graphics::draw_util::ViewportInfo& viewport, Ratio raster_y, uint32_t snap,
                    float y0, float y1, float* top_band, float* bottom_band);
  // Whether a taller frame's HUD draws are drawn k as tall (HudAnchorRows): a menu frame below 16:9
  // (hud_tall_menu_); otherwise not in a frame laid out as a 2D screen (it comes up over a taller
  // frame's last half second: as drawn, as stage 1 had it) nor in a menu's 3D scene.
  bool TallHudFrame() const;
  // Menus below 16:9 (HudSqueezeOfFrame): this frame's 2D layer is laid out as the pause
  // menu's over a taller race - the whole layer at its 16:9 size about the middle row, plain
  // full-height panels and bars at the top or bottom edge to the screen's edges, full-screen
  // pictures zoomed to the screen's height (TallMenuPicture). hud_tall_scene_rows_: the frame's 3D
  // view was drawn by a 16:9 camera (a 2D screen's box, the race behind a loading screen), and its
  // scene composite is placed in the middle band by rows. hud_tall_loading_: the race loading
  // screen (its rows above and below are its own, not faded; LayoutNextFrame). tall_dealer_ ...:
  // the 2D screen kinds that keep the next frame one (BeginHudFrame). menus_tall_k_: the menus'
  // factor when below 16:9, else 0.
  bool hud_tall_menu_ = false, hud_tall_scene_rows_ = false, hud_tall_loading_ = false;
  bool tall_dealer_ = false, tall_event_ = false, tall_vinyl_ = false, tall_logged_ = false;
  float menus_tall_k_ = 0.0f;
  bool scene_taller_for_test_ = false;
  float scene_unwiden_for_test_ = 1.0f;
  void LogTallMenu();
  // A full-screen picture of a taller menu frame (a textured quad as tall as the screen, its
  // texture at least 256x128, over the whole width or a third of it from a side edge: the
  // backgrounds, the title's car panels): zoomed about the screen's centre to the screen's height,
  // its shape kept, the sides cropped evenly.
  bool TallMenuPicture(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                       const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor);
  // A title panel's draw (wide-art image `index`): its quad stretched to the image's reach, the 4
  // moved by TitlePanelShift. Identity when its extent is unknown.
  HudMap TitlePanelMap(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                       const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor,
                       int index);
  // A HUD draw of a dealership frame (dealership.cpp): where it goes (x' = a x + b), the columns it
  // is clipped to (guest pixels of the squeezed frame) and whether its own viewport is widened to
  // the whole frame (the car strip's, so its tiles reach the right edge).
  struct DealerMap {
    HudMap map;
    float clip0 = 0.0f, clip1 = 1280.0f;
    bool widen_viewport = false;
    // The columns rounded, not widened to whole pixels (the loading screen's gradient strips,
    // which must not overlap: an overlap is a darker line).
    bool round_clip = false;
    // Rows too (guest pixels; row1 0 = the draw's own).
    float row0 = 0.0f, row1 = 0.0f;
  };
  DealerMap DealershipAnchor(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                             const HudShader& hud, const rex::graphics::draw_util::ViewportInfo& viewport,
                             const rex::graphics::draw_util::Scissor& scissor, Ratio raster_x);
  // The scene's composite in a dealership frame with a 3D view in a box (dealer_box_).
  DealerMap DealershipComposite();
  // The scene's composite in a race loading frame whose 3D view is 16:9, or one of its black copies
  // beside it (loading.cpp; loading_scene_side_).
  DealerMap LoadingSceneComposite(const DrawInput& input);
  // A HUD draw of a race loading frame (loading.cpp).
  DealerMap LoadingAnchor(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                          const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor);
  // A HUD draw of PAINT's colour picker (paint.cpp).
  DealerMap PaintAnchor(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                        const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor);
  // A HUD draw that is a textured quad over the whole screen (or a predicated tiling band).
  bool FullScreenPicture(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                         const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor);
  // In the title layout: a tile (a plain panel taller than a third of the screen), kept centred.
  bool TitleTile(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                 const rex::graphics::draw_util::Scissor& scissor, const HudExtent& e);
  // In the title layout: the draw's centre on a tile of this frame or the last.
  bool OnTitleTile(const HudExtent& e) const;
  // A menu frame's HUD draw: a full-screen picture (set_menu_scene_source)?
  void DetectMenuPicture(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                         const HudShader& hud, const rex::graphics::draw_util::Scissor& scissor);
  // The wide-art image whose original fetch constant 0 holds (-1: none).
  // `original_hash`: the original's hash when the texture is one, whatever the style in use (WideArt::Match).
  int MatchWideArt(const DrawInput& input, uint64_t* original_hash = nullptr);
  // A help bar's A button drawn: its quad through the draw's map `map`, kept as the frame's prompt anchor
  // (the lowest of the frame's), which BeginHudFrame publishes (wide_art.h PublishPromptAnchor).
  void NotePromptAnchor(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                        const rex::graphics::draw_util::Scissor& scissor, const HudMap& map, bool long_key);
  PromptAnchor prompt_anchor_;
  bool prompt_anchor_found_ = false;
  // The storage screen's spinner ring (wide_art.h SpinnerAnchor): its texture (by size, format and hash,
  // cached per memory version) and its draw's extent through the draw's map, kept as the frame's spinner anchor.
  bool SpinnerKey(const DrawInput& input);
  void NoteSpinnerAnchor(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                         const rex::graphics::draw_util::Scissor& scissor, const HudMap& map);
  std::map<std::pair<uint32_t, uint64_t>, bool> spinner_key_cache_;
  SpinnerAnchor spinner_anchor_;
  bool spinner_anchor_found_ = false;
  // An options page's table lines, flat panels (shader D32E316E339C510D) through the draw's map `map`: a thin
  // horizontal rule at least 300 long above the middle row, not at the screen's edge (the header rule: its
  // left end, the leftmost of the frame's), and a thin line from the top that ends above the screen's bottom
  // (the divider before the description panel; the title column's lines run the full height). the Shift+F10
  // seq-9889 frame 9889 at 2.04:1: rules x 117..980 / 996..1280 at y 168, the divider x 995..996 y 0..652.
  void NoteTableLine(const DrawInput& input, const rex::graphics::DxbcShader& vs, const HudShader& hud,
                     const rex::graphics::draw_util::Scissor& scissor, const HudMap& map);
  float table_left_ = 2.0f, table_right_ = -1.0f;  // presented 0-1; 2 / -1 none yet this frame
  // Fetch constant 0 has a title panel's size and format (another slide of the title's slide show).
  bool TitleSlideSized(const DrawInput& input) const;
  // A pass over the frame to present (present_passes.cpp): a compute shader copying it into a
  // texture of the pass's own while changing part of it - root constants at b0, the frame at t0,
  // the copy at u0. The pipeline and the copy are created on first use.
  struct PresentPass {
    gfx::Ref<gfx::PipelineLayout> root_signature;
    gfx::Ref<gfx::Pipeline> pipeline;
    gfx::Ref<gfx::Resource> texture;
    gfx::ResourceState state = gfx::ResourceState::kUnorderedAccess;
    bool failed = false;  // logged once; the frame is presented without the pass
  };
  // Records `pass` over `in` into the open list; `out` = `in` with the copy's resource and format
  // (readable by shaders, like the swap texture). The copy is in `in`'s format, or `format`, and
  // `in`'s size, or out_width x out_height (the shader then places the frame itself).
  // `extra_view`, if set, writes a second shader resource view (t1) into the descriptor it is
  // given, after room for `extra_upload` bytes of upload memory is reserved (a pass keeps the same
  // choice every time: its root signature is made once).
  using ExtraView = std::function<bool(gfx::CpuDescriptor)>;
  bool RunPresentPass(PresentPass& pass, const char* name, gfx::ShaderCode shader,
                      const uint32_t* constants, uint32_t constant_count,
                      const Textures::BoundTextureInfo& in, Textures::BoundTextureInfo* out,
                      gfx::Format format = gfx::Format::kUnknown, uint64_t extra_upload = 0,
                      const ExtraView& extra_view = {}, uint32_t out_width = 0,
                      uint32_t out_height = 0);
  PresentPass side_fade_, text_overlay_, present_resample_;
  PresentPass backdrop_down_, backdrop_across_, backdrop_along_, backdrop_compose_;  // BlurBackdrop's steps
  // DrawOverlayText's last layout, made again only when its lines or the copy's size change.
  struct OverlayCache {
    std::vector<std::string> lines;
    uint32_t width = 0, height = 0;
    float stretch = 0;
    bool ok = false;
    OverlayText text;
  } overlay_cache_;

  // HDR output (hdr_passes.cpp). After a tone-map draw (DrawGuest): its HDR counterpart over the
  // screen rectangle the draw covers, reading the game's composite from `target` (its colour
  // render target, in RENDER_TARGET state, left so).
  void RecordHdrToneMap(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                        const ToneMapShader& shader, Edram::RenderTarget& target);
  // set_note_tonemap_inputs: the first tone-map draw's inputs into tonemap_inputs_.
  void NoteToneMapInputs(const DrawInput& input, const rex::graphics::DxbcShader& vs,
                         const ToneMapShader& shader, const Edram::RenderTarget& target);
  bool note_tonemap_ = false;
  ToneMapInputs tonemap_inputs_;
  // A compute pass of the HDR passes: a root signature with one descriptor table (a constant
  // buffer at b0, `srvs` SRVs from t0, `uavs` UAVs from u0) and static samplers (s0 linear, s1
  // point, both clamping), and its pipeline; created on first use.
  struct HdrPass {
    gfx::Ref<gfx::PipelineLayout> root_signature;
    gfx::Ref<gfx::Pipeline> pipeline;
    bool failed = false;
  };
  bool PrepareHdrPass(HdrPass& pass, const char* name, gfx::ShaderCode shader, uint32_t srvs,
                      uint32_t uavs);
  // A constant buffer in the upload ring: its view at `cpu`.
  bool HdrConstants(const void* data, uint32_t size, gfx::CpuDescriptor cpu);
  // hdr_linear_ in the upload ring: its buffer view (1024 float4) at `cpu`.
  bool HdrLinearTableView(gfx::CpuDescriptor cpu);
  // The tone-map passes' outputs at `width` x `height` host pixels (made or remade as needed).
  bool EnsureHdrTargets(uint32_t width, uint32_t height);
  HdrOutput hdr_;
  HdrLinearTable hdr_linear_ = HdrLinearTableFromPwl(nullptr);
  HdrPass hdr_tonemap_pass_, hdr_tonemap_ms_pass_, hdr_compose_pass_;
  bool hdr_debug_marker_ = false;
  // The 2D layer's coverage (what the HUD, menus, panels, fades and text drawn after a tone-map
  // draw cover): from that draw on, every draw into its render target is drawn first into a shadow
  // of the target cleared to kHdrMarker (DrawGuest; the same pipeline, its depth and stencil read
  // only), and whatever no longer holds the marker is covered. At each resolve of the target
  // (HdrCoverageAtResolve: what that copy holds) it goes into the screen-space hdr_coverage_ the
  // composition reads (FlushHdrCoverage); tracking ends at the next tone-map draw (the next
  // predicated tiling band) or the swap (EndHdrCoverage). `target` null: not tracking.
  struct HdrShadow {
    gfx::Ref<gfx::Resource> resource;  // a render target of the tracked target's description
    gfx::ResourceState state = {};
    gfx::CpuDescriptor rtv{};
    gfx::Format format = gfx::Format::kUnknown;  // its views'
    uint64_t used = 0;                         // hdr_shadow_uses_ at its last use
  };
  struct HdrCoverage {
    Edram::RenderTarget* target = nullptr;
    HdrShadow* shadow = nullptr;
    int32_t rect[4] = {};           // the screen's host pixels it tracks
    int32_t target_offset[2] = {};  // + this = the render target's pixel
    uint32_t edram_end = 0;         // the EDRAM tiles [target->base, this) the band occupies
    uint32_t draws = 0;             // drawn into the shadow
    bool resolved = false;          // hdr_coverage_ holds what the last resolve of it copied
    bool lost = false;              // a draw since then that the shadow could not follow
  } hdr_cover_;
  // Shadows by description (the menus' 4x bands, the race's 1x frame), each with an RTV of its own
  // (the slot of its index).
  static constexpr uint32_t kHdrShadows = 3, kHdrShadowRtvs = 16;
  HdrShadow hdr_shadows_[kHdrShadows];
  gfx::Ref<gfx::DescriptorHeap> hdr_shadow_rtvs_;
  uint64_t hdr_shadow_uses_ = 0;
  gfx::Ref<gfx::Resource> hdr_coverage_;
  gfx::ResourceState hdr_coverage_state_ = {};
  HdrPass hdr_coverage_pass_, hdr_coverage_ms_pass_;
  // The sun flare's own light (hdr_passes.cpp): with HDR on, the flare draw
  // (kSunFlareVertexShader / kSunFlarePixelShader into a 1280-wide scene target) is drawn first into
  // a shadow of its render target cleared to black, and after it its band goes into the screen-space
  // `layer` (the scene texture's place, as the band's resolve puts it there; RecordSunFlare). The
  // tone-map pass takes that light out of the scene for the highlights' expansion and adds it back
  // as the SDR picture shows it. `written`: the layer holds this frame's flare (until the swap).
  struct SunFlareLayer {
    HdrShadow shadow;
    gfx::Ref<gfx::Resource> layer;  // R16G16B16A16_FLOAT, 1280x720 at the flare's raster
    gfx::ResourceState layer_state = {};
    bool written = false;
  } sun_flare_;
  HdrPass hdr_flare_pass_, hdr_flare_ms_pass_;
  // The flare draw's shadow ready for `target` (made or remade as needed) and cleared: false when it
  // cannot be (the flare then stays as it is in HDR).
  bool PrepareSunFlareShadow(const Edram::RenderTarget& target);
  // After the flare draw: its shadow's rectangle `rect` (the target's host pixels) into the layer at
  // the screen's place (target pixel - `offset`, host pixels).
  void RecordSunFlare(const int32_t rect[4], const int32_t offset[2]);
  // This frame has a 2D layer whose coverage is not known (no shadow, or a draw that could not be
  // drawn into it): ComposeHdr shows the frame in SDR rather than guess.
  bool hdr_cover_failed_ = false;
  // Starts tracking `target`'s 2D layer over the screen rectangle `rect` (host pixels; the target's
  // pixel is it + `offset`).
  bool StartHdrCoverage(Edram::RenderTarget& target, const int32_t rect[4], const int32_t offset[2]);
  // The shadow's coverage so far into hdr_coverage_ (tracking goes on).
  void FlushHdrCoverage();
  // A resolve copying colour from EDRAM tile `base`: of the tracked target, what it copies is the
  // coverage (and a draw the shadow could not follow before it makes the frame's unknown).
  void HdrCoverageAtResolve(uint32_t base);
  // Ends the tracking; without a resolve of the target since it began, the coverage is the
  // shadow's now.
  void EndHdrCoverage();
  // A draw into the tracked target (or over its EDRAM) that cannot go into the shadow: the
  // coverage is not known if a resolve of the target follows (HdrCoverageAtResolve).
  void HdrCoverageLost(const DrawInput& input, const char* why);
  // The frame's coverage is not known (hdr_cover_failed_), logged with `why`.
  void HdrCoverageFailed(std::string why);
  // Game occlusion queries begun and not ended yet (SampleCountEvent): a 2D draw inside one is not
  // drawn into the shadow (its samples would count).
  uint32_t guest_queries_open_ = 0;
  uint32_t hdr_cover_lost_logged_ = 0;
  bool hdr_cover_was_lost_ = false;  // the last frame with tone-map passes went out in SDR for it
  uint64_t hdr_composed_ = 0;        // ComposeHdr calls (the log's frame numbers)
  uint64_t hdr_cover_lost_frames_ = 0;  // frames shown in SDR for it (fpk, logs)
  std::string hdr_cover_lost_reason_, hdr_cover_lost_pending_;
  PresentPass hdr_compose_, hdr_encode_;
  // The scene held while the game changes a menu's room (scene_hold.cpp): at each
  // tone-map draw (a band's, with predicated tiling) into `target` - after its HDR counterpart -
  // the live band copied for the measurement, the held picture drawn over it, the band taken as
  // the new picture, as this frame's decision (SceneHoldBeginFrame, at its first band) says.
  void SceneHoldAtToneMap(const DrawInput& input, Edram::RenderTarget& target);
  void SceneHoldBeginFrame(bool debug, float debug_weight);
  // The held picture's textures at `width` x `height` (made or remade; remade, nothing is held).
  bool SceneHoldTextures(uint32_t width, uint32_t height);
  // A band of `target` (the screen's host pixels `rect`, the target's pixel + `offset`) into a
  // screen-space picture.
  bool SceneHoldCopy(Edram::RenderTarget& target, const int32_t rect[4], const int32_t offset[2],
                     gfx::Resource* picture, gfx::ResourceState& state);
  // The held picture over the band at `weight`.
  bool SceneHoldBlend(Edram::RenderTarget& target, const int32_t rect[4], const int32_t offset[2],
                      float weight);
  // HDR output's scene (hdr_scene_): the held one over it in `rect` at `weight`, or taken as held.
  bool SceneHoldHdrBlend(const int32_t rect[4], float weight);
  bool SceneHoldHdrCapture(const int32_t rect[4]);
  bool SceneHoldHdrTextures();  // HDR output's held and live scenes at hdr_scene_'s size
  // The live picture's cells into a read-back slot; the slots the GPU has finished, reported.
  void SceneHoldMeasure();
  void SceneHoldReadBack();
  // The passes' pipelines, built off the GPU thread when the source is set (a first change of room
  // must not wait for the driver), taken over once built.
  struct SceneHoldPasses {
    HdrPass copy, copy_ms, measure, hdr;
    gfx::Ref<gfx::PipelineLayout> blend_layout;
    std::map<uint32_t, gfx::Ref<gfx::Pipeline>> blend;  // by the target's samples
    double ms = 0.0;                                    // how long they took
  };
  void StartSceneHoldPasses();
  std::unique_ptr<SceneHoldPasses> BuildSceneHoldPasses();  // any thread
  gfx::Pipeline* SceneHoldBlendPipeline(gfx::Format format, uint32_t samples);
  bool SceneHoldPassesReady();
  struct SceneHoldState {
    std::function<SceneHoldRequest()> source;
    std::function<void(const SceneHoldReport&)> report;
    bool new_frame = true;  // BeginHudFrame since the last decision
    // This frame: the held picture's share over its bands; its bands taken as the new picture;
    // copied as the live picture (measured at the next frame).
    float weight = 0.0f;
    bool capture = false, measure = false, prepare = false;
    // Holding (the request's hold seen); fading out since fade_start; a picture is held; this
    // frame took one / filled the live picture (both counted at the next frame).
    bool holding = false, fading = false, held_valid = false, captured = false, live_filled = false;
    // HDR output's held scene was taken with every band of the held picture; a band of this frame was taken.
    bool held_hdr_valid = false, captured_band = false;
    std::chrono::steady_clock::time_point fade_start{};
    float fade_seconds = 0.35f;
    uint32_t pictures = 0;
    // Screen-space pictures (the guest's 1280x720 at the target's raster): the held and live
    // composites (the game's 10-bit format), HDR output's held and live scenes, the cells.
    gfx::Ref<gfx::Resource> held, live, held_hdr, live_hdr, cells;
    gfx::ResourceState held_state{}, live_state{}, held_hdr_state{}, live_hdr_state{}, cells_state{};
    std::future<std::unique_ptr<SceneHoldPasses>> building;
    std::unique_ptr<SceneHoldPasses> passes;
    struct Slot {
      gfx::Ref<gfx::Resource> buffer;
      const uint8_t* mapped = nullptr;
      uint64_t fence = 0;
      bool pending = false;
    };
    static constexpr uint32_t kSlots = 4;
    Slot slots[kSlots];
    uint32_t next_slot = 0;
    bool failed = false;
    uint32_t logged = 0;
  } scene_hold_;
  // Frame generation (framegen_passes.cpp): its HUD-less copy's passes, the inputs pass and its
  // textures, and this frame's tone-map draw's mapping of the screen to the scene.
  bool framegen_ = false;
  PresentPass framegen_hudless_, side_fade_hudless_, present_resample_hudless_, hdr_encode_hudless_;
  HdrPass framegen_hudless_pass_, framegen_inputs_pass_;
  gfx::Ref<gfx::Resource> framegen_depth_, framegen_motion_;
  struct FrameGenMapping {
    bool valid = false;
    float uv_map[4] = {};
    float composite_size[2] = {};
    float scene_size[2] = {};  // the scene texture's guest texels
  } framegen_mapping_;
  gfx::Ref<gfx::Resource> hdr_scene_, hdr_reference_;
  gfx::ResourceState hdr_scene_state_ = {}, hdr_reference_state_ = {};
  // This frame's tone-map passes so far, and the host-pixel rectangle they covered (x0, y0, x1, y1).
  uint32_t hdr_tonemaps_ = 0;
  std::array<int32_t, 4> hdr_rect_ = {0, 0, 0, 0};
  uint32_t hdr_logged_ = 0;  // passes described in the log
  std::vector<gfx::Ref<gfx::Resource>> releases_;  // released with the next submission
  // The vendor SDK calls (the upscaler, CommandList::External) recorded into the
  // open list: held with its submission until the GPU has run it. The worker lets
  // go of its own reference as soon as it has recorded the call, and a call can
  // be its upscaler's last owner (a switch made it the previous one): FSR's
  // context or DLSS's feature was then destroyed before the list even ran - the
  // debug layer's error #921 on an 'nv.ngx.dlss.resource', then a crash or a TDR.
  std::vector<std::shared_ptr<gfx::CommandList::External>> externals_;
  std::vector<NativeWrite> native_writes_;
  std::vector<PendingResolve> resolves_;
  // The destination extent of the last resolve (length 0: the last draw was none, or wrote none).
  uint32_t last_resolve_start_ = 0, last_resolve_length_ = 0;
  // ReadbackResolve's buffers per key: persistently mapped readback buffers, the fence value of the
  // submission holding each one's copy (0: none yet), and the one the next copy goes to. Three, so
  // a delayed readback whose last copy the GPU has not executed yet (it can be a few milliseconds
  // old when a destination's pass count changes) takes the one before
  // instead of waiting.
  // A slot's copy is in its readback buffer, or (`in_video`) in its video memory buffer,
  // whose state on this queue is `video_states`.
  static constexpr uint32_t kReadbackSlots = 3;
  struct ReadbackPair {
    gfx::Ref<gfx::Resource> buffers[kReadbackSlots];
    uint8_t* mapped[kReadbackSlots] = {};
    uint32_t sizes[kReadbackSlots] = {};
    uint64_t fences[kReadbackSlots] = {};
    gfx::Ref<gfx::Resource> video[kReadbackSlots];
    uint32_t video_sizes[kReadbackSlots] = {};
    gfx::ResourceState video_states[kReadbackSlots] = {};
    bool in_video[kReadbackSlots] = {};
    uint32_t current = 0;
  };
  std::unordered_map<uint64_t, ReadbackPair> readbacks_;
  // Records a copy of the last resolve's destination extent into the key's next buffer (in video
  // memory with `video`); its slot, or -1.
  int RecordReadbackCopy(uint64_t key, bool video = false);
  // Makes the slot's buffer at least `size` bytes (readback or video memory), after the GPU is done
  // with its last copy; false if it cannot be made.
  bool EnsureReadbackBuffer(ReadbackPair& rb, uint32_t slot, uint32_t size, bool video);
  // The parts of an upload MemorySource::PrepareUpload listed (reused).
  std::vector<MemorySource::HeldPart> held_parts_;
  // Waits until the GPU passed `fence_value` (flushing first if it is the open list's).
  bool WaitForFence(uint64_t fence_value);
  // WaitForFence for the resolve write-backs, the time a wait took counted by its site (Stats).
  bool WaitForWriteback(uint64_t fence_value, uint32_t site);

  // The real-wheel blur (wheel_passes.cpp). A spinning rim's spoke draws become copies
  // turned back about the axle (kLayer passes into a layer of the scene target's description, kDepth
  // passes into the layer's own depth buffer), as many as the arc the wheel turns over the frame
  // needs at its size on the screen; the composite lays the layer over the scene later, once the
  // parts the game draws behind the rim after it are there. The wheel's turn comes from
  // the frame before: wheel_previous_ holds its spoke draws.
  bool real_wheels_ = false;
  struct WheelRecord {
    uint32_t buffer = 0;
    uint64_t pixel_shader = 0;
    exec::Mat4 world, wvp;
  };
  std::vector<WheelRecord> wheel_frame_, wheel_previous_;
  struct WheelLayer {
    gfx::Ref<gfx::Resource> resource;
    gfx::ResourceState state = {};
    gfx::CpuDescriptor rtv{}, srv{};  // CPU views (the SRVs are copied into the ring)
    uint32_t width = 0, height = 0, samples = 0;
    gfx::Format format = gfx::Format::kUnknown;
    // Its depth buffer (the scene depth buffer's description): the nearest of the copies, which
    // the composite tests against the scene's depth. srv + 1 views its depth plane.
    gfx::Ref<gfx::Resource> depth;
    gfx::ResourceState depth_state = {};
    gfx::CpuDescriptor dsv{};
    gfx::Format depth_format = gfx::Format::kUnknown;  // the depth stencil view's format
    uint64_t used = 0;
  };
  static constexpr uint32_t kWheelLayers = 2, kWheelViews = 16;
  WheelLayer wheel_layers_[kWheelLayers];
  gfx::Ref<gfx::DescriptorHeap> wheel_rtvs_, wheel_dsvs_, wheel_srvs_;  // CPU only; a slot per layer
  uint64_t wheel_uses_ = 0;
  gfx::Ref<gfx::PipelineLayout> wheel_root_signature_;
  // By the layer's samples_log2, its colour and depth formats and the depth test.
  std::map<std::array<uint32_t, 4>, gfx::Ref<gfx::Pipeline>> wheel_composites_;
  bool wheel_failed_ = false;
  // A blurred rim waiting for its composite: the game draws what is behind a rim after it (a car's
  // brake discs and calipers after all four rims, the road and the car's underside later still),
  // so the composite comes at the end of the scene pass - before anything else touches its
  // surfaces (another target, a draw without its depth buffer, a resolve, a query) - tested
  // against the scene's depth with the layer's (what was drawn in front of the rim stays in front).
  struct WheelComposite {
    WheelLayer* layer = nullptr;
    Edram::RenderTarget* color = nullptr;
    Edram::RenderTarget* depth = nullptr;
    gfx::Rect rect = {};
    uint32_t count = 0;
    uint32_t depth_func = gfx::kCompareAlways;
    double distance = 0.0;  // the wheel's from the camera (clip w): the farthest is laid first
    // The wheel (its vertex buffer and the World's origin): its other blurred part (a rim is drawn
    // as the spokes and a small part with another pixel shader) joins this layer and composite.
    uint32_t buffer = 0;
    double origin[3] = {};
  };
  std::vector<WheelComposite> wheel_pending_;
  // Whether a draw on these render targets (`other`: more colour targets, or in screen space)
  // leaves the waiting composites waiting.
  bool WheelCompositesWait(const Edram::RenderTarget* color, const Edram::RenderTarget* depth,
                           bool other) const;
  // With `layer` and `rect`: only that layer's composites overlapping the rectangle. `why` and
  // the draw index go to stderr with FM4_DEBUG_WHEEL_LOG.
  void FlushWheelComposites(const char* why = "", const WheelLayer* layer = nullptr,
                            const gfx::Rect* rect = nullptr);
  size_t wheel_draw_index_ = 0;
  std::unique_ptr<rex::graphics::RegisterFile> wheel_regs_[2];  // the layer and depth passes'
  // set_game_motion_blur(false): the replay motion blur's registers with identity reprojections.
  std::unique_ptr<rex::graphics::RegisterFile> game_blur_regs_;
  bool game_motion_blur_ = true;
  // The same for the road grain pass: its registers with the sharp map only.
  std::unique_ptr<rex::graphics::RegisterFile> road_blur_regs_;
  // set_vignette(false): a vignetting tone-map draw's registers with the vignette's strength 0.
  std::unique_ptr<rex::graphics::RegisterFile> vignette_regs_;
  bool vignette_ = true;
  // Test aid (g_draw_only_vertices): the scene's clear quad's registers, blending to black.
  std::unique_ptr<rex::graphics::RegisterFile> clear_black_regs_;



  // Test aid (g_debug_tint_shaders): a tinted draw's registers (its blending replaced).
  std::unique_ptr<rex::graphics::RegisterFile> debug_tint_regs_;
  std::unique_ptr<rex::graphics::RegisterFile> wheel_patch_regs_;  // FM4_DEBUG_WHEEL_B0
  // What a spoke draw needs to be blurred, from DrawGuest.
  struct WheelDrawContext {
    const rex::graphics::draw_util::ViewportInfo* viewport_info = nullptr;
    gfx::Viewport viewport = {};
    gfx::Rect scissor = {};          // host pixels
    Edram::RenderTarget* color = nullptr;  // colour 0 (null: none)
    Edram::RenderTarget* depth = nullptr;  // the depth buffer (null: none)
    bool scene_draw = false;  // temporal upscaling's scene draw: its passes are jittered too
    uint32_t rtv_count = 0;
  };
  // Draws `described`'s rim as blurred copies and returns true, or false: draw it as it is.
  bool TryWheelBlur(const DrawInput& input, const exec::DescribedDraw& described,
                    const WheelDrawContext& context);
  // A blur copy after the first of a pass: the copies differ only in their clip
  // correction, so once DrawGuestOne has drawn one, the next is that draw again with its own
  // correction - the same commands DrawGuestOne would record for it (everything else it would bind
  // is bound already), without its CPU work: at a race start the copies were ~4.5 ms of the
  // command thread at 4K. DrawGuest when the last draw was not that copy, or the bound state is no
  // longer its (a submission, other work recorded since). FM4_DEBUG_WHEEL_REPEAT=off: DrawGuest.
  const char* RepeatWheelCopy(const DrawInput& copy);
  struct WheelRepeat {
    bool valid = false;
    const WheelPass* pass = nullptr;
    const rex::graphics::RegisterFile* regs = nullptr;
    uint64_t epoch = 0;
    // The draw call: DrawIndexedInstanced with the bound index buffer, or DrawInstanced.
    bool indexed = false;
    uint32_t count = 0, first_index = 0;
    // How the copy's correction was completed: the scene's jitter (and, with motion vectors, the
    // motion scale) from `jitter`.
    bool scene = false, motion = false, jittered = false;
    ClipCorrection jitter = {};
    bool described = false;
    exec::DescribedDraw draw;
  };
  WheelRepeat wheel_repeat_;
  // Repeat draws: a guest draw whose registers are those of the draw before it,
  // all but its index range and count (DrawInput::regs_unchanged), with the same shaders and the
  // same memory versions apart from its index buffer, right after a plain draw (no HUD layout, no
  // REAL WHEELS candidate, no upscaler, no HDR coverage, no clear rectangle, no index conversion,
  // no viz query): everything the plain draw bound is what this one would bind, so only its memory
  // is uploaded and the draw call made with its own index range. The plain draw notes here what
  // that needs; anything recorded in between ends it (draw_serial_, the list's state epoch and
  // fence, the EDRAM ownership and the scaled resolves' validity are checked as well).
  // FM4_DEBUG_DRAW_REPEAT=off: every draw in full (comparison); =verify: in full, and the registers
  // of each draw that claims to be unchanged compared with the previous draw's (live: the SDK's
  // claim), mismatches logged.
  struct DrawRepeat {
    bool valid = false;
    uint64_t serial = 0;
    const rex::graphics::RegisterFile* regs = nullptr;
    uint64_t vertex_shader = 0, pixel_shader = 0;
    uint64_t epoch = 0, fence = 0, ownership = 0, scaled_invalidations = 0;
    uint32_t initiator_low = 0;  // VGT_DRAW_INITIATOR without num_indices
    uint32_t dma_swap = 0;       // VGT_DMA_SIZE's swap mode
    std::vector<ir::MemoryRef> memory;  // the draw's references, its index buffer's left out
    bool rewrite_reset = false;
    uint32_t reset_guest = 0, reset_mask_guest = 0;
    rex::graphics::xenos::Endian index_endian = rex::graphics::xenos::Endian::kNone;
    uint16_t sample_area = 64;  // in 64ths (sample_segment_area_)
    uint8_t sample_msaa = 1;  // 2 on a 2x or 4x target (sample_segment_msaa_)
    GpuPass pass = GpuPass::kOther;  // what the draw counts as (profiling)
    bool described = false;
    exec::DescribedDraw draw;
  };
  DrawRepeat draw_repeat_;
  uint64_t draw_serial_ = 0;  // Draw calls (and Skip) so far
  const DrawInput* top_input_ = nullptr;  // the input Draw was called with (not a copy made of it)
  enum class RepeatMode { kOn, kOff, kVerify };
  static RepeatMode DrawRepeatMode();
  // Registers of the last draw for FM4_DEBUG_DRAW_REPEAT=verify.
  std::unique_ptr<rex::graphics::RegisterFile> repeat_verify_regs_;
  bool repeat_verify_valid_ = false;
  void VerifyRepeatClaim(const DrawInput& input);
  // The repeat path: *taken false when the draw must go the full way (nothing recorded then, or
  // only its memory uploaded - which the full way finds in place).
  const char* RepeatDraw(const DrawInput& input, bool* taken);
  void ForgetRepeat() { draw_repeat_.valid = false; }
  uint32_t render_target_idle_seconds_ = 15;
  static bool RenderTargetReleaseStress();
  // FM4_DEBUG_LINE_LOG=1 (test aid): each frame's line draws logged at its end -
  // vertex shader, vertex count, PA_SU_LINE_CNTL's half width - to find the frames with sparks.
  static bool LineLog();
  void LogLineDraw(const DrawInput& input, uint32_t vertices, uint32_t half_width);
  std::string line_log_;
  // A layer for a wheel in `rect` (no waiting composite's there).
  WheelLayer* EnsureWheelLayer(const Edram::RenderTarget& target, const Edram::RenderTarget& depth,
                               const gfx::Rect& rect);
  // A waiting composite: the layer's contents over its colour target inside its rectangle.
  bool CompositeWheelLayer(const WheelComposite& composite);
  void EndWheelFrame();  // the frame's spoke draws become the previous frame's

  // Viz queries: a binary occlusion query per ID, resolved into a 64-bit predicate per ID.
  gfx::Ref<gfx::QueryHeap> viz_query_heap_;
  gfx::Ref<gfx::Resource> viz_results_;
  gfx::ResourceState viz_results_state_ = gfx::ResourceState::kCopyDest;
  uint64_t viz_answered_ = 0;     // bit per ID: viz_results_ holds an answer
  int32_t viz_open_ = -1;         // the ID between begin and end, or -1
  bool viz_host_open_ = false;    // its host query is open in the current command list
  bool viz_measured_ = true;      // false: answer "visible"
  size_t viz_event_ = 0;          // Draw(index): the packet's next viz query event
  // A test draw's registers with color, depth and stencil writes off.
  std::unique_ptr<rex::graphics::RegisterFile> viz_test_regs_;

  // Sample counting (SampleCountEvent). Segments are numbered in order; segment n uses query and
  // readback slot n % kSampleSlots. None is open while a viz query is (host occlusion queries do
  // not overlap here).
  static constexpr uint32_t kSampleSlots = 1024;
  gfx::Ref<gfx::QueryHeap> sample_query_heap_;
  gfx::Ref<gfx::Resource> sample_readback_;
  const uint64_t* sample_readback_mapping_ = nullptr;
  // Per slot: host samples per guest sample of the draws its segment counted (their raster area;
  // the scene may rasterize below the scale - the last draw's), in 64ths (a rational raster's area,
  // 2.25 at 3/2 is 144; SampleArea64).
  std::array<uint16_t, kSampleSlots> sample_segment_area_{};
  static uint16_t SampleArea64(Ratio x, Ratio y) {
    if (x.whole() && y.whole()) return uint16_t(x.p * y.p * 64);
    return uint16_t(std::max(1L, std::lround(x.value_d() * y.value_d() * 64.0)));
  }
  // Per slot: 2 when its draws' target is 2x or 4x MSAA, else 1 - the count goes to the Xbox 360's
  // units, about one per pixel at 2x.
  std::array<uint8_t, kSampleSlots> sample_segment_msaa_{};
  bool sample_counting_ = false;  // since the first event
  bool sample_segment_open_ = false;
  // The open list holds a resolve whose write-back has no copy (SharedReadback): a CPU read of its
  // range waits for this list's fence (SubmitBeforeWait submits it).
  bool shared_readback_open_ = false;
  bool shared_readback_submit_ = true;  // FM4_DEBUG_SHARED_READBACK_SUBMIT=0: off
  uint64_t sample_segments_ended_ = 0, sample_segments_read_ = 0;
  uint64_t sample_total_ = 0;  // samples of the segments read
  struct SampleEvent {
    uint32_t address;
    uint64_t segments_before;  // the segments its running total covers
  };
  std::vector<SampleEvent> sample_events_;   // recorded, not yet read
  std::vector<SampleCounts> sample_counts_;  // read, not yet taken
  uint32_t last_color_base_ = UINT32_MAX, last_color_format_ = 0;
  Stats stats_;

  // Temporal upscaling (upscale.h): the scene's render targets as its last draw bound
  // them (render targets are never destroyed), and the jitter's generation (a frame's).
  std::unique_ptr<SceneUpscale> upscale_;
  Edram::RenderTarget* scene_color_ = nullptr;
  Edram::RenderTarget* scene_depth_ = nullptr;
  // The scene draws' viewport depth mappings since its last upscale (depth = NDC z * scale +
  // offset) and how many drew with each; none: no scene draws since.
  struct DepthMapping {
    float scale, offset;
    uint32_t draws;
  };
  std::array<DepthMapping, 4> scene_depth_mappings_{};
  uint32_t scene_depth_mapping_count_ = 0;
  uint64_t jitter_generation_ = 1;
  // FSR upscaling (set_scene_raster): the scene's raster (0: the scale's) and pipelines, and the
  // depth buffer (EDRAM base) the scene's colour draws use - depth-only draws on it are the scene's.
  Ratio scene_raster_x_ = Ratio(0), scene_raster_y_ = Ratio(0);
  Pipelines* scene_pipelines_ = nullptr;
  // The texture LOD bias of the draws at the scene's raster, in the fetch constant's
  // units (1/32): log2 of the scene's raster width over the scale's (-19 for 2 of 3), 0 at the scale. The
  // fetch constants of such a draw, with it added to the computed-LOD fetches' bias.
  int32_t scene_lod_bias_ = 0;
  std::array<uint32_t, 32 * 6> scene_fetch_constants_{};
  uint32_t scene_depth_base_ = UINT32_MAX;
  // This frame's scene was upscaled into its colour surface's render target at the scale: the post
  // chain drawn into that surface after it (motion blur, the bloom and luminance chain) stays there.
  bool scene_upscaled_ = false;
  // Temporal upscaling: whether the last draw with a colour target on a depth buffer was
  // one of the scene's, and that depth buffer's EDRAM base - the depth / stencil-only draws after it on
  // the same buffer (the cars' depth pre-pass, the ground shadow's stencil box) are the scene's and are
  // jittered as its colour draws are.
  bool scene_depth_pass_ = false;
  uint32_t scene_depth_pass_base_ = UINT32_MAX;

































































  // What the open command list has bound for guest draws: DrawGuest leaves out the calls that
  // would set the same again (each costs driver time, and a race frame has ~3000 draws). Forgotten
  // when a list opens and whenever other work recorded into the list may have changed it: the
  // EDRAM model's tile transfers and resolves and the texture loads set pipelines and graphics
  // state of their own (their state_epoch), the present passes a compute pipeline.
  struct BoundState {
    gfx::PipelineLayout* root_signature = nullptr;
    gfx::Pipeline* pipeline = nullptr;
    // Root arguments by parameter: CBV addresses and descriptor table handles (0 = not set).
    std::array<uint64_t, kRootBaseCount + 4> root{};
    bool targets_set = false, viewport_set = false, scissor_set = false, blend_set = false,
         stencil_set = false;
    uint32_t rtv_count = 0;
    std::array<uint64_t, 4> rtvs{};
    uint64_t dsv = 0;
    gfx::Viewport viewport{};
    gfx::Rect scissor{};
    std::array<float, 4> blend{};
    uint32_t stencil_ref = 0;
    gfx::PrimitiveTopology topology = gfx::PrimitiveTopology::kUndefined;
    gfx::IndexBufferView index_buffer{};  // address 0: not set
    // The clip correction holds the scene's jitter of this generation (0: none, as the root
    // signature leaves it).
    uint64_t jitter_generation = 0;
    uint64_t epoch = 0;  // StateEpoch() it is valid for
  };
  BoundState bound_;
  uint64_t StateEpoch() const { return edram_.state_epoch() + textures_.state_epoch(); }
  void ForgetBoundState() {
    bound_ = {};
    bound_.epoch = StateEpoch();
    wheel_repeat_.valid = false;
  }
  // Data the open list already holds that a draw with the same bytes binds again instead of
  // uploading or copying it once more: the last draw's constant buffers (with a CPU copy of their
  // bytes), and per stage (0 pixel, 1 vertex) its texture SRV table (by the views' sources) and
  // sampler table (by what the samplers are built from). Valid until the list is submitted: the
  // rings reuse the space once the GPU is done with it, and texture SRV cache slots are only
  // recycled at a submission (Textures::SrvSource).
  enum ConstantSlot : uint32_t {
    kCbSystem,
    kCbFloatVertex,
    kCbFloatPixel,
    kCbBoolLoop,
    kCbFetch,
    kCbCount
  };
  struct UploadedConstants {
    std::vector<uint8_t> bytes;
    gfx::GpuAddress gpu = 0;  // 0: none in the open list
  };
  std::array<UploadedConstants, kCbCount> uploaded_constants_;
  bool constants_digest_on_ = false;
  uint64_t constants_digest_ = 0;
  struct SrvTable {
    std::vector<gfx::CpuDescriptor> sources;
    gfx::GpuDescriptor gpu{};  // ptr 0: none in the open list
  };
  std::array<SrvTable, 2> srv_tables_;
  std::vector<gfx::CpuDescriptor> srv_sources_;
  struct SamplerTableUse {
    std::vector<rex::graphics::DxbcShader::SamplerBinding> bindings;
    std::vector<uint32_t> fetch_dwords;  // the fetch constant of each binding, 6 dwords each
    uint32_t anisotropy = 0;
    bool clamp = false;
    gfx::GpuDescriptor gpu{};  // ptr 0: none in the open list
    Textures::SamplerStats stats;       // what building the descriptions counted
  };
  std::array<SamplerTableUse, 2> sampler_uses_;
  std::vector<uint32_t> hud_vertices_;  // DrawVertices scratch for the HUD helpers
  Reuse reuse_;
};

// A presented image read back (Executor::ReadTexture of a swap image: 4 bytes a texel) as 8-bit R,
// G, B rows, as the presenter views it (`srv_format` for a typeless texture, `srv_mapping` the
// swizzle; GpuSwapSource), cropped to (x, y, width, height) - 0 width or height: to the edge. The
// live renderer's sequence images and fpk bench's are both made by this.
std::vector<uint8_t> SwapImageRgb8(const Executor::Image& image, uint32_t srv_format,
                                   uint32_t srv_mapping, uint32_t x, uint32_t y, uint32_t width,
                                   uint32_t height, uint32_t* out_width, uint32_t* out_height);

// A link-time check of Executor's layout. Every file that includes this header refers to the tag of
// the Executor size it was compiled with; executor.cpp alone defines the tag, for the size it sees.
// An object compiled against an older executor.h (a stale build) then names a tag nobody defines and
// fails to link, instead of reading the members at the wrong offsets at run time. It catches size
// changes, not a reordering that keeps the size. `retain` keeps the reference when the linker drops
// unused sections (ELF); the explicit instantiation declaration says the definition is elsewhere.
template <std::size_t Size>
struct ExecutorLayoutTag {
  static const char value;
};
extern template struct ExecutorLayoutTag<sizeof(Executor)>;
namespace {
[[maybe_unused, gnu::used, gnu::retain]] const char* const executor_layout_tag =
    &ExecutorLayoutTag<sizeof(Executor)>::value;
}  // namespace

}  // namespace renderer::exec
