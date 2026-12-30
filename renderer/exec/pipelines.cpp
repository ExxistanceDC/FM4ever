#include "exec/pipelines.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <xxhash.h>

#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/thread.h>
#include <rex/ui/graphics_provider.h>

#include "exec/d3d12_codes.h"  // D3D12's state numbers, the pipeline key's codes (pipeline_key.h)
#if !defined(_WIN32)
#include "app/win32_shim.h"  // SetThreadDescription (fm4\src\app)
#endif
#include "exec/pipeline_guard.h"
#include "exec/pipeline_store.h"
#include "exec/draw_transforms.h"

namespace renderer::exec {

// The D3D12 names of the canonical codes and casts (exec\d3d12_codes.h).
using d3d12::Native;
using d3d12::ToGfx;

namespace {

using namespace rex::graphics;
using Modification = DxbcShaderTranslator::Modification;
using Clock = std::chrono::steady_clock;

// Xenos blend factors (0-16) to D3D12, for color and for alpha (color factors used for alpha
// become their alpha versions, as in the SDK backend).
constexpr D3D12_BLEND kBlendColor[32] = {
    D3D12_BLEND_ZERO,           D3D12_BLEND_ONE,           D3D12_BLEND_ZERO,
    D3D12_BLEND_ZERO,           D3D12_BLEND_SRC_COLOR,     D3D12_BLEND_INV_SRC_COLOR,
    D3D12_BLEND_SRC_ALPHA,      D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_COLOR,
    D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_DEST_ALPHA,    D3D12_BLEND_INV_DEST_ALPHA,
    D3D12_BLEND_BLEND_FACTOR,   D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_BLEND_FACTOR,
    D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_SRC_ALPHA_SAT,
    // 17-31: unknown, zero.
};
constexpr D3D12_BLEND kBlendAlpha[32] = {
    D3D12_BLEND_ZERO,           D3D12_BLEND_ONE,           D3D12_BLEND_ZERO,
    D3D12_BLEND_ZERO,           D3D12_BLEND_SRC_ALPHA,     D3D12_BLEND_INV_SRC_ALPHA,
    D3D12_BLEND_SRC_ALPHA,      D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_ALPHA,
    D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_DEST_ALPHA,    D3D12_BLEND_INV_DEST_ALPHA,
    D3D12_BLEND_BLEND_FACTOR,   D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_BLEND_FACTOR,
    D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_SRC_ALPHA_SAT,
};
constexpr D3D12_BLEND_OP kBlendOp[8] = {
    D3D12_BLEND_OP_ADD, D3D12_BLEND_OP_SUBTRACT,     D3D12_BLEND_OP_MIN, D3D12_BLEND_OP_MAX,
    D3D12_BLEND_OP_REV_SUBTRACT, D3D12_BLEND_OP_ADD, D3D12_BLEND_OP_ADD, D3D12_BLEND_OP_ADD,
};

D3D12_BLEND Factor(const D3D12_BLEND* map, xenos::BlendFactor f) {
  const D3D12_BLEND b = map[uint32_t(f) & 31];
  return b ? b : D3D12_BLEND_ZERO;
}

double Milliseconds(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

uint64_t ShaderKey(uint64_t hash, bool pixel) { return (hash & ~uint64_t(1)) | uint64_t(pixel); }

}  // namespace

gfx::Format ColorDrawFormat(xenos::ColorRenderTargetFormat format) {
  switch (xenos::GetStorageColorFormat(format)) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
      return gfx::Format::kR8G8B8A8Unorm;
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      return gfx::Format::kR16G16B16A16Unorm;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      return gfx::Format::kR10G10B10A2Unorm;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      return gfx::Format::kR16G16B16A16Float;
    case xenos::ColorRenderTargetFormat::k_16_16:
      return gfx::Format::kR16G16Snorm;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      return gfx::Format::kR16G16B16A16Snorm;
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      return gfx::Format::kR16G16Float;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      return gfx::Format::kR16G16B16A16Float;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return gfx::Format::kR32Float;
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      return gfx::Format::kR32G32Float;
    default:
      return gfx::Format::kUnknown;
  }
}

gfx::Format DepthFormat(xenos::DepthRenderTargetFormat format) {
  return format == xenos::DepthRenderTargetFormat::kD24FS8 ? gfx::Format::kD32FloatS8X24Uint
                                                           : gfx::Format::kD24UnormS8Uint;
}

Pipelines::Pipelines(gfx::Device& device, Ratio raster_x, Ratio raster_y)
    : device_(device),
      raster_x_(raster_x),
      raster_y_(raster_y),
      raster_scale_(std::max(raster_x, raster_y)),
      // Host render targets (no ROV), bindful resources, gamma render targets as UNORM16, 2x MSAA
      // supported, the raster scale (p / q per axis), read by the shaders from the system constants
      // (SDK patch 0184): a shader is then the same bytes at every raster, so a
      // raster new to the driver finds its shaders compiled (written into them as literals, a new
      // raster's 7,000 pipelines were built cold: a race froze for 6-15 s). The executor fills
      // SystemConstants::draw_resolution_scale / _inverse per draw (ScaleConstants).
      translator_(rex::ui::GraphicsProvider::GpuVendorID(device.vendor_id()), false, false, false,
                  true, raster_x.p, raster_y.p, false, raster_x.q, raster_y.q, true) {
  log_builds_ = FM4_TEST_ENV("FM4_DEBUG_PIPELINE_LOG") != nullptr;
  ConfigureTranslator(translator_);
}

bool ClipCorrectionInShaders() {
  static const bool off = FM4_TEST_ENV("FM4_DEBUG_NO_CLIP_CORRECTION") != nullptr;
  return !off;
}

void Pipelines::ConfigureTranslator(DxbcShaderTranslator& translator) {
  translator.set_clip_correction(ClipCorrectionInShaders());  // kRootClipCorrection
  translator.set_motion_vector_target(kMotionVectorTarget);
  // The translator's eye and shift lanes (the eye constants and the projected shadows' lookups of
  // motion interpolation's in-between images) stay unset; the delta lanes are the
  // real-wheel blur's copies, shaded turned.
  DxbcShaderTranslator::DeltaLanes turn_lanes;
  for (uint32_t i = 0; i < exec::kTurnLaneCount; ++i) {
    turn_lanes.constant[i] = exec::kTurnLanes[i].constant;
    turn_lanes.component[i] = exec::kTurnLanes[i].component;
  }
  translator.set_delta_lanes(turn_lanes);
}

Pipelines::~Pipelines() {
  {
    std::lock_guard lock(queue_mutex_);
    stop_ = true;
  }
  queue_wake_.notify_all();
  for (std::thread& worker : workers_) worker.join();
}

Pipelines::ShaderSlot* Pipelines::GetShader(const ShaderSource& source, bool pixel) {
  // The stage's last shader first (consecutive draws mostly share their shaders; a slot, once
  // made, stays where it is).
  LastShader& last = last_shader_[pixel ? 1 : 0];
  if (last.slot && last.hash == source.hash) return last.slot;
  LastShader& front = shader_front_[pixel ? 1 : 0][size_t((source.hash * 0x9E3779B97F4A7C15ull) >>
                                                         (64 - kShaderFrontBits))];
  if (front.slot && front.hash == source.hash) {
    last = front;
    return front.slot;
  }
  const uint64_t id = ShaderKey(source.hash, pixel);
  auto it = shaders_.find(id);
  ShaderSlot* slot = it != shaders_.end()
                         ? it->second.get()
                         : AddShader(source.hash, pixel, source.ucode, source.dwords, source.byte_order);
  last = {source.hash, slot};
  front = last;
  if (it == shaders_.end() && base_ && base_->by_shader.count(id)) {
    // A shader first seen at a draw (one the game patches into the draw itself): the listed keys
    // it completes with shaders known already.
    std::vector<Entry*> queued, later;
    QueueListed({id}, queued, later);
    stored_ += uint32_t(queued.size() + later.size());
    if (!queued.empty() || !later.empty()) Enqueue(queued, Clock::now(), true, later);
  }
  return slot;
}

Pipelines::ShaderSlot* Pipelines::AddShader(uint64_t hash, bool pixel, const uint32_t* ucode,
                                            uint32_t dwords, std::endian byte_order) {
  auto slot = std::make_unique<ShaderSlot>();
  slot->shader = std::make_unique<DxbcShader>(
      pixel ? xenos::ShaderType::kPixel : xenos::ShaderType::kVertex, hash, ucode, dwords,
      byte_order);
  slot->shader->AnalyzeUcode(disassembly_);
  ++shader_count_;
  return shaders_.insert_or_assign(ShaderKey(hash, pixel), std::move(slot)).first->second.get();
}

Shader::Translation* Pipelines::Translate(ShaderSlot& slot, uint64_t modification,
                                          DxbcShaderTranslator& translator) {
  std::lock_guard lock(slot.mutex);
  DxbcShader& shader = *slot.shader;
  Shader::Translation* translation = shader.GetOrCreateTranslation(modification);
  if (!translation->is_translated()) {
    counters_.translations.fetch_add(1, std::memory_order_relaxed);
    if (!translator.TranslateAnalyzedShader(*translation)) {
      counters_.translation_failures.fetch_add(1, std::memory_order_relaxed);
    }
    // FM4_DEBUG_DXBC_DIR=<dir>: every translation to <dir>\<hash>-<modification>.dxbc (debugging).
    if (const char* dir = FM4_TEST_ENV("FM4_DEBUG_DXBC_DIR"); dir && translation->is_valid()) {
      const auto& binary = translation->translated_binary();
      char name[64];
      std::snprintf(name, sizeof(name), "\\%016llX-%016llX.dxbc", (unsigned long long)shader.ucode_data_hash(),
                    (unsigned long long)modification);
      std::ofstream(std::string(dir) + name, std::ios::binary)
          .write(reinterpret_cast<const char*>(binary.data()), std::streamsize(binary.size()));
    }
  }
  return translation->is_valid() ? translation : nullptr;
}

gfx::PipelineLayout* Pipelines::GetRootSignature(const DxbcShader& vertex_shader,
                                                 const DxbcShader* pixel_shader) {
  const uint32_t textures_vertex = uint32_t(vertex_shader.GetTextureBindingsAfterTranslation().size());
  const uint32_t samplers_vertex = uint32_t(vertex_shader.GetSamplerBindingsAfterTranslation().size());
  const uint32_t textures_pixel =
      pixel_shader ? uint32_t(pixel_shader->GetTextureBindingsAfterTranslation().size()) : 0;
  const uint32_t samplers_pixel =
      pixel_shader ? uint32_t(pixel_shader->GetSamplerBindingsAfterTranslation().size()) : 0;
  const uint32_t key = textures_pixel | samplers_pixel << 8 | textures_vertex << 16 |
                       samplers_vertex << 24;
  std::lock_guard lock(shared_mutex_);
  if (auto it = root_signatures_.find(key); it != root_signatures_.end()) return it->second.get();

  using gfx::ShaderVisibility;
  gfx::LayoutParameter parameters[kRootBaseCount + 4] = {};
  auto cbv = [&](RootParameter p, DxbcShaderTranslator::CbufferRegister reg,
                 ShaderVisibility visibility) {
    parameters[p].type = gfx::LayoutParameterType::kConstantBuffer;
    parameters[p].shader_register = uint32_t(reg);
    parameters[p].visibility = visibility;
  };
  using Cb = DxbcShaderTranslator::CbufferRegister;
  cbv(kRootFetchConstants, Cb::kFetchConstants, ShaderVisibility::kAll);
  cbv(kRootFloatConstantsVertex, Cb::kFloatConstants, ShaderVisibility::kVertex);
  cbv(kRootFloatConstantsPixel, Cb::kFloatConstants, ShaderVisibility::kPixel);
  cbv(kRootSystemConstants, Cb::kSystemConstants, ShaderVisibility::kAll);
  cbv(kRootBoolLoopConstants, Cb::kBoolLoopConstants, ShaderVisibility::kAll);
  cbv(kRootClipCorrection, Cb::kClipCorrection, ShaderVisibility::kAll);  // and PS

  // Shared memory: t0 (SRV, space 0) and u0.
  const gfx::DescriptorRange shared_memory[2] = {
      {gfx::DescriptorRangeType::kSrv, 1,
       uint32_t(DxbcShaderTranslator::SRVMainRegister::kSharedMemory),
       uint32_t(DxbcShaderTranslator::SRVSpace::kMain), 0},
      {gfx::DescriptorRangeType::kUav, 1, uint32_t(DxbcShaderTranslator::UAVRegister::kSharedMemory),
       0, 1}};
  parameters[kRootSharedMemory].type = gfx::LayoutParameterType::kTable;
  parameters[kRootSharedMemory].range_count = 2;
  parameters[kRootSharedMemory].ranges = shared_memory;
  parameters[kRootSharedMemory].visibility = ShaderVisibility::kAll;

  // Per-stage textures (from t1) and samplers (from s0), in this order: pixel textures, pixel
  // samplers, vertex textures, vertex samplers (each only if used).
  gfx::DescriptorRange ranges[4] = {};
  uint32_t count = kRootBaseCount;
  auto table = [&](uint32_t descriptors, bool sampler, ShaderVisibility visibility) {
    if (!descriptors) return;
    gfx::DescriptorRange& range = ranges[count - kRootBaseCount];
    range.type = sampler ? gfx::DescriptorRangeType::kSampler : gfx::DescriptorRangeType::kSrv;
    range.count = descriptors;
    range.base_register =
        sampler ? 0 : uint32_t(DxbcShaderTranslator::SRVMainRegister::kBindfulTexturesStart);
    range.space = sampler ? 0 : uint32_t(DxbcShaderTranslator::SRVSpace::kMain);
    gfx::LayoutParameter& p = parameters[count++];
    p.type = gfx::LayoutParameterType::kTable;
    p.range_count = 1;
    p.ranges = &range;
    p.visibility = visibility;
  };
  table(textures_pixel, false, ShaderVisibility::kPixel);
  table(samplers_pixel, true, ShaderVisibility::kPixel);
  table(textures_vertex, false, ShaderVisibility::kVertex);
  table(samplers_vertex, true, ShaderVisibility::kVertex);

  gfx::PipelineLayoutDesc desc;
  desc.parameter_count = count;
  desc.parameters = parameters;
  gfx::Ref<gfx::PipelineLayout> signature = device_.CreatePipelineLayout(desc);
  if (!signature) return nullptr;
  counters_.root_signatures.fetch_add(1, std::memory_order_relaxed);
  return root_signatures_.emplace(key, std::move(signature)).first->second.get();
}
const std::vector<uint32_t>& Pipelines::GetGeometryShader(DxbcGeometryShaderKey key) {
  std::lock_guard lock(shared_mutex_);
  auto it = geometry_shaders_.find(key);
  if (it == geometry_shaders_.end()) {
    std::vector<uint32_t> shader;
    CreateDxbcGeometryShader(key, shader);
    it = geometry_shaders_.emplace(key, std::move(shader)).first;
  }
  return it->second;  // a node of the map: stays where it is
}

Pipelines::DrawPipeline Pipelines::Prepare(const ShaderSource& vertex_shader,
                                           const ShaderSource& pixel_shader, const RegisterFile& regs,
                                           bool motion, bool depth_stencil_read_only,
                                           bool motion_opaque, bool record) {
  return PrepareKey(vertex_shader, pixel_shader, regs, motion, depth_stencil_read_only, motion_opaque, record, false);
}

void Pipelines::PrepareAhead(const ShaderSource& vertex_shader, const ShaderSource& pixel_shader,
                             const RegisterFile& regs) {
  PrepareKey(vertex_shader, pixel_shader, regs, false, false, false, true, true);
}

Pipelines::DrawPipeline Pipelines::PrepareKey(const ShaderSource& vertex_shader,
                                              const ShaderSource& pixel_shader, const RegisterFile& regs,
                                              bool motion, bool depth_stencil_read_only,
                                              bool motion_opaque, bool record, bool ahead) {
  DrawPipeline out;
  const xenos::EdramMode edram_mode = regs.Get<reg::RB_MODECONTROL>().edram_mode;
  if (edram_mode == xenos::EdramMode::kCopy) {
    out.skipped = "resolve";
    return out;
  }
  if (!vertex_shader.dwords) {
    out.skipped = "no vertex shader";
    return out;
  }
  ShaderSlot* vs_slot = GetShader(vertex_shader, false);
  DxbcShader* vs = vs_slot->shader.get();

  // Pixel shader and rasterization (IssueDraw).
  const bool polygonal = draw_util::IsPrimitivePolygonal(regs);
  const bool rasterization = draw_util::IsRasterizationPotentiallyDone(regs, polygonal);
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  if (!surface_info.surface_pitch && rasterization) {
    out.skipped = "zero surface pitch";
    return out;
  }
  ShaderSlot* ps_slot = nullptr;
  DxbcShader* ps = nullptr;
  if (rasterization) {
    if (edram_mode == xenos::EdramMode::kColorDepth && pixel_shader.dwords) {
      ps_slot = GetShader(pixel_shader, true);
      ps = ps_slot->shader.get();
      if (!draw_util::IsPixelShaderNeededWithRasterization(*ps, regs)) {
        ps = nullptr;
        ps_slot = nullptr;
      }
    }
  } else if (!vs->memexport_eM_written()) {
    out.skipped = "no effect";
    return out;
  }

  // Host primitive topology (GetCurrentStateDescription with the primitive processor's host
  // primitive types): point, rectangle and quad lists go through a geometry shader - quads as
  // lines with adjacency, 4 vertices each. Tessellation comes later. Lines too: host
  // lines are 1 host pixel wide, the guest's are its width (PA_SU_LINE_CNTL) in guest pixels.
  if (regs.Get<reg::VGT_OUTPUT_PATH_CNTL>().path_select ==
      xenos::VGTOutputPath::kTessellationEnable) {
    out.skipped = "tessellation";
    return out;
  }
  const auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  D3D12_PRIMITIVE_TOPOLOGY_TYPE topology;
  DxbcGeometryShaderType geometry_shader_type = DxbcGeometryShaderType::kNone;
  switch (initiator.prim_type) {
    case xenos::PrimitiveType::kPointList:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      out.topology = gfx::PrimitiveTopology::kPointList;
      geometry_shader_type = DxbcGeometryShaderType::kPointList;
      break;
    case xenos::PrimitiveType::kLineList:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
      out.topology = gfx::PrimitiveTopology::kLineList;
      geometry_shader_type = DxbcGeometryShaderType::kLineList;
      break;
    case xenos::PrimitiveType::kLineStrip:
    case xenos::PrimitiveType::k2DLineStrip:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
      out.topology = gfx::PrimitiveTopology::kLineStrip;
      geometry_shader_type = DxbcGeometryShaderType::kLineList;
      break;
    case xenos::PrimitiveType::kLineLoop:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
      out.topology = gfx::PrimitiveTopology::kLineStrip;
      out.needs_index_conversion = true;
      geometry_shader_type = DxbcGeometryShaderType::kLineList;
      break;
    case xenos::PrimitiveType::kTriangleList:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      out.topology = gfx::PrimitiveTopology::kTriangleList;
      break;
    case xenos::PrimitiveType::kTriangleStrip:
    case xenos::PrimitiveType::k2DTriStrip:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      out.topology = gfx::PrimitiveTopology::kTriangleStrip;
      break;
    case xenos::PrimitiveType::kTriangleFan:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      out.topology = gfx::PrimitiveTopology::kTriangleList;
      out.needs_index_conversion = true;
      break;
    case xenos::PrimitiveType::kRectangleList:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      out.topology = gfx::PrimitiveTopology::kTriangleList;
      geometry_shader_type = DxbcGeometryShaderType::kRectangleList;
      break;
    case xenos::PrimitiveType::kQuadList:
      topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
      out.topology = gfx::PrimitiveTopology::kLineListAdj;
      geometry_shader_type = DxbcGeometryShaderType::kQuadList;
      break;
    default:
      out.skipped = "unsupported primitive type";
      return out;
  }
  // FM4_DEBUG_HOST_LINES (test aid): 1 = lines as host lines again, 1 host pixel wide;
  // 2 = lines not drawn (the frame without them, to measure what they add).
  static const int host_lines = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_HOST_LINES");
    return v ? std::atoi(v) : 0;
  }();
  if (host_lines && geometry_shader_type == DxbcGeometryShaderType::kLineList) {
    if (host_lines == 2) {
      out.skipped = "lines left out" FM4_TEST_NOTE(" (FM4_DEBUG_HOST_LINES=2)");
      return out;
    }
    geometry_shader_type = DxbcGeometryShaderType::kNone;
  }
  const bool point_list = initiator.prim_type == xenos::PrimitiveType::kPointList;

