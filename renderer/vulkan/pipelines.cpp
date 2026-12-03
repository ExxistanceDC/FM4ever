// Pipeline layouts and pipelines (gfx\pipeline.h) on Vulkan: the D3D12-shaped descriptions mapped
// to Vulkan state, the shaders converted (shaders.h) and their descriptors laid out in one set.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include <rex/logging.h>
#include <xxhash.h>

#include "vulkan/device.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV
#include "vulkan/formats.h"
#include "vulkan/wrap_patch.h"

namespace renderer::vulkan {

namespace {

template <typename T>
gfx::Ref<T> Adopt(Object* object) {
  return gfx::Ref<T>::Adopt(reinterpret_cast<T*>(object));
}

bool Visible(gfx::ShaderVisibility visibility, VkShaderStageFlagBits stage) {
  switch (visibility) {
    case gfx::ShaderVisibility::kAll: return true;
    case gfx::ShaderVisibility::kVertex: return stage == VK_SHADER_STAGE_VERTEX_BIT;
    case gfx::ShaderVisibility::kGeometry: return stage == VK_SHADER_STAGE_GEOMETRY_BIT;
    case gfx::ShaderVisibility::kPixel: return stage == VK_SHADER_STAGE_FRAGMENT_BIT;
  }
  return false;
}

RegisterKind KindOf(gfx::DescriptorRangeType type) {
  switch (type) {
    case gfx::DescriptorRangeType::kCbv: return RegisterKind::kCbv;
    case gfx::DescriptorRangeType::kUav: return RegisterKind::kUav;
    case gfx::DescriptorRangeType::kSampler: return RegisterKind::kSampler;
    default: return RegisterKind::kSrv;
  }
}

// Where the root signature puts a register the shader declares (D3D12's rules: the first
// parameter visible to the stage that covers it).
BindingSlot Locate(const PipelineLayout& layout, VkShaderStageFlagBits stage, const ShaderBinding& b) {
  BindingSlot slot;
  const RegisterKind kind = b.kind();
  const uint32_t reg = b.reg(), space = b.set;
  for (uint32_t p = 0; p < layout.parameters.size(); ++p) {
    const gfx::LayoutParameter& param = layout.parameters[p].desc;
    if (!Visible(param.visibility, stage)) continue;
    switch (param.type) {
      case gfx::LayoutParameterType::kConstantBuffer:
        if (kind == RegisterKind::kCbv && param.shader_register == reg && param.space == space) {
          slot.source = BindingSlot::Source::kRootCbv;
          slot.parameter = p;
          return slot;
        }
        break;
      case gfx::LayoutParameterType::kConstants:
        if (kind == RegisterKind::kCbv && param.shader_register == reg && param.space == space) {
          slot.source = BindingSlot::Source::kRootConstants;
          slot.parameter = p;
          slot.constants = param.values;
          return slot;
        }
        break;
      case gfx::LayoutParameterType::kTable: {
        uint32_t running = 0;
        for (const gfx::DescriptorRange& r : layout.parameters[p].ranges) {
          const uint32_t start = r.offset == 0xFFFFFFFFu ? running : r.offset;
          if (KindOf(r.type) == kind && r.space == space && reg >= r.base_register &&
              (r.count == 0xFFFFFFFFu || reg - r.base_register < r.count)) {
            slot.source = BindingSlot::Source::kTable;
            slot.parameter = p;
            slot.offset = start + (reg - r.base_register);
            return slot;
          }
          running = start + r.count;
        }
        break;
      }
    }
  }
  for (uint32_t s = 0; s < layout.static_samplers.size(); ++s) {
    const gfx::StaticSampler& sampler = layout.static_samplers[s];
    if (kind == RegisterKind::kSampler && sampler.shader_register == reg && sampler.space == space &&
        Visible(sampler.visibility, stage)) {
      slot.source = BindingSlot::Source::kStaticSampler;
      slot.parameter = s;
      return slot;
    }
  }
  return slot;  // kNone: not in the layout
}

VkBlendFactor Blend(uint32_t d3d12) {
  switch (d3d12) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 14: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 15: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 16: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 17: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 18: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 19: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 20: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 21: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return VK_BLEND_FACTOR_ZERO;
  }
}
// D3D12's blend ops, comparison functions and stencil ops are Vulkan's plus one.
VkBlendOp BlendOp(uint32_t d3d12) { return d3d12 >= 1 && d3d12 <= 5 ? VkBlendOp(d3d12 - 1) : VK_BLEND_OP_ADD; }
VkCompareOp Compare(uint32_t d3d12) {
  return d3d12 >= 1 && d3d12 <= 8 ? VkCompareOp(d3d12 - 1) : VK_COMPARE_OP_ALWAYS;
}
VkStencilOp StencilOp(uint32_t d3d12) {
  return d3d12 >= 1 && d3d12 <= 8 ? VkStencilOp(d3d12 - 1) : VK_STENCIL_OP_KEEP;
}
VkStencilOpState Stencil(const gfx::StencilFace& f, uint8_t read, uint8_t write) {
  VkStencilOpState s = {};
  s.failOp = StencilOp(f.fail);
  s.depthFailOp = StencilOp(f.depth_fail);
  s.passOp = StencilOp(f.pass);
  s.compareOp = Compare(f.func);
  s.compareMask = read;
  s.writeMask = write;
  return s;
}

VkFormat AttachmentFormat(gfx::Format format, bool depth) {
  if (format == gfx::Format::kUnknown) return VK_FORMAT_UNDEFINED;
  if (depth) {
    const VkFormat f = DepthImageFormat(format);
    if (f != VK_FORMAT_UNDEFINED) return f;
  }
  return Info(format).format;
}

}  // namespace

