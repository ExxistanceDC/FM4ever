// Frame generation's inputs (exec\framegen.h,
// shaders\framegen.hlsl): the frame without its HUD (FrameGenHudless), and the scene's depth, motion
// vectors and camera in the screen's orientation (MakeFrameGenInputs). Recorded into the open list at
// the swap; nothing here reaches guest memory or the frame's resolves.
#include "exec/executor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include <rex/logging.h>

#include "exec/d3d12_codes.h"  // the native textures frame generation hands on (framegen.h)
#include "exec/draw_transforms.h"

namespace renderer::exec {

// The D3D12 names of the canonical codes and casts (exec\d3d12_codes.h).
using d3d12::Native;
using d3d12::ToGfx;

namespace shaders {
// FM4ever's own (DXC, shaders\framegen.hlsl).
#include "framegen_hudless_cs.h"
#include "framegen_hudless_cs_spv.h"
#include "framegen_inputs_cs.h"
#include "framegen_inputs_cs_spv.h"
}  // namespace shaders

namespace {

constexpr gfx::ResourceState kShaderRead = gfx::ResourceState::kAllShaderResource;
using gfx::Format;

// framegen.hlsl's constant buffers.
struct HudlessConstants {
  int32_t rect[4];
  uint32_t hdr;
  uint32_t pad[3];
};
struct InputsConstants {
  float uv_map[4];
  float composite_size[2];
  float scene_size[2];
  float out_size[2];
  float render_scale[2];
  float depth_to_ndc[2];
  float pad[2];
};

// Streamline's matrices are row-major for row vectors (v * M): exec::Mat4 (clip = m * v) transposed.
void ToRowVector(const exec::Mat4& m, float out[16]) {
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) out[i * 4 + j] = float(m.m[j][i]);
  }
}

double Dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

bool Normalize3(double v[3]) {
  const double length = std::sqrt(Dot3(v, v));
  if (!(length > 1e-12)) return false;
  for (int i = 0; i < 3; ++i) v[i] /= length;
  return true;
}

// The point where a perspective view-projection's clip x, y and w are all 0: the eye (Cramer's
// rule on rows 0, 1 and 3 with w = 1).
bool Eye(const exec::Mat4& vp, double eye[3]) {
  const double a[3][3] = {{vp.m[0][0], vp.m[0][1], vp.m[0][2]},
                          {vp.m[1][0], vp.m[1][1], vp.m[1][2]},
                          {vp.m[3][0], vp.m[3][1], vp.m[3][2]}};
  const double b[3] = {-vp.m[0][3], -vp.m[1][3], -vp.m[3][3]};
  auto det3 = [](const double m[3][3]) {
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
           m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  };
  const double d = det3(a);
  if (!(std::abs(d) > 1e-30)) return false;
  for (int k = 0; k < 3; ++k) {
    double c[3][3];
    for (int r = 0; r < 3; ++r) {
      for (int col = 0; col < 3; ++col) c[r][col] = col == k ? b[r] : a[r][col];
    }
    eye[k] = det3(c) / d;
  }
  return true;
}

}  // namespace

