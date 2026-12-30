// HDR output (exec\hdr.h): the tone-map passes recorded after the
// game's tone-map draws, and the swap's ComposeHdr / EncodeHdr. Nothing here reaches guest memory,
// the game's render targets or its resolves: the passes only read the draw's inputs and write
// textures of their own.
#include "exec/executor.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/logging.h>

namespace renderer::exec {

namespace shaders {
// FM4ever's own (DXC, shaders\hdr_*.hlsl).
#include "hdr_compose_cs.h"
#include "hdr_compose_cs_spv.h"
#include "hdr_coverage_cs.h"
#include "hdr_coverage_cs_spv.h"
#include "hdr_coverage_ms_cs.h"
#include "hdr_coverage_ms_cs_spv.h"
#include "hdr_encode_cs.h"
#include "hdr_encode_cs_spv.h"
#include "hdr_flare_cs.h"
#include "hdr_flare_cs_spv.h"
#include "hdr_flare_ms_cs.h"
#include "hdr_flare_ms_cs_spv.h"
#include "hdr_tonemap_cs.h"
#include "hdr_tonemap_cs_spv.h"
#include "hdr_tonemap_ms_cs.h"
#include "hdr_tonemap_ms_cs_spv.h"
}  // namespace shaders

using namespace rex::graphics;

namespace {

constexpr gfx::ResourceState kShaderRead = gfx::ResourceState::kAllShaderResource;
using gfx::Format;

// The display's light (paper white = 1) for a presenter output value 0-1 (an SDR display's 2.2).
float Display(float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), 2.2f); }

// hdr_tonemap.hlsl's constant buffer.
struct ToneMapConstants {
  float vs_c1[4], vs_c2[4], vs_c3[4], vs_c4[4], vs_c5[4], vs_c6[4], vs_c255[4];
  float hable_ab[4], hable_c[4], lut[4];
  float saturation[3][4];
  float vignette[3][4];
  float ps_c255[4];
  float curve[4];
  float adjust[4];
  int32_t rect[4];
  float screen[4];
  float offsets[4];
  float lut_offset[4];
  int32_t target_offset[4];
  float uv_map[4];
};

// The tone-map quad's scene coordinate (the vertex shader's uv0) at the centre of a screen host
// pixel p: uv0 = (p + 0.5) * map.xy + map.zw, from the draw's vertices. The vertex shader
// (50FDB5D3AB1CC2D8's microcode): the position is the first attribute (float2, its x times c0.x),
// the quad's coordinate the second (float2 at dword 2), and uv0 = c255.x - that coordinate. The
// races' quad has the scene turned by 180 degrees (uv0 = 1 - the screen's uv), the menus' quad
// not (uv0 = the screen's uv; earlier the race's turn was assumed everywhere, and the
// menus' scene was recomputed upside down). False when the quad is not one this can map.
bool ToneMapUvMap(const RegisterFile& regs, const DxbcShader& vs, const uint8_t* data,
                  uint64_t length, Ratio raster_x, Ratio raster_y, float map[4]) {
  const auto& bindings = vs.vertex_bindings();
  if (bindings.empty() || bindings[0].attributes.size() < 2) return false;
  const auto& binding = bindings[0];
  const auto& position = binding.attributes[0].fetch_instr.attributes;
  const auto& texcoord = binding.attributes[1].fetch_instr.attributes;
  if (position.data_format != xenos::VertexFormat::k_32_32_FLOAT ||
      texcoord.data_format != xenos::VertexFormat::k_32_32_FLOAT || !data) {
    return false;
  }
  const auto fetch = regs.GetVertexFetch(binding.fetch_constant);
  const uint32_t first = regs.Get<reg::VGT_INDX_OFFSET>().indx_offset;
  auto word = [&](uint32_t vertex, uint32_t dword, float* out) {
    const size_t at = (size_t(first) + vertex) * binding.stride_words + dword;
    if ((at + 1) * 4 > length) return false;
    uint32_t bits;
    std::memcpy(&bits, data + at * 4, 4);
    *out = std::bit_cast<float>(xenos::GpuSwap(bits, xenos::Endian(fetch.endian)));
    return std::isfinite(*out);
  };
  auto constant = [&](uint32_t row, uint32_t component) {
    return regs.Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + row * 4 + component);
  };
  // The first rectangle's three vertices on the screen (guest pixels; the viewport transform, as
  // PA_CL_VTE_CNTL enables it) and their uv0.
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  float screen[3][2], uv0[3][2];
  for (uint32_t v = 0; v < 3; ++v) {
    float x, y, u, t;
    if (!word(v, position.offset, &x) || !word(v, position.offset + 1, &y) ||
        !word(v, texcoord.offset, &u) || !word(v, texcoord.offset + 1, &t)) {
      return false;
    }
    x *= constant(0, 0);
    screen[v][0] = vte.vport_x_scale_ena ? x * regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE) : x;
    screen[v][1] = vte.vport_y_scale_ena ? y * regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE) : y;
    if (vte.vport_x_offset_ena) screen[v][0] += regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XOFFSET);
    if (vte.vport_y_offset_ena) screen[v][1] += regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET);
    uv0[v][0] = constant(255, 0) - u;
    uv0[v][1] = constant(255, 0) - t;
  }
  // An axis-aligned rectangle (vertex 1 beside vertex 0, vertex 2 below it) whose coordinate runs
  // along the screen's axes.
  const float dx = screen[1][0] - screen[0][0], dy = screen[2][1] - screen[0][1];
  if (std::abs(dx) < 1.0f || std::abs(dy) < 1.0f || screen[1][1] != screen[0][1] ||
      screen[2][0] != screen[0][0] || uv0[1][1] != uv0[0][1] || uv0[2][0] != uv0[0][0]) {
    return false;
  }
  const float ax = (uv0[1][0] - uv0[0][0]) / dx, ay = (uv0[2][1] - uv0[0][1]) / dy;
  // A pixel's centre: at .5 of its screen coordinate with OpenGL's centres (FM4's), else at .0.
  const float centre =
      regs.Get<reg::PA_SU_VTX_CNTL>().pix_center == xenos::PixelCenter::kD3DZero ? 0.5f : 0.0f;
  map[0] = ax / raster_x.value();
  map[1] = ay / raster_y.value();
  map[2] = uv0[0][0] - ax * (screen[0][0] + centre);
  map[3] = uv0[0][1] - ay * (screen[0][1] + centre);
  return true;
}

// hdr_compose.hlsl's.
struct ComposeConstants {
  int32_t rect[4];
};

}  // namespace

