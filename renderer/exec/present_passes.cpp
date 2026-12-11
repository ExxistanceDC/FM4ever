// Passes over the frame to present (Executor::FadeSwapSides, Executor::ResampleToShape,
// Executor::BlurBackdrop, Executor::DrawOverlayText). The swap texture is a cached texture later draws may sample, so each pass copies it into a texture of its
// own with a compute shader that changes part of it, recorded into the open list after
// PrepareSwapTexture; the presenter shows the last copy. Nothing here reaches guest memory or the
// frame's resolves.
#include "exec/executor.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <string_view>

#include <rex/logging.h>

namespace renderer::exec {

namespace shaders {
// FM4ever's own (DXC, shaders\side_fade.hlsl, shaders\text_overlay.hlsl, shaders\present_resample.hlsl,
// shaders\backdrop_blur.hlsl).
#include "backdrop_blur_cs.h"
#include "backdrop_blur_cs_spv.h"
#include "backdrop_compose_cs.h"
#include "backdrop_compose_cs_spv.h"
#include "backdrop_down_cs.h"
#include "backdrop_down_cs_spv.h"
#include "present_resample_cs.h"
#include "present_resample_cs_spv.h"
#include "side_fade_cs.h"
#include "side_fade_cs_spv.h"
#include "text_overlay_cs.h"
#include "text_overlay_cs_spv.h"
}  // namespace shaders

bool Executor::RunPresentPass(PresentPass& pass, const char* name, gfx::ShaderCode shader,
                              const uint32_t* constants,
                              uint32_t constant_count, const Textures::BoundTextureInfo& in,
                              Textures::BoundTextureInfo* out, gfx::Format out_format,
                              uint64_t extra_upload, const ExtraView& extra_view,
                              uint32_t out_width, uint32_t out_height) {
  if (pass.failed || !in.resource || !list_open_) return false;
  const uint32_t srvs = extra_view ? 2 : 1;  // t0 the frame, t1 the pass's own (ExtraView)
  auto fail = [&pass, name](const char* what) {
    pass.failed = true;
    REXLOG_WARN("[executor] {} unavailable: {}", name, what);
    return false;
  };
  if (!pass.pipeline) {
    const gfx::DescriptorRange ranges[2] = {{gfx::DescriptorRangeType::kSrv, srvs, 0, 0, 0},
                                            {gfx::DescriptorRangeType::kUav, 1, 0, 0, srvs}};
    gfx::LayoutParameter parameters[2];
    parameters[0].type = gfx::LayoutParameterType::kConstants;
    parameters[0].values = constant_count;
    parameters[1].ranges = ranges;
    parameters[1].range_count = 2;
    gfx::PipelineLayoutDesc desc;
    desc.parameters = parameters;
    desc.parameter_count = 2;
    pass.root_signature = device_.CreatePipelineLayout(desc);
    if (!pass.root_signature) return fail("root signature");
    pass.pipeline = device_.CreateComputePipeline(pass.root_signature.get(), shader);
    if (!pass.pipeline) return fail("pipeline");
  }
  // The copy has the source's size (the presenter derives the resolution scale from it), or the
  // one asked for, and view format (or the one asked for), or 16-bit float where shaders cannot
  // store that (the same values reach the presenter).
  const gfx::TextureDesc source = device_.TextureDescOf(in.resource);
  gfx::Format format = out_format != gfx::Format::kUnknown ? out_format : in.format;
  if (!device_.ShaderWritable(format)) format = gfx::Format::kR16G16B16A16Float;
  const uint32_t width = out_width ? out_width : source.width;
  const uint32_t height = out_height ? out_height : source.height;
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
    pass.state = gfx::ResourceState::kUnorderedAccess;
    pass.texture = device_.CreateTexture(desc, pass.state);
    if (!pass.texture) return fail("texture");
  }
  if (!ReserveRoom(extra_upload, srvs + 1) || !BeginList()) return false;
  const GpuPassScope pass_scope(list_.get(), GpuPass::kPresent);
  ForgetBoundState();  // a compute pipeline of its own
  Transition(pass.texture.get(), pass.state, gfx::ResourceState::kUnorderedAccess);
  const DescriptorRange views = AllocateViews(srvs + 1);
  gfx::ViewDesc srv;
  srv.format = in.format;
  srv.mip_levels = 1;
  device_.CreateShaderResourceView(in.resource, &srv, views.cpu);
  gfx::ViewDesc uav;
  uav.format = format;
  if (extra_view && !extra_view({views.cpu.ptr + view_size_})) return false;
  device_.CreateUnorderedAccessView(pass.texture.get(), &uav, {views.cpu.ptr + srvs * view_size_});
  list_->SetComputeRootSignature(pass.root_signature.get());
  list_->SetPipelineState(pass.pipeline.get());
  list_->SetComputeRoot32BitConstants(0, constant_count, constants, 0);
  list_->SetComputeRootDescriptorTable(1, views.gpu);
  list_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  // Readable like the swap texture it stands in for.
  Transition(pass.texture.get(), pass.state, gfx::ResourceState::kAllShaderResource);
  *out = in;
  out->resource = pass.texture.get();
  out->format = format;
  return true;
}