  // Shader modifications (GetCurrentVertex/PixelShaderModification, host render target path
  // without float24 depth conversion in the pixel shader).
  const auto depth_control = draw_util::GetNormalizedDepthControl(regs);
  const auto program_cntl = regs.Get<reg::SQ_PROGRAM_CNTL>();
  uint32_t param_gen_pos = UINT32_MAX;
  const uint32_t interpolator_mask =
      ps ? vs->writes_interpolators() &
               ps->GetInterpolatorInputMask(program_cntl, regs.Get<reg::SQ_CONTEXT_MISC>(),
                                            param_gen_pos)
         : 0;
  Modification vertex_modification(translator_.GetDefaultVertexShaderModification(
      vs->GetDynamicAddressableRegisterCount(program_cntl.vs_num_reg),
      Shader::HostVertexShaderType::kVertex));
  vertex_modification.vertex.interpolator_mask = interpolator_mask;
  const auto clip_cntl = regs.Get<reg::PA_CL_CLIP_CNTL>();
  const uint32_t user_clip_planes = clip_cntl.clip_disable ? 0 : clip_cntl.ucp_ena;
  vertex_modification.vertex.user_clip_plane_count = uint32_t(std::popcount(user_clip_planes));
  vertex_modification.vertex.user_clip_plane_cull =
      uint32_t(user_clip_planes && clip_cntl.ucp_cull_only_ena);
  vertex_modification.vertex.point_ps_ucp_mode = clip_cntl.ps_ucp_mode;
  vertex_modification.vertex.vertex_kill_and =
      uint32_t((vs->writes_point_size_edge_flag_kill_vertex() & 0b100) && !clip_cntl.vtx_kill_or);
  vertex_modification.vertex.output_point_size =
      uint32_t((vs->writes_point_size_edge_flag_kill_vertex() & 0b001) && point_list);
  Modification pixel_modification(0);
  if (ps) {
    pixel_modification = Modification(translator_.GetDefaultPixelShaderModification(
        ps->GetDynamicAddressableRegisterCount(program_cntl.ps_num_reg)));
    pixel_modification.pixel.interpolator_mask = interpolator_mask;
    pixel_modification.pixel.interpolators_centroid =
        interpolator_mask &
        ~xenos::GetInterpolatorSamplingPattern(surface_info.msaa_samples,
                                               regs.Get<reg::SQ_CONTEXT_MISC>().sc_sample_cntl,
                                               regs.Get<reg::SQ_INTERPOLATOR_CNTL>().sampling_pattern);
    if (param_gen_pos < xenos::kMaxInterpolators) {
      pixel_modification.pixel.param_gen_enable = 1;
      pixel_modification.pixel.param_gen_interpolator = param_gen_pos;
      pixel_modification.pixel.param_gen_point = uint32_t(point_list);
    }
    using DepthStencilMode = Modification::DepthStencilMode;
    pixel_modification.pixel.depth_stencil_mode =
        ps->implicit_early_z_write_allowed() &&
                (!ps->writes_color_target(0) ||
                 !draw_util::DoesCoverageDependOnAlpha(regs.Get<reg::RB_COLORCONTROL>()))
            ? DepthStencilMode::kEarlyHint
            : DepthStencilMode::kNoModifiers;
  }

