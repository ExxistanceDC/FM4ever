// The real-wheel blur (Executor::TryWheelBlur, called from
// DrawGuest for a rim's spoke draws when set_real_wheels is on).
//
// A wheel spinning fast shows its 3D rim as a blur, not as the sharp spokes that would strobe at the
// game's frame rate. The spokes are drawn N times, each copy turned back about the axle by its share
// of the turn the wheel makes over the frame, and the copies are averaged:
//   1. The layer (a render target of the scene's description, cleared in the wheel's rectangle)
//      takes the copies, depth-tested against the scene, with the blend colour += colour * colour,
//      alpha += alpha; the pixel shaders write sqrt(linear light), so the squares sum linear light.
//   2. The same copies write their depth into the layer's own depth buffer (cleared in the wheel's
//      rectangle): per pixel the nearest copy of the rim.
//   3. The composite (shaders\wheel_composite.hlsl) lays the layer over the scene: the linear-light
//      average of the covering copies, weighted by how many of the N covered the pixel - later
//      (Executor::FlushWheelComposites), tested against the scene's depth with the layer's.
// Each copy is the guest's draw again (DrawGuest with a WheelPass): the same shaders, constants and
// textures, its own correction (exec::TurnedCopy: the World turned about the axle, and the shading
// turned with it) and, in the layer pass, the render target and blend replaced.
//
// Why the composite waits and the scene's depth is never written: FM4 draws a car's four
// rims (barrel, brake back, spokes, tyre each) and only then its brake discs and calipers,
// which sit behind the spokes; the road and the car's underside, seen between the spokes,
// come later still. The depth of the copies, written into the scene's depth buffer (six
// copies after the composite, so later draws tested against the rim), hid all of that
// wherever the union of the turned spokes reached - the whole disc at speed - and the wheel
// showed the colour under it: a flat grey disc (the Abarth 500 in the player's Shift+F10
// pair). Without that depth, laid over the scene at once, the blurred rim would be under
// them. So the composite comes at the end of the scene pass (Executor::WheelCompositesWait),
// farthest wheel first, and tests the copies' nearest depth against the scene's: what was
// drawn in front of the rim (the tyre's bulge, another car) stays in front, and the blurred
// rim lies over what is behind it. Two layers, for a rim whose rectangle overlaps another
// waiting one (the other wheel on its axle); a rim's two blurred parts share one; a third
// rim overlapping waiting ones on both lays only those of one layer over first.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>

#include <fmt/format.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>

#include "exec/executor.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