HdrLinearTable HdrLinearTableFromPwl(const uint32_t* pwl) {
  HdrLinearTable table{};
  for (uint32_t code = 0; code < 1024; ++code) {
    for (uint32_t c = 0; c < 3; ++c) {
      float out;
      if (pwl) {
        // As the SDK's apply_gamma_pwl: the 7 high bits pick the entry, the 3 low ones step along
        // its delta (16-bit fixed point), written to a 10-bit target.
        const uint32_t entry = pwl[(code >> 3) * 3 + c];
        const float base = float(entry & 0xFFFF), delta = float(entry >> 16);
        out = std::min((base + delta * float(code & 7) * 0.125f) * (1.0f / 65535.0f), 1.0f);
        out = std::round(out * 1023.0f) / 1023.0f;
      } else {
        out = float(code) / 1023.0f;
      }
      table[code * 4 + c] = Display(out);
    }
    table[code * 4 + 3] = 0.0f;
  }
  return table;
}

HdrLinearTable HdrLinearTableFromTable(const uint32_t* entries) {
  if (!entries) return HdrLinearTableFromPwl(nullptr);
  HdrLinearTable table{};
  for (uint32_t code = 0; code < 1024; ++code) {
    // The 8-bit frontbuffer's code for this 10-bit one; the entry's 10-bit R, G, B.
    const uint32_t entry = entries[(code * 255 + 511) / 1023];
    const uint32_t rgb[3] = {(entry >> 20) & 0x3FF, (entry >> 10) & 0x3FF, entry & 0x3FF};
    for (uint32_t c = 0; c < 3; ++c) table[code * 4 + c] = Display(float(rgb[c]) / 1023.0f);
    table[code * 4 + 3] = 0.0f;
  }
  return table;
}

bool Executor::PrepareHdrPass(HdrPass& pass, const char* name, gfx::ShaderCode shader,
                              uint32_t srvs, uint32_t uavs) {
  if (pass.failed) return false;
  if (pass.pipeline) return true;
  using gfx::DescriptorRangeType;
  const gfx::DescriptorRange ranges[3] = {{DescriptorRangeType::kCbv, 1, 0, 0, 0},
                                          {DescriptorRangeType::kSrv, srvs, 0, 0, 1},
                                          {DescriptorRangeType::kUav, uavs, 0, 0, 1 + srvs}};
  gfx::LayoutParameter parameter;
  parameter.ranges = ranges;
  parameter.range_count = 3;
  gfx::StaticSampler samplers[2];
  for (uint32_t i = 0; i < 2; ++i) {
    samplers[i].filter = i == 0 ? gfx::kFilterLinear : gfx::kFilterPoint;
    samplers[i].address_u = samplers[i].address_v = samplers[i].address_w = gfx::kAddressClamp;
    samplers[i].max_lod = gfx::kFloat32Max;
    samplers[i].shader_register = i;
  }
  gfx::PipelineLayoutDesc desc;
  desc.parameters = &parameter;
  desc.parameter_count = 1;
  desc.static_samplers = samplers;
  desc.static_sampler_count = 2;
  pass.root_signature = device_.CreatePipelineLayout(desc);
  if (!pass.root_signature) {
    pass.failed = true;
    REXLOG_WARN("[hdr] {} unavailable: root signature", name);
    return false;
  }
  pass.pipeline = device_.CreateComputePipeline(pass.root_signature.get(), shader);
  if (!pass.pipeline) {
    pass.failed = true;
    REXLOG_WARN("[hdr] {} unavailable: pipeline", name);
    return false;
  }
  return true;
}

bool Executor::HdrConstants(const void* data, uint32_t size, gfx::CpuDescriptor cpu) {
  const uint32_t aligned = (size + 255u) & ~255u;
  gfx::GpuAddress gpu = 0;
  uint8_t* out = AllocateUpload(aligned, gfx::kConstantBufferAlignment, &gpu, nullptr);
  if (!out) return false;
  std::memcpy(out, data, size);
  std::memset(out + size, 0, aligned - size);
  device_.CreateConstantBufferView(gpu, aligned, cpu);
  return true;
}

bool Executor::HdrLinearTableView(gfx::CpuDescriptor cpu) {
  constexpr uint32_t kBytes = sizeof(HdrLinearTable);
  uint64_t offset = 0;
  uint8_t* out = AllocateUpload(kBytes, 16, nullptr, &offset);
  if (!out) return false;
  std::memcpy(out, hdr_linear_.data(), kBytes);
  gfx::ViewDesc view;
  view.format = Format::kR32G32B32A32Float;
  view.dimension = gfx::ViewDimension::kBuffer;
  view.first_element = offset / 16;
  view.elements = 1024;
  device_.CreateShaderResourceView(upload_.get(), &view, cpu);
  return true;
}

bool Executor::EnsureHdrTargets(uint32_t width, uint32_t height) {
  auto ensure = [&](gfx::Ref<gfx::Resource>& texture, gfx::ResourceState& state, Format format) {
    if (texture) {
      const gfx::TextureDesc current = device_.TextureDescOf(texture.get());
      if (current.width == width && current.height == height) return true;
      releases_.push_back(std::move(texture));
    }
    gfx::TextureDesc desc;
    desc.format = format;
    desc.width = width;
    desc.height = height;
    desc.usage = gfx::kTextureShaderWrite;
    state = kShaderRead;
    texture = device_.CreateTexture(desc, state);
    return bool(texture);
  };
  return ensure(hdr_scene_, hdr_scene_state_, Format::kR16G16B16A16Float) &&
         ensure(hdr_reference_, hdr_reference_state_, Format::kR10G10B10A2Unorm) &&
         ensure(hdr_coverage_, hdr_coverage_state_, Format::kR8Unorm);
}