  // Cylindrical wrapping of interpolated coordinates (SQ_WRAPPING_0/1): the Xenos
  // interpolates the flagged components across a triangle the short way round the wrap. FM4's
  // car body shaders set it for their sky map's azimuth u (SQ_WRAPPING_0 = 4: interpolator 0,
  // z), which jumps from 0.99 to -0.01 down the car's centre line; without it the triangles
  // there sweep the whole map. Triangles without another geometry shader only (none of the
  // game's wrapped draws is anything else). Two register reads when the registers are 0.
  // FM4_DEBUG_NO_WRAP=1 (test aid): the wrapping left out, as earlier.
  static const bool no_wrap = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_NO_WRAP");
    return v && std::atoi(v) != 0;
  }();
  uint32_t interpolator_wrap = 0;
  if (const uint32_t sq_wrapping_0 = regs[XE_GPU_REG_SQ_WRAPPING_0],
      sq_wrapping_1 = regs[XE_GPU_REG_SQ_WRAPPING_1];
      (sq_wrapping_0 | sq_wrapping_1) && interpolator_mask && !no_wrap &&
      topology == D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
      geometry_shader_type == DxbcGeometryShaderType::kNone) {
    interpolator_wrap =
        GetDxbcGeometryShaderInterpolatorWrap(sq_wrapping_0, sq_wrapping_1, interpolator_mask);
    if (interpolator_wrap) geometry_shader_type = DxbcGeometryShaderType::kTriangleWrap;
  }

  // Bound render targets (RenderTargetCache::Update): depth first, then color; a render target
  // whose EDRAM base another one already uses is dropped (lower color indices win over higher
  // ones and over depth).
  const uint32_t color_mask = ps ? draw_util::GetNormalizedColorMask(regs, ps->writes_color_targets()) : 0;
  out.normalized_color_mask = color_mask;
  out.normalized_depth_control = depth_control.value;
  if (rasterization) {
    if (depth_control.z_enable || depth_control.stencil_enable) {
      const auto depth_info = regs.Get<reg::RB_DEPTH_INFO>();
      out.bound_render_targets |= 1;
      out.render_target_formats[0] = uint32_t(depth_info.depth_format);
      out.render_target_edram_bases[0] = depth_info.depth_base;
    }
    for (uint32_t i = 0; i < 4; ++i) {
      if (!(color_mask & (0xFu << (4 * i)))) continue;
      const auto color_info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[i]);
      out.bound_render_targets |= 1u << (1 + i);
      out.render_target_formats[1 + i] = uint32_t(color_info.color_format);
      out.render_target_edram_bases[1 + i] = color_info.color_base;
    }
    for (uint32_t i = 1; i < 5; ++i) {
      if (!(out.bound_render_targets & (1u << i))) continue;
      for (uint32_t j = 0; j < 5; ++j) {
        if ((j == 0 || j > i) && (out.bound_render_targets & (1u << j)) &&
            out.render_target_edram_bases[j] == out.render_target_edram_bases[i]) {
          out.bound_render_targets &= ~(1u << j);
        }
      }
    }
  }
  out.vertex_shader = vs;
  out.pixel_shader = ps;

  // The pipeline's key: its state description in host terms (GetCurrentStateDescription), with
  // the shaders by hash and modification. Build turns it back into the description.
  using Key = PipelineKey;
  PipelineKey key;
  key.vertex_shader_hash = vs->ucode_data_hash();
  key.vertex_modification = vertex_modification.value;
  uint32_t raster = uint32_t(topology) << Key::kRasterTopologyShift;
  if (geometry_shader_type == DxbcGeometryShaderType::kLineList) {
    raster |= Key::kRasterLineGeometryShader;
  } else if (geometry_shader_type == DxbcGeometryShaderType::kTriangleWrap) {
    key.interpolator_wrap = interpolator_wrap;  // the geometry shader follows from it
  } else {
    raster |= uint32_t(geometry_shader_type) << Key::kRasterGeometryShaderShift;
  }
  if (ps) {
    key.pixel_shader_hash = ps->ucode_data_hash();
    key.pixel_modification = pixel_modification.value;
    raster |= Key::kRasterPixelShader;
  }
  const auto mode_cntl = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  if (mode_cntl.multi_prim_ib_ena && initiator.source_select == xenos::SourceSelect::kDMA) {
    raster |= uint32_t(initiator.index_size == xenos::IndexFormat::kInt32
                           ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF
                           : D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF)
              << Key::kRasterStripCutShift;
  }

  // Rasterizer.
  bool cull_front = false, cull_back = false;
  D3D12_CULL_MODE cull_mode = D3D12_CULL_MODE_NONE;
  if (polygonal) {
    if (mode_cntl.face == 0) raster |= Key::kRasterFrontCounterClockwise;
    cull_front = mode_cntl.cull_front != 0;
    cull_back = mode_cntl.cull_back != 0;
    cull_mode = cull_front ? D3D12_CULL_MODE_FRONT
                : cull_back ? D3D12_CULL_MODE_BACK
                            : D3D12_CULL_MODE_NONE;
    if (mode_cntl.poly_mode == xenos::PolygonModeEnable::kDualMode &&
        ((!cull_front && mode_cntl.polymode_front_ptype != xenos::PolygonType::kTriangles) ||
         (!cull_back && mode_cntl.polymode_back_ptype != xenos::PolygonType::kTriangles))) {
      raster |= Key::kRasterWireframe;
    }
  }
  raster |= uint32_t(cull_mode) << Key::kRasterCullShift;
  float polygon_offset, polygon_offset_scale;
  draw_util::GetPreferredFacePolygonOffset(regs, polygonal, polygon_offset_scale, polygon_offset);
  key.depth_bias = draw_util::GetD3D10IntegerPolygonOffset(
      regs.Get<reg::RB_DEPTH_INFO>().depth_format, polygon_offset);
  // Per guest pixel of slope; Build multiplies it by the raster scale (a guest pixel spans
  // raster_scale_ host pixels; the SDK's D3D12PipelineCache does the same). -0 is stored as +0.
  float slope_scaled_depth_bias = polygon_offset_scale * xenos::kPolygonOffsetScaleSubpixelUnit;
  if (slope_scaled_depth_bias == 0.0f) slope_scaled_depth_bias = 0.0f;
  key.slope_scaled_depth_bias = std::bit_cast<uint32_t>(slope_scaled_depth_bias);
  if (!clip_cntl.clip_disable) raster |= Key::kRasterDepthClip;

  // Depth / stencil.
  uint32_t depth_stencil = 0;
  bool depth_used = false;
  if (out.bound_render_targets & 1) {
    if (depth_control.z_enable) {
      if (depth_control.zfunc != xenos::CompareFunction::kAlways || depth_control.z_write_enable) {
        depth_stencil |= Key::kDepthEnable;
        if (depth_control.z_write_enable) depth_stencil |= Key::kDepthWrite;
        depth_stencil |= (uint32_t(D3D12_COMPARISON_FUNC_NEVER) + uint32_t(depth_control.zfunc))
                         << Key::kDepthFuncShift;
      }
    }
    if (depth_control.stencil_enable) {
      const bool backface = polygonal && depth_control.backface_enable;
      const auto ref_mask = regs.Get<reg::RB_STENCILREFMASK>(
          backface && cull_front ? XE_GPU_REG_RB_STENCILREFMASK_BF : XE_GPU_REG_RB_STENCILREFMASK);
      depth_stencil |= Key::kStencilEnable |
                       uint32_t(ref_mask.stencilmask & 0xFF) << Key::kStencilReadMaskShift |
                       uint32_t(ref_mask.stencilwritemask & 0xFF) << Key::kStencilWriteMaskShift;
      auto face = [](xenos::StencilOp fail, xenos::StencilOp depth_fail, xenos::StencilOp pass,
                     xenos::CompareFunction func) {
        auto op = [](xenos::StencilOp o) { return uint32_t(D3D12_STENCIL_OP_KEEP) + uint32_t(o); };
        return op(fail) << Key::kStencilOpFailShift | op(depth_fail) << Key::kStencilOpDepthFailShift |
               op(pass) << Key::kStencilOpPassShift |
               (uint32_t(D3D12_COMPARISON_FUNC_NEVER) + uint32_t(func)) << Key::kStencilFuncShift;
      };
      const uint32_t front = face(depth_control.stencilfail, depth_control.stencilzfail,
                                  depth_control.stencilzpass, depth_control.stencilfunc);
      const uint32_t back = backface ? face(depth_control.stencilfail_bf, depth_control.stencilzfail_bf,
                                            depth_control.stencilzpass_bf, depth_control.stencilfunc_bf)
                                     : front;
      key.stencil_ops = front | back << Key::kStencilBackShift;
    }
    // A read-only variant (the HDR output's coverage draws): the same tests, no writes.
    if (depth_stencil_read_only) {
      depth_stencil &= ~(Key::kDepthWrite | (0xFFu << Key::kStencilWriteMaskShift));
    }
    depth_used = (depth_stencil & (Key::kDepthEnable | Key::kStencilEnable)) != 0;
    out.writes_depth_stencil =
        (depth_stencil & Key::kDepthWrite) != 0 ||
        ((depth_stencil & Key::kStencilEnable) != 0 &&
         Key::Field(depth_stencil, Key::kStencilWriteMaskShift, 8) != 0);
    if (depth_used) {
      raster |= (DepthFormat(xenos::DepthRenderTargetFormat(out.render_target_formats[0])) ==
                         gfx::Format::kD32FloatS8X24Uint
                     ? Key::kDsvD32S8
                     : Key::kDsvD24S8)
                << Key::kRasterDsvShift;
    }
  }

  // Render targets and blending.
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(out.bound_render_targets & (1u << (1 + i)))) continue;
    const gfx::Format format =
        ColorDrawFormat(xenos::ColorRenderTargetFormat(out.render_target_formats[1 + i]));
    if (format == gfx::Format::kUnknown) {
      out.skipped = "unsupported render target format";
      return out;
    }
    PipelineKey::Target& target = key.targets[i];
    target.format = uint8_t(format);
    target.write_mask = uint8_t((color_mask >> (4 * i)) & 0xF);
    if (!target.write_mask) continue;
    const auto control = regs.Get<reg::RB_BLENDCONTROL>(reg::RB_BLENDCONTROL::rt_register_indices[i]);
    target.src = uint8_t(Factor(kBlendColor, control.color_srcblend));
    target.dest = uint8_t(Factor(kBlendColor, control.color_destblend));
    target.op = uint8_t(kBlendOp[uint32_t(control.color_comb_fcn) & 7]);
    target.src_alpha = uint8_t(Factor(kBlendAlpha, control.alpha_srcblend));
    target.dest_alpha = uint8_t(Factor(kBlendAlpha, control.alpha_destblend));
    target.op_alpha = uint8_t(kBlendOp[uint32_t(control.alpha_comb_fcn) & 7]);
  }

  // Temporal upscaling: the motion vector variant, for a draw writing colour 0 without
  // a geometry shader (or with the wrapping one, which passes the clip positions through: the car
  // bodies) and with the target free - both shaders' modification bits and the
  // R16G16_FLOAT target. Opaque draws write their vectors; alpha-blended ones (source alpha or
  // premultiplied over: most of FM4's scene, opaque where alpha is 1) blend them by the shader's
  // "covers" alpha (DxbcShaderTranslator::set_motion_vector_target); other blending (additive
  // light, multiplied decals) keeps the vectors under it - unless `motion_opaque` (the real-wheel
  // blur's layer copies, whose colour sums squares: their vectors written as an opaque draw's).
  const PipelineKey::Target& color0 = key.targets[0];
  const bool opaque = motion_opaque || (color0.src == D3D12_BLEND_ONE &&
                                        color0.dest == D3D12_BLEND_ZERO &&
                                        color0.op == D3D12_BLEND_OP_ADD);
  const bool over = (color0.src == D3D12_BLEND_SRC_ALPHA || color0.src == D3D12_BLEND_ONE) &&
                    color0.dest == D3D12_BLEND_INV_SRC_ALPHA && color0.op == D3D12_BLEND_OP_ADD;
  if (motion && ps && ClipCorrectionInShaders() &&
      (geometry_shader_type == DxbcGeometryShaderType::kNone ||
       geometry_shader_type == DxbcGeometryShaderType::kTriangleWrap) &&
      ps->writes_color_target(0) &&
      !ps->writes_color_target(kMotionVectorTarget) && (color0.write_mask & 0b0111) &&
      (opaque || over) && !key.targets[kMotionVectorTarget].format) {
    vertex_modification.vertex.motion_vectors = 1;
    pixel_modification.pixel.motion_vectors = 1;
    key.vertex_modification = vertex_modification.value;
    key.pixel_modification = pixel_modification.value;
    PipelineKey::Target& t = key.targets[kMotionVectorTarget];
    t.format = uint8_t(DXGI_FORMAT_R16G16_FLOAT);
    t.write_mask = 0b0011;
    t.src = uint8_t(opaque ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA);
    t.dest = uint8_t(opaque ? D3D12_BLEND_ZERO : D3D12_BLEND_INV_SRC_ALPHA);
    t.src_alpha = uint8_t(D3D12_BLEND_ONE);
    t.dest_alpha = uint8_t(D3D12_BLEND_ZERO);
    t.op = t.op_alpha = uint8_t(D3D12_BLEND_OP_ADD);
    out.motion = true;
  }

  // Samples (1 when nothing is bound, as Direct3D 12 requires).
  out.msaa_samples = 1u << uint32_t(surface_info.msaa_samples);
  if (!(out.bound_render_targets & ~1u) && !depth_used) out.msaa_samples = 1;
  raster |= uint32_t(std::countr_zero(out.msaa_samples)) << Key::kRasterSamplesLog2Shift;
  if (!rasterization) depth_stencil &= ~(Key::kDepthEnable | Key::kStencilEnable);
  key.raster = raster;
  key.depth_stencil = depth_stencil;

  // The pipeline: ready, or built now - by this thread, or by the worker already building it.
  // The last draw's entry first (an entry, once made, stays where it is).
  Entry* entry = last_entry_ && last_entry_->key == key ? last_entry_ : nullptr;
  if (!entry) {
    if (auto it = pipelines_.find(key); it != pipelines_.end()) entry = it->second.get();
  }
  if (ahead) {
    out.skipped = "prepared ahead";
    if (entry || (guard_ && guard_->Crashed(key))) return out;  // built, queued, or left to its draw
    auto created = std::make_unique<Entry>();
    created->key = key;
    created->vs = vs_slot;
    created->ps = ps_slot;
    created->record_on_use = store_ != nullptr;
    entry = pipelines_.emplace(key, std::move(created)).first->second.get();
    ++stored_;
    Enqueue({entry}, Clock::now());
    return out;
  }
  if (entry) {
    uint8_t status = entry->status.load(std::memory_order_acquire);
    if (status == kQueued &&
        entry->status.compare_exchange_strong(status, kBuilding, std::memory_order_acquire)) {
      // A stored key the workers have not reached yet.
      const Clock::time_point start = Clock::now();
      const bool built = Build(*entry, translator_);
      const double ms = Milliseconds(Clock::now() - start);
      built_stored_.fetch_add(1, std::memory_order_relaxed);
      built_ms_ += ms;
      built_worst_ms_ = std::max(built_worst_ms_, ms);
      Finish(*entry, built);
      if (log_builds_ || logged_stored_builds_ < 20) {
        ++logged_stored_builds_;
        REXLOG_INFO("[pipelines] stored pipeline built on the draw thread (the workers had not "
                    "reached it) in {:.2f} ms: vs {:016X} ps {:016X}",
                    ms, key.vertex_shader_hash, key.pixel_shader_hash);
      }
    } else if (status == kBuilding) {
      // A worker is building it: at most the rest of one build.
      const Clock::time_point start = Clock::now();
      SetWorkersWaitedFor(true);
      while ((status = entry->status.load(std::memory_order_acquire)) == kBuilding) {
        entry->status.wait(kBuilding, std::memory_order_acquire);
      }
      SetWorkersWaitedFor(false);
      ++waits_;
      wait_ms_ += Milliseconds(Clock::now() - start);
    }
  } else {
    auto created = std::make_unique<Entry>();
    created->key = key;
    created->vs = vs_slot;
    created->ps = ps_slot;
    created->status.store(kBuilding, std::memory_order_relaxed);
    entry = pipelines_.emplace(key, std::move(created)).first->second.get();
    const Clock::time_point start = Clock::now();
    const bool built = Build(*entry, translator_);
    const double ms = Milliseconds(Clock::now() - start);
    ++built_new_;
    built_ms_ += ms;
    built_worst_ms_ = std::max(built_worst_ms_, ms);
    Finish(*entry, built);
    if (built && guard_ && guard_->Cleared(key)) {
      // A key on the crash list (left out of the precompile) built for its draw.
      REXLOG_INFO("[pipelines] crash guard: vs {:016X} ps {:016X} built for a draw in {:.2f} ms; "
                  "off the crash list, precompiled again from the next start",
                  key.vertex_shader_hash, key.pixel_shader_hash, ms);
    }
    if (built && store_ && record) {
      // Shaders before the key: a key is only useful with its microcode.
      store_->AddShader(vs->ucode_data_hash(), 0, vs->ucode_data().data(),
                        uint32_t(vs->ucode_dword_count()));
      if (ps) {
        store_->AddShader(ps->ucode_data_hash(), 1, ps->ucode_data().data(),
                          uint32_t(ps->ucode_dword_count()));
      }
      store_->AddKey(key);
    }
    if (log_builds_) {
      REXLOG_INFO("[pipelines] new pipeline built on the draw thread in {:.2f} ms: vs {:016X} ps "
                  "{:016X}",
                  ms, key.vertex_shader_hash, key.pixel_shader_hash);
    }
  }
  last_entry_ = entry;
  if (entry->status.load(std::memory_order_acquire) != kReady) {
    out.skipped = entry->failure ? entry->failure : "pipeline creation failed";
    return out;
  }
  if (entry->record_on_use) RecordUse(*entry);
  out.pipeline = entry->state.get();
  out.root_signature = entry->root_signature;
  out.vertex_translation = entry->vertex_translation;
  out.pixel_translation = entry->pixel_translation;
  return out;
}