namespace renderer::exec {

namespace shaders {
#include "wheel_composite_ms_ps.h"
#include "wheel_composite_ms_ps_spv.h"
#include "wheel_composite_ps.h"
#include "wheel_composite_ps_spv.h"
#include "wheel_composite_vs.h"
#include "wheel_composite_vs_spv.h"
}  // namespace shaders

using namespace rex::graphics;

namespace {

// Copies of a rim: at most this many (into the layer, and the same into its depth). The step
// between copies at the rim's lip, in host pixels, sets how many a wheel needs.
constexpr uint32_t kMaxCopies = 32, kCopyCapacity = 64;
constexpr double kStepPixels = 3.0;
// The wheel's local size (metres): the radius that holds the rim and the tyre, and the axle's
// half-width. Its bounding rectangle is the projection of these.
constexpr double kWheelRadius = 0.45, kWheelHalfWidth = 0.2;
// The rim's radius in the bounding rectangle's: the arc the copies must cover is that of the lip.
constexpr double kRimShare = 0.55;
// A rim smaller than this on the screen (its radius in pixels of the image shown: of the
// resolution scale, also when an upscaler draws the scene below it) or turning less than this over
// the frame (degrees): drawn as the game draws it. The game keeps the 3D spokes of every
// wheel the fm4 hook reaches (b = 0), so a rim drawn so is sharp at any speed: the limit stays
// small: 2 px, where a 5-spoke rim's spokes are a pixel or less apart and the 3D rim is little more
// than a dot (FM4's far cars take the rim picture from about 50 m anyway).
// It was 12 px of the scene's raster - with BASE RESOLUTION 50% every wheel beyond about 13 m - and
// then 6 px of the image shown, which left about 15% of the Amalfi benchmark's spoke
// draws sharp: the far opponents' rims, strobing.
constexpr double kMinWheelPixels = 2.0, kMinShownDegrees = 1.0;
// A small rim needs few copies by the step at its lip, but its copies must still cover each spoke's
// turn at a few angles, or the average is a rim with more spokes that strobes as the sharp one did
// (a 5-spoke rim is periodic every 72 degrees): at least one copy per this many degrees of the
// shown turn, at most kMaxAngleCopies so (a rim under about 8 px; larger ones get more by the
// step).
constexpr double kMaxCopyDegrees = 24.0;
constexpr uint32_t kMaxAngleCopies = 8;

double Env(const char* value, double fallback) { return value ? std::atof(value) : fallback; }

// FM4_DEBUG_WHEEL_TRACE=<lines> (test aid): each spoke draw's turn into the log, at most that many
// lines - the frame, the buffer, how far the wheel moved, the turn seen (modulo a revolution), the
// rolling turn expected (distance / 0.33 m) and the turn taken.
uint64_t trace_frame = 0;
bool TraceLine() {
  static int64_t left = int64_t(Env(FM4_TEST_ENV("FM4_DEBUG_WHEEL_TRACE"), 0.0));
  if (left <= 0) return false;
  --left;
  return true;
}

}  // namespace

void Executor::EndWheelFrame() {
  wheel_previous_ = std::move(wheel_frame_);
  wheel_frame_.clear();
  // A composite still waiting: nothing showed its scene (no resolve came after it).
  wheel_pending_.clear();
  ++trace_frame;
}

bool Executor::WheelCompositesWait(const Edram::RenderTarget* color, const Edram::RenderTarget* depth,
                                   bool other) const {
  // A draw of the scene pass: on its depth buffer, with its colour or none, not in screen space
  // (the post chain, the HUD).
  const WheelComposite& w = wheel_pending_.front();
  return !other && depth == w.depth && (!color || color == w.color);
}

void Executor::FlushWheelComposites(const char* why, const WheelLayer* layer, const gfx::Rect* rect) {
  std::vector<WheelComposite> pending;
  if (layer && rect) {
    std::vector<WheelComposite> keep;
    for (WheelComposite& c : wheel_pending_) {
      const bool overlaps = c.rect.left < rect->right && rect->left < c.rect.right &&
                            c.rect.top < rect->bottom && rect->top < c.rect.bottom;
      (c.layer == layer && overlaps ? pending : keep).push_back(c);
    }
    wheel_pending_.swap(keep);
  } else {
    pending.swap(wheel_pending_);
  }
  static const bool log = FM4_TEST_ENV("FM4_DEBUG_WHEEL_LOG") != nullptr;
  if (log) {
    std::fprintf(stderr, "[wheels] %zu composites laid over at draw %zu (%zu still waiting): %s\n",
                 pending.size(), wheel_draw_index_, wheel_pending_.size(), why);
    if (layer) {
      for (const WheelComposite& c : pending) {
        std::fprintf(stderr, "[wheels]   buffer %08X rectangle %ld,%ld %ldx%ld\n", c.buffer, long(c.rect.left),
                     long(c.rect.top), long(c.rect.right - c.rect.left), long(c.rect.bottom - c.rect.top));
      }
    }
  }
  if (!BeginList()) return;
  // Back to front: a rim's depth is not in the scene's, so a farther one's composite (the other
  // wheel on the axle, seen under the car) would cover a nearer one where it overlaps.
  std::stable_sort(pending.begin(), pending.end(),
                   [](const WheelComposite& a, const WheelComposite& b) { return a.distance > b.distance; });
  for (const WheelComposite& c : pending) CompositeWheelLayer(c);
}

namespace {

// The depth plane's shader resource view format of a depth buffer drawn with `dsv`.
gfx::Format DepthPlaneFormat(gfx::Format dsv) {
  switch (dsv) {
    case gfx::Format::kD32FloatS8X24Uint: return gfx::Format::kR32FloatX8X24Typeless;
    case gfx::Format::kD24UnormS8Uint: return gfx::Format::kR24UnormX8Typeless;
    case gfx::Format::kD32Float: return gfx::Format::kR32Float;
    case gfx::Format::kD16Unorm: return gfx::Format::kR16Unorm;
    default: return gfx::Format::kUnknown;
  }
}

}  // namespace

Executor::WheelLayer* Executor::EnsureWheelLayer(const Edram::RenderTarget& target,
                                                 const Edram::RenderTarget& depth, const gfx::Rect& rect) {
  if (wheel_failed_) return nullptr;
  const uint32_t samples = 1u << target.samples_log2;
  const gfx::Format depth_plane = DepthPlaneFormat(depth.draw_format);
  if (depth_plane == gfx::Format::kUnknown || (1u << depth.samples_log2) != samples) return nullptr;
  // A layer holds one wheel a pixel: a waiting composite there keeps it (a rim's rectangle often
  // overlaps the other one's on its axle: then the second layer).
  auto waiting = [&](const WheelLayer& l, bool overlapping) {
    for (const WheelComposite& c : wheel_pending_) {
      if (c.layer == &l && (!overlapping || (c.rect.left < rect.right && rect.left < c.rect.right &&
                                             c.rect.top < rect.bottom && rect.top < c.rect.bottom))) {
        return true;
      }
    }
    return false;
  };
  auto matches = [&](const WheelLayer& l) {
    return l.resource && l.width == target.host_width && l.height == target.host_height &&
           l.samples == samples && l.format == target.draw_format && l.depth_format == depth.draw_format;
  };
  // A new layer in place of the least recently used one no waiting composite reads (released
  // with the frame: work recorded before may still use it). None free: the waiting composites in
  // the way on one layer (the one with the fewest) are laid over the scene first - only those, as
  // what the game draws after a composite covers that rim (a third rim overlapping both
  // layers laid every waiting rim over mid-scene, and the cars and road drawn after cut into them).
  WheelLayer* layer = nullptr;
  for (int attempt = 0; attempt < 2 && !layer; ++attempt) {
    for (WheelLayer& l : wheel_layers_) {
      if (matches(l) && !waiting(l, true)) {
        l.used = ++wheel_uses_;
        return &l;
      }
    }
    for (WheelLayer& l : wheel_layers_) {
      if (waiting(l, false)) continue;
      if (!l.resource) {
        layer = &l;
        break;
      }
      if (!layer || l.used < layer->used) layer = &l;
    }
    if (layer || attempt) break;
    const WheelLayer* fewest = nullptr;
    size_t fewest_count = SIZE_MAX;
    for (const WheelLayer& l : wheel_layers_) {
      if (!matches(l)) continue;
      size_t count = 0;
      for (const WheelComposite& c : wheel_pending_) {
        count += c.layer == &l && c.rect.left < rect.right && rect.left < c.rect.right &&
                 c.rect.top < rect.bottom && rect.top < c.rect.bottom;
      }
      if (count < fewest_count) fewest = &l, fewest_count = count;
    }
    if (fewest) {
      FlushWheelComposites("no free layer", fewest, &rect);
    } else {
      FlushWheelComposites("no free layer");
    }
  }
  if (!layer) return nullptr;
  using gfx::DescriptorHeapType;
  if (!wheel_rtvs_) {
    wheel_rtvs_ = device_.CreateDescriptorHeap(DescriptorHeapType::kRenderTargets, kWheelViews, false);
    wheel_dsvs_ = device_.CreateDescriptorHeap(DescriptorHeapType::kDepthStencils, kWheelViews, false);
    // The layer's and its depth's, side by side.
    wheel_srvs_ = device_.CreateDescriptorHeap(DescriptorHeapType::kViews, 2 * kWheelViews, false);
    if (!wheel_rtvs_ || !wheel_dsvs_ || !wheel_srvs_) {
      wheel_rtvs_.Reset();
      wheel_failed_ = true;
      REXLOG_WARN("[wheels] no descriptor heaps: the real-wheel blur is off");
      return nullptr;
    }
  }
  if (layer->resource) releases_.push_back(std::move(layer->resource));
  if (layer->depth) releases_.push_back(std::move(layer->depth));
  layer->format = gfx::Format::kUnknown;
  gfx::TextureDesc desc = device_.TextureDescOf(target.resource.get());
  desc.usage = gfx::kTextureRenderTarget;
  gfx::ClearValue clear;
  clear.format = target.draw_format;
  layer->state = gfx::ResourceState::kRenderTarget;
  // Its depth: the scene depth buffer's description (typeless, the same size and samples).
  gfx::TextureDesc depth_desc = device_.TextureDescOf(depth.resource.get());
  depth_desc.usage = gfx::kTextureDepthStencil;
  gfx::ClearValue depth_clear;
  depth_clear.format = depth.draw_format;
  layer->depth_state = gfx::ResourceState::kDepthWrite;
  layer->resource = device_.CreateTexture(desc, layer->state, &clear);
  if (layer->resource) layer->depth = device_.CreateTexture(depth_desc, layer->depth_state, &depth_clear);
  if (!layer->resource || !layer->depth) {
    layer->resource.Reset();
    layer->depth.Reset();
    REXLOG_WARN("[wheels] no layer for {}x{} with {} samples", desc.width, desc.height, samples);
    return nullptr;
  }
  layer->width = target.host_width;
  layer->height = target.host_height;
  layer->samples = samples;
  layer->format = target.draw_format;
  layer->depth_format = depth.draw_format;
  layer->used = ++wheel_uses_;
  // The layer's own slot (its index): a ring could wrap onto a layer still in use.
  const uint32_t slot = uint32_t(layer - wheel_layers_);
  layer->rtv = {device_.CpuStart(wheel_rtvs_.get()).ptr +
                uint64_t(slot) * device_.DescriptorSize(DescriptorHeapType::kRenderTargets)};
  layer->dsv = {device_.CpuStart(wheel_dsvs_.get()).ptr +
                uint64_t(slot) * device_.DescriptorSize(DescriptorHeapType::kDepthStencils)};
  const uint64_t srv_size = device_.DescriptorSize(DescriptorHeapType::kViews);
  layer->srv = {device_.CpuStart(wheel_srvs_.get()).ptr + uint64_t(2 * slot) * srv_size};
  const bool msaa = samples > 1;
  gfx::ViewDesc view;
  view.dimension = msaa ? gfx::ViewDimension::kTexture2DMS : gfx::ViewDimension::kTexture2D;
  view.format = target.draw_format;
  list_->WaitReplayed();  // the slots' old views: recorded draws may still name them
  device_.CreateRenderTargetView(layer->resource.get(), &view, layer->rtv);
  view.format = depth.draw_format;
  device_.CreateDepthStencilView(layer->depth.get(), &view, layer->dsv);
  view.format = target.draw_format;
  if (!msaa) view.mip_levels = 1;
  device_.CreateShaderResourceView(layer->resource.get(), &view, layer->srv);
  view.format = depth_plane;
  device_.CreateShaderResourceView(layer->depth.get(), &view, {layer->srv.ptr + srv_size});
  return layer;
}

bool Executor::CompositeWheelLayer(const WheelComposite& c) {
  const GpuPassScope pass_scope(list_.get(), GpuPass::kWheel);
  WheelLayer& layer = *c.layer;
  Edram::RenderTarget& target = *c.color;
  Edram::RenderTarget& depth = *c.depth;
  const uint32_t samples_log2 = uint32_t(std::countr_zero(layer.samples));
  if (!wheel_root_signature_) {
    const gfx::DescriptorRange range = {gfx::DescriptorRangeType::kSrv, 2, 0, 0, 0};
    gfx::LayoutParameter parameters[2];
    parameters[0].type = gfx::LayoutParameterType::kConstants;
    parameters[0].values = 1;
    parameters[0].visibility = gfx::ShaderVisibility::kPixel;
    parameters[1].ranges = &range;
    parameters[1].range_count = 1;
    parameters[1].visibility = gfx::ShaderVisibility::kPixel;
    gfx::PipelineLayoutDesc desc;
    desc.parameters = parameters;
    desc.parameter_count = 2;
    wheel_root_signature_ = device_.CreatePipelineLayout(desc);
    if (!wheel_root_signature_) {
      wheel_failed_ = true;
      REXLOG_WARN("[wheels] the composite's root signature failed");
      return false;
    }
  }
  gfx::Ref<gfx::Pipeline>& pipeline = wheel_composites_[{
      samples_log2, uint32_t(layer.format), uint32_t(layer.depth_format), c.depth_func}];
  if (!pipeline) {
    gfx::GraphicsPipelineDesc desc;
    desc.layout = wheel_root_signature_.get();
    desc.vs = FM4_OWN_SHADER(wheel_composite_vs);
    desc.ps = samples_log2 ? FM4_OWN_SHADER(wheel_composite_ms_ps) : FM4_OWN_SHADER(wheel_composite_ps);
    desc.render_target_count = 1;
    desc.render_target_formats[0] = layer.format;
    desc.depth_format = layer.depth_format;
    gfx::BlendTarget& blend = desc.blend.targets[0];
    blend.enable = 1;
    blend.src = gfx::kBlendOne;
    blend.dest = gfx::kBlendInvSrcAlpha;
    blend.op = gfx::kBlendOpAdd;
    blend.src_alpha = gfx::kBlendOne;
    blend.dest_alpha = gfx::kBlendOne;
    blend.op_alpha = gfx::kBlendOpAdd;
    blend.write_mask = gfx::kWriteAll;
    // The layer's depth (the shader's) against the scene's, with the guest draw's test; nothing
    // written.
    desc.depth_stencil.depth_enable = 1;
    desc.depth_stencil.depth_write_mask = 0;
    desc.depth_stencil.depth_func = c.depth_func;
    desc.sample_mask = UINT32_MAX;
    desc.rasterizer.fill = gfx::kFillSolid;
    desc.rasterizer.cull = gfx::kCullNone;
    desc.rasterizer.depth_clip = 0;
    desc.topology = gfx::TopologyType::kTriangle;
    desc.samples = layer.samples;
    pipeline = device_.CreateGraphicsPipeline(desc);
    if (!pipeline) {
      wheel_failed_ = true;
      REXLOG_WARN("[wheels] the composite's pipeline failed ({} samples)", layer.samples);
      return false;
    }
  }
  // The depth buffers' barriers with the positions they are drawn with.
  edram_.SetSamplePositions(list_.get(), samples_log2);
  Transition(layer.resource.get(), layer.state, gfx::ResourceState::kPixelShaderResource);
  Transition(layer.depth.get(), layer.depth_state, gfx::ResourceState::kPixelShaderResource);
  Transition(target.resource.get(), target.state, gfx::ResourceState::kRenderTarget);
  Transition(depth.resource.get(), depth.state, gfx::ResourceState::kDepthWrite);
  const DescriptorRange views = AllocateViews(2);
  device_.CopyDescriptors(2, views.cpu, layer.srv, gfx::DescriptorHeapType::kViews);
  list_->OMSetRenderTargets(1, &target.draw_view, false, &depth.draw_view);
  const gfx::Viewport viewport = {0.0f, 0.0f, float(target.host_width), float(target.host_height),
                                  0.0f, 1.0f};
  list_->RSSetViewports(1, &viewport);
  list_->RSSetScissorRects(1, &c.rect);
  list_->SetGraphicsRootSignature(wheel_root_signature_.get());
  const float inverse_count = 1.0f / float(std::max(c.count, 1u));
  list_->SetGraphicsRoot32BitConstants(0, 1, &inverse_count, 0);
  list_->SetGraphicsRootDescriptorTable(1, views.gpu);
  list_->SetPipelineState(pipeline.get());
  list_->IASetPrimitiveTopology(gfx::PrimitiveTopology::kTriangleList);
  list_->DrawInstanced(3, 1, 0, 0);
  // Everything this set is the next guest draw's to set again.
  ForgetBoundState();
  return true;
}

bool Executor::TryWheelBlur(const DrawInput& input, const exec::DescribedDraw& d,
                            const WheelDrawContext& context) {
  const GpuPassScope pass_scope(list_.get(), GpuPass::kWheel);
  using exec::Mat4;
  // This frame's spoke draws are the next frame's matches, whether this one is blurred or not.
  wheel_frame_.push_back({d.buffer, d.pixel_shader, d.world, d.wvp});
  static const double debug_degrees = Env(FM4_TEST_ENV("FM4_DEBUG_WHEEL_DEGREES"), 0.0);
  static const uint32_t max_copies =
      std::min(uint32_t(Env(FM4_TEST_ENV("FM4_DEBUG_WHEEL_COPIES"), kMaxCopies)), kCopyCapacity);
  static const uint32_t min_copies = uint32_t(Env(FM4_TEST_ENV("FM4_DEBUG_WHEEL_MIN_COPIES"), 2.0));
  static const bool log = FM4_TEST_ENV("FM4_DEBUG_WHEEL_LOG") != nullptr;
  // FM4_DEBUG_WHEEL_SKIP: 1 the layer passes, 2 the composite, 4 the depth passes are left out
  // (4: the composite untested against the scene's depth).
  static const uint32_t skip = uint32_t(Env(FM4_TEST_ENV("FM4_DEBUG_WHEEL_SKIP"), 0.0));
  const RegisterFile& regs = *input.regs;
  Edram::RenderTarget* color = context.color;
  // FM4_DEBUG_WHEEL_LOG=1: why a spoke draw is not blurred, and what is.
  auto reject = [&](const char* why) {
    if (log) std::fprintf(stderr, "[wheels] draw %zu buffer %08X: not blurred: %s\n", input.index, d.buffer, why);
    if (TraceLine()) {
      REXLOG_INFO("[wheels] trace frame {} draw {} buffer {:08X}: not blurred: {}", trace_frame,
                  input.index, d.buffer, why);
    }
    return false;
  };
  if (wheel_failed_ || !color || !context.depth || hdr_cover_.target || viz_open_ >= 0 ||
      guest_queries_open_ || (input.viz_query_condition & 0x100) ||
      color->draw_format != gfx::Format::kR16G16B16A16Float ||
      regs.Get<reg::RB_MODECONTROL>().edram_mode != xenos::EdramMode::kColorDepth ||
      !(regs.Get<reg::RB_COLOR_MASK>().value & 0xF) || context.viewport.width < 480.0f * color->raster_x.value()) {
    return reject("the draw is not the scene's (state, target or viewport)");
  }
  // Opaque spokes: the 3D rim is kept (c40.x, the share of the flat picture, is 0) and visible
  // (c57.x, the part's alpha).
  float c40x, c57x;
  std::memcpy(&c40x, &regs[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * 40], sizeof(float));
  std::memcpy(&c57x, &regs[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * 57], sizeof(float));
  if (!(c40x < 0.01f) || !(c57x > 0.5f)) return reject("the 3D spokes are hidden (c40.x, c57.x)");
  // FM4_DEBUG_WHEEL_LOD0_ONLY=1 (test aid): as earlier - only LOD0's rims, and none under
  // 12 pixels of the scene's raster.
  static const bool lod0_only = FM4_TEST_ENV("FM4_DEBUG_WHEEL_LOD0_ONLY") != nullptr;
  if (lod0_only && d.vertex_shader != 0xBBD01C26B1C45733ull) return reject("not LOD0 (test aid)");

  // How the wheel turned over the frame: about its axle by the angle of the match in the frame
  // before (exec::WheelSpin), or - a test - a fixed angle about the World's x axis.
  double axis[3] = {}, angle = 0.0;
  const WheelRecord* previous = nullptr;
  WheelRecord synthetic_previous;
  if (debug_degrees != 0.0) {
    double l = 0.0;
    for (int i = 0; i < 3; ++i) {
      axis[i] = d.world.m[i][0];
      l += axis[i] * axis[i];
    }
    l = std::sqrt(l);
    if (l < 1e-9) return reject("no axle");
    for (double& a : axis) a /= l;
    angle = debug_degrees * std::numbers::pi / 180.0;
    // FM4_DEBUG_WHEEL_MOVE=dx,dy,dz: the wheel was that far back in the frame before (the motion
    // vectors of the upscaler's copies).
    static const char* move_text = FM4_TEST_ENV("FM4_DEBUG_WHEEL_MOVE");
    if (move_text) {
      double move[3] = {};
      std::sscanf(move_text, "%lf,%lf,%lf", &move[0], &move[1], &move[2]);
      synthetic_previous.world = d.world;
      for (int i = 0; i < 3; ++i) synthetic_previous.world.m[i][3] -= move[i];
      Mat4 inverse_world;
      if (exec::Invert(d.world, &inverse_world)) {
        synthetic_previous.wvp = d.wvp * inverse_world * synthetic_previous.world;
        previous = &synthetic_previous;
      }
    }
  } else {
    double nearest = 6.0 * 6.0;  // metres, squared
    for (const WheelRecord& p : wheel_previous_) {
      if (p.buffer != d.buffer || p.pixel_shader != d.pixel_shader ||
          !exec::SameSideWheel(p.world, d.world)) {
        continue;
      }
      double distance = 0.0;
      for (int j = 0; j < 3; ++j) {
        const double e = p.world.m[j][3] - d.world.m[j][3];
        distance += e * e;
      }
      if (distance <= nearest) {
        nearest = distance;
        previous = &p;
      }
    }
    if (!previous) return reject("no match in the frame before");
    if (!exec::WheelSpin(previous->world, d.world, axis, &angle)) return reject("it does not roll");
  }
  const double shown = std::abs(angle);  // radians over the frame
  if (previous && TraceLine()) {
    double distance = 0.0;
    for (int j = 0; j < 3; ++j) {
      const double e = d.world.m[j][3] - previous->world.m[j][3];
      distance += e * e;
    }
    distance = std::sqrt(distance);
    constexpr double kDegrees = 180.0 / std::numbers::pi;
    // The axle against up x the motion (the slip and steering angle).
    const double move_x = d.world.m[0][3] - previous->world.m[0][3];
    const double move_z = d.world.m[2][3] - previous->world.m[2][3];
    const double roll_length = std::hypot(move_x, move_z);
    const double off = roll_length > 1e-9
                           ? std::acos(std::clamp(std::abs(axis[0] * move_z - axis[2] * move_x) /
                                                      roll_length, 0.0, 1.0)) * kDegrees
                           : 0.0;
    REXLOG_INFO("[wheels] trace frame {} draw {} buffer {:08X} from {:08X}: moved {:.3f} m, seen {:.1f}, "
                "rolling {:.1f}, taken {:.1f} degrees; shown {:.1f}; axle off the roll axis {:.1f}; "
                "at ({:.2f} {:.2f} {:.2f})",
                trace_frame, input.index, d.buffer, previous->buffer, distance,
                std::remainder(angle, 2.0 * std::numbers::pi) * kDegrees, distance / 0.33 * kDegrees,
                angle * kDegrees, shown * kDegrees, off, d.world.m[0][3], d.world.m[1][3], d.world.m[2][3]);
  }
  if (shown * 180.0 / std::numbers::pi < kMinShownDegrees) return reject("it turns too little");

  // The wheel's rectangle on the screen (host pixels): its disc projected by this frame's
  // transform.
  const draw_util::ViewportInfo& info = *context.viewport_info;
  const gfx::Viewport& vp = context.viewport;
  double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
  double rim_pixels = 0.0;
  bool visible = true;
  auto project = [&](const Mat4& wvp, bool measure) {
    double center_x = 0.0, center_y = 0.0;
    for (int ring = -1; ring < 2 * 16 && visible; ++ring) {
      // ring -1: the origin; then 16 points around the disc on each side of it.
      double p[3] = {0.0, 0.0, 0.0};
      if (ring >= 0) {
        const double a = 2.0 * std::numbers::pi * double(ring % 16) / 16.0;
        p[0] = ring < 16 ? -kWheelHalfWidth : kWheelHalfWidth;
        p[1] = kWheelRadius * std::cos(a);
        p[2] = kWheelRadius * std::sin(a);
      }
      double clip[4];
      for (int i = 0; i < 4; ++i) {
        clip[i] = wvp.m[i][0] * p[0] + wvp.m[i][1] * p[1] + wvp.m[i][2] * p[2] + wvp.m[i][3];
      }
      if (clip[3] <= 0.05) {
        visible = false;
        return;
      }
      const double hx = clip[0] / clip[3] * info.ndc_scale[0] + info.ndc_offset[0];
      const double hy = clip[1] / clip[3] * info.ndc_scale[1] + info.ndc_offset[1];
      const double px = vp.x + (hx * 0.5 + 0.5) * vp.width;
      const double py = vp.y + (0.5 - hy * 0.5) * vp.height;
      if (ring < 0) {
        center_x = px;
        center_y = py;
      } else if (measure) {
        rim_pixels = std::max(rim_pixels, std::hypot(px - center_x, py - center_y));
      }
      x0 = std::min(x0, px);
      x1 = std::max(x1, px);
      y0 = std::min(y0, py);
      y1 = std::max(y1, py);
    }
  };
  project(d.wvp, true);
  if (!visible) return reject("part of it is behind the camera");
  rim_pixels *= kRimShare;
  // Of the image shown: the scene's raster may be below the resolution scale (upscaling).
  const double shown_scale = scale_.raster_x().value_d() / std::max(color->raster_x, Ratio(1)).value_d();
  if (rim_pixels * shown_scale < kMinWheelPixels || (lod0_only && rim_pixels < 12.0)) {
    return reject("it is small on the screen");
  }
  const double margin = 6.0 + 0.06 * (x1 - x0);
  gfx::Rect rect = {int32_t(std::floor(x0 - margin)), int32_t(std::floor(y0 - margin)),
                    int32_t(std::ceil(x1 + margin)), int32_t(std::ceil(y1 + margin))};
  rect.left = std::max({rect.left, context.scissor.left, 0});
  rect.top = std::max({rect.top, context.scissor.top, 0});
  rect.right = std::min({rect.right, context.scissor.right, int32_t(color->host_width),
                         int32_t(context.depth->host_width)});
  rect.bottom = std::min({rect.bottom, context.scissor.bottom, int32_t(color->host_height),
                          int32_t(context.depth->host_height)});
  if (rect.right <= rect.left || rect.bottom <= rect.top) return reject("it is outside the scissor");

  // The composite's test: the guest draw's (the nearest copy against what is in front of it now);
  // the layer's depth starts at the far end of it. A test without a near and far end (or the
  // depth pass left out): none.
  const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
  uint32_t depth_func = gfx::kCompareAlways;
  float far_depth = 0.0f;
  if (depth_control.z_enable && !(skip & 4)) {
    const uint32_t guest_func = gfx::kCompareNever + uint32_t(depth_control.zfunc);
    switch (depth_control.zfunc) {
      case xenos::CompareFunction::kGreater:
      case xenos::CompareFunction::kGreaterEqual:
        depth_func = guest_func;
        far_depth = 0.0f;
        break;
      case xenos::CompareFunction::kLess:
      case xenos::CompareFunction::kLessEqual:
        depth_func = guest_func;
        far_depth = 1.0f;
        break;
      default:
        break;
    }
  }
  // The same wheel's other part, waiting: drawn into its layer with its number of
  // copies and laid over by its composite. With a layer each, the two parts of one rim took both
  // layers, and the next rim overlapping it (the other wheel on its side) laid the waiting rims
  // over the scene mid-pass.
  WheelComposite* merge = nullptr;
  for (WheelComposite& c : wheel_pending_) {
    if (c.color == color && c.depth == context.depth && c.buffer == d.buffer && c.depth_func == depth_func &&
        c.rect.left == rect.left && c.rect.top == rect.top && c.rect.right == rect.right &&
        c.rect.bottom == rect.bottom && std::abs(c.origin[0] - d.world.m[0][3]) < 1e-4 &&
        std::abs(c.origin[1] - d.world.m[1][3]) < 1e-4 && std::abs(c.origin[2] - d.world.m[2][3]) < 1e-4) {
      merge = &c;
    }
  }

  // How many copies: one every kStepPixels along the rim's lip over the turn of the image, and one
  // every kMaxCopyDegrees of it at least (small rims). FM4_DEBUG_WHEEL_SMALL=old (test aid): as
  // earlier - rims under 6 px drawn sharp, copies by the step alone.
  static const bool small_old = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_WHEEL_SMALL");
    return v && std::strcmp(v, "old") == 0;
  }();
  if (small_old && rim_pixels * shown_scale < 6.0) return reject("it is small on the screen");
  const uint32_t by_step = uint32_t(std::ceil(shown * rim_pixels / kStepPixels));
  const uint32_t by_angle =
      small_old ? 0u
                : std::min(uint32_t(std::ceil(shown * 180.0 / std::numbers::pi / kMaxCopyDegrees)),
                           kMaxAngleCopies);
  const uint32_t copies =
      merge ? merge->count : std::clamp(std::max(by_step, by_angle), min_copies, std::max(max_copies, 1u));
  if (copies < min_copies) return reject("one copy would do");
  if (TraceLine()) {
    REXLOG_INFO("[wheels] trace frame {} draw {} buffer {:08X}: blurred, rim {:.1f} px shown, {} copies",
                trace_frame, input.index, d.buffer, rim_pixels * shown_scale, copies);
  }
  // The copies' corrections, before anything is drawn (a shader the turn lanes do not cover:
  // drawn as the game draws it).
  ClipCorrection layer_copies[kCopyCapacity];
  const uint32_t layer_count = copies;
  auto make = [&](ClipCorrection* out, uint32_t k, uint32_t of) {
    const double share = (double(k) + 0.5) / double(of);  // of the frame's turn
    exec::DrawCorrection c;
    if (!exec::TurnedCopy(d, axis, -share * angle, &c)) return false;
    *out = ToClipCorrection(c);
    return true;
  };
  for (uint32_t k = 0; k < layer_count; ++k) {
    if (!make(&layer_copies[k], k, layer_count)) return reject("its shading cannot be turned");
  }