bool Executor::StartHdrCoverage(Edram::RenderTarget& target, const int32_t rect[4],
                                const int32_t offset[2]) {
  if (!hdr_shadow_rtvs_) {
    hdr_shadow_rtvs_ =
        device_.CreateDescriptorHeap(gfx::DescriptorHeapType::kRenderTargets, kHdrShadowRtvs, false);
    if (!hdr_shadow_rtvs_) return false;
  }
  // The target's shadow: one of its description, else a new one in place of the least recently
  // used (released with the frame).
  const gfx::TextureDesc desc = device_.TextureDescOf(target.resource.get());
  HdrShadow* shadow = nullptr;
  for (HdrShadow& s : hdr_shadows_) {
    if (!s.resource) continue;
    const gfx::TextureDesc d = device_.TextureDescOf(s.resource.get());
    if (d.width == desc.width && d.height == desc.height && d.format == desc.format &&
        d.samples == desc.samples && s.format == target.draw_format) {
      shadow = &s;
      break;
    }
  }
  if (!shadow) {
    shadow = &hdr_shadows_[0];
    for (HdrShadow& s : hdr_shadows_) {
      if (!s.resource) {
        shadow = &s;
        break;
      }
      if (s.used < shadow->used) shadow = &s;
    }
    if (shadow->resource) releases_.push_back(std::move(shadow->resource));
    gfx::TextureDesc create = desc;
    create.usage = gfx::kTextureRenderTarget;
    gfx::ClearValue clear;
    clear.format = target.draw_format;
    std::memcpy(clear.color, kHdrMarker, sizeof(clear.color));
    shadow->state = gfx::ResourceState::kRenderTarget;
    shadow->resource = device_.CreateTexture(create, shadow->state, &clear);
    if (!shadow->resource) {
      REXLOG_WARN("[hdr] no coverage shadow ({}x{}, {} samples)", desc.width, desc.height,
                  desc.samples);
      return false;
    }
    shadow->format = target.draw_format;
    // The shadow's own slot (its index): a ring could wrap onto a shadow still in use.
    shadow->rtv = {device_.CpuStart(hdr_shadow_rtvs_.get()).ptr +
                   uint64_t(shadow - hdr_shadows_) * device_.DescriptorSize(gfx::DescriptorHeapType::kRenderTargets)};
    gfx::ViewDesc rtv;
    rtv.format = target.draw_format;
    rtv.dimension = desc.samples > 1 ? gfx::ViewDimension::kTexture2DMS : gfx::ViewDimension::kTexture2D;
    list_->WaitReplayed();  // the slot's old view: recorded draws may still name it
    device_.CreateRenderTargetView(shadow->resource.get(), &rtv, shadow->rtv);
  }
  shadow->used = ++hdr_shadow_uses_;
  Transition(shadow->resource.get(), shadow->state, gfx::ResourceState::kRenderTarget);
  const gfx::Rect clear_rect = {rect[0] + offset[0], rect[1] + offset[1], rect[2] + offset[0],
                                rect[3] + offset[1]};
  list_->ClearRenderTargetView(shadow->rtv, kHdrMarker, 1, &clear_rect);
  HdrCoverage& cover = hdr_cover_;
  cover.target = &target;
  cover.shadow = shadow;
  std::copy(rect, rect + 4, cover.rect);
  std::copy(offset, offset + 2, cover.target_offset);
  // The band's EDRAM tiles: its rows in the target (guest rows; a tile row is 16 of them, 8 with
  // MSAA) times the target's pitch.
  const uint32_t rows = target.raster_y.Guest(uint32_t(std::max(rect[3] + offset[1], 0)));
  const uint32_t tile_rows = target.samples_log2 ? 8 : 16;
  cover.edram_end = target.base + target.pitch_tiles * ((rows + tile_rows - 1) / tile_rows);
  cover.draws = 0;
  cover.resolved = false;
  cover.lost = false;
  return true;
}

void Executor::HdrCoverageLost(const DrawInput& input, const char* why) {
  hdr_cover_.lost = true;
  hdr_cover_lost_pending_ = fmt::format("draw {} (vs {:016X} ps {:016X}) over the scene: {}",
                                        input.index, input.vertex_shader.hash,
                                        input.pixel_shader.hash, why);
}

void Executor::HdrCoverageFailed(std::string why) {
  hdr_cover_failed_ = true;
  hdr_cover_lost_reason_ = std::move(why);  // logged by ComposeHdr when frames turn SDR
}

void Executor::HdrCoverageAtResolve(uint32_t base) {
  HdrCoverage& cover = hdr_cover_;
  if (!cover.target || base != cover.target->base) return;
  if (cover.lost) HdrCoverageFailed(hdr_cover_lost_pending_);
  cover.lost = false;
  FlushHdrCoverage();
  cover.resolved = true;
}

void Executor::EndHdrCoverage() {
  HdrCoverage& cover = hdr_cover_;
  if (!cover.target) return;
  // Without a resolve of the target since the tone-map draw (none seen so far in FM4), what the
  // shadow holds now.
  if (!cover.resolved) {
    if (cover.lost) HdrCoverageFailed(hdr_cover_lost_pending_);
    FlushHdrCoverage();
  }
  cover.target = nullptr;
}

void Executor::FlushHdrCoverage() {
  HdrCoverage& cover = hdr_cover_;
  if (!cover.target) return;
  HdrShadow& shadow = *cover.shadow;
  const bool msaa = device_.TextureDescOf(shadow.resource.get()).samples > 1;
  HdrPass& pass = msaa ? hdr_coverage_ms_pass_ : hdr_coverage_pass_;
  if (!(msaa ? PrepareHdrPass(pass, "coverage pass (MSAA)", FM4_OWN_SHADER(hdr_coverage_ms_cs), 1, 1)
             : PrepareHdrPass(pass, "coverage pass", FM4_OWN_SHADER(hdr_coverage_cs), 1, 1)) ||
      !hdr_coverage_ || !ReserveRoom(16 << 10, 3) || !BeginList()) {
    HdrCoverageFailed("no coverage pass");
    return;
  }
  const int32_t constants[8] = {cover.rect[0],          cover.rect[1], cover.rect[2], cover.rect[3],
                                cover.target_offset[0], cover.target_offset[1], 0, 0};
  const DescriptorRange views = AllocateViews(3);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(constants, sizeof(constants), at(0))) {
    HdrCoverageFailed("no room for the coverage pass");
    return;
  }
  gfx::ViewDesc view;
  view.format = shadow.format;
  if (msaa) {
    view.dimension = gfx::ViewDimension::kTexture2DMS;
  } else {
    view.mip_levels = 1;
  }
  device_.CreateShaderResourceView(shadow.resource.get(), &view, at(1));
  gfx::ViewDesc uav;
  uav.format = Format::kR8Unorm;
  device_.CreateUnorderedAccessView(hdr_coverage_.get(), &uav, at(2));
  ForgetBoundState();
  Transition(shadow.resource.get(), shadow.state, gfx::ResourceState::kNonPixelShaderResource);
  Transition(hdr_coverage_.get(), hdr_coverage_state_, gfx::ResourceState::kUnorderedAccess);
  list_->SetComputeRootSignature(pass.root_signature.get());
  list_->SetPipelineState(pass.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch(uint32_t(cover.rect[2] - cover.rect[0] + 7) / 8,
                  uint32_t(cover.rect[3] - cover.rect[1] + 7) / 8, 1);
  Transition(hdr_coverage_.get(), hdr_coverage_state_, kShaderRead);
  Transition(shadow.resource.get(), shadow.state, gfx::ResourceState::kRenderTarget);
}