bool Pipelines::GetStages(const Entry& entry, DxbcShaderTranslator& translator, Stages& stages) {
  using Key = PipelineKey;
  const PipelineKey& key = entry.key;
  // Translation, then the root signature (it depends on the bindings found by translation).
  stages.vertex = Translate(*entry.vs, key.vertex_modification, translator);
  stages.pixel = entry.ps ? Translate(*entry.ps, key.pixel_modification, translator) : nullptr;
  if (!stages.vertex || (entry.ps && !stages.pixel)) {
    stages.failure = "translation failed";
    return false;
  }
  stages.root_signature =
      GetRootSignature(*entry.vs->shader, entry.ps ? entry.ps->shader.get() : nullptr);
  if (!stages.root_signature) {
    stages.failure = "root signature failed";
    return false;
  }
  const uint32_t raster = key.raster;
  DxbcGeometryShaderType geometry_shader_type =
      (raster & Key::kRasterLineGeometryShader)
          ? DxbcGeometryShaderType::kLineList
          : DxbcGeometryShaderType(Key::Field(raster, Key::kRasterGeometryShaderShift, 2));
  if (geometry_shader_type == DxbcGeometryShaderType::kNone && key.interpolator_wrap) {
    geometry_shader_type = DxbcGeometryShaderType::kTriangleWrap;
  }
  DxbcGeometryShaderKey geometry_shader_key;
  if (GetDxbcGeometryShaderKey(geometry_shader_type, Modification(key.vertex_modification),
                               Modification(key.pixel_modification), geometry_shader_key,
                               key.interpolator_wrap)) {
    stages.geometry = &GetGeometryShader(geometry_shader_key);
  }
  return true;
}