  // Temporal upscaling: the wheel's motion, its guest clip position to its clip position in the
  // previous image - the match's WorldViewProj (the turn between the frames included), or for the
  // test turn the turn back about the axle after the test move. Each copy's is that after its own
  // turn back: the blurred rim turns with the wheel.
  // FM4_DEBUG_WHEEL_NO_MOTION=1: the copies write no motion vectors.
  static const bool no_motion = FM4_TEST_ENV("FM4_DEBUG_WHEEL_NO_MOTION") != nullptr;
  Mat4 wheel_motion;
  bool has_motion = false;
  Mat4 inverse_wvp;
  if (!no_motion && upscale_active() && context.scene_draw && exec::Invert(d.wvp, &inverse_wvp)) {
    wheel_motion = previous ? previous->wvp * inverse_wvp : Mat4::Identity();
    has_motion = previous != nullptr;
    if (debug_degrees != 0.0) {
      exec::DrawCorrection back;
      has_motion = exec::TurnedCopy(d, axis, -angle, &back);
      Mat4 turn_back;
      for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) turn_back.m[i][j] = back.m[i][j];
      }
      wheel_motion = wheel_motion * turn_back;
    }
  }

  // Waiting composites of another scene pass are laid over the scene first.
  if (!merge && !wheel_pending_.empty() && !WheelCompositesWait(color, context.depth, false)) {
    FlushWheelComposites("a rim of another pass");
  }
  WheelLayer* layer = merge ? merge->layer : EnsureWheelLayer(*color, *context.depth, rect);
  if (!layer) return reject("no layer");
  if (log) {
    std::fprintf(stderr,
                 "[wheels] draw %zu buffer %08X: turn %.1f degrees a frame, %u copies, rim %.0f px, "
                 "rectangle %ld,%ld %ldx%ld%s\n",
                 input.index, d.buffer, angle * 180.0 / std::numbers::pi, layer_count, rim_pixels,
                 long(rect.left), long(rect.top), long(rect.right - rect.left),
                 long(rect.bottom - rect.top), merge ? ", with the wheel's other part" : "");
  }

  // The two passes' registers: the layer pass sums the squares of the colours and the coverage and
  // only tests depth and stencil; the depth pass writes no colour (and no pixel shader needs to
  // run: no alpha test) and only the depth, into the layer's depth buffer.
  for (auto& regs_copy : wheel_regs_) {
    if (!regs_copy) regs_copy = std::make_unique<RegisterFile>();
    std::memcpy(regs_copy->values, regs.values, sizeof(regs_copy->values));
  }
  {
    RegisterFile& r = *wheel_regs_[0];
    reg::RB_BLENDCONTROL blend;
    blend.value = r[XE_GPU_REG_RB_BLENDCONTROL0];
    blend.color_srcblend = xenos::BlendFactor::kSrcColor;
    blend.color_comb_fcn = xenos::BlendOp::kAdd;
    blend.color_destblend = xenos::BlendFactor::kOne;
    blend.alpha_srcblend = xenos::BlendFactor::kOne;
    blend.alpha_comb_fcn = xenos::BlendOp::kAdd;
    blend.alpha_destblend = xenos::BlendFactor::kOne;
    r[XE_GPU_REG_RB_BLENDCONTROL0] = blend.value;
    auto depth_control = r.Get<reg::RB_DEPTHCONTROL>();
    depth_control.z_write_enable = 0;
    r[XE_GPU_REG_RB_DEPTHCONTROL] = depth_control.value;
    for (const uint32_t reference : {XE_GPU_REG_RB_STENCILREFMASK, XE_GPU_REG_RB_STENCILREFMASK_BF}) {
      auto mask = r.Get<reg::RB_STENCILREFMASK>(reference);
      mask.stencilwritemask = 0;
      r[reference] = mask.value;
    }
  }
  {
    RegisterFile& r = *wheel_regs_[1];
    r[XE_GPU_REG_RB_COLOR_MASK] = 0;
    auto color_control = r.Get<reg::RB_COLORCONTROL>();
    color_control.alpha_test_enable = 0;
    color_control.alpha_to_mask_enable = 0;
    r[XE_GPU_REG_RB_COLORCONTROL] = color_control.value;
    auto depth_control = r.Get<reg::RB_DEPTHCONTROL>();
    depth_control.stencil_enable = 0;
    r[XE_GPU_REG_RB_DEPTHCONTROL] = depth_control.value;
  }
  // The layer and its depth, cleared in the rectangle (the depth buffer with the sample positions
  // it is drawn with); not for the wheel's other part, which adds to them.
  edram_.SetSamplePositions(list_.get(), color->samples_log2);
  Transition(layer->resource.get(), layer->state, gfx::ResourceState::kRenderTarget);
  Transition(layer->depth.get(), layer->depth_state, gfx::ResourceState::kDepthWrite);
  if (!merge) {
    static constexpr float kZero[4] = {};
    list_->ClearRenderTargetView(layer->rtv, kZero, 1, &rect);
    list_->ClearDepthStencilView(layer->dsv, gfx::ClearFlags::kDepthStencil, far_depth, 0, 1, &rect);
  }

  WheelPass pass;
  pass.rect = rect;
  pass.target = layer->rtv;
  pass.jitter = context.scene_draw;
  DrawInput copy = input;
  copy.wheel = &pass;
  copy.regs = wheel_regs_[0].get();
  pass.kind = WheelPass::kLayer;
  for (uint32_t k = 0; k < layer_count && !(skip & 1); ++k) {
    pass.correction = layer_copies[k];
    pass.has_motion = has_motion;
    if (has_motion) {
      Mat4 turn;
      for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) turn.m[i][j] = pass.correction.m[i][j];
      }
      const Mat4 motion = wheel_motion * turn;
      for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) pass.motion[i][j] = float(motion.m[i][j]);
      }
    }
    const char* reason = k ? RepeatWheelCopy(copy) : DrawGuest(copy);
    if (log && reason) std::fprintf(stderr, "[wheels]   layer copy %u not drawn: %s\n", k, reason);
  }
  // The same copies' depth (the layer pass leaves it alone: its copies are tested against the
  // scene, each one wherever it is not hidden).
  copy.regs = wheel_regs_[1].get();
  pass.kind = WheelPass::kDepth;
  pass.depth_view = layer->dsv;
  pass.has_motion = false;
  for (uint32_t k = 0; k < layer_count && depth_func != gfx::kCompareAlways; ++k) {
    pass.correction = layer_copies[k];
    const char* reason = k ? RepeatWheelCopy(copy) : DrawGuest(copy);
    if (log && reason) std::fprintf(stderr, "[wheels]   depth copy %u not drawn: %s\n", k, reason);
  }
  // The composite waits (FlushWheelComposites).
  if (!(skip & 2) && !merge) {
    wheel_pending_.push_back({layer, color, context.depth, rect, layer_count, depth_func, d.wvp.m[3][3], d.buffer,
                              {d.world.m[0][3], d.world.m[1][3], d.world.m[2][3]}});
  }
  return true;
}