bool Executor::FrameGenHudless(const Textures::BoundTextureInfo& in, bool hdr,
                               Textures::BoundTextureInfo* out) {
  if (!framegen_ || !in.resource || !hdr_tonemaps_ || !hdr_reference_ || (hdr && !hdr_scene_)) {
    return false;
  }
  if (!PrepareHdrPass(framegen_hudless_pass_, "frame generation HUD-less pass",
                      FM4_OWN_SHADER(framegen_hudless_cs), 4, 1)) {
    return false;
  }
  const gfx::TextureDesc source = device_.TextureDescOf(in.resource);
  const uint32_t width = source.width, height = source.height;
  // HDR: the picture before its encoding (as ComposeHdr's); SDR: the 10-bit codes.
  const Format format = hdr ? Format::kR16G16B16A16Float : Format::kR10G10B10A2Unorm;
  PresentPass& pass = framegen_hudless_;
  if (pass.texture) {
    const gfx::TextureDesc current = device_.TextureDescOf(pass.texture.get());
    if (current.width != width || current.height != height || current.format != format) {
      releases_.push_back(std::move(pass.texture));
    }
  }
  if (!pass.texture) {
    gfx::TextureDesc desc;
    desc.format = format;
    desc.width = width;
    desc.height = height;
    desc.usage = gfx::kTextureShaderWrite;
    pass.state = kShaderRead;
    pass.texture = device_.CreateTexture(desc, pass.state);
    if (!pass.texture) {
      REXLOG_WARN("[framegen] HUD-less pass unavailable: texture");
      return false;
    }
  }
  if (!ReserveRoom(64 << 10, 6) || !BeginList()) return false;
  HudlessConstants c = {};
  const gfx::TextureDesc targets = device_.TextureDescOf(hdr_reference_.get());
  c.rect[0] = hdr_rect_[0];
  c.rect[1] = hdr_rect_[1];
  c.rect[2] = std::min(hdr_rect_[2], int32_t(std::min<uint32_t>(targets.width, width)));
  c.rect[3] = std::min(hdr_rect_[3], int32_t(std::min<uint32_t>(targets.height, height)));
  c.hdr = hdr ? 1u : 0u;
  const DescriptorRange views = AllocateViews(6);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(&c, sizeof(c), at(0))) return false;
  gfx::ViewDesc view;
  view.mip_levels = 1;
  view.format = in.format;
  view.mapping = in.mapping;  // the frontbuffer's channel order
  device_.CreateShaderResourceView(in.resource, &view, at(1));
  view.mapping = gfx::kDefaultMapping;
  view.format = hdr ? Format::kR16G16B16A16Float : in.format;
  device_.CreateShaderResourceView(hdr ? hdr_scene_.get() : in.resource, &view, at(2));
  view.format = Format::kR10G10B10A2Unorm;
  device_.CreateShaderResourceView(hdr_reference_.get(), &view, at(3));
  if (!HdrLinearTableView(at(4))) return false;
  gfx::ViewDesc uav;
  uav.format = format;
  device_.CreateUnorderedAccessView(pass.texture.get(), &uav, at(5));
  ForgetBoundState();
  Transition(pass.texture.get(), pass.state, gfx::ResourceState::kUnorderedAccess);
  list_->SetComputeRootSignature(framegen_hudless_pass_.root_signature.get());
  list_->SetPipelineState(framegen_hudless_pass_.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  Transition(pass.texture.get(), pass.state, kShaderRead);
  *out = in;
  out->resource = pass.texture.get();
  out->format = format;
  out->mapping = gfx::kDefaultMapping;
  return true;
}

void Executor::EndFrameGenToneMaps() {
  EndHdrCoverage();
  hdr_tonemaps_ = 0;
  hdr_cover_failed_ = false;
  sun_flare_.written = false;
}