bool Executor::PrepareSunFlareShadow(const Edram::RenderTarget& target) {
  if (!hdr_shadow_rtvs_) {
    hdr_shadow_rtvs_ =
        device_.CreateDescriptorHeap(gfx::DescriptorHeapType::kRenderTargets, kHdrShadowRtvs, false);
    if (!hdr_shadow_rtvs_) return false;
  }
  HdrShadow& shadow = sun_flare_.shadow;
  const gfx::TextureDesc desc = device_.TextureDescOf(target.resource.get());
  if (shadow.resource) {
    const gfx::TextureDesc d = device_.TextureDescOf(shadow.resource.get());
    if (d.width != desc.width || d.height != desc.height || d.format != desc.format ||
        d.samples != desc.samples || shadow.format != target.draw_format) {
      releases_.push_back(std::move(shadow.resource));
    }
  }
  if (!shadow.resource) {
    gfx::TextureDesc create = desc;
    create.usage = gfx::kTextureRenderTarget;
    gfx::ClearValue clear;
    clear.format = target.draw_format;
    shadow.state = gfx::ResourceState::kRenderTarget;
    shadow.resource = device_.CreateTexture(create, shadow.state, &clear);
    if (!shadow.resource) return false;
    shadow.format = target.draw_format;
    // The last of the shadows' RTV slots (the coverage shadows take the first kHdrShadows).
    shadow.rtv = {device_.CpuStart(hdr_shadow_rtvs_.get()).ptr +
                  uint64_t(kHdrShadowRtvs - 1) * device_.DescriptorSize(gfx::DescriptorHeapType::kRenderTargets)};
    gfx::ViewDesc rtv;
    rtv.format = target.draw_format;
    rtv.dimension = desc.samples > 1 ? gfx::ViewDimension::kTexture2DMS : gfx::ViewDimension::kTexture2D;
    list_->WaitReplayed();  // the slot's old view: recorded draws may still name it
    device_.CreateRenderTargetView(shadow.resource.get(), &rtv, shadow.rtv);
  }
  // The layer: the scene texture's size at the target's raster (FM4's frame, 1280x720).
  const uint32_t width = target.raster_x.Host(1280), height = target.raster_y.Host(720);
  if (sun_flare_.layer) {
    const gfx::TextureDesc d = device_.TextureDescOf(sun_flare_.layer.get());
    if (d.width != width || d.height != height) {
      releases_.push_back(std::move(sun_flare_.layer));
      sun_flare_.written = false;
    }
  }
  if (!sun_flare_.layer) {
    gfx::TextureDesc create;
    create.format = Format::kR16G16B16A16Float;
    create.width = width;
    create.height = height;
    create.usage = gfx::kTextureShaderWrite;
    sun_flare_.layer_state = kShaderRead;
    sun_flare_.layer = device_.CreateTexture(create, sun_flare_.layer_state);
    if (!sun_flare_.layer) return false;
  }
  Transition(shadow.resource.get(), shadow.state, gfx::ResourceState::kRenderTarget);
  static constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  list_->ClearRenderTargetView(shadow.rtv, kBlack, 0, nullptr);
  return true;
}

void Executor::RecordSunFlare(const int32_t rect[4], const int32_t offset[2]) {
  HdrShadow& shadow = sun_flare_.shadow;
  if (!shadow.resource || !sun_flare_.layer || rect[2] <= rect[0] || rect[3] <= rect[1]) return;
  const bool msaa = device_.TextureDescOf(shadow.resource.get()).samples > 1;
  HdrPass& pass = msaa ? hdr_flare_ms_pass_ : hdr_flare_pass_;
  if (!(msaa ? PrepareHdrPass(pass, "sun flare pass (MSAA)", FM4_OWN_SHADER(hdr_flare_ms_cs), 1, 1)
             : PrepareHdrPass(pass, "sun flare pass", FM4_OWN_SHADER(hdr_flare_cs), 1, 1)) ||
      !ReserveRoom(16 << 10, 3) || !BeginList()) {
    return;
  }
  // The first band of a frame writes the whole layer (black outside its rectangle), later ones
  // their own rows.
  const bool whole = !sun_flare_.written;
  const int32_t constants[8] = {rect[0], rect[1], rect[2], rect[3], offset[0], offset[1], whole ? 1 : 0, 0};
  const DescriptorRange views = AllocateViews(3);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(constants, sizeof(constants), at(0))) return;
  gfx::ViewDesc view;
  view.format = shadow.format;
  if (msaa) {
    view.dimension = gfx::ViewDimension::kTexture2DMS;
  } else {
    view.mip_levels = 1;
  }
  device_.CreateShaderResourceView(shadow.resource.get(), &view, at(1));
  gfx::ViewDesc uav;
  uav.format = Format::kR16G16B16A16Float;
  device_.CreateUnorderedAccessView(sun_flare_.layer.get(), &uav, at(2));
  ForgetBoundState();
  Transition(shadow.resource.get(), shadow.state, gfx::ResourceState::kNonPixelShaderResource);
  Transition(sun_flare_.layer.get(), sun_flare_.layer_state, gfx::ResourceState::kUnorderedAccess);
  list_->SetComputeRootSignature(pass.root_signature.get());
  list_->SetPipelineState(pass.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  const gfx::TextureDesc layer = device_.TextureDescOf(sun_flare_.layer.get());
  if (whole) {
    list_->Dispatch((layer.width + 7) / 8, (layer.height + 7) / 8, 1);
  } else {
    list_->Dispatch(uint32_t(rect[2] - rect[0] + 7) / 8, uint32_t(rect[3] - rect[1] + 7) / 8, 1);
  }
  Transition(sun_flare_.layer.get(), sun_flare_.layer_state, kShaderRead);
  Transition(shadow.resource.get(), shadow.state, gfx::ResourceState::kRenderTarget);
  sun_flare_.written = true;
  static uint32_t logged = 0;
  if (logged < 2) {
    ++logged;
    REXLOG_INFO("[hdr] sun flare: its light kept to the SDR picture's in HDR (target rows {}-{}, "
                "offset {} {}, {} samples)",
                rect[1], rect[3], offset[0], offset[1], msaa ? "several" : "one");
  }
}