const char* Executor::RepeatWheelCopy(const DrawInput& copy) {
  static const bool off = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_WHEEL_REPEAT");
    return v && std::strcmp(v, "off") == 0;
  }();
  const WheelRepeat& r = wheel_repeat_;
  if (off || !r.valid || r.pass != copy.wheel || r.regs != copy.regs || !list_open_ ||
      r.epoch != StateEpoch()) {
    return DrawGuest(copy);
  }
  // Room for the correction without a submission now (one forgets the bound state: then the copy
  // is drawn in full).
  constexpr uint32_t kSize = (uint32_t(sizeof(ClipCorrection)) + 255u) & ~255u;
  if (!ReserveRoom(kSize, 0)) return "device lost";
  if (!list_open_ || !r.valid) return DrawGuest(copy);
  // The correction as DrawGuestOne completes a copy's.
  ClipCorrection c = copy.wheel->correction;
  if (r.scene) {
    std::memcpy(c.jitter, r.jitter.jitter, sizeof(c.jitter));
    if (r.motion) {
      std::memcpy(c.motion, copy.wheel->motion, sizeof(c.motion));
      std::memcpy(c.motion_scale, r.jitter.motion_scale, sizeof(c.motion_scale));
    }
  } else if (r.jittered) {
    std::memcpy(c.jitter, r.jitter.jitter, sizeof(c.jitter));
  }
  gfx::GpuAddress gpu = 0;
  uint8_t* out = AllocateUpload(kSize, gfx::kConstantBufferAlignment, &gpu, nullptr);
  if (!out) return "upload failed";
  std::memcpy(out, &c, sizeof(c));
  std::memset(out + sizeof(c), 0, kSize - sizeof(c));
  list_->SetGraphicsRootConstantBufferView(kRootClipCorrection, gpu);
  if (r.described) frame_draws_.push_back(r.draw);
  if (r.indexed) {
    list_->DrawIndexedInstanced(r.count, 1, r.first_index, 0, 0);
  } else {
    list_->DrawInstanced(r.count, 1, 0, 0);
  }
  ++stats_.draws;
  ++stats_.wheel_repeats;
  return nullptr;
}

}  // namespace renderer::exec