namespace {

// The raw channel the presented alpha comes from (left alone by the passes), 4 = none.
uint32_t AlphaChannel(uint32_t mapping) {
  const uint32_t alpha = gfx::MappingSource(mapping, 3);
  return alpha <= 3 ? alpha : 4u;
}

}  // namespace

bool Executor::FadeSwapSides(const Textures::BoundTextureInfo& in, float keep, float visibility,
                             Textures::BoundTextureInfo* out, bool hudless, bool rows) {
  if (!in.resource) return false;
  // The centred `keep` of the width (of the height for `rows`) is kept.
  const gfx::TextureDesc desc = device_.TextureDescOf(in.resource);
  const float half = (rows ? float(desc.height) : float(desc.width)) * 0.5f;
  const uint32_t constants[5] = {uint32_t(std::max(0.0f, std::floor(half - half * keep))),
                                 uint32_t(std::ceil(half + half * keep)),
                                 std::bit_cast<uint32_t>(std::clamp(visibility, 0.0f, 1.0f)),
                                 AlphaChannel(in.mapping), rows ? 1u : 0u};
  return RunPresentPass(hudless ? side_fade_hudless_ : side_fade_, "side fade",
                        FM4_OWN_SHADER(side_fade_cs), constants, 5, in, out);
}

bool Executor::ResampleToShape(const Textures::BoundTextureInfo& in, float frame_wide,
                               Textures::BoundTextureInfo* out, bool hudless) {
  // Whole scales: unequal ones leave host pixels off the screen's shape. A fractional scale from
  // the shape rule has square host pixels already, so its trigger becomes "shown width differs"
  // alone (B5).
  if (!in.resource || scale_.x == scale_.y || !in.width || !in.height) return false;
  const gfx::TextureDesc source = device_.TextureDescOf(in.resource);
  const uint32_t width = source.width, height = source.height;
  // The guest frame's shape (1280x720) at the texture's height, widened by the frame's factor (a
  // taller frame's, below 1, narrower: its shape at the same height).
  const auto shown = uint32_t(std::lround(double(height) * double(in.width) / double(in.height) *
                                          double(frame_wide > 0.0f ? frame_wide : 1.0f)));
  if (shown == width || !shown) return false;
  const float step = float(width) / float(shown);
  const uint32_t constants[4] = {std::bit_cast<uint32_t>(step),
                                 std::bit_cast<uint32_t>(std::max(step, 1.0f)), width, 0};
  return RunPresentPass(hudless ? present_resample_hudless_ : present_resample_, "resample",
                        FM4_OWN_SHADER(present_resample_cs), constants, 4, in, out, gfx::Format::kUnknown, 0, {}, shown, height);
}

namespace {

// The shader's root constants (OverlayConstants in shaders\text_overlay.hlsl).
struct OverlayConstants {
  uint32_t box[4];
  uint32_t pitch;  // texels a row of the text's buffer (the box's width)
  uint32_t alpha_channel;
  float backing;
  uint32_t pad;
  uint32_t offset[2];  // the frame's top-left corner in the copy
  uint32_t pad2[2];
};
static_assert(sizeof(OverlayConstants) == 12 * sizeof(uint32_t));

// What the backing leaves of the frame under it.
constexpr float kBacking = 0.3f;

}  // namespace