gfx::Ref<gfx::PipelineLayout> Device::CreatePipelineLayout(const gfx::PipelineLayoutDesc& d) {
  auto* l = new PipelineLayout(this);
  for (uint32_t i = 0; i < d.parameter_count; ++i) {
    PipelineLayout::Parameter p;
    p.desc = d.parameters[i];
    if (p.desc.type == gfx::LayoutParameterType::kTable) {
      p.ranges.assign(p.desc.ranges, p.desc.ranges + p.desc.range_count);
    }
    p.desc.ranges = nullptr;
    l->parameters.push_back(std::move(p));
  }
  l->static_samplers.assign(d.static_samplers, d.static_samplers + d.static_sampler_count);
  return Adopt<gfx::PipelineLayout>(l);
}

std::shared_ptr<const ConvertedShader> Device::ShaderFor(gfx::ShaderCode code, const ConvertedShader* previous,
                                                         uint64_t previous_key, uint64_t* key_out) {
  const bool own = code.spirv && code.spirv_size;
  const uint64_t key = own ? XXH3_64bits_withSeed(code.spirv, code.spirv_size, 1)
                           : XXH3_64bits_withSeed(code.data, code.size, previous_key);
  if (key_out) *key_out = key;
  {
    std::lock_guard lock(shaders_mutex_);
    if (auto it = shaders_.find(key); it != shaders_.end()) return it->second;
  }
  auto shader = std::make_shared<ConvertedShader>();
  if (own) {
    if (code.spirv_size % 4) return nullptr;
    shader->spirv.resize(code.spirv_size / 4);
    std::memcpy(shader->spirv.data(), code.spirv, code.spirv_size);
  } else {
    if (!code.data || !code.size) return nullptr;
    // The SPIR-V cache on disk (spirv_cache.h): the same key, and the DXBC hashed another way.
    SpirvCache* const cache = spirv_cache_.load(std::memory_order_acquire);
    const uint64_t check = cache ? XXH3_64bits_withSeed(code.data, code.size, ~previous_key) : 0;
    if (cache) {
      SpirvCache::Entry entry;
      if (cache->Find(key, check, &entry)) {
        StageOutputsPtr outputs = DeserializeOutputs(entry.outputs.data(), entry.outputs.size());
        if (outputs) {
          shader->spirv = std::move(entry.spirv);
          shader->outputs = std::move(outputs);
          cache_loaded_.fetch_add(1, std::memory_order_relaxed);
        }
      }
      if (!shader->spirv.empty() && cache_verify_) {
        ConvertedShader fresh;
        std::string error;
        const bool same =
            ConvertDxbc(code.data, code.size, previous ? previous->outputs.get() : nullptr, converter_options_,
                        &fresh, &error) &&
            fresh.spirv == shader->spirv &&
            SerializeOutputs(fresh.outputs.get()) == SerializeOutputs(shader->outputs.get());
        if (!same) {
          cache_mismatches_.fetch_add(1, std::memory_order_relaxed);
          REXLOG_WARN("[vulkan] the SPIR-V cache's module for DXBC hash {:016X} differs from a fresh conversion",
                      XXH3_64bits(code.data, code.size));
        }
      }
    }
  }
  if (!own && shader->spirv.empty()) {
    SpirvCache* const cache = spirv_cache_.load(std::memory_order_acquire);
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    const bool converted = ConvertDxbc(code.data, code.size, previous ? previous->outputs.get() : nullptr,
                                       converter_options_, shader.get(), &error);
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count());
    converted_.fetch_add(1, std::memory_order_relaxed);
    convert_ns_.fetch_add(ns, std::memory_order_relaxed);
    for (uint64_t max = convert_max_ns_.load(std::memory_order_relaxed);
         ns > max && !convert_max_ns_.compare_exchange_weak(max, ns, std::memory_order_relaxed);) {
    }
    if (!converted) {
      REXLOG_WARN("[vulkan] DXBC to SPIR-V failed ({} bytes, DXBC hash {:016X}): {}", code.size,
                  XXH3_64bits(code.data, code.size), error);
      return nullptr;
    }
    if (cache) {
      cache->Add(key, XXH3_64bits_withSeed(code.data, code.size, ~previous_key), uint32_t(shader->stage),
                 shader->spirv, SerializeOutputs(shader->outputs.get()));
    }
  }
  ShaderReflection reflection;
  if (!Reflect(shader->spirv, &reflection, nullptr)) return nullptr;
  shader->stage = reflection.stage;
  shader->entry = reflection.entry.empty() ? "main" : reflection.entry;
  std::lock_guard lock(shaders_mutex_);
  return shaders_.emplace(key, std::move(shader)).first->second;
}