void Executor::RecordHdrToneMap(const DrawInput& input, const DxbcShader& vs,
                                const ToneMapShader& shader, Edram::RenderTarget& target) {
  // The last band's 2D layer (predicated tiling) ends here.
  EndHdrCoverage();
  const RegisterFile& regs = *input.regs;
  const Ratio raster_x = target.raster_x, raster_y = target.raster_y;
  // The composite is read as the 10-bit colour the game's 2_10_10_10 target holds.
  if (target.depth || target.draw_format != gfx::Format::kR10G10B10A2Unorm ||
      target.samples_log2 == 1) {
    if (hdr_logged_ < 4) {
      ++hdr_logged_;
      REXLOG_WARN("[hdr] tone-map draw {} (ps {:016X}): render target format {} with {} samples "
                  "not handled; no HDR pass",
                  input.index, shader.pixel_shader, uint32_t(target.draw_format),
                  1u << target.samples_log2);
    }
    HdrCoverageFailed("a tone-map draw's render target not handled");  // a band without its HDR pass
    return;
  }
  // The draw's textures: the scene (fetch 0), the bloom (2), the grading LUT (7, 3D) and the
  // exposure measurement (17, the vertex shader's).
  Textures::BoundTextureInfo scene, bloom, lut, exposure;
  if (!textures_.BoundTexture(0, &scene) || !textures_.BoundTexture(2, &bloom) ||
      !textures_.BoundTexture(7, &lut) || !textures_.BoundTexture(17, &exposure) ||
      device_.TextureDescOf(lut.resource).dimension != gfx::TextureDimension::k3D) {
    if (hdr_logged_ < 4) {
      ++hdr_logged_;
      REXLOG_WARN("[hdr] tone-map draw {} (ps {:016X}): its textures are not all bound; no HDR "
                  "pass",
                  input.index, shader.pixel_shader);
    }
    HdrCoverageFailed("a tone-map draw's textures not bound");
    return;
  }
  // The screen rectangle the draw covers (guest pixels): its scissor, which predicated tiling
  // moves into the band's render target with the window offset - back on the screen here.
  draw_util::Scissor scissor;
  draw_util::GetScissor(regs, scissor);
  int32_t offset_x = 0, offset_y = 0;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    const auto offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    offset_x = offset.window_x_offset;
    offset_y = offset.window_y_offset;
  }
  // FM4's frame is 1280x720 (guest pixels); the passes' textures are its size at the raster.
  constexpr int32_t kWidth = 1280, kHeight = 720;
  int32_t x0 = std::clamp(int32_t(scissor.offset[0]) - offset_x, 0, kWidth);
  const int32_t y0 = std::clamp(int32_t(scissor.offset[1]) - offset_y, 0, kHeight);
  int32_t x1 = std::clamp(int32_t(scissor.offset[0] + scissor.extent[0]) - offset_x, 0, kWidth);
  const int32_t y1 = std::clamp(int32_t(scissor.offset[1] + scissor.extent[1]) - offset_y, 0, kHeight);
  // A race loading frame's 16:9 scene placed in the middle (LoadingSceneComposite):
  // the pass over those columns only, sampling as the placed draw does.
  const Executor::SceneSqueeze squeeze = std::exchange(loading_scene_squeeze_, {});
  if (squeeze.active) {
    x0 = std::max(x0, squeeze.x0);
    x1 = std::min(x1, squeeze.x1);
  }
  if (x1 <= x0 || y1 <= y0) return;
  // The target must hold the band where the passes write and read it (as scene hold checks).
  {
    const int32_t left = raster_x.HostSigned(x0 + offset_x), top = raster_y.HostSigned(y0 + offset_y);
    const int32_t right = raster_x.HostSigned(x1 + offset_x), bottom = raster_y.HostSigned(y1 + offset_y);
    if (left < 0 || top < 0 || right > int32_t(target.host_width) || bottom > int32_t(target.host_height)) {
      if (hdr_logged_ < 4) {
        ++hdr_logged_;
        REXLOG_WARN("[hdr] tone-map draw {}: its band is outside its render target; no HDR pass", input.index);
      }
      HdrCoverageFailed("a tone-map draw's band outside its render target");
      return;
    }
  }
  const uint32_t width = raster_x.Host(uint32_t(kWidth)), height = raster_y.Host(uint32_t(kHeight));
  // Where the quad samples the scene.
  float uv_map[4];
  {
    const auto& bindings = vs.vertex_bindings();
    const ir::MemoryRef* ref = nullptr;
    const uint8_t* data =
        bindings.empty() ? nullptr
                         : FindBytes(input, ir::MemoryKind::kVertexBuffer, bindings[0].fetch_constant, &ref);
    if (!ToneMapUvMap(regs, vs, data, ref ? ref->length : 0, raster_x, raster_y, uv_map)) {
      if (hdr_logged_ < 4) {
        ++hdr_logged_;
        REXLOG_WARN("[hdr] tone-map draw {} (ps {:016X}): its quad's vertices are not a screen "
                    "rectangle this pass can map; no HDR pass",
                    input.index, shader.pixel_shader);
      }
      HdrCoverageFailed("a tone-map draw's quad not mapped");
      return;
    }
    // Placed (x' = a x + b): a host pixel's centre s' was s = (s' - b raster) / a in the quad.
    if (squeeze.active && squeeze.a > 0.0f) {
      uv_map[2] -= squeeze.b * raster_x.value() * uv_map[0] / squeeze.a;
      uv_map[0] /= squeeze.a;
    }
  }

  const bool msaa = target.samples_log2 != 0;
  HdrPass& pass = msaa ? hdr_tonemap_ms_pass_ : hdr_tonemap_pass_;
  if (!(msaa ? PrepareHdrPass(pass, "tone-map pass (MSAA)", FM4_OWN_SHADER(hdr_tonemap_ms_cs), 7, 2)
             : PrepareHdrPass(pass, "tone-map pass", FM4_OWN_SHADER(hdr_tonemap_cs), 7, 2)) ||
      !ReserveRoom(64 << 10, 10) || !BeginList() || !EnsureHdrTargets(width, height)) {
    HdrCoverageFailed("no tone-map pass");
    return;
  }

  // Constants: the game's (vertex shader registers 0x4000 + 4 i, pixel shader 0x4400 + 4 i).
  ToneMapConstants c = {};
  auto vs_c = [&regs](uint32_t i, float out[4]) {
    std::memcpy(out, &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + 4 * i], 16);
  };
  auto ps = [&regs](uint32_t i, float out[4]) {
    std::memcpy(out, &regs.values[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * i], 16);
  };
  vs_c(1, c.vs_c1);
  vs_c(2, c.vs_c2);
  vs_c(3, c.vs_c3);
  vs_c(4, c.vs_c4);
  vs_c(5, c.vs_c5);
  vs_c(6, c.vs_c6);
  vs_c(255, c.vs_c255);
  ps(shader.hable_ab, c.hable_ab);
  ps(shader.hable_c, c.hable_c);
  float scale[4], offset[4];
  ps(shader.lut_scale, scale);
  ps(shader.lut_offset, offset);
  c.lut[0] = scale[0];
  c.lut[1] = offset[0];
  for (uint32_t i = 0; i < 3; ++i) ps(shader.saturation + i, c.saturation[i]);
  if (shader.vignette >= 0) {
    for (uint32_t i = 0; i < 3; ++i) ps(uint32_t(shader.vignette) + i, c.vignette[i]);
    c.adjust[2] = 1.0f;
  }
  ps(255, c.ps_c255);
  // The fetches' exponent adjustment (fetch constant dword 3, bits 13-18, signed), as the
  // translated shaders apply it.
  auto exp_adjust = [&regs](uint32_t slot) {
    const uint32_t dword3 = regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 6 * slot + 3];
    const int32_t adjust = int32_t(dword3 << (32 - 19)) >> (32 - 6);
    return std::ldexp(1.0f, adjust);
  };
  c.adjust[0] = exp_adjust(0);
  c.adjust[1] = exp_adjust(2);
  // The sun flare's own light: HDR output only (the reference, frame generation's
  // input, never uses it).
  const bool flare = hdr_.enabled && sun_flare_.written && sun_flare_.layer;
  c.adjust[3] = flare ? 1.0f : 0.0f;
  c.rect[0] = raster_x.HostSigned(x0);
  c.rect[1] = raster_y.HostSigned(y0);
  c.rect[2] = raster_x.HostSigned(x1);
  c.rect[3] = raster_y.HostSigned(y1);
  c.screen[0] = float(width);
  c.screen[1] = float(height);
  c.screen[2] = 1.0f / float(width);
  c.screen[3] = 1.0f / float(height);
  // The translated shaders add 1.5 / 1024 of a texel (of the guest's size) to every fetch's
  // coordinates (dxbc_translator_fetch.cpp, rounding_offset): so do these, or the LUT's dark end
  // comes out a little darker than the game's.
  constexpr float kRounding = 1.5f / 1024.0f;
  c.offsets[0] = kRounding / float(std::max(scene.width, 1u));
  c.offsets[1] = kRounding / float(std::max(scene.height, 1u));
  c.offsets[2] = kRounding / float(std::max(bloom.width, 1u));
  c.offsets[3] = kRounding / float(std::max(bloom.height, 1u));
  {
    const gfx::TextureDesc desc = device_.TextureDescOf(lut.resource);
    c.lut_offset[0] = kRounding / float(std::max(lut.width, 1u));
    c.lut_offset[1] = kRounding / float(std::max(lut.height, 1u));
    c.lut_offset[2] = kRounding / float(std::max<uint32_t>(desc.depth_or_array_size, 1u));
  }

  // The highlights' curve: where the game's tone curve (SDR value y of e x, as the display shows
  // it: the gamma ramp's green, then 2.2) reaches the knee, its value and slope there.
  const float a = c.hable_ab[1], b = c.hable_ab[2];
  const float cb = c.hable_c[0], df = c.hable_c[1], de = c.hable_c[2], ef = c.hable_c[3];
  const float w = c.vs_c4[0], aw = c.vs_c4[1] * w;
  const float fw = ((aw + c.vs_c6[0]) * w + c.vs_c6[2]) / ((c.vs_c4[2] + aw) * w + c.vs_c6[1]) -
                   c.vs_c6[3];
  auto y_of = [&](float ex) { return ((ex * (a * ex + cb) + de) / (ex * (a * ex + b) + df) - ef) / fw; };
  auto shown = [&](float ex) {
    const float v = std::sqrt(std::clamp(y_of(ex), 0.0f, 1.0f)) * 1023.0f;
    const uint32_t i = std::min(uint32_t(v), 1022u);
    const float t = v - float(i);
    return hdr_linear_[i * 4 + 1] * (1.0f - t) + hdr_linear_[(i + 1) * 4 + 1] * t;
  };
  float knee_ex = 0.0f, curve_ok = 0.0f;
  if (fw > 0.0f && a > 0.0f && std::isfinite(fw)) {
    // The game's curve rises with e x up to SDR white (y 1 at e x = W): bisect for y = knee.
    float lo = 0.0f, hi = std::max(w, 1.0e-3f);
    if (y_of(hi) >= hdr_.knee) {
      for (int i = 0; i < 40; ++i) {
        const float mid = 0.5f * (lo + hi);
        (y_of(mid) < hdr_.knee ? lo : hi) = mid;
      }
      knee_ex = hi;
      curve_ok = 1.0f;
    }
  }
  const float delta = std::max(knee_ex * 1.0e-3f, 1.0e-5f);
  c.curve[0] = curve_ok != 0.0f ? knee_ex : 1.0e30f;
  c.curve[1] = shown(knee_ex);
  c.curve[2] = (shown(knee_ex) - shown(knee_ex - delta)) / delta;
  c.curve[3] = std::max(hdr_.peak_nits / std::max(hdr_.paper_white_nits, 1.0f), 1.0f);

  // The render target's pixel of a screen pixel (host pixels): the window offset moved the band.
  // (At a fractional scale with a window offset, rect + offset may be a pixel off the band's
  // Host(x + offset) edge checked above; B3. FM4's tone-map bands are at offset 0.)
  c.target_offset[0] = raster_x.HostSigned(offset_x);
  c.target_offset[1] = raster_y.HostSigned(offset_y);
  std::copy(uv_map, uv_map + 4, c.uv_map);

  // Descriptors: the constants, the seven inputs, the two outputs.
  const DescriptorRange views = AllocateViews(10);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(&c, sizeof(c), at(0))) {
    HdrCoverageFailed("no room for the tone-map pass");
    return;
  }
  auto srv_2d = [&](const Textures::BoundTextureInfo& t, uint32_t i) {
    gfx::ViewDesc view;
    view.format = t.format;
    view.mapping = t.mapping;
    view.mip_levels = 1;
    device_.CreateShaderResourceView(t.resource, &view, at(i));
  };
  srv_2d(scene, 1);
  srv_2d(bloom, 2);
  {
    gfx::ViewDesc view;
    view.format = lut.format;
    view.dimension = gfx::ViewDimension::kTexture3D;
    view.mapping = lut.mapping;
    view.mip_levels = 1;
    device_.CreateShaderResourceView(lut.resource, &view, at(3));
  }
  srv_2d(exposure, 4);
  if (!HdrLinearTableView(at(5))) {
    HdrCoverageFailed("no room for the tone-map pass");
    return;
  }
  {
    gfx::ViewDesc view;
    view.format = target.draw_format;
    if (msaa) {
      view.dimension = gfx::ViewDimension::kTexture2DMS;
    } else {
      view.mip_levels = 1;
    }
    device_.CreateShaderResourceView(target.resource.get(), &view, at(6));
  }
  {
    // The flare's layer, or (no flare this frame) the scene again as a stand-in nothing reads.
    gfx::ViewDesc view;
    view.mip_levels = 1;
    if (flare) {
      view.format = Format::kR16G16B16A16Float;
      device_.CreateShaderResourceView(sun_flare_.layer.get(), &view, at(7));
    } else {
      srv_2d(scene, 7);
    }
  }
  gfx::ViewDesc uav;
  uav.format = Format::kR16G16B16A16Float;
  device_.CreateUnorderedAccessView(hdr_scene_.get(), &uav, at(8));
  uav.format = Format::kR10G10B10A2Unorm;
  device_.CreateUnorderedAccessView(hdr_reference_.get(), &uav, at(9));

  ForgetBoundState();  // a compute pipeline of its own
  if (flare) Transition(sun_flare_.layer.get(), sun_flare_.layer_state, kShaderRead);
  Transition(hdr_scene_.get(), hdr_scene_state_, gfx::ResourceState::kUnorderedAccess);
  Transition(hdr_reference_.get(), hdr_reference_state_, gfx::ResourceState::kUnorderedAccess);
  Transition(target.resource.get(), target.state, gfx::ResourceState::kNonPixelShaderResource);
  list_->SetComputeRootSignature(pass.root_signature.get());
  list_->SetPipelineState(pass.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch(uint32_t(c.rect[2] - c.rect[0] + 7) / 8, uint32_t(c.rect[3] - c.rect[1] + 7) / 8, 1);
  Transition(hdr_scene_.get(), hdr_scene_state_, kShaderRead);
  Transition(hdr_reference_.get(), hdr_reference_state_, kShaderRead);
  Transition(target.resource.get(), target.state, gfx::ResourceState::kRenderTarget);
  // Test aid: the composite cleared to the marker (the 2D draws then go over the marker alone).
  if (hdr_debug_marker_) {
    const gfx::Rect rect = {c.rect[0] + c.target_offset[0], c.rect[1] + c.target_offset[1],
                            c.rect[2] + c.target_offset[0], c.rect[3] + c.target_offset[1]};
    list_->ClearRenderTargetView(target.draw_view, kHdrMarker, 1, &rect);
  }
  // From here on the 2D layer over this rectangle: its coverage, from the target's shadow (HDR's
  // composition only; frame generation's HUD-less copy reads `reference` alone).
  if (hdr_.enabled && !StartHdrCoverage(target, c.rect, c.target_offset)) {
    HdrCoverageFailed("no coverage shadow");
  }
  // Frame generation (framegen_passes.cpp): the screen's mapping to the scene, for its depth and
  // motion vectors in the screen's orientation.
  if (framegen_) {
    FrameGenMapping& m = framegen_mapping_;
    m.valid = true;
    std::copy(uv_map, uv_map + 4, m.uv_map);
    m.composite_size[0] = float(width);
    m.composite_size[1] = float(height);
    m.scene_size[0] = float(scene.width);
    m.scene_size[1] = float(scene.height);
  }

  if (hdr_tonemaps_++ == 0) {
    hdr_rect_ = {c.rect[0], c.rect[1], c.rect[2], c.rect[3]};
  } else {
    hdr_rect_ = {std::min(hdr_rect_[0], c.rect[0]), std::min(hdr_rect_[1], c.rect[1]),
                 std::max(hdr_rect_[2], c.rect[2]), std::max(hdr_rect_[3], c.rect[3])};
  }
  if (hdr_logged_ < 4) {
    ++hdr_logged_;
    REXLOG_INFO("[hdr] tone-map draw {} (ps {:016X}): guest rows {}-{} at {}x{}; the game's "
                "curve A {:.3f} B {:.3f}, white {:.3f}; knee {:.2f} at e x {:.3f} (display {:.3f}, "
                "slope {:.3f}), peak {:.2f}x paper white",
                input.index, shader.pixel_shader, y0, y1, raster_x.ToString(), raster_y.ToString(), a, b, w, hdr_.knee,
                knee_ex, c.curve[1], c.curve[2], c.curve[3]);
  }
}