bool Executor::DrawOverlayText(const Textures::BoundTextureInfo& in,
                               const std::vector<std::string>& lines, float stretch,
                               float output_aspect, Textures::BoundTextureInfo* out) {
  if (!in.resource || lines.empty()) return false;
  const gfx::TextureDesc source = device_.TextureDescOf(in.resource);
  const uint32_t frame_width = source.width, frame_height = source.height;
  // A frame shown narrower (or wider) than the window - a 16:9 scene on an ultrawide display,
  // which the presenter would show with black sides - is copied into one of the window's shape at
  // the same texel density, centred with black around it, so the text keeps to the window's
  // corner in every scene.
  uint32_t width = frame_width, height = frame_height;
  if (output_aspect > 0.0f) {
    const float k = stretch > 0.0f ? stretch : 1.0f;  // below 1: a taller frame, shown narrower
    const auto across = uint32_t(std::lround(float(frame_height) * output_aspect / k));
    const auto down = uint32_t(std::lround(float(frame_width) * k / output_aspect));
    constexpr uint32_t kMaxSize = gfx::kMaxTextureDimension;
    if (across > frame_width) {
      width = std::min(across, kMaxSize);
    } else if (down > frame_height) {
      height = std::min(down, kMaxSize);
    }
  }
  // The text, laid out and rasterized at the size shown (exec\overlay_font.h) - again only when
  // the lines (twice a second) or the frame change.
  OverlayCache& cache = overlay_cache_;
  if (cache.lines != lines || cache.width != width || cache.height != height ||
      cache.stretch != stretch) {
    cache.lines = lines;
    cache.width = width;
    cache.height = height;
    cache.stretch = stretch;
    cache.ok = LayoutOverlayText(lines, width, height, stretch, &cache.text);
  }
  if (!cache.ok) return false;
  const OverlayText& text = cache.text;
  OverlayConstants c = {};
  std::memcpy(c.box, text.box, sizeof(c.box));
  c.pitch = text.box[2] - text.box[0];
  c.alpha_channel = AlphaChannel(in.mapping);
  c.backing = kBacking;
  c.offset[0] = (width - frame_width) / 2;
  c.offset[1] = (height - frame_height) / 2;
  uint32_t constants[sizeof(OverlayConstants) / 4];
  std::memcpy(constants, &c, sizeof(c));
  // The text's texels go up with the frame (a typed buffer view of the upload ring: R8G8, ink and
  // light).
  const uint64_t bytes = text.texels.size();
  return RunPresentPass(
      text_overlay_, "text overlay", FM4_OWN_SHADER(text_overlay_cs),
      constants, uint32_t(std::size(constants)), in, out, gfx::Format::kUnknown, bytes + 16,
      [&](gfx::CpuDescriptor cpu) {
        uint64_t offset = 0;
        uint8_t* data = AllocateUpload(bytes, 16, nullptr, &offset);
        if (!data) return false;
        std::memcpy(data, text.texels.data(), bytes);
        gfx::ViewDesc view;
        view.format = gfx::Format::kR8G8Unorm;
        view.dimension = gfx::ViewDimension::kBuffer;
        view.first_element = offset / 2;
        view.elements = uint32_t(bytes / 2);
        device_.CreateShaderResourceView(upload_.get(), &view, cpu);
        return true;
      },
      width, height);
}

namespace {

// The shader's root constants (BlurConstants in shaders\backdrop_blur.hlsl).
struct BlurConstants {
  uint32_t axis, radius;
  float sigma, strength, dim;
  uint32_t alpha_channel, pad[2];
};
static_assert(sizeof(BlurConstants) == 8 * sizeof(uint32_t));

}  // namespace