uint32_t Pipelines::UnitIds(const Stages& stages, uint64_t (&ids)[3]) {
  // A stage's bytes, seeded with its root signature (one object per binding layout, kept for the
  // object's life) and the stage.
  const uint64_t root = uint64_t(reinterpret_cast<uintptr_t>(stages.root_signature));
  uint32_t count = 0;
  auto add = [&](const void* data, size_t size, uint64_t stage) {
    ids[count++] = XXH3_64bits_withSeed(data, size, root * 4 + stage);
  };
  const auto& vs = stages.vertex->translated_binary();
  add(vs.data(), vs.size(), 0);
  if (stages.pixel) {
    const auto& ps = stages.pixel->translated_binary();
    add(ps.data(), ps.size(), 1);
  }
  if (stages.geometry) {
    add(stages.geometry->data(), stages.geometry->size() * sizeof(uint32_t), 2);
  }
  return count;
}

int Pipelines::CheckUnits(Entry& entry, DxbcShaderTranslator& translator, uint32_t stage) {
  Stages stages;
  if (!GetStages(entry, translator, stages)) return -1;  // Build fails it and says why
  uint64_t ids[3];
  const uint32_t count = UnitIds(stages, ids);
  std::lock_guard lock(units_mutex_);
  uint32_t fresh = 0;
  for (uint32_t i = 0; i < count; ++i) fresh += units_.count(ids[i]) ? 0 : 1;
  // Stage 0 builds a key whose every stage is new (as SCSKiller's planner pairs them: about one
  // pipeline per vertex or pixel shader unit instead of one per pairing); stage 1, any that still
  // brings one.
  if (fresh == 0) return 2;
  if (stage == 0 && fresh < count) return 1;
  for (uint32_t i = 0; i < count; ++i) units_.insert(ids[i]);
  entry.brings_units.store(true, std::memory_order_relaxed);
  return -1;
}

// vulkan\driver_cache.h: the group of the game's pipelines (its file keeps the 1x1 raster's name).
static constexpr uint32_t kAllRastersCacheGroup = (1u << 8) | 1u;

