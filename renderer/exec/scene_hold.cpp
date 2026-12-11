// The scene held while the game changes a menu's room (exec\scene_hold.h,
// shaders\scene_hold.hlsl). Called from DrawGuest after each tone-map draw - the 3D scene's final
// composite, drawn band by band with the menus' predicated tiling - once its HDR counterpart is
// recorded. Per band, in this order:
//   1. measuring: the live band copied into `live` (read at the next frame: SceneHoldMeasure);
//   2. the held picture drawn over the band at the frame's weight (and over HDR output's scene);
//   3. taking a picture: the band, as the frame now shows it, copied into `held`.
// Nothing reaches guest memory: the passes read and write the frame's colour target and textures
// of their own. With no source set, or the source asking nothing, no pass is recorded.
//
// FM4_DEBUG_SCENE_HOLD=<weight 0-1> (test aid, fpk): every tone-map band is taken as the held
// picture, cleared to black and drawn over again at that weight (1: the frame as without the aid,
// bit for bit; 0.5: the scene at half brightness under an untouched HUD), and every frame's cells
// are measured and printed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/logging.h>

#include "exec/executor.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

namespace renderer::exec {

namespace shaders {
#include "scene_hold_copy_cs.h"
#include "scene_hold_copy_cs_spv.h"
#include "scene_hold_copy_ms_cs.h"
#include "scene_hold_copy_ms_cs_spv.h"
#include "scene_hold_hdr_cs.h"
#include "scene_hold_hdr_cs_spv.h"
#include "scene_hold_measure_cs.h"
#include "scene_hold_measure_cs_spv.h"
#include "scene_hold_ps.h"
#include "scene_hold_ps_spv.h"
#include "scene_hold_vs.h"
#include "scene_hold_vs_spv.h"
}  // namespace shaders

using namespace rex::graphics;
using gfx::Format;

namespace {

constexpr gfx::ResourceState kShaderRead = gfx::ResourceState::kAllShaderResource;
constexpr uint32_t kCells = 16;
constexpr uint32_t kCellRowPitch = 256;  // 16 RGBA32F texels; the copy's row alignment

// The held picture's share t of the fade's way through it: eased out and in.
float FadeWeight(float t) {
  t = std::clamp(t, 0.0f, 1.0f);
  return 1.0f - t * t * (3.0f - 2.0f * t);
}

}  // namespace

std::unique_ptr<Executor::SceneHoldPasses> Executor::BuildSceneHoldPasses() {
  const auto start = std::chrono::steady_clock::now();
  auto p = std::make_unique<SceneHoldPasses>();
  bool ok = PrepareHdrPass(p->copy, "scene hold copy", FM4_OWN_SHADER(scene_hold_copy_cs), 1, 1) &&
            PrepareHdrPass(p->copy_ms, "scene hold copy (MSAA)", FM4_OWN_SHADER(scene_hold_copy_ms_cs), 1, 1) &&
            PrepareHdrPass(p->measure, "scene hold measure", FM4_OWN_SHADER(scene_hold_measure_cs), 1, 1) &&
            PrepareHdrPass(p->hdr, "scene hold HDR blend", FM4_OWN_SHADER(scene_hold_hdr_cs), 2, 1);
  if (ok) {
    const gfx::DescriptorRange range = {gfx::DescriptorRangeType::kSrv, 1, 0, 0, 0};
    gfx::LayoutParameter parameters[2];
    parameters[0].type = gfx::LayoutParameterType::kConstants;
    parameters[0].values = 3;
    parameters[0].visibility = gfx::ShaderVisibility::kPixel;
    parameters[1].ranges = &range;
    parameters[1].range_count = 1;
    parameters[1].visibility = gfx::ShaderVisibility::kPixel;
    gfx::PipelineLayoutDesc desc;
    desc.parameters = parameters;
    desc.parameter_count = 2;
    p->blend_layout = device_.CreatePipelineLayout(desc);
    ok = bool(p->blend_layout);
  }
  // The game's colour target: 2_10_10_10, single-sampled or the menus' 4x (2x too, to be sure).
  for (const uint32_t samples : {1u, 2u, 4u}) {
    if (!ok) break;
    gfx::GraphicsPipelineDesc desc;
    desc.layout = p->blend_layout.get();
    desc.vs = FM4_OWN_SHADER(scene_hold_vs);
    desc.ps = FM4_OWN_SHADER(scene_hold_ps);
    desc.render_target_count = 1;
    desc.render_target_formats[0] = Format::kR10G10B10A2Unorm;
    gfx::BlendTarget& blend = desc.blend.targets[0];
    blend.enable = 1;
    blend.src = gfx::kBlendSrcAlpha;
    blend.dest = gfx::kBlendInvSrcAlpha;
    blend.op = gfx::kBlendOpAdd;
    blend.src_alpha = gfx::kBlendZero;  // the target's alpha kept
    blend.dest_alpha = gfx::kBlendOne;
    blend.op_alpha = gfx::kBlendOpAdd;
    blend.write_mask = gfx::kWriteAll;
    desc.sample_mask = UINT32_MAX;
    desc.rasterizer.fill = gfx::kFillSolid;
    desc.rasterizer.cull = gfx::kCullNone;
    desc.rasterizer.depth_clip = 0;
    desc.topology = gfx::TopologyType::kTriangle;
    desc.samples = samples;
    p->blend[samples] = device_.CreateGraphicsPipeline(desc);
    ok = bool(p->blend[samples]);
  }
  p->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  if (!ok) {
    REXLOG_WARN("[scene hold] its pipelines could not be built: no held picture");
    return nullptr;
  }
  return p;
}

void Executor::StartSceneHoldPasses() {
  SceneHoldState& h = scene_hold_;
  if (h.passes || h.building.valid()) return;
  // Off the GPU thread: building them at the first change of room held that frame (and the game,
  // waiting for it) long enough that the change went ahead without a picture.
  h.building = std::async(std::launch::async, [this] {
    auto passes = BuildSceneHoldPasses();
    if (passes) REXLOG_INFO("[scene hold] pipelines built in {:.0f} ms, off the GPU thread", passes->ms);
    return passes;
  });
}

bool Executor::SceneHoldPassesReady() {
  SceneHoldState& h = scene_hold_;
  if (h.passes) return true;
  if (!h.building.valid()) {
    StartSceneHoldPasses();
    return false;
  }
  if (h.building.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
  h.passes = h.building.get();
  if (!h.passes) {
    h.failed = true;
    return false;
  }
  return true;
}

gfx::Pipeline* Executor::SceneHoldBlendPipeline(Format format, uint32_t samples) {
  SceneHoldState& h = scene_hold_;
  if (!h.passes || format != Format::kR10G10B10A2Unorm) return nullptr;
  const auto it = h.passes->blend.find(samples);
  return it == h.passes->blend.end() ? nullptr : it->second.get();
}

bool Executor::SceneHoldTextures(uint32_t width, uint32_t height) {
  SceneHoldState& h = scene_hold_;
  bool remade = false;
  auto ensure = [&](gfx::Ref<gfx::Resource>& texture, gfx::ResourceState& state, Format format, uint32_t w,
                    uint32_t ht) {
    if (texture) {
      const gfx::TextureDesc current = device_.TextureDescOf(texture.get());
      if (current.width == w && current.height == ht) return true;
      releases_.push_back(std::move(texture));
    }
    remade = true;
    gfx::TextureDesc desc;
    desc.format = format;
    desc.width = w;
    desc.height = ht;
    desc.usage = gfx::kTextureShaderWrite;
    state = kShaderRead;
    texture = device_.CreateTexture(desc, state);
    return bool(texture);
  };
  const bool ok = ensure(h.held, h.held_state, Format::kR10G10B10A2Unorm, width, height) &&
                  ensure(h.live, h.live_state, Format::kR10G10B10A2Unorm, width, height) &&
                  ensure(h.cells, h.cells_state, Format::kR32G32B32A32Float, kCells, 1);
  if (remade) {
    h.held_valid = false;
    h.live_filled = false;
  }
  if (!ok && h.logged < 4) {
    ++h.logged;
    REXLOG_WARN("[scene hold] no textures for {}x{}", width, height);
  }
  return ok;
}

void Executor::SceneHoldBeginFrame(bool debug, float debug_weight) {
  SceneHoldState& h = scene_hold_;
  // What the last frame did: its picture is the held one now; its live copy is measured.
  if (h.captured) {
    h.captured = false;
    h.held_valid = true;
    ++h.pictures;
  }
  if (h.live_filled) {
    h.live_filled = false;
    SceneHoldMeasure();
  }
  SceneHoldReadBack();
  const auto now = std::chrono::steady_clock::now();
  if (debug) {
    h.capture = true;
    h.measure = true;
    h.weight = debug_weight;
    return;
  }
  SceneHoldRequest request = h.source ? h.source() : SceneHoldRequest{};
  h.capture = false;
  h.captured_band = false;
  h.prepare = request.prepare || request.hold;
  // Without the passes (still being built) no hold starts: the caller sees no picture and goes on
  // without one.
  if (request.hold && !h.holding && !SceneHoldPassesReady()) request.hold = false;
  auto fade_weight = [&] {
    const float seconds = std::chrono::duration<float>(now - h.fade_start).count();
    return h.fade_seconds > 0.0f ? FadeWeight(seconds / h.fade_seconds) : 0.0f;
  };
  if (request.hold) {
    if (!h.holding) {
      // A new picture: this frame as it shows - with the last picture still fading over it, if one
      // is - so the change is seamless.
      h.holding = true;
      h.capture = true;
      h.weight = h.fading && h.held_valid ? fade_weight() : 0.0f;
      h.fading = false;
    } else {
      h.weight = h.held_valid ? 1.0f : 0.0f;
      h.capture = !h.held_valid;  // the last frame took none (no tone-map band): this one
    }
  } else {
    if (h.holding) {
      h.holding = false;
      h.fading = h.held_valid;
      h.fade_start = now;
      h.fade_seconds = request.fade_seconds;
    }
    h.weight = h.fading ? fade_weight() : 0.0f;
    if (h.fading && h.weight <= 0.0f) h.fading = false;
  }
  h.measure = request.hold && request.measure;
  if (h.report) {
    SceneHoldReport report;
    report.pictures = h.pictures;
    report.holding = h.holding;
    report.weight = h.weight;
    h.report(report);
  }
}

void Executor::SceneHoldAtToneMap(const DrawInput& input, Edram::RenderTarget& target) {
  static const char* debug_text = FM4_TEST_ENV("FM4_DEBUG_SCENE_HOLD");
  static const float debug_weight = debug_text ? std::clamp(float(std::atof(debug_text)), 0.0f, 1.0f) : -1.0f;
  const bool debug = debug_weight >= 0.0f;
  SceneHoldState& h = scene_hold_;
  if ((!debug && !h.source) || h.failed) return;
  if (h.new_frame) {
    h.new_frame = false;
    if (debug && !h.passes) {
      // The test aid waits for the passes (fpk renders one frame at a time).
      if (!h.building.valid()) StartSceneHoldPasses();
      h.building.wait();
      SceneHoldPassesReady();
    }
    SceneHoldBeginFrame(debug, debug_weight);
  }
  if (!(h.weight > 0.0f) && !h.capture && !h.measure && !h.prepare) return;
  // The composite is the game's 2_10_10_10 colour (as HDR output's pass reads it).
  if (target.depth || target.draw_format != Format::kR10G10B10A2Unorm) {
    if (h.logged < 4) {
      ++h.logged;
      REXLOG_WARN("[scene hold] tone-map draw {}: render target format {} not handled", input.index,
                  uint32_t(target.draw_format));
    }
    return;
  }
  // The band's screen rectangle (guest pixels): its scissor, which predicated tiling moves into the
  // band's render target with the window offset (as RecordHdrToneMap).
  const RegisterFile& regs = *input.regs;
  draw_util::Scissor scissor;
  draw_util::GetScissor(regs, scissor);
  int32_t offset_x = 0, offset_y = 0;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    const auto offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    offset_x = offset.window_x_offset;
    offset_y = offset.window_y_offset;
  }
  constexpr int32_t kWidth = 1280, kHeight = 720;
  const int32_t x0 = std::clamp(int32_t(scissor.offset[0]) - offset_x, 0, kWidth);
  const int32_t y0 = std::clamp(int32_t(scissor.offset[1]) - offset_y, 0, kHeight);
  const int32_t x1 = std::clamp(int32_t(scissor.offset[0] + scissor.extent[0]) - offset_x, 0, kWidth);
  const int32_t y1 = std::clamp(int32_t(scissor.offset[1] + scissor.extent[1]) - offset_y, 0, kHeight);
  if (x1 <= x0 || y1 <= y0) return;
  const Ratio rx = target.raster_x, ry = target.raster_y;
  // Host edges of the band in the frame, and the window offset in host pixels. At a fractional
  // scale with a window offset, rect + offset can be a pixel off Host(x + offset) (B3
  // checks the bands; FM4's are at offset 0).
  const int32_t rect[4] = {rx.HostSigned(x0), ry.HostSigned(y0), rx.HostSigned(x1), ry.HostSigned(y1)};
  const int32_t offset[2] = {rx.HostSigned(offset_x), ry.HostSigned(offset_y)};
  // The target must hold the band where the passes look for it.
  if (rect[2] + offset[0] > int32_t(target.host_width) || rect[3] + offset[1] > int32_t(target.host_height) ||
      rect[0] + offset[0] < 0 || rect[1] + offset[1] < 0) {
    if (h.logged < 4) {
      ++h.logged;
      REXLOG_WARN("[scene hold] tone-map draw {}: its band is outside its render target", input.index);
    }
    return;
  }
  // Made ahead (prepare: the screens offering a hold are up), so the first picture is as quick as
  // the others.
  const uint32_t frame_w = rx.Host(uint32_t(kWidth)), frame_h = ry.Host(uint32_t(kHeight));
  if (!SceneHoldTextures(frame_w, frame_h)) return;
  const bool hdr = hdr_.enabled && hdr_scene_ &&
                   device_.TextureDescOf(hdr_scene_.get()).width == frame_w &&
                   device_.TextureDescOf(hdr_scene_.get()).height == frame_h;
  if (hdr && !SceneHoldHdrTextures()) return;
  if (!h.passes || (!(h.weight > 0.0f) && !h.capture && !h.measure)) return;
  const GpuPassScope pass_scope(list_.get(), GpuPass::kPostDraw);
  if (debug) {
    // The test aid: the band taken, cleared to black, drawn again at the weight.
    if (!SceneHoldCopy(target, rect, offset, h.held.get(), h.held_state)) return;
    if (!SceneHoldCopy(target, rect, offset, h.live.get(), h.live_state)) return;
    h.live_filled = true;
    h.held_valid = true;
    static constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const gfx::Rect clear = {rect[0] + offset[0], rect[1] + offset[1], rect[2] + offset[0], rect[3] + offset[1]};
    Transition(target.resource.get(), target.state, gfx::ResourceState::kRenderTarget);
    list_->ClearRenderTargetView(target.draw_view, kBlack, 1, &clear);
    SceneHoldBlend(target, rect, offset, h.weight);
    return;
  }
  if (h.measure && SceneHoldCopy(target, rect, offset, h.live.get(), h.live_state)) h.live_filled = true;
  if (h.weight > 0.0f && h.held_valid) {
    SceneHoldBlend(target, rect, offset, h.weight);
    if (hdr && h.held_hdr_valid) SceneHoldHdrBlend(rect, h.weight);
  }
  if (h.capture) {
    if (SceneHoldCopy(target, rect, offset, h.held.get(), h.held_state)) {
      h.captured = true;
      // HDR output's scene with it (none held without HDR: a stale one is never drawn).
      h.held_hdr_valid = hdr && SceneHoldHdrCapture(rect) && (h.held_hdr_valid || !h.captured_band);
      h.captured_band = true;
    }
  }
}

bool Executor::SceneHoldCopy(Edram::RenderTarget& target, const int32_t rect[4], const int32_t offset[2],
                             gfx::Resource* picture, gfx::ResourceState& state) {
  SceneHoldState& h = scene_hold_;
  const bool msaa = target.samples_log2 != 0;
  if (!h.passes) return false;
  HdrPass& pass = msaa ? h.passes->copy_ms : h.passes->copy;
  if (!pass.pipeline || !ReserveRoom(4 << 10, 3) || !BeginList()) {
    return false;
  }
  const int32_t constants[8] = {rect[0], rect[1], rect[2], rect[3], offset[0], offset[1], 0, 0};
  const DescriptorRange views = AllocateViews(3);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(constants, sizeof(constants), at(0))) return false;
  gfx::ViewDesc view;
  view.format = target.draw_format;
  if (msaa) {
    view.dimension = gfx::ViewDimension::kTexture2DMS;
  } else {
    view.mip_levels = 1;
  }
  device_.CreateShaderResourceView(target.resource.get(), &view, at(1));
  gfx::ViewDesc uav;
  uav.format = Format::kR10G10B10A2Unorm;
  device_.CreateUnorderedAccessView(picture, &uav, at(2));
  ForgetBoundState();
  Transition(picture, state, gfx::ResourceState::kUnorderedAccess);
  Transition(target.resource.get(), target.state, gfx::ResourceState::kNonPixelShaderResource);
  list_->SetComputeRootSignature(pass.root_signature.get());
  list_->SetPipelineState(pass.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch(uint32_t(rect[2] - rect[0] + 7) / 8, uint32_t(rect[3] - rect[1] + 7) / 8, 1);
  Transition(picture, state, kShaderRead);
  Transition(target.resource.get(), target.state, gfx::ResourceState::kRenderTarget);
  ForgetBoundState();
  return true;
}

bool Executor::SceneHoldBlend(Edram::RenderTarget& target, const int32_t rect[4], const int32_t offset[2],
                              float weight) {
  SceneHoldState& h = scene_hold_;
  gfx::Pipeline* pipeline = SceneHoldBlendPipeline(target.draw_format, 1u << target.samples_log2);
  if (!pipeline) return false;
  if (!ReserveRoom(1 << 10, 1) || !BeginList()) return false;
  const DescriptorRange views = AllocateViews(1);
  gfx::ViewDesc view;
  view.format = Format::kR10G10B10A2Unorm;
  view.mip_levels = 1;
  device_.CreateShaderResourceView(h.held.get(), &view, views.cpu);
  ForgetBoundState();
  Transition(h.held.get(), h.held_state, gfx::ResourceState::kPixelShaderResource);
  Transition(target.resource.get(), target.state, gfx::ResourceState::kRenderTarget);
  list_->OMSetRenderTargets(1, &target.draw_view, false, nullptr);
  const gfx::Viewport viewport = {0.0f, 0.0f, float(target.host_width), float(target.host_height), 0.0f, 1.0f};
  list_->RSSetViewports(1, &viewport);
  const gfx::Rect scissor = {rect[0] + offset[0], rect[1] + offset[1], rect[2] + offset[0], rect[3] + offset[1]};
  list_->RSSetScissorRects(1, &scissor);
  list_->SetGraphicsRootSignature(h.passes->blend_layout.get());
  uint32_t constants[3];
  constants[0] = uint32_t(offset[0]);
  constants[1] = uint32_t(offset[1]);
  std::memcpy(&constants[2], &weight, sizeof(float));
  list_->SetGraphicsRoot32BitConstants(0, 3, constants, 0);
  list_->SetGraphicsRootDescriptorTable(1, views.gpu);
  list_->SetPipelineState(pipeline);
  list_->IASetPrimitiveTopology(gfx::PrimitiveTopology::kTriangleList);
  list_->DrawInstanced(3, 1, 0, 0);
  Transition(h.held.get(), h.held_state, kShaderRead);
  // Everything this set is the next guest draw's to set again.
  ForgetBoundState();
  return true;
}

bool Executor::SceneHoldHdrTextures() {
  SceneHoldState& h = scene_hold_;
  const gfx::TextureDesc desc = device_.TextureDescOf(hdr_scene_.get());
  auto ensure = [&](gfx::Ref<gfx::Resource>& texture, gfx::ResourceState& state) {
    if (texture) {
      const gfx::TextureDesc current = device_.TextureDescOf(texture.get());
      if (current.width == desc.width && current.height == desc.height) return true;
      releases_.push_back(std::move(texture));
    }
    gfx::TextureDesc make = desc;
    make.usage = gfx::kTextureShaderWrite;
    state = kShaderRead;
    texture = device_.CreateTexture(make, state);
    return bool(texture);
  };
  if (ensure(h.held_hdr, h.held_hdr_state) && ensure(h.live_hdr, h.live_hdr_state)) return true;
  h.held_hdr_valid = false;
  return false;
}

bool Executor::SceneHoldHdrCapture(const int32_t rect[4]) {
  SceneHoldState& h = scene_hold_;
  if (!SceneHoldHdrTextures() || !BeginList()) return false;
  gfx::TextureCopyLocation source, dest;
  source.resource = hdr_scene_.get();
  dest.resource = h.held_hdr.get();
  const gfx::Box box = {uint32_t(rect[0]), uint32_t(rect[1]), 0, uint32_t(rect[2]), uint32_t(rect[3]), 1};
  Transition(hdr_scene_.get(), hdr_scene_state_, gfx::ResourceState::kCopySource);
  Transition(h.held_hdr.get(), h.held_hdr_state, gfx::ResourceState::kCopyDest);
  list_->CopyTextureRegion(dest, uint32_t(rect[0]), uint32_t(rect[1]), 0, source, &box);
  Transition(hdr_scene_.get(), hdr_scene_state_, kShaderRead);
  Transition(h.held_hdr.get(), h.held_hdr_state, kShaderRead);
  return true;
}

bool Executor::SceneHoldHdrBlend(const int32_t rect[4], float weight) {
  SceneHoldState& h = scene_hold_;
  if (!h.live_hdr || !h.held_hdr || !h.passes || !h.passes->hdr.pipeline || !ReserveRoom(4 << 10, 4) ||
      !BeginList()) {
    return false;
  }
  // The live scene copied out first (the pass writes hdr_scene_ from it).
  gfx::TextureCopyLocation source, dest;
  source.resource = hdr_scene_.get();
  dest.resource = h.live_hdr.get();
  const gfx::Box box = {uint32_t(rect[0]), uint32_t(rect[1]), 0, uint32_t(rect[2]), uint32_t(rect[3]), 1};
  Transition(hdr_scene_.get(), hdr_scene_state_, gfx::ResourceState::kCopySource);
  Transition(h.live_hdr.get(), h.live_hdr_state, gfx::ResourceState::kCopyDest);
  list_->CopyTextureRegion(dest, uint32_t(rect[0]), uint32_t(rect[1]), 0, source, &box);
  struct {
    int32_t rect[4];
    float weight[4];
  } c = {{rect[0], rect[1], rect[2], rect[3]}, {weight, 0.0f, 0.0f, 0.0f}};
  const DescriptorRange views = AllocateViews(4);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(&c, sizeof(c), at(0))) return false;
  gfx::ViewDesc view;
  view.format = Format::kR16G16B16A16Float;
  view.mip_levels = 1;
  device_.CreateShaderResourceView(h.live_hdr.get(), &view, at(1));
  device_.CreateShaderResourceView(h.held_hdr.get(), &view, at(2));
  gfx::ViewDesc uav;
  uav.format = Format::kR16G16B16A16Float;
  device_.CreateUnorderedAccessView(hdr_scene_.get(), &uav, at(3));
  ForgetBoundState();
  Transition(h.live_hdr.get(), h.live_hdr_state, gfx::ResourceState::kNonPixelShaderResource);
  Transition(h.held_hdr.get(), h.held_hdr_state, gfx::ResourceState::kNonPixelShaderResource);
  Transition(hdr_scene_.get(), hdr_scene_state_, gfx::ResourceState::kUnorderedAccess);
  list_->SetComputeRootSignature(h.passes->hdr.root_signature.get());
  list_->SetPipelineState(h.passes->hdr.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch(uint32_t(rect[2] - rect[0] + 7) / 8, uint32_t(rect[3] - rect[1] + 7) / 8, 1);
  Transition(hdr_scene_.get(), hdr_scene_state_, kShaderRead);
  Transition(h.live_hdr.get(), h.live_hdr_state, kShaderRead);
  Transition(h.held_hdr.get(), h.held_hdr_state, kShaderRead);
  ForgetBoundState();
  return true;
}

void Executor::SceneHoldMeasure() {
  SceneHoldState& h = scene_hold_;
  if (!h.live || !h.cells) return;
  SceneHoldState::Slot& slot = h.slots[h.next_slot % SceneHoldState::kSlots];
  if (slot.pending) return;  // the GPU is that far behind: this frame goes unmeasured
  if (!slot.buffer) {
    slot.buffer = ReadbackBuffer(kCellRowPitch);
    slot.mapped = slot.buffer ? device_.Map(slot.buffer.get(), true) : nullptr;
    if (!slot.mapped) {
      slot.buffer.Reset();
      return;
    }
  }
  if (!h.passes || !h.passes->measure.pipeline || !ReserveRoom(4 << 10, 3) || !BeginList()) {
    return;
  }
  const gfx::TextureDesc live = device_.TextureDescOf(h.live.get());
  const int32_t constants[4] = {int32_t(live.width), int32_t(live.height), 0, 0};
  const DescriptorRange views = AllocateViews(3);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(constants, sizeof(constants), at(0))) return;
  gfx::ViewDesc view;
  view.format = Format::kR10G10B10A2Unorm;
  view.mip_levels = 1;
  device_.CreateShaderResourceView(h.live.get(), &view, at(1));
  gfx::ViewDesc uav;
  uav.format = Format::kR32G32B32A32Float;
  device_.CreateUnorderedAccessView(h.cells.get(), &uav, at(2));
  ForgetBoundState();
  Transition(h.live.get(), h.live_state, gfx::ResourceState::kNonPixelShaderResource);
  Transition(h.cells.get(), h.cells_state, gfx::ResourceState::kUnorderedAccess);
  list_->SetComputeRootSignature(h.passes->measure.root_signature.get());
  list_->SetPipelineState(h.passes->measure.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch(4, 4, 1);
  Transition(h.cells.get(), h.cells_state, gfx::ResourceState::kCopySource);
  gfx::TextureCopyLocation source, dest;
  source.resource = h.cells.get();
  dest.resource = slot.buffer.get();
  dest.type = gfx::TextureCopyLocation::Type::kPlacedFootprint;
  dest.footprint = {Format::kR32G32B32A32Float, kCells, 1, 1, kCellRowPitch};
  list_->CopyTextureRegion(dest, 0, 0, 0, source, nullptr);
  Transition(h.cells.get(), h.cells_state, kShaderRead);
  Transition(h.live.get(), h.live_state, kShaderRead);
  ForgetBoundState();
  // The open list is submitted with the next fence value.
  slot.fence = fence_value_ + 1;
  slot.pending = true;
  ++h.next_slot;
}

void Executor::SceneHoldReadBack() {
  SceneHoldState& h = scene_hold_;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_SCENE_HOLD") != nullptr;
  // Oldest first (the slots are used in turn).
  for (uint32_t k = 0; k < SceneHoldState::kSlots; ++k) {
    SceneHoldState::Slot& slot = h.slots[(h.next_slot + k) % SceneHoldState::kSlots];
    if (!slot.pending || fence_->completed() < slot.fence) continue;
    slot.pending = false;
    SceneHoldReport report;
    report.pictures = h.pictures;
    report.holding = h.holding;
    report.weight = h.weight;
    report.measured = true;
    float cells[kCells * 4];
    std::memcpy(cells, slot.mapped, sizeof(cells));
    for (uint32_t i = 0; i < kCells; ++i) {
      for (uint32_t c = 0; c < 3; ++c) report.cells[i * 3 + c] = cells[i * 4 + c];
    }
    if (debug) {
      std::fprintf(stderr, "[scene hold] cells (R G B):");
      for (uint32_t i = 0; i < kCells; ++i) {
        std::fprintf(stderr, " %.4f %.4f %.4f%s", cells[i * 4], cells[i * 4 + 1], cells[i * 4 + 2],
                     i + 1 < kCells ? " |" : "\n");
      }
    }
    if (h.report) h.report(report);
  }
}

}  // namespace renderer::exec