VkShaderModule Device::Module(const std::vector<uint32_t>& spirv) {
  if (const char* dir = FM4_TEST_ENV("FM4_VULKAN_SPIRV_DIR")) {
    // FM4_VULKAN_SPIRV_DIR=<dir>: every module as it goes to the driver (its bindings rewritten),
    // <dir>\<hash>.spv, for spirv-val.
    char name[64];
    std::snprintf(name, sizeof(name), "\\%016llX.spv",
                  (unsigned long long)XXH3_64bits(spirv.data(), spirv.size() * 4));
    if (FILE* f = std::fopen((std::string(dir) + name).c_str(), "wb")) {
      std::fwrite(spirv.data(), 4, spirv.size(), f);
      std::fclose(f);
    }
  }
  VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  info.codeSize = spirv.size() * 4;
  info.pCode = spirv.data();
  VkShaderModule module = VK_NULL_HANDLE;
  if (vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
  return module;
}

bool Device::BuildBindings(PipelineLayout* layout, const std::vector<const ConvertedShader*>& stages,
                           Pipeline* pipeline, std::vector<std::vector<uint32_t>>* patched) {
  patched->clear();
  for (const ConvertedShader* stage : stages) {
    ShaderReflection reflection;
    std::string error;
    if (!Reflect(stage->spirv, &reflection, &error)) {
      REXLOG_WARN("[vulkan] shader reflection failed: {}", error);
      return false;
    }
    std::vector<uint32_t> words = stage->spirv;
    for (const ShaderBinding& b : reflection.bindings) {
      BindingSlot slot = Locate(*layout, stage->stage, b);
      if (slot.source == BindingSlot::Source::kNone) {
        REXLOG_WARN("[vulkan] a shader register (kind {}, space {}, register {}) is not in the pipeline layout",
                    uint32_t(b.kind()), b.set, b.reg());
      }
      // One binding per source: a register both stages see is one descriptor.
      BindingSlot* found = nullptr;
      for (BindingSlot& s : pipeline->slots) {
        if (s.source == slot.source && s.parameter == slot.parameter && s.offset == slot.offset &&
            s.type == b.type && slot.source != BindingSlot::Source::kNone) {
          found = &s;
          break;
        }
      }
      if (!found) {
        slot.binding = uint32_t(pipeline->slots.size());
        slot.type = b.type;
        slot.count = b.count;
        pipeline->slots.push_back(slot);
        found = &pipeline->slots.back();
      }
      found->stages |= stage->stage;
      found->count = std::max(found->count, b.count);
      if (b.set_word) words[b.set_word] = 0;
      words[b.binding_word] = found->binding;
    }
    patched->push_back(std::move(words));
  }
  // Root constant buffer views and root constants are dynamic uniform buffers (as many as the
  // device takes): their place in the buffer is an offset given as the set is bound, so a set of
  // the same descriptors serves draws whose constants differ (the sink keeps sets by content).
  uint32_t dynamic = 0;
  for (BindingSlot& s : pipeline->slots) {
    if ((s.source == BindingSlot::Source::kRootCbv || s.source == BindingSlot::Source::kRootConstants) &&
        s.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && s.count == 1 &&
        dynamic < limits_.maxDescriptorSetUniformBuffersDynamic) {
      s.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
      ++dynamic;
    }
  }
  std::vector<VkDescriptorSetLayoutBinding> bindings;
  // Static samplers' arrays first, so their pointers stay put.
  pipeline->static_samplers.clear();
  for (const BindingSlot& s : pipeline->slots) {
    if (s.source == BindingSlot::Source::kStaticSampler) {
      pipeline->static_samplers.push_back(StaticSampler(layout->static_samplers[s.parameter]));
    }
  }
  size_t next_static = 0;
  for (const BindingSlot& s : pipeline->slots) {
    VkDescriptorSetLayoutBinding b = {};
    b.binding = s.binding;
    b.descriptorType = s.type;
    b.descriptorCount = s.count;
    b.stageFlags = s.stages;
    if (s.source == BindingSlot::Source::kStaticSampler) b.pImmutableSamplers = &pipeline->static_samplers[next_static++];
    bindings.push_back(b);
  }
  VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set.bindingCount = uint32_t(bindings.size());
  set.pBindings = bindings.data();
  if (vkCreateDescriptorSetLayout(device_, &set, nullptr, &pipeline->set_layout) != VK_SUCCESS) return false;
  VkPipelineLayoutCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  info.setLayoutCount = 1;
  info.pSetLayouts = &pipeline->set_layout;
  return vkCreatePipelineLayout(device_, &info, nullptr, &pipeline->layout) == VK_SUCCESS;
}

gfx::Ref<gfx::Pipeline> Device::CreateComputePipeline(gfx::PipelineLayout* layout, gfx::ShaderCode cs) {
  uint64_t key = 0;
  const std::shared_ptr<const ConvertedShader> shader = ShaderFor(cs, nullptr, 0, &key);
  if (!shader) return nullptr;
  auto* p = new Pipeline(this);
  p->bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
  p->trace_key = key;
  std::vector<std::vector<uint32_t>> patched;
  if (!BuildBindings(Get(layout), {shader.get()}, p, &patched)) {
    delete p;
    return nullptr;
  }
  VkShaderModule module = Module(patched[0]);
  if (!module) {
    delete p;
    return nullptr;
  }
  const uint32_t one_sample = 1;
  const VkSpecializationMapEntry entry = {0, 0, sizeof(uint32_t)};
  const VkSpecializationInfo specialization = {1, &entry, sizeof(one_sample), &one_sample};
  VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  info.stage.module = module;
  info.stage.pName = shader->entry.c_str();
  info.stage.pSpecializationInfo = &specialization;
  info.layout = p->layout;
  const VkResult r = vkCreateComputePipelines(device_, driver_cache_.For(0), 1, &info, nullptr, &p->pipeline);
  vkDestroyShaderModule(device_, module, nullptr);
  if (r != VK_SUCCESS) {
    REXLOG_WARN("[vulkan] compute pipeline failed ({})", int(r));
    p->pipeline = VK_NULL_HANDLE;
    delete p;
    return nullptr;
  }
  return Adopt<gfx::Pipeline>(p);
}

gfx::Ref<gfx::Pipeline> Device::CreateGraphicsPipeline(const gfx::GraphicsPipelineDesc& d) {
  return CreateGraphicsPipeline(d, true);
}

gfx::Ref<gfx::Pipeline> Device::CreateGraphicsPipeline(const gfx::GraphicsPipelineDesc& d, bool wrap_in_shaders) {
  uint64_t vs_key = 0, gs_key = 0, ps_key = 0;
  const std::shared_ptr<const ConvertedShader> vs = ShaderFor(d.vs, nullptr, 0, &vs_key);
  if (!vs) return nullptr;
  // FM4_VULKAN_WRAP_PS (test switch, wrap_patch.h): the cylindrical wrap in
  // the vertex and pixel shaders, without the geometry shader. Each wrapped component: its
  // interpolator's location (semantic TEXCOORD<host interpolator>) and a free one for its copy.
  const WrapMode wrap_mode = WrapModeFromEnvironment();
  std::vector<WrapComponent> wrap;
  if (wrap_in_shaders && wrap_mode != WrapMode::kGeometryShader && d.interpolator_wrap && (d.gs.data || d.gs.spirv) &&
      (d.ps.data || d.ps.spirv) && (wrap_mode != WrapMode::kBarycentric || fragment_barycentric_)) {
    uint32_t next = OutputLocationEnd(vs->outputs.get());
    for (uint32_t j = 0; j < 8 && wrap_in_shaders; ++j) {
      const uint32_t mask = (d.interpolator_wrap >> (4 * j)) & 0xF;
      if (!mask) continue;
      uint32_t location = 0;
      if (!OutputLocation(vs->outputs.get(), "TEXCOORD", j, &location)) {
        wrap_in_shaders = false;
        break;
      }
      for (uint32_t c = 0; c < 4; ++c) {
        if (mask & (1u << c)) wrap.push_back({location, c, next++});
      }
    }
    // One BaryCoordKHR built-in a shader: the barycentric form takes one wrapped component.
    if (wrap_mode == WrapMode::kBarycentric && wrap.size() != 1) wrap_in_shaders = false;
  } else {
    wrap_in_shaders = false;
  }
  std::shared_ptr<const ConvertedShader> gs, ps;
  if ((d.gs.data || d.gs.spirv) && !wrap_in_shaders) {
    gs = ShaderFor(d.gs, vs.get(), vs_key, &gs_key);
    if (!gs) return nullptr;
  }
  if (d.ps.data || d.ps.spirv) {
    ps = gs ? ShaderFor(d.ps, gs.get(), gs_key, &ps_key) : ShaderFor(d.ps, vs.get(), vs_key, &ps_key);
    if (!ps) return nullptr;
  }
  std::vector<const ConvertedShader*> stages = {vs.get()};
  if (gs) stages.push_back(gs.get());
  if (ps) stages.push_back(ps.get());

  auto* p = new Pipeline(this);
  p->bind_point = VK_PIPELINE_BIND_POINT_GRAPHICS;
  p->trace_key = ps_key ? ps_key : vs_key;
  std::vector<std::vector<uint32_t>> patched;
  if (!BuildBindings(Get(d.layout), stages, p, &patched)) {
    delete p;
    return nullptr;
  }
  if (wrap_in_shaders) {
    std::string error;
    std::string notes;
    if (patched.size() != 2 || !PatchWrap(wrap_mode, wrap, &patched[0], &patched[1], &error, &notes)) {
      REXLOG_WARN("[vulkan] the wrap in the shaders: the geometry shader stays for vs {:016X} ps {:016X} ({})",
                  d.debug_ids[0], d.debug_ids[2], error);
      delete p;
      return CreateGraphicsPipeline(d, false);
    }
    if (!notes.empty()) {
      REXLOG_INFO("[vulkan] the wrap in the shaders: vs {:016X} ps {:016X}: {}", d.debug_ids[0], d.debug_ids[2], notes);
    }
  }
  if (const char* dir = FM4_TEST_ENV("FM4_VULKAN_SPIRV_DIR")) {
    // FM4_VULKAN_SPIRV_DIR (test aid): a guest pipeline's stages as they go to
    // the driver, for offline compilers (RGA) that take a pipeline's stages together:
    // <dir>\p-<vertex>-<modification>-<pixel>-<modification>.vert.spv / .geom.spv / .frag.spv,
    // named by the guest shaders' microcode hashes (GraphicsPipelineDesc::debug_ids).
    const uint64_t* ids = d.debug_ids;
    for (size_t i = 0; i < stages.size() && ids[0]; ++i) {
      const char* kind = stages[i]->stage == VK_SHADER_STAGE_FRAGMENT_BIT   ? "frag"
                         : stages[i]->stage == VK_SHADER_STAGE_GEOMETRY_BIT ? "geom"
                                                                            : "vert";
      char name[128];
      std::snprintf(name, sizeof(name), "\\p-%016llX-%016llX-%016llX-%016llX.%s.spv", (unsigned long long)ids[0],
                    (unsigned long long)ids[1], (unsigned long long)ids[2], (unsigned long long)ids[3], kind);
      if (FILE* f = std::fopen((std::string(dir) + name).c_str(), "wb")) {
        std::fwrite(patched[i].data(), 4, patched[i].size(), f);
        std::fclose(f);
      }
    }
  }
  const uint32_t samples = std::max<uint32_t>(d.samples, 1);
  const VkSpecializationMapEntry entry = {0, 0, sizeof(uint32_t)};
  const VkSpecializationInfo specialization = {1, &entry, sizeof(samples), &samples};
  VkPipelineShaderStageCreateInfo stage_info[3] = {};
  uint32_t stage_count = 0;
  bool modules_ok = true;
  for (size_t i = 0; i < stages.size(); ++i) {
    VkPipelineShaderStageCreateInfo& s = stage_info[stage_count++];
    s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    s.stage = stages[i]->stage;
    s.module = Module(patched[i]);
    s.pName = stages[i]->entry.c_str();
    s.pSpecializationInfo = &specialization;
    modules_ok = modules_ok && s.module;
  }

  VkPipelineVertexInputStateCreateInfo vertex_input = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo input = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  // The topology is set per draw (IASetPrimitiveTopology; dynamic state within its class).
  switch (d.topology) {
    case gfx::TopologyType::kPoint: input.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case gfx::TopologyType::kLine: input.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    default: input.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
  }
  p->strip_cut = d.strip_cut != 0;
  VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  // D3D12 without depth clipping clamps to the viewport's depth range.
  raster.depthClampEnable = d.rasterizer.depth_clip ? VK_FALSE : VK_TRUE;
  raster.polygonMode = d.rasterizer.fill == gfx::kFillWireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
  raster.cullMode = d.rasterizer.cull == gfx::kCullFront  ? VK_CULL_MODE_FRONT_BIT
                    : d.rasterizer.cull == gfx::kCullBack ? VK_CULL_MODE_BACK_BIT
                                                          : VK_CULL_MODE_NONE;
  // The viewport is flipped (negative height, sink.cpp), so framebuffer winding is D3D's.
  raster.frontFace = d.rasterizer.front_counter_clockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
  raster.depthBiasEnable = d.rasterizer.depth_bias || d.rasterizer.slope_scaled_depth_bias != 0.0f;
  raster.depthBiasConstantFactor = float(d.rasterizer.depth_bias);
  raster.depthBiasClamp = d.rasterizer.depth_bias_clamp;
  raster.depthBiasSlopeFactor = d.rasterizer.slope_scaled_depth_bias;
  raster.lineWidth = 1.0f;
  // 24-bit unorm depth kept in a float image: the constant bias in units of 2^-24, as a D24
  // attachment takes it (D3D12's DepthBias for D24; a float attachment's unit depends on the
  // primitive's depth: 2^-24 only for depths from 0.5 to 1). Without the extension the float
  // unit stands (the same there, finer nearer the camera).
  VkDepthBiasRepresentationInfoEXT bias_representation = {
      VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT};
  if (raster.depthBiasEnable && depth24_as_float_ && depth_bias_unorm_ &&
      DepthImageFormat(d.depth_format) == VK_FORMAT_D32_SFLOAT_S8_UINT &&
      (d.depth_format == gfx::Format::kD24UnormS8Uint || d.depth_format == gfx::Format::kR24G8Typeless)) {
    bias_representation.depthBiasRepresentation =
        VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT;
    bias_representation.depthBiasExact = depth_bias_exact_ ? VK_TRUE : VK_FALSE;
    raster.pNext = &bias_representation;
  }
  VkPipelineMultisampleStateCreateInfo multisample = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VkSampleCountFlagBits(samples);
  const VkSampleMask sample_mask = d.sample_mask;
  multisample.pSampleMask = &sample_mask;
  multisample.alphaToCoverageEnable = d.blend.alpha_to_coverage ? VK_TRUE : VK_FALSE;
  // 2x MSAA takes its sample positions per draw (the Xenos ones, or the standard ones).
  VkPipelineSampleLocationsStateCreateInfoEXT locations = {
      VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT};
  p->sample_locations = samples == 2 && features_.programmable_sample_positions;
  if (p->sample_locations) {
    locations.sampleLocationsEnable = VK_TRUE;
    locations.sampleLocationsInfo.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;  // set per draw
    multisample.pNext = &locations;
  }
  VkPipelineDepthStencilStateCreateInfo depth = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  const gfx::DepthStencilDesc& ds = d.depth_stencil;
  depth.depthTestEnable = ds.depth_enable ? VK_TRUE : VK_FALSE;
  depth.depthWriteEnable = ds.depth_enable && ds.depth_write_mask ? VK_TRUE : VK_FALSE;
  depth.depthCompareOp = Compare(ds.depth_func);
  depth.stencilTestEnable = ds.stencil_enable ? VK_TRUE : VK_FALSE;
  depth.front = Stencil(ds.front, ds.stencil_read_mask, ds.stencil_write_mask);
  depth.back = Stencil(ds.back, ds.stencil_read_mask, ds.stencil_write_mask);
  VkPipelineColorBlendAttachmentState attachments[8] = {};
  p->color_count = d.render_target_count;
  for (uint32_t i = 0; i < d.render_target_count && i < 8; ++i) {
    const gfx::BlendTarget& t = d.blend.targets[d.blend.independent ? i : 0];
    VkPipelineColorBlendAttachmentState& a = attachments[i];
    a.blendEnable = t.enable ? VK_TRUE : VK_FALSE;
    a.srcColorBlendFactor = Blend(t.src);
    a.dstColorBlendFactor = Blend(t.dest);
    a.colorBlendOp = BlendOp(t.op);
    a.srcAlphaBlendFactor = Blend(t.src_alpha);
    a.dstAlphaBlendFactor = Blend(t.dest_alpha);
    a.alphaBlendOp = BlendOp(t.op_alpha);
    a.colorWriteMask = t.write_mask & 0xF;
    p->color_formats[i] = AttachmentFormat(d.render_target_formats[i], false);
  }
  VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = p->color_count;
  blend.pAttachments = attachments;
  const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                           VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                                           VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
                                           VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
                                           VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT};
  VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = uint32_t(std::size(dynamic_states)) - (p->sample_locations ? 0 : 1);
  dynamic.pDynamicStates = dynamic_states;
  p->depth_format = AttachmentFormat(d.depth_format, true);
  p->depth_has_stencil = p->depth_format == VK_FORMAT_D24_UNORM_S8_UINT || p->depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT;
  p->samples = samples;
  VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rendering.colorAttachmentCount = p->color_count;
  rendering.pColorAttachmentFormats = p->color_formats;
  rendering.depthAttachmentFormat = p->depth_format;
  rendering.stencilAttachmentFormat = p->depth_has_stencil ? p->depth_format : VK_FORMAT_UNDEFINED;

  VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  info.pNext = &rendering;
  info.stageCount = stage_count;
  info.pStages = stage_info;
  info.pVertexInputState = &vertex_input;
  info.pInputAssemblyState = &input;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pDepthStencilState = &depth;
  info.pColorBlendState = &blend;
  info.pDynamicState = &dynamic;
  info.layout = p->layout;
  if (pipeline_stats_) info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
  VkResult r = VK_ERROR_UNKNOWN;
  if (modules_ok) r = vkCreateGraphicsPipelines(device_, driver_cache_.For(d.cache_group), 1, &info, nullptr, &p->pipeline);
  for (uint32_t i = 0; i < stage_count; ++i) {
    if (stage_info[i].module) vkDestroyShaderModule(device_, stage_info[i].module, nullptr);
  }
  if (r != VK_SUCCESS) {
    REXLOG_WARN("[vulkan] graphics pipeline failed ({})", int(r));
    p->pipeline = VK_NULL_HANDLE;
    delete p;
    return nullptr;
  }
  if (pipeline_stats_) WritePipelineStats(p->pipeline, d.debug_ids);
  return Adopt<gfx::Pipeline>(p);
}