bool Pipelines::Build(Entry& entry, DxbcShaderTranslator& translator) {
  using Key = PipelineKey;
  const PipelineKey& key = entry.key;
  // In flight until this returns: a build the driver never returns from is on the
  // crash list at the next start, and left out of its precompile.
  const PipelineGuard::Scope guarded(guard_, key, entry.from_store);
  Stages stages;
  const bool staged = GetStages(entry, translator, stages);
  entry.vertex_translation = stages.vertex;
  entry.pixel_translation = stages.pixel;
  entry.root_signature = stages.root_signature;
  if (!staged) {
    entry.failure = stages.failure;
    return false;
  }
  // Its units, for the workers' order (a worker's CheckUnits may have claimed them already).
  {
    uint64_t ids[3];
    const uint32_t count = UnitIds(stages, ids);
    std::lock_guard lock(units_mutex_);
    for (uint32_t i = 0; i < count; ++i) {
      if (units_.insert(ids[i]).second) entry.brings_units.store(true, std::memory_order_relaxed);
    }
  }

  // The description (CreateD3D12Pipeline), from the key alone.
  gfx::GraphicsPipelineDesc desc;
  desc.layout = entry.root_signature;
  desc.vs = {entry.vertex_translation->translated_binary().data(),
             entry.vertex_translation->translated_binary().size()};
  if (entry.pixel_translation) {
    desc.ps = {entry.pixel_translation->translated_binary().data(),
               entry.pixel_translation->translated_binary().size()};
  }
  const uint32_t raster = key.raster;
  desc.topology = gfx::TopologyType(Key::Field(raster, Key::kRasterTopologyShift, 2));
  if (stages.geometry) {
    desc.gs = {stages.geometry->data(), stages.geometry->size() * sizeof(uint32_t)};
    desc.interpolator_wrap = key.interpolator_wrap;
  }
  desc.debug_ids[0] = key.vertex_shader_hash;
  desc.debug_ids[1] = key.vertex_modification;
  desc.debug_ids[2] = key.pixel_shader_hash;
  desc.debug_ids[3] = key.pixel_modification;
  desc.strip_cut = Key::Field(raster, Key::kRasterStripCutShift, 2);
  gfx::RasterizerDesc& rs = desc.rasterizer;
  rs.fill = (raster & Key::kRasterWireframe) ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
  rs.cull = Key::Field(raster, Key::kRasterCullShift, 2);
  rs.front_counter_clockwise = (raster & Key::kRasterFrontCounterClockwise) ? 1 : 0;
  rs.depth_bias = key.depth_bias;
  rs.slope_scaled_depth_bias = std::bit_cast<float>(key.slope_scaled_depth_bias) * raster_scale_.value();
  rs.depth_clip = (raster & Key::kRasterDepthClip) ? 1 : 0;

  const uint32_t depth_stencil = key.depth_stencil;
  gfx::DepthStencilDesc& ds = desc.depth_stencil;
  ds.depth_enable = (depth_stencil & Key::kDepthEnable) ? 1 : 0;
  ds.depth_write_mask = (depth_stencil & Key::kDepthWrite) ? 1 : 0;
  ds.depth_func = Key::Field(depth_stencil, Key::kDepthFuncShift, 4);
  ds.stencil_enable = (depth_stencil & Key::kStencilEnable) ? 1 : 0;
  ds.stencil_read_mask = uint8_t(Key::Field(depth_stencil, Key::kStencilReadMaskShift, 8));
  ds.stencil_write_mask = uint8_t(Key::Field(depth_stencil, Key::kStencilWriteMaskShift, 8));
  auto face = [](uint32_t bits) {
    return gfx::StencilFace{Key::Field(bits, Key::kStencilOpFailShift, 4),
                            Key::Field(bits, Key::kStencilOpDepthFailShift, 4),
                            Key::Field(bits, Key::kStencilOpPassShift, 4),
                            Key::Field(bits, Key::kStencilFuncShift, 4)};
  };
  ds.front = face(key.stencil_ops);
  ds.back = face(key.stencil_ops >> Key::kStencilBackShift);
  switch (Key::Field(raster, Key::kRasterDsvShift, 2)) {
    case Key::kDsvD24S8:
      desc.depth_format = gfx::Format::kD24UnormS8Uint;
      break;
    case Key::kDsvD32S8:
      desc.depth_format = gfx::Format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
      break;
    default:
      break;
  }

  desc.blend.independent = 1;
  for (uint32_t i = 0; i < 4; ++i) {
    const PipelineKey::Target& target = key.targets[i];
    if (!target.format) continue;
    desc.render_target_count = i + 1;
    desc.render_target_formats[i] = gfx::Format(target.format);
    gfx::BlendTarget& blend = desc.blend.targets[i];
    blend.write_mask = target.write_mask;
    if (!blend.write_mask) continue;
    blend.src = target.src;
    blend.dest = target.dest;
    blend.op = target.op;
    blend.src_alpha = target.src_alpha;
    blend.dest_alpha = target.dest_alpha;
    blend.op_alpha = target.op_alpha;
    blend.enable = !(blend.src == D3D12_BLEND_ONE && blend.dest == D3D12_BLEND_ZERO &&
                     blend.op == D3D12_BLEND_OP_ADD && blend.src_alpha == D3D12_BLEND_ONE &&
                     blend.dest_alpha == D3D12_BLEND_ZERO && blend.op_alpha == D3D12_BLEND_OP_ADD);
  }
  desc.sample_mask = UINT_MAX;
  desc.samples = 1u << Key::Field(raster, Key::kRasterSamplesLog2Shift, 2);
  // One cache on disk for every raster (Vulkan): the shaders are the same at each,
  // so a raster new to the PC finds its pipelines in it. (Per raster before: a new one compiled them all.)
  desc.cache_group = kAllRastersCacheGroup;

  gfx::Ref<gfx::Pipeline> state = device_.CreateGraphicsPipeline(desc);
  if (!state) {
    counters_.pipeline_failures.fetch_add(1, std::memory_order_relaxed);
    entry.failure = "pipeline creation failed";
    return false;
  }
  counters_.pipelines.fetch_add(1, std::memory_order_relaxed);
  entry.state = std::move(state);
  return true;
}
void Pipelines::Finish(Entry& entry, bool built) {
  if (built && entry.brings_units.load(std::memory_order_relaxed)) {
    cover_built_.fetch_add(1, std::memory_order_relaxed);
  }
  entry.status.store(built ? kReady : kFailed, std::memory_order_release);
  entry.status.notify_all();
  if (!entry.from_store || precompile_remaining_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
    return;
  }
  // The last stored key taken so far.
  double seconds;
  uint32_t total;
  {
    std::lock_guard lock(queue_mutex_);
    seconds = std::chrono::duration<double>(Clock::now() - precompile_start_).count();
    total = precompile_total_;
  }
  precompile_seconds_.store(seconds, std::memory_order_relaxed);
  REXLOG_INFO("[pipelines] precompiled {} pipelines in {:.2f} s on {} threads (raster {}x{}; {} "
              "failed; {} built by the draw thread before a worker reached them)",
              total, seconds, threads_, raster_x_.ToString(), raster_y_.ToString(),
              counters_.precompile_failed.load(std::memory_order_relaxed),
              built_stored_.load(std::memory_order_relaxed));
  // What the driver compiled kept on disk (Vulkan), in the background.
  device_.SavePipelineCaches(false);
}

void PipelineKeyBase::SetKeys(std::vector<PipelineKey> list) {
  keys = std::move(list);
  by_shader.clear();
  for (uint32_t i = 0; i < uint32_t(keys.size()); ++i) {
    by_shader[ShaderKey(keys[i].vertex_shader_hash, false)].push_back(i);
    if (keys[i].raster & PipelineKey::kRasterPixelShader) {
      by_shader[ShaderKey(keys[i].pixel_shader_hash, true)].push_back(i);
    }
  }
}

bool PipelineKeyBase::Uses(uint64_t hash, uint32_t stage) const {
  return by_shader.count(ShaderKey(hash, stage != 0)) != 0;
}

bool PipelineKeyBase::Likely(const PipelineKey& key) const {
  const uint32_t samples_log2 = PipelineKey::Field(key.raster, PipelineKey::kRasterSamplesLog2Shift, 2);
  if (samples_log2 && !(likely_samples & (1u << samples_log2))) return false;
  // With the game's MSAA the race and replay scene - 7e3 colour (RGBA16F here) over D24FS8 depth -
  // is 2x or 4x; its 1x keys come from single-sample settings (the menus' 1x scene is 8-bit: of the
  // 75 1x keys a race session on default settings drew, none was of this pass).
  if (!samples_log2 && (likely_samples & 0b110) &&
      PipelineKey::Field(key.raster, PipelineKey::kRasterDsvShift, 2) == PipelineKey::kDsvD32S8 &&
      key.targets[0].format == uint8_t(DXGI_FORMAT_R16G16B16A16_FLOAT)) {
    return false;
  }
  if (!likely_motion && (key.raster & PipelineKey::kRasterPixelShader) &&
      Modification(key.pixel_modification).pixel.motion_vectors) {
    return false;
  }
  return true;
}

void Pipelines::AttachStore(PipelineStore* store, uint32_t threads, const PipelineKeyBase* base,
                            PipelineGuard* guard) {
  store_ = store;
  base_ = base;
  guard_ = guard;
  threads_ = threads;
  Sync();
}

uint32_t Pipelines::TakeBaseShaders(std::vector<uint64_t>& arrived) {
  uint32_t analyzed = 0;
  for (; base_ && base_shaders_taken_ < base_->loaded.size(); ++base_shaders_taken_) {
    const ShaderLoad& shader = base_->loaded[base_shaders_taken_];
    const uint64_t id = ShaderKey(shader.hash, shader.stage != 0);
    if (shaders_.count(id)) continue;
    AddShader(shader.hash, shader.stage != 0, shader.ucode.data(), uint32_t(shader.ucode.size()),
              std::endian::native);
    arrived.push_back(id);
    ++analyzed;
  }
  return analyzed;
}

void Pipelines::QueueListed(const std::vector<uint64_t>& arrived, std::vector<Entry*>& queued,
                            std::vector<Entry*>& later) {
  if (!base_) return;
  uint32_t listed = 0;
  for (const uint64_t id : arrived) {
    const auto keys = base_->by_shader.find(id);
    if (keys == base_->by_shader.end()) continue;
    for (const uint32_t index : keys->second) {
      const PipelineKey& key = base_->keys[index];
      if (pipelines_.count(key)) continue;
      const auto vs = shaders_.find(ShaderKey(key.vertex_shader_hash, false));
      if (vs == shaders_.end()) continue;
      ShaderSlot* ps = nullptr;
      if (key.raster & PipelineKey::kRasterPixelShader) {
        const auto it = shaders_.find(ShaderKey(key.pixel_shader_hash, true));
        if (it == shaders_.end()) continue;  // taken when the pixel shader arrives
        ps = it->second.get();
      }
      if (vs->second->shader->is_ucode_truncated() || (ps && ps->shader->is_ucode_truncated())) {
        continue;
      }
      if (guard_ && guard_->Crashed(key)) {
        ++left_out_crashed_;  // a draw that needs it builds it
        continue;
      }
      auto entry = std::make_unique<Entry>();
      entry->key = key;
      entry->vs = vs->second.get();
      entry->ps = ps;
      entry->from_store = true;
      entry->record_on_use = store_ != nullptr;
      (base_->Likely(key) ? queued : later).push_back(entry.get());
      pipelines_.emplace(key, std::move(entry));
      ++listed;
    }
  }
  listed_ += listed;
}