bool Executor::MakeFrameGenInputs(FrameGenInputs* out) {
  const FrameGenMapping m = std::exchange(framegen_mapping_, FrameGenMapping{});
  if (!framegen_ || !m.valid || !upscale_ || !upscale_->active()) return false;
  const SceneUpscale::LastScene& s = upscale_->last_scene();
  if (!s.valid || !s.has_camera || !s.depth || !s.motion || !s.width || !s.height) return false;
  if (!(std::abs(m.uv_map[0]) > 0.0f) || !(std::abs(m.uv_map[1]) > 0.0f)) return false;
  if (!PrepareHdrPass(framegen_inputs_pass_, "frame generation inputs pass",
                      FM4_OWN_SHADER(framegen_inputs_cs), 2, 2)) {
    return false;
  }
  // The textures: render size, made again at a new one.
  auto ensure = [&](gfx::Ref<gfx::Resource>& texture, Format format) {
    if (texture) {
      const gfx::TextureDesc desc = device_.TextureDescOf(texture.get());
      if (desc.width == s.width && desc.height == s.height) return true;
      releases_.push_back(std::move(texture));
    }
    gfx::TextureDesc desc;
    desc.format = format;
    desc.width = s.width;
    desc.height = s.height;
    desc.usage = gfx::kTextureShaderWrite;
    texture = device_.CreateTexture(desc, FrameGenInputs::kState);
    return bool(texture);
  };
  if (!ensure(framegen_depth_, Format::kR32Float) || !ensure(framegen_motion_, Format::kR16G16Float)) {
    REXLOG_WARN("[framegen] inputs pass unavailable: textures");
    return false;
  }
  if (!ReserveRoom(64 << 10, 5) || !BeginList()) return false;
  InputsConstants c = {};
  std::copy(m.uv_map, m.uv_map + 4, c.uv_map);
  c.composite_size[0] = m.composite_size[0];
  c.composite_size[1] = m.composite_size[1];
  c.scene_size[0] = m.scene_size[0];
  c.scene_size[1] = m.scene_size[1];
  c.out_size[0] = float(s.width);
  c.out_size[1] = float(s.height);
  c.render_scale[0] = float(s.width) / 1280.0f;
  c.render_scale[1] = float(s.height) / 720.0f;
  c.depth_to_ndc[0] = s.depth_to_ndc[0];
  c.depth_to_ndc[1] = s.depth_to_ndc[1];
  const DescriptorRange views = AllocateViews(5);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(&c, sizeof(c), at(0))) return false;
  gfx::Resource* const scene_depth = s.depth.get();
  gfx::Resource* const scene_motion = s.motion.get();
  gfx::ViewDesc view;
  view.mip_levels = 1;
  view.format = Format::kR32Float;
  device_.CreateShaderResourceView(scene_depth, &view, at(1));
  view.format = Format::kR16G16Float;
  device_.CreateShaderResourceView(scene_motion, &view, at(2));
  gfx::ViewDesc uav;
  uav.format = Format::kR32Float;
  device_.CreateUnorderedAccessView(framegen_depth_.get(), &uav, at(3));
  uav.format = Format::kR16G16Float;
  device_.CreateUnorderedAccessView(framegen_motion_.get(), &uav, at(4));
  ForgetBoundState();
  // SceneUpscale's copies are UNORDERED_ACCESS when idle (its call of this frame wrote them).
  using gfx::Barrier;
  constexpr gfx::ResourceState kUav = gfx::ResourceState::kUnorderedAccess;
  const Barrier before[4] = {Barrier::Transition(scene_depth, kUav, kShaderRead),
                             Barrier::Transition(scene_motion, kUav, kShaderRead),
                             Barrier::Transition(framegen_depth_.get(), FrameGenInputs::kState, kUav),
                             Barrier::Transition(framegen_motion_.get(), FrameGenInputs::kState, kUav)};
  list_->ResourceBarrier(4, before);
  list_->SetComputeRootSignature(framegen_inputs_pass_.root_signature.get());
  list_->SetPipelineState(framegen_inputs_pass_.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch((s.width + 7) / 8, (s.height + 7) / 8, 1);
  const Barrier after[4] = {Barrier::Transition(scene_depth, kShaderRead, kUav),
                            Barrier::Transition(scene_motion, kShaderRead, kUav),
                            Barrier::Transition(framegen_depth_.get(), kUav, FrameGenInputs::kState),
                            Barrier::Transition(framegen_motion_.get(), kUav, FrameGenInputs::kState)};
  list_->ResourceBarrier(4, after);

  // The camera in the screen's orientation: the scene's clip space taken to the screen's as the
  // tone-map draw maps the screen to the scene (a = scene units a screen unit, c the offset; the
  // race's composite turns it by 180 degrees: a = -1 on both axes).
  const double ax = double(m.uv_map[0]) * m.composite_size[0] * m.scene_size[0] / 1280.0;
  const double bx = double(m.uv_map[2]) * m.scene_size[0] / 1280.0;
  const double ay = double(m.uv_map[1]) * m.composite_size[1] * m.scene_size[1] / 720.0;
  const double by = double(m.uv_map[3]) * m.scene_size[1] / 720.0;
  const double cx = ax + 2.0 * bx - 1.0, cy = 1.0 - ay - 2.0 * by;
  exec::Mat4 to_screen = exec::Mat4::Identity();
  to_screen.m[0][0] = 1.0 / ax;
  to_screen.m[0][3] = -cx / ax;
  to_screen.m[1][1] = 1.0 / ay;
  to_screen.m[1][3] = -cy / ay;
  const exec::Mat4 vp = to_screen * s.vp;
  const exec::Mat4 previous_vp = to_screen * s.previous_vp;
  // The view: the eye, forward along clip w, right and up along clip x and y.
  double eye[3], forward[3] = {vp.m[3][0], vp.m[3][1], vp.m[3][2]};
  double right[3] = {vp.m[0][0], vp.m[0][1], vp.m[0][2]}, up[3] = {vp.m[1][0], vp.m[1][1], vp.m[1][2]};
  if (!Eye(vp, eye) || !Normalize3(forward)) return false;
  const double rf = Dot3(right, forward);
  for (int i = 0; i < 3; ++i) right[i] -= rf * forward[i];
  if (!Normalize3(right)) return false;
  const double uf = Dot3(up, forward), ur = Dot3(up, right);
  for (int i = 0; i < 3; ++i) up[i] -= uf * forward[i] + ur * right[i];
  if (!Normalize3(up)) return false;
  exec::Mat4 world_to_view = exec::Mat4::Identity();
  const double* axes[3] = {right, up, forward};
  for (int r = 0; r < 3; ++r) {
    for (int k = 0; k < 3; ++k) world_to_view.m[r][k] = axes[r][k];
    world_to_view.m[r][3] = -Dot3(axes[r], eye);
  }
  exec::Mat4 view_inverse, projection_inverse, vp_inverse;
  if (!exec::Invert(world_to_view, &view_inverse) || !exec::Invert(vp, &vp_inverse)) return false;
  const exec::Mat4 projection = vp * view_inverse;
  if (!exec::Invert(projection, &projection_inverse)) return false;
  const exec::Mat4 to_previous = previous_vp * vp_inverse;
  exec::Mat4 from_previous;
  if (!exec::Invert(to_previous, &from_previous)) return false;

  FrameGenInputs& f = *out;
  f = {};
  f.depth = Native(framegen_depth_.get());
  f.motion = Native(framegen_motion_.get());
  f.width = s.width;
  f.height = s.height;
  ToRowVector(projection, f.view_to_clip);
  ToRowVector(projection_inverse, f.clip_to_view);
  ToRowVector(to_previous, f.clip_to_prev_clip);
  ToRowVector(from_previous, f.prev_clip_to_clip);
  // The jitter (render pixels of the scene) as the screen sees it.
  const double span_x = double(m.uv_map[0]) * m.scene_size[0] * (s.width / 1280.0) *
                        m.composite_size[0] / s.width;
  const double span_y = double(m.uv_map[1]) * m.scene_size[1] * (s.height / 720.0) *
                        m.composite_size[1] / s.height;
  f.jitter[0] = float(s.jitter_x / span_x);
  f.jitter[1] = float(s.jitter_y / span_y);
  for (int i = 0; i < 3; ++i) {
    f.position[i] = float(eye[i]);
    f.right[i] = float(right[i]);
    f.up[i] = float(up[i]);
    f.forward[i] = float(forward[i]);
  }
  f.fov_y = float(s.lens[0]);
  f.near_z = float(s.lens[1]);
  f.far_z = float(s.lens[2]);
  f.aspect = std::abs(projection.m[0][0]) > 1e-12
                 ? float(std::abs(projection.m[1][1] / projection.m[0][0]))
                 : 1.0f;
  f.reset = s.reset;
  return true;
}

}  // namespace renderer::exec