void Device::OpenPipelineStats(bool supported) {
  const char* path = FM4_TEST_ENV("FM4_VULKAN_PIPELINE_STATS");
  if (!path || !*path) return;
  if (!supported || !vkGetPipelineExecutablePropertiesKHR || !vkGetPipelineExecutableStatisticsKHR) {
    REXLOG_WARN("[vulkan] FM4_VULKAN_PIPELINE_STATS: the device has no VK_KHR_pipeline_executable_properties");
    return;
  }
  pipeline_stats_ = std::fopen(path, "ab");
  if (!pipeline_stats_) {
    REXLOG_WARN("[vulkan] FM4_VULKAN_PIPELINE_STATS: cannot open {}", path);
    return;
  }
  REXLOG_INFO("[vulkan] pipeline statistics to {} (FM4_VULKAN_PIPELINE_STATS)", path);
}

void Device::WritePipelineStats(VkPipeline pipeline, const uint64_t ids[4]) {
  // One line per statistic: vertex shader, its modification, pixel shader, its modification (the
  // guest shaders' microcode hashes; 0 for pipelines of the renderer's own), executable index and
  // name (a stage, as the driver names it), statistic name, value.
  VkPipelineInfoKHR info = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
  info.pipeline = pipeline;
  uint32_t count = 0;
  if (vkGetPipelineExecutablePropertiesKHR(device_, &info, &count, nullptr) != VK_SUCCESS || !count) return;
  std::vector<VkPipelineExecutablePropertiesKHR> executables(
      count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
  if (vkGetPipelineExecutablePropertiesKHR(device_, &info, &count, executables.data()) != VK_SUCCESS) return;
  std::string lines;
  char head[96];
  std::snprintf(head, sizeof(head), "%016llX,%016llX,%016llX,%016llX,", (unsigned long long)ids[0],
                (unsigned long long)ids[1], (unsigned long long)ids[2], (unsigned long long)ids[3]);
  for (uint32_t e = 0; e < count; ++e) {
    VkPipelineExecutableInfoKHR exec_info = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
    exec_info.pipeline = pipeline;
    exec_info.executableIndex = e;
    uint32_t stats = 0;
    if (vkGetPipelineExecutableStatisticsKHR(device_, &exec_info, &stats, nullptr) != VK_SUCCESS) continue;
    std::vector<VkPipelineExecutableStatisticKHR> values(stats, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
    if (vkGetPipelineExecutableStatisticsKHR(device_, &exec_info, &stats, values.data()) != VK_SUCCESS) continue;
    for (const VkPipelineExecutableStatisticKHR& s : values) {
      char value[48];
      switch (s.format) {
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
          std::snprintf(value, sizeof(value), "%u", unsigned(s.value.b32));
          break;
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
          std::snprintf(value, sizeof(value), "%lld", (long long)s.value.i64);
          break;
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
          std::snprintf(value, sizeof(value), "%llu", (unsigned long long)s.value.u64);
          break;
        default:
          std::snprintf(value, sizeof(value), "%g", s.value.f64);
          break;
      }
      std::string name = s.name;
      std::replace(name.begin(), name.end(), ',', ';');
      std::string exec_name = executables[e].name;
      std::replace(exec_name.begin(), exec_name.end(), ',', ';');
      lines += head + std::to_string(e) + "," + exec_name + "," + name + "," + value + "\n";
    }
  }
  std::lock_guard lock(pipeline_stats_mutex_);
  std::fwrite(lines.data(), 1, lines.size(), pipeline_stats_);
  std::fflush(pipeline_stats_);
}

}  // namespace renderer::vulkan