void Pipelines::TakeShaderLoads() {
  if (!base_ || base_shaders_taken_ == base_->loaded.size()) return;
  const Clock::time_point start = Clock::now();
  std::vector<uint64_t> arrived;
  const uint32_t analyzed = TakeBaseShaders(arrived);
  std::vector<Entry*> queued, later;
  QueueListed(arrived, queued, later);
  if (log_builds_) {
    REXLOG_INFO("[pipelines] raster {}x{}: {} shaders the game created analyzed, {} listed "
                "pipelines to precompile (+{} after the others), in {:.2f} ms",
                raster_x_.ToString(), raster_y_.ToString(), analyzed, queued.size(), later.size(),
                Milliseconds(Clock::now() - start));
  }
  stored_ += uint32_t(queued.size() + later.size());
  if (!queued.empty() || !later.empty()) Enqueue(queued, start, true, later);
}

void Pipelines::RecordUse(Entry& entry) {
  entry.record_on_use = false;
  ++listed_used_;
  if (!store_) return;
  const DxbcShader& vs = *entry.vs->shader;
  store_->AddShader(vs.ucode_data_hash(), 0, vs.ucode_data().data(), uint32_t(vs.ucode_dword_count()));
  if (entry.ps) {
    const DxbcShader& ps = *entry.ps->shader;
    store_->AddShader(ps.ucode_data_hash(), 1, ps.ucode_data().data(),
                      uint32_t(ps.ucode_dword_count()));
  }
  store_->AddKey(entry.key);
}

void Pipelines::Sync() {
  if (!store_ && !base_) return;
  const Clock::time_point start = Clock::now();
  // Shaders first (analyzed now, before any key can refer to them), then keys, in store order;
  // then the listed keys those shaders complete.
  uint32_t analyzed = 0;
  std::vector<uint64_t> arrived;
  if (store_) {
    const std::vector<PipelineStore::Shader>& shaders = store_->shaders();
    for (; store_shaders_taken_ < shaders.size(); ++store_shaders_taken_) {
      const PipelineStore::Shader& shader = shaders[store_shaders_taken_];
      const uint64_t id = ShaderKey(shader.hash, shader.stage != 0);
      if (shaders_.count(id)) continue;
      AddShader(shader.hash, shader.stage != 0, shader.ucode.data(), uint32_t(shader.ucode.size()),
                std::endian::native);
      arrived.push_back(id);
      ++analyzed;
    }
  }
  analyzed += TakeBaseShaders(arrived);
  // Stored keys the settings in effect do not draw (drawn under other settings: another AA (MSAA),
  // an upscaler) go behind the others, as listed ones do (the hand-over waits only for
  // the keys the settings draw).
  std::vector<Entry*> queued, later;
  const std::vector<PipelineKey> no_keys;
  const std::vector<PipelineKey>& keys = store_ ? store_->keys() : no_keys;
  for (; store_keys_taken_ < keys.size(); ++store_keys_taken_) {
    const PipelineKey& key = keys[store_keys_taken_];
    if (pipelines_.count(key)) continue;
    const auto vs = shaders_.find(ShaderKey(key.vertex_shader_hash, false));
    ShaderSlot* ps = nullptr;
    bool missing = vs == shaders_.end();
    if (key.raster & PipelineKey::kRasterPixelShader) {
      const auto it = shaders_.find(ShaderKey(key.pixel_shader_hash, true));
      if (it == shaders_.end()) {
        missing = true;
      } else {
        ps = it->second.get();
      }
    }
    if (missing) {
      ++stored_missing_shaders_;
      continue;
    }
    // A shader recorded earlier from a partial load: never translatable (its exec
    // blocks reach past its microcode); the game now loads the whole program instead.
    if (vs->second->shader->is_ucode_truncated() || (ps && ps->shader->is_ucode_truncated())) {
      ++stored_cut_shaders_;
      continue;
    }
    // On the crash guard's list: its build never finished in an earlier run (the
    // driver crashed, or the game was closed during it). Not precompiled; a draw that needs it
    // builds it.
    if (guard_ && guard_->Crashed(key)) {
      ++left_out_crashed_;
      continue;
    }
    auto entry = std::make_unique<Entry>();
    entry->key = key;
    entry->vs = vs->second.get();
    entry->ps = ps;
    entry->from_store = true;
    (base_ && !base_->Likely(key) ? later : queued).push_back(entry.get());
    pipelines_.emplace(key, std::move(entry));
  }
  const size_t stored_likely = queued.size();
  QueueListed(arrived, queued, later);
  stored_ += uint32_t(queued.size() + later.size());
  if (!queued.empty() || !later.empty() || analyzed) {
    REXLOG_INFO("[pipelines] raster {}x{}: {} stored{} pipelines to precompile on {} threads{}{}{}; "
                "{} stored shaders analyzed in {:.1f} ms",
                raster_x_.ToString(), raster_y_.ToString(), stored_likely,
                base_ ? fmt::format(" + {} listed (+{} not what the settings draw, after them)",
                                    queued.size() - stored_likely, later.size())
                      : std::string(),
                threads_,
                stored_missing_shaders_
                    ? " (" + std::to_string(stored_missing_shaders_) + " without their shaders)"
                    : std::string(),
                stored_cut_shaders_
                    ? " (" + std::to_string(stored_cut_shaders_) + " with a shader cut short left out)"
                    : std::string(),
                left_out_crashed_
                    ? " (" + std::to_string(left_out_crashed_) +
                          " on the crash list left out: built when drawn)"
                    : std::string(),
                analyzed, Milliseconds(Clock::now() - start));
  }
  Enqueue(queued, start, false, later);
}

bool Pipelines::LikelyQueuedLocked() const {
  for (uint32_t c = 0; c < 2; ++c) {
    for (const std::deque<Entry*>& queue : queues_[c]) {
      if (!queue.empty()) return true;
    }
  }
  return false;
}

void Pipelines::Enqueue(const std::vector<Entry*>& queued, Clock::time_point start, bool urgent,
                        const std::vector<Entry*>& later) {
  {
    std::lock_guard lock(queue_mutex_);
    paused_ = false;
    if (const size_t count = queued.size() + later.size()) {
      if (!precompile_remaining_.load(std::memory_order_relaxed)) {
        precompile_start_ = start;
        precompile_total_ = 0;
        precompile_seconds_.store(0, std::memory_order_relaxed);
      }
      if (!queued.empty() && !likely_in_flight_ && !LikelyQueuedLocked()) {
        likely_start_ = start;  // the likely keys' queue starts again
      }
      precompile_total_ += uint32_t(count);
      precompile_remaining_.fetch_add(uint32_t(count), std::memory_order_acq_rel);
      for (Entry* entry : queued) entry->urgent = urgent;
      for (Entry* entry : later) entry->later = 1;
      std::deque<Entry*>& likely = queues_[urgent ? 0 : 1][0];
      likely.insert(likely.end(), queued.begin(), queued.end());
      queues_[2][0].insert(queues_[2][0].end(), later.begin(), later.end());
      queued_ += count;
    }
  }
  if (threads_) {
    StartWorkers();
    queue_wake_.notify_all();
    return;
  }
  // No workers: built here, before the game goes on (the order does not matter then).
  for (;;) {
    Entry* entry;
    {
      std::lock_guard lock(queue_mutex_);
      uint32_t stage;
      entry = PopLocked(stage);
      if (!entry) break;
    }
    uint8_t expected = kQueued;
    if (!entry->status.compare_exchange_strong(expected, kBuilding, std::memory_order_acquire)) {
      continue;
    }
    const bool built = Build(*entry, translator_);
    (built ? counters_.precompiled : counters_.precompile_failed).fetch_add(1, std::memory_order_relaxed);
    Finish(*entry, built);
  }
}

Pipelines::Entry* Pipelines::PopLocked(uint32_t& stage) {
  if (!queued_) return nullptr;
  for (uint32_t c = 0; c < kQueueClasses; ++c) {
    for (stage = 0; stage < 3; ++stage) {
      std::deque<Entry*>& queue = queues_[c][stage];
      if (queue.empty()) continue;
      // A key put behind waits while its class still has builds compiling new units: its own
      // may be among them, and built now it would compile them a second time. Nothing of a later
      // class goes first meanwhile.
      if (stage == 2 && cover_in_flight_[c]) return nullptr;
      Entry* entry = queue.front();
      queue.pop_front();
      --queued_;
      return entry;
    }
  }
  return nullptr;
}

void Pipelines::LikelyDoneLocked(const Entry* built) {
  --likely_in_flight_;
  if (built) {
    ++likely_built_;
    if (built->brings_units.load(std::memory_order_relaxed)) {
      ++likely_cover_;
      likely_last_unit_ = Clock::now();
    }
  }
  if (likely_in_flight_ || LikelyQueuedLocked() || !likely_built_) {
    return;
  }
  // FM4_DEBUG_PIPELINE_LOG, or the first few: every time the likely keys' queue runs empty.
  static std::atomic<uint32_t> logged{0};
  if (log_builds_ || logged.fetch_add(1, std::memory_order_relaxed) < 100) {
    auto since = [this](Clock::time_point t) {
      return std::chrono::duration<double>(t - likely_start_).count();
    };
    REXLOG_INFO("[pipelines] raster {}x{}: likely keys done in {:.2f} s ({} order): {} built by the "
                "workers, {} of them brought new driver cache units, the last at {:.2f} s; {} put "
                "behind those ({} units in all)",
                raster_x_.ToString(), raster_y_.ToString(), since(Clock::now()), cover_first_ ? "cover-first" : "queue",
                likely_built_, likely_cover_, likely_cover_ ? since(likely_last_unit_) : 0.0,
                likely_deferred_, [this] {
                  std::lock_guard lock(units_mutex_);
                  return units_.size();
                }());
  }
  likely_built_ = likely_cover_ = likely_deferred_ = 0;
}