void Executor::NoteToneMapInputs(const DrawInput& input, const DxbcShader& vs,
                                 const ToneMapShader& shader, const Edram::RenderTarget& target) {
  const RegisterFile& regs = *input.regs;
  ToneMapInputs t;
  if (!textures_.BoundTexture(0, &t.scene) || !textures_.BoundTexture(17, &t.exposure)) return;
  const auto& bindings = vs.vertex_bindings();
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* data =
      bindings.empty() ? nullptr
                       : FindBytes(input, ir::MemoryKind::kVertexBuffer, bindings[0].fetch_constant, &ref);
  if (!ToneMapUvMap(regs, vs, data, ref ? ref->length : 0, target.raster_x, target.raster_y,
                    t.uv_map)) {
    return;
  }
  auto vs_c = [&regs](uint32_t i, float out[4]) {
    std::memcpy(out, &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + 4 * i], 16);
  };
  auto ps = [&regs](uint32_t i, float out[4]) {
    std::memcpy(out, &regs.values[XE_GPU_REG_SHADER_CONSTANT_256_X + 4 * i], 16);
  };
  vs_c(2, t.vs_c2);
  vs_c(3, t.vs_c3);
  vs_c(4, t.vs_c4);
  vs_c(5, t.vs_c5);
  vs_c(6, t.vs_c6);
  vs_c(255, t.vs_c255);
  ps(shader.hable_ab, t.hable_ab);
  ps(shader.hable_c, t.hable_c);
  // The scene fetch's exponent adjustment (fetch constant dword 3, bits 13-18, signed).
  const uint32_t dword3 = regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 3];
  t.scene_adjust = std::ldexp(1.0f, int32_t(dword3 << (32 - 19)) >> (32 - 6));
  draw_util::Scissor scissor;
  draw_util::GetScissor(regs, scissor);
  int32_t offset_x = 0, offset_y = 0;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    const auto offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    offset_x = offset.window_x_offset;
    offset_y = offset.window_y_offset;
  }
  t.rect[0] = int32_t(scissor.offset[0]) - offset_x;
  t.rect[1] = int32_t(scissor.offset[1]) - offset_y;
  t.rect[2] = int32_t(scissor.offset[0] + scissor.extent[0]) - offset_x;
  t.rect[3] = int32_t(scissor.offset[1] + scissor.extent[1]) - offset_y;
  t.draw = input.index;
  t.pixel_shader = shader.pixel_shader;
  t.valid = true;
  tonemap_inputs_ = t;
}