bool Executor::BlurBackdrop(const Textures::BoundTextureInfo& in, float strength, float radius, float dim,
                            Textures::BoundTextureInfo* out) {
  if (!in.resource || strength <= 0.0f) return false;
  const gfx::TextureDesc source = device_.TextureDescOf(in.resource);
  if (!source.width || !source.height) return false;
  const uint32_t quarter_width = (source.width + 3) / 4, quarter_height = (source.height + 3) / 4;
  // Sigma: half the reach, in quarter texels; taps to three sigmas.
  const float sigma = std::max(0.5f, radius * float(source.height) * 0.5f / 4.0f);
  BlurConstants c = {};
  c.radius = uint32_t(std::ceil(3.0f * sigma));
  c.sigma = sigma;
  c.strength = std::clamp(strength, 0.0f, 1.0f);
  c.dim = std::clamp(dim, 0.0f, 1.0f);
  c.alpha_channel = AlphaChannel(in.mapping);
  uint32_t constants[sizeof(BlurConstants) / 4];
  // 1. A quarter of the size, in 16-bit float.
  Textures::BoundTextureInfo down, across, along;
  std::memcpy(constants, &c, sizeof(c));
  if (!RunPresentPass(backdrop_down_, "backdrop down", FM4_OWN_SHADER(backdrop_down_cs), constants,
                      uint32_t(std::size(constants)), in, &down, gfx::Format::kR16G16B16A16Float, 0, {},
                      quarter_width, quarter_height)) {
    return false;
  }
  // 2. The Gaussian across, then down.
  c.axis = 0;
  std::memcpy(constants, &c, sizeof(c));
  if (!RunPresentPass(backdrop_across_, "backdrop blur across", FM4_OWN_SHADER(backdrop_blur_cs), constants,
                      uint32_t(std::size(constants)), down, &across, gfx::Format::kR16G16B16A16Float)) {
    return false;
  }
  c.axis = 1;
  std::memcpy(constants, &c, sizeof(c));
  if (!RunPresentPass(backdrop_along_, "backdrop blur down", FM4_OWN_SHADER(backdrop_blur_cs), constants,
                      uint32_t(std::size(constants)), across, &along, gfx::Format::kR16G16B16A16Float)) {
    return false;
  }
  // 3. Back to full size over the frame (t0), from the blurred quarter (t1), darkened and mixed.
  gfx::Resource* blurred = along.resource;
  return RunPresentPass(backdrop_compose_, "backdrop compose", FM4_OWN_SHADER(backdrop_compose_cs), constants,
                        uint32_t(std::size(constants)), in, out, gfx::Format::kUnknown, 0,
                        [this, blurred](gfx::CpuDescriptor cpu) {
                          gfx::ViewDesc view;
                          view.format = gfx::Format::kR16G16B16A16Float;
                          view.mip_levels = 1;
                          device_.CreateShaderResourceView(blurred, &view, cpu);
                          return true;
                        });
}

std::vector<uint8_t> SwapImageRgb8(const Executor::Image& image, uint32_t srv_format,
                                   uint32_t srv_mapping, uint32_t x, uint32_t y, uint32_t width,
                                   uint32_t height, uint32_t* out_width, uint32_t* out_height) {
  const uint32_t x0 = std::min(x, image.width), y0 = std::min(y, image.height);
  const uint32_t w = width ? std::min(width, image.width - x0) : image.width - x0;
  const uint32_t h = height ? std::min(height, image.height - y0) : image.height - y0;
  *out_width = w;
  *out_height = h;
  // The texel's components as its view reads them, then the presenter's swizzle (one for all the
  // swap's images). A typeless texture (the last replay's target, R10G10B10A2_TYPELESS: its image
  // came out as noise earlier) as the presenter views it.
  gfx::Format format = image.format;
  if (format == gfx::Format::kR10G10B10A2Typeless || format == gfx::Format::kB8G8R8A8Typeless ||
      format == gfx::Format::kR8G8B8A8Typeless) {
    format = gfx::Format(srv_format);
  }
  const bool ten_bit = format == gfx::Format::kR10G10B10A2Unorm;
  const bool bgra = format == gfx::Format::kB8G8R8A8Unorm;
  std::vector<uint8_t> rgb(size_t(w) * h * 3);
  if (image.bytes_per_pixel != 4) return rgb;
  for (uint32_t row = 0; row < h; ++row) {
    for (uint32_t column = 0; column < w; ++column) {
      uint32_t v;
      std::memcpy(&v, &image.pixels[(size_t(y0 + row) * image.width + x0 + column) * 4], 4);
      uint8_t texel[4];
      for (uint32_t c = 0; c < 4; ++c) {
        texel[c] = ten_bit ? (c < 3 ? uint8_t(((v >> (10 * c)) & 0x3FF) >> 2) : uint8_t((v >> 30) * 85))
                           : uint8_t(v >> (8 * (bgra && c < 3 ? 2 - c : c)));
      }
      uint8_t* out = &rgb[(size_t(row) * w + column) * 3];
      for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t from = gfx::MappingSource(srv_mapping, c);
        out[c] = from < 4 ? texel[from] : from == gfx::kMappingOne ? 255 : 0;
      }
    }
  }
  return rgb;
}

}  // namespace renderer::exec