void Pipelines::Pause() {
  std::lock_guard lock(queue_mutex_);
  paused_ = true;
}

void Pipelines::WaitForPrecompile() {
  while (precompile_remaining_.load(std::memory_order_acquire)) {
    {
      std::lock_guard lock(queue_mutex_);
      if (paused_ || stop_ || workers_.empty()) return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

bool Pipelines::WriteUnitReport(const char* path) {
  using Key = PipelineKey;
  std::ofstream out(path, std::ios::trunc);
  if (!out) return false;
  const std::vector<PipelineKey> no_keys;
  const std::vector<PipelineKey>& keys = store_ ? store_->keys() : no_keys;
  auto bytes_hash = [](const rex::graphics::Shader::Translation* t) -> uint64_t {
    if (!t) return 0;
    const auto& binary = t->translated_binary();
    return std::hash<std::string_view>{}(
        std::string_view(reinterpret_cast<const char*>(binary.data()), binary.size()));
  };
  for (size_t i = 0; i < keys.size(); ++i) {
    const auto it = pipelines_.find(keys[i]);
    if (it == pipelines_.end() || it->second->status.load() != kReady) {
      out << i << " -\n";
      continue;
    }
    const Entry& entry = *it->second;
    uint32_t root = 0;
    for (const auto& [root_key, signature] : root_signatures_) {
      if (signature.get() == entry.root_signature) root = root_key;
    }
    // The geometry shader Build gave it (the same derivation), 0 when none.
    uint64_t gs_hash = 0;
    const PipelineKey& key = entry.key;
    const uint32_t raster = key.raster;
    DxbcGeometryShaderType geometry_shader_type =
        (raster & Key::kRasterLineGeometryShader)
            ? DxbcGeometryShaderType::kLineList
            : DxbcGeometryShaderType(Key::Field(raster, Key::kRasterGeometryShaderShift, 2));
    if (geometry_shader_type == DxbcGeometryShaderType::kNone && key.interpolator_wrap) {
      geometry_shader_type = DxbcGeometryShaderType::kTriangleWrap;
    }
    DxbcGeometryShaderKey geometry_shader_key;
    if (GetDxbcGeometryShaderKey(geometry_shader_type, Modification(key.vertex_modification),
                                 Modification(key.pixel_modification), geometry_shader_key,
                                 key.interpolator_wrap)) {
      const std::vector<uint32_t>& gs = GetGeometryShader(geometry_shader_key);
      gs_hash = std::hash<std::string_view>{}(
          std::string_view(reinterpret_cast<const char*>(gs.data()), gs.size() * sizeof(uint32_t)));
    }
    out << i << ' ' << std::hex << bytes_hash(entry.vertex_translation) << ' '
        << bytes_hash(entry.pixel_translation) << ' ' << root << ' ' << gs_hash << std::dec << '\n';
  }
  return bool(out);
}

void Pipelines::StartWorkers() {
  while (workers_.size() < threads_) workers_.emplace_back(&Pipelines::WorkerMain, this);
}

void Pipelines::SetWorkersWaitedFor(bool waiting) {
#if defined(_WIN32)
  const bool normal = waiting || workers_boost_.load(std::memory_order_relaxed);
  for (std::thread& worker : workers_) {
    SetThreadPriority(worker.native_handle(),
                      normal ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
  }
#else
  (void)waiting;
#endif
}

void Pipelines::SetWorkersBoost(bool on) {
  if (workers_boost_.exchange(on, std::memory_order_relaxed) == on) return;
  SetWorkersWaitedFor(false);
}

uint32_t Pipelines::LikelyPending() {
  std::lock_guard lock(queue_mutex_);
  if (paused_ || stop_ || !threads_) return 0;
  uint32_t queued = 0;
  for (uint32_t c = 0; c < 2; ++c) {
    for (const std::deque<Entry*>& queue : queues_[c]) queued += uint32_t(queue.size());
  }
  return queued + likely_in_flight_;
}

void Pipelines::WorkerMain() {
  SetThreadDescription(GetCurrentThread(), L"fm4 pipeline precompile");
  // Below the game's threads: on a busy processor the precompile gives way to the
  // game and its sound. A pipeline a draw needs is built by the draw thread, or waited for with
  // the workers back at normal for the wait (SetWorkersWaitedFor).
  // (Not while the hand-over's hold waits for them: SetWorkersBoost.)
  if (!workers_boost_.load(std::memory_order_relaxed)) {
    const std::string priority = rex::thread::LowerCurrentThreadPriority();
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) {
      REXLOG_INFO("[pipelines] precompile workers: {}", priority);
    }
  }
  // A translator of its own (the class keeps its whole working state in members).
  DxbcShaderTranslator translator(rex::ui::GraphicsProvider::GpuVendorID(device_.vendor_id()),
                                  false, false, false, true, raster_x_.p, raster_y_.p, false,
                                  raster_x_.q, raster_y_.q, true);
  ConfigureTranslator(translator);
  for (;;) {
    Entry* entry = nullptr;
    uint32_t stage = 0;
    {
      std::unique_lock lock(queue_mutex_);
      queue_wake_.wait(lock, [&] {
        return stop_ || (!paused_ && (entry = PopLocked(stage)) != nullptr);
      });
      if (stop_) return;
      if (!entry->later) ++likely_in_flight_;
    }
    bool tried = false, covering = false;
    if (entry->status.load(std::memory_order_acquire) == kQueued) {
      // Cover first: a key whose units another build has claimed waits behind the keys that
      // compile something (translated here, so its later build only links).
      const int back = cover_first_ && stage < 2 ? CheckUnits(*entry, translator, stage) : -1;
      if (back >= 0) {
        // (Counted once a key brings no new unit: it then only links.)
        if (back == 2) deferred_.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lock(queue_mutex_);
        queues_[QueueClass(*entry)][back].push_back(entry);
        ++queued_;
        if (!entry->later) {
          if (back == 2) ++likely_deferred_;
          LikelyDoneLocked(nullptr);
        }
        continue;
      }
      if (cover_first_ && stage < 2 && entry->brings_units.load(std::memory_order_relaxed)) {
        covering = true;  // its check claimed new units: they compile from here
        std::lock_guard lock(queue_mutex_);
        ++cover_in_flight_[QueueClass(*entry)];
      }
      uint8_t expected = kQueued;
      if (entry->status.compare_exchange_strong(expected, kBuilding, std::memory_order_acquire)) {
        tried = true;
        const bool built = Build(*entry, translator);
        (built ? counters_.precompiled : counters_.precompile_failed)
            .fetch_add(1, std::memory_order_relaxed);
        if (!built && log_builds_) {
          REXLOG_INFO("[pipelines] stored pipeline not built ({}): vs {:016X} ps {:016X} raster "
                      "{:08X} wrap {:08X}",
                      entry->failure ? entry->failure : "?", entry->key.vertex_shader_hash,
                      entry->key.pixel_shader_hash, entry->key.raster, entry->key.interpolator_wrap);
        }
        Finish(*entry, built);
        if (!built && device_.Removed()) {
          // Nothing more can be built; the draw thread reports the lost device.
          std::lock_guard lock(queue_mutex_);
          paused_ = true;
        }
      }
    }
    if (covering || !entry->later) {
      bool wake = false;
      {
        std::lock_guard lock(queue_mutex_);
        if (covering) wake = --cover_in_flight_[QueueClass(*entry)] == 0 && queued_;
        if (!entry->later) LikelyDoneLocked(tried ? entry : nullptr);
      }
      if (wake) queue_wake_.notify_all();  // the keys put behind can go now
    }
  }
}

Pipelines::Stats Pipelines::stats() const {
  Stats s;
  s.shaders = shader_count_;
  s.translations = counters_.translations.load(std::memory_order_relaxed);
  s.translation_failures = counters_.translation_failures.load(std::memory_order_relaxed);
  s.root_signatures = counters_.root_signatures.load(std::memory_order_relaxed);
  s.pipelines = counters_.pipelines.load(std::memory_order_relaxed);
  s.pipeline_failures = counters_.pipeline_failures.load(std::memory_order_relaxed);
  s.stored = stored_;
  s.precompiled = counters_.precompiled.load(std::memory_order_relaxed);
  s.precompile_failed = counters_.precompile_failed.load(std::memory_order_relaxed);
  s.precompile_remaining = precompile_remaining_.load(std::memory_order_relaxed);
  s.stored_missing_shaders = stored_missing_shaders_;
  s.listed = listed_;
  s.listed_used = listed_used_;
  s.threads = threads_;
  s.precompile_seconds = precompile_seconds_.load(std::memory_order_relaxed);
  s.built_stored = built_stored_.load(std::memory_order_relaxed);
  s.built_new = built_new_;
  s.built_ms = built_ms_;
  s.built_worst_ms = built_worst_ms_;
  s.waits = waits_;
  s.wait_ms = wait_ms_;
  {
    std::lock_guard lock(units_mutex_);
    s.units = uint32_t(units_.size());
  }
  s.cover_built = cover_built_.load(std::memory_order_relaxed);
  s.deferred = deferred_.load(std::memory_order_relaxed);
  return s;
}

}  // namespace renderer::exec