bool Executor::ComposeHdr(const Textures::BoundTextureInfo& in, Textures::BoundTextureInfo* out) {
  // The frame's last 2D layer ends here.
  EndHdrCoverage();
  const uint32_t tonemaps = std::exchange(hdr_tonemaps_, 0);
  sun_flare_.written = false;  // the next frame's flare
  const bool cover_failed = std::exchange(hdr_cover_failed_, false);
  const bool lost = tonemaps && cover_failed;
  ++hdr_composed_;
  if (lost) ++hdr_cover_lost_frames_;
  // The log: when frames turn SDR for it (with the reason) and when they are HDR again.
  if (lost != hdr_cover_was_lost_ && tonemaps && hdr_cover_lost_logged_ < 64) {
    ++hdr_cover_lost_logged_;
    if (lost) {
      REXLOG_INFO("[hdr] from frame {} on: shown in SDR - {}; the 2D layer's coverage is not known",
                  hdr_composed_, hdr_cover_lost_reason_);
    } else {
      REXLOG_INFO("[hdr] from frame {} on: HDR again", hdr_composed_);
    }
  }
  if (tonemaps) hdr_cover_was_lost_ = lost;
  if (!in.resource) return false;
  if (!PrepareHdrPass(hdr_compose_pass_, "compose pass", FM4_OWN_SHADER(hdr_compose_cs), 5, 1)) {
    return false;
  }
  const gfx::TextureDesc source = device_.TextureDescOf(in.resource);
  const uint32_t width = source.width, height = source.height;
  PresentPass& pass = hdr_compose_;
  constexpr Format kFormat = Format::kR16G16B16A16Float;
  if (pass.texture) {
    const gfx::TextureDesc current = device_.TextureDescOf(pass.texture.get());
    if (current.width != width || current.height != height) releases_.push_back(std::move(pass.texture));
  }
  if (!pass.texture) {
    gfx::TextureDesc desc;
    desc.format = kFormat;
    desc.width = width;
    desc.height = height;
    desc.usage = gfx::kTextureShaderWrite;
    pass.state = kShaderRead;
    pass.texture = device_.CreateTexture(desc, pass.state);
    if (!pass.texture) {
      pass.failed = true;
      REXLOG_WARN("[hdr] compose pass unavailable: texture");
      return false;
    }
  }
  if (!ReserveRoom(64 << 10, 8) || !BeginList()) return false;
  // Without this frame's tone-map passes (2D screens), their textures, or the 2D layer's coverage,
  // the frontbuffer alone.
  ComposeConstants c = {};
  const bool scene = tonemaps && !cover_failed && hdr_scene_ && hdr_reference_ && hdr_coverage_;
  if (scene) {
    const gfx::TextureDesc targets = device_.TextureDescOf(hdr_scene_.get());
    c.rect[0] = hdr_rect_[0];
    c.rect[1] = hdr_rect_[1];
    c.rect[2] = std::min(hdr_rect_[2], int32_t(std::min<uint32_t>(targets.width, width)));
    c.rect[3] = std::min(hdr_rect_[3], int32_t(std::min<uint32_t>(targets.height, height)));
  }
  const DescriptorRange views = AllocateViews(7);
  auto at = [&](uint32_t i) { return gfx::CpuDescriptor{views.cpu.ptr + uint64_t(i) * view_size_}; };
  if (!HdrConstants(&c, sizeof(c), at(0))) return false;
  gfx::ViewDesc view;
  view.mip_levels = 1;
  view.format = in.format;
  view.mapping = in.mapping;  // the frontbuffer's channel order
  device_.CreateShaderResourceView(in.resource, &view, at(1));
  // Without tone-map textures yet, the frontbuffer stands in (the shader reads none of them then).
  view.format = scene ? Format::kR16G16B16A16Float : in.format;
  view.mapping = gfx::kDefaultMapping;
  device_.CreateShaderResourceView(scene ? hdr_scene_.get() : in.resource, &view, at(2));
  view.format = scene ? Format::kR10G10B10A2Unorm : in.format;
  device_.CreateShaderResourceView(scene ? hdr_reference_.get() : in.resource, &view, at(3));
  if (!HdrLinearTableView(at(4))) return false;
  view.format = scene ? Format::kR8Unorm : in.format;
  device_.CreateShaderResourceView(scene ? hdr_coverage_.get() : in.resource, &view, at(5));
  gfx::ViewDesc uav;
  uav.format = kFormat;
  device_.CreateUnorderedAccessView(pass.texture.get(), &uav, at(6));
  ForgetBoundState();
  Transition(pass.texture.get(), pass.state, gfx::ResourceState::kUnorderedAccess);
  list_->SetComputeRootSignature(hdr_compose_pass_.root_signature.get());
  list_->SetPipelineState(hdr_compose_pass_.pipeline.get());
  list_->SetComputeRootDescriptorTable(0, views.gpu);
  list_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  Transition(pass.texture.get(), pass.state, kShaderRead);
  *out = in;
  out->resource = pass.texture.get();
  out->format = kFormat;
  out->mapping = gfx::kDefaultMapping;
  return true;
}

bool Executor::EncodeHdr(const Textures::BoundTextureInfo& in, Textures::BoundTextureInfo* out,
                         bool hudless) {
  if (!in.resource) return false;
  const float constants[4] = {hdr_.paper_white_nits, hdr_.peak_nits, 0.0f, 0.0f};
  uint32_t words[4];
  std::memcpy(words, constants, sizeof(words));
  // The presenter copies the signal as it is: only in its 10-bit format (RunPresentPass falls back
  // to 16-bit float where shaders cannot store a format).
  return RunPresentPass(hudless ? hdr_encode_hudless_ : hdr_encode_, "HDR10 encode",
                        FM4_OWN_SHADER(hdr_encode_cs), words, 4, in, out,
                        Format::kR10G10B10A2Unorm) &&
         out->format == Format::kR10G10B10A2Unorm;
}

}  // namespace renderer::exec
