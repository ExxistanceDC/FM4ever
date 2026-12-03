#include "vulkan/shaders.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include <xxhash.h>

#include "dxbc-spirv/dxbc/dxbc_container.h"
#include "dxbc-spirv/dxbc/dxbc_converter.h"
#include "dxbc-spirv/ir/ir.h"
#include "dxbc-spirv/ir/ir_builder.h"
#include "dxbc-spirv/ir/ir_legalize.h"
#include "dxbc-spirv/ir/passes/ir_pass_lower_io.h"
#include "dxbc-spirv/spirv/spirv_builder.h"
#include "dxbc-spirv/spirv/spirv_mapping.h"
#include "dxbc-spirv/util/util_log.h"

namespace renderer::vulkan {

using namespace dxbc_spv;

struct StageOutputs {
  ir::ShaderStage stage = ir::ShaderStage::eVertex;
  ir::IoMap map;
};
void StageOutputsDeleter::operator()(StageOutputs* outputs) const { delete outputs; }

namespace {

// D3D's registers as they are (shaders.h): set = space, binding = kind << 16 | register.
class RegisterMapping final : public spirv::ResourceMapping {
 public:
  spirv::DescriptorBinding mapDescriptor(ir::ScalarType type, uint32_t space, uint32_t index) override {
    RegisterKind kind = RegisterKind::kSrv;
    switch (type) {
      case ir::ScalarType::eCbv: kind = RegisterKind::kCbv; break;
      case ir::ScalarType::eSrv: kind = RegisterKind::kSrv; break;
      case ir::ScalarType::eUav: kind = RegisterKind::kUav; break;
      case ir::ScalarType::eSampler: kind = RegisterKind::kSampler; break;
      default: unmapped = true; break;  // UAV counters, input targets: not used by the executor
    }
    spirv::DescriptorBinding binding;
    binding.set = space;
    binding.binding = (uint32_t(kind) << kRegisterKindShift) | (index & 0xFFFF);
    return binding;
  }
  uint32_t mapPushData(ir::ShaderStageMask) override { return 0; }
  bool unmapped = false;
};

// The converter's messages for this thread's conversion (it logs to stderr without a logger).
class CollectingLogger final : public util::Logger {
 public:
  void message(util::LogLevel severity, const char* text) override {
    if (severity >= util::LogLevel::eWarn) {
      if (!messages.empty()) messages += "; ";
      messages += text;
    }
  }
  util::LogLevel getMinimumSeverity() override { return util::LogLevel::eWarn; }
  std::string messages;
};

VkShaderStageFlagBits VulkanStage(ir::ShaderStage stage) {
  switch (stage) {
    case ir::ShaderStage::ePixel: return VK_SHADER_STAGE_FRAGMENT_BIT;
    case ir::ShaderStage::eGeometry: return VK_SHADER_STAGE_GEOMETRY_BIT;
    case ir::ShaderStage::eCompute: return VK_SHADER_STAGE_COMPUTE_BIT;
    case ir::ShaderStage::eHull: return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    case ir::ShaderStage::eDomain: return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    default: return VK_SHADER_STAGE_VERTEX_BIT;
  }
}

}  // namespace

bool ConvertDxbc(const void* dxbc, size_t size, const StageOutputs* previous,
                 const ConverterOptions& options, ConvertedShader* out, std::string* error) {
  CollectingLogger logger;
  auto fail = [&](const char* what) {
    if (error) *error = logger.messages.empty() ? std::string(what) : std::string(what) + ": " + logger.messages;
    return false;
  };
  dxbc::Container container(dxbc, size);
  if (!container) return fail("not a DXBC container");
  dxbc::Converter::Options converter_options = {};
  converter_options.includeDebugNames = false;
  dxbc::Converter converter(std::move(container), converter_options);
  ir::Builder builder;
  if (!converter.convertShader(builder)) return fail("conversion failed");

  // The compile options of dxbc-spirv's own compiler (tools\dxbc_compiler.cpp), which the stage 0
  // spike validated on every shader of the baseline captures.
  ir::CompileOptions compile = {};
  compile.bufferOptions.useTypedForSparseFeedback = true;
  compile.bufferIndexing.allowDynamicIndexing = true;
  compile.cseOptions.relocateDescriptorLoad = true;
  compile.cseOptions.resolveOverlappingLoads = true;
  compile.descriptorIndexing.optimizeDescriptorIndexing = true;
  ir::legalizeIr(builder, compile);

  const ir::ShaderStage stage = ir::IoMap::getStageForBuilder(builder);
  {
    ir::LowerIoPass io(builder);
    // D3D links a stage's inputs to the previous stage's outputs by semantic: where the
    // registers differ, the inputs move to the outputs' locations, and inputs nothing writes
    // read zero.
    if (previous && stage != ir::ShaderStage::eVertex && stage != ir::ShaderStage::eCompute) {
      if (!ir::IoMap::checkCompatibility(previous->stage, previous->map, stage,
                                         ir::IoMap::forInputs(builder), true)) {
        io.resolveSemanticIo(previous->map);
        if (!ir::IoMap::checkCompatibility(previous->stage, previous->map, stage,
                                           ir::IoMap::forInputs(builder), false)) {
          io.resolveMismatchedIo(previous->stage, previous->map);
        }
      }
    }
    io.lowerSampleCountToSpecConstant(0u);
  }

  RegisterMapping mapping;
  spirv::SpirvBuilder::Options spirv_options = {};
  spirv_options.includeDebugNames = false;
  spirv_options.floatControls2 = false;
  using ir::RoundMode;
  using ir::DenormMode;
  spirv_options.supportedRoundModesF16 = ir::RoundModes(
      (options.round_rte_f16 ? RoundMode::eNearestEven : RoundMode::eFlagEnum) |
      (options.round_rtz_f16 ? RoundMode::eZero : RoundMode::eFlagEnum));
  spirv_options.supportedRoundModesF32 = ir::RoundModes(
      (options.round_rte_f32 ? RoundMode::eNearestEven : RoundMode::eFlagEnum) |
      (options.round_rtz_f32 ? RoundMode::eZero : RoundMode::eFlagEnum));
  // Float controls the device does not have must not be declared (the RTX 5080 reports no
  // 32-bit denormal flushing, stage 0).
  spirv_options.supportedDenormModesF16 = ir::DenormModes(
      (options.denorm_flush_f16 ? DenormMode::eFlush : DenormMode::eFlagEnum) |
      (options.denorm_preserve_f16 ? DenormMode::ePreserve : DenormMode::eFlagEnum));
  spirv_options.supportedDenormModesF32 = ir::DenormModes(
      (options.denorm_flush_f32 ? DenormMode::eFlush : DenormMode::eFlagEnum) |
      (options.denorm_preserve_f32 ? DenormMode::ePreserve : DenormMode::eFlagEnum));
  spirv_options.supportsZeroInfNanPreserveF16 = options.zero_inf_nan_f16;
  spirv_options.supportsZeroInfNanPreserveF32 = options.zero_inf_nan_f32;
  spirv::SpirvBuilder spirv_builder(builder, mapping, spirv_options);
  spirv_builder.buildSpirvBinary();
  if (mapping.unmapped) return fail("declares a UAV counter or input target");
  out->spirv = spirv_builder.getSpirvBinary();
  if (out->spirv.empty()) return fail("no SPIR-V");
  out->stage = VulkanStage(stage);
  out->outputs.reset(new StageOutputs{stage, ir::IoMap::forOutputs(builder, 0)});
  return true;
}

bool OutputLocation(const StageOutputs* outputs, const char* name, uint32_t index, uint32_t* location) {
  if (!outputs) return false;
  ir::IoSemantic wanted;
  wanted.name = name;
  wanted.index = index;
  for (const ir::IoLocation& entry : outputs->map) {
    if (entry.getType() != ir::IoEntryType::ePerVertex) continue;
    if (outputs->map.getSemanticForEntry(entry).matches(wanted)) {
      *location = entry.getLocationIndex();
      return true;
    }
  }
  return false;
}

uint32_t OutputLocationEnd(const StageOutputs* outputs) {
  uint32_t end = 0;
  if (!outputs) return end;
  for (const ir::IoLocation& entry : outputs->map) {
    if (entry.getType() == ir::IoEntryType::ePerVertex) end = std::max<uint32_t>(end, entry.getLocationIndex() + 1u);
  }
  return end;
}

// The map: u8 stage, u16 entries; per entry u8 type, u8 location or built-in, u8 component mask,
// u8 semantic name length, u32 semantic index, the name.
std::vector<uint8_t> SerializeOutputs(const StageOutputs* outputs) {
  std::vector<uint8_t> out;
  if (!outputs) return out;
  out.push_back(uint8_t(outputs->stage));
  const uint32_t count = outputs->map.getCount();
  out.push_back(uint8_t(count));
  out.push_back(uint8_t(count >> 8));
  for (const ir::IoLocation& entry : outputs->map) {
    const ir::IoSemantic semantic = outputs->map.getSemanticForEntry(entry);
    const ir::IoEntryType type = entry.getType();
    out.push_back(uint8_t(type));
    out.push_back(type == ir::IoEntryType::eBuiltIn ? uint8_t(entry.getBuiltIn()) : entry.getLocationIndex());
    out.push_back(entry.getComponentMask());
    const size_t name = std::min<size_t>(semantic.name.size(), 255);
    out.push_back(uint8_t(name));
    for (uint32_t i = 0; i < 4; ++i) out.push_back(uint8_t(semantic.index >> (8 * i)));
    out.insert(out.end(), semantic.name.begin(), semantic.name.begin() + ptrdiff_t(name));
  }
  return out;
}

StageOutputsPtr DeserializeOutputs(const uint8_t* data, size_t size) {
  if (!data || size < 3) return nullptr;
  StageOutputsPtr outputs(new StageOutputs{});
  outputs->stage = ir::ShaderStage(data[0]);
  const uint32_t count = uint32_t(data[1]) | uint32_t(data[2]) << 8;
  size_t at = 3;
  for (uint32_t i = 0; i < count; ++i) {
    if (size - at < 8) return nullptr;
    const auto type = ir::IoEntryType(data[at]);
    const uint8_t where = data[at + 1], mask = data[at + 2], name = data[at + 3];
    uint32_t index = 0;
    for (uint32_t b = 0; b < 4; ++b) index |= uint32_t(data[at + 4 + b]) << (8 * b);
    at += 8;
    if (size - at < name || uint8_t(type) > uint8_t(ir::IoEntryType::eBuiltIn)) return nullptr;
    ir::IoSemantic semantic;
    semantic.name.assign(reinterpret_cast<const char*>(data + at), name);
    semantic.index = index;
    at += name;
    const ir::IoLocation entry = type == ir::IoEntryType::eBuiltIn
                                     ? ir::IoLocation(ir::BuiltIn(where), mask)
                                     : ir::IoLocation(type, where, mask);
    outputs->map.add(entry, std::move(semantic));
  }
  if (at != size) return nullptr;
  return outputs;
}

#ifndef FM4_DXBC_SPIRV_VERSION
#define FM4_DXBC_SPIRV_VERSION "unknown"
#endif

uint64_t ConverterStamp(const ConverterOptions& options) {
  std::string what = std::string("dxbc-spirv ") + FM4_DXBC_SPIRV_VERSION + "; conversion " +
                     std::to_string(kConversionVersion) + "; options ";
  const bool flags[] = {options.round_rte_f16,       options.round_rte_f32,      options.round_rtz_f16,
                        options.round_rtz_f32,       options.denorm_preserve_f16, options.denorm_preserve_f32,
                        options.denorm_flush_f16,    options.denorm_flush_f32,    options.zero_inf_nan_f16,
                        options.zero_inf_nan_f32};
  for (const bool flag : flags) what += flag ? '1' : '0';
  return XXH3_64bits(what.data(), what.size());
}

namespace {

// SPIR-V opcodes, decorations and enums the reflection reads.
enum : uint32_t {
  kOpEntryPoint = 15,
  kOpTypeImage = 25,
  kOpTypeSampler = 26,
  kOpTypeSampledImage = 27,
  kOpTypeArray = 28,
  kOpTypeRuntimeArray = 29,
  kOpTypeStruct = 30,
  kOpTypePointer = 32,
  kOpConstant = 43,
  kOpVariable = 59,
  kOpDecorate = 71,
  kDecorationSpecId = 1,
  kDecorationBlock = 2,
  kDecorationBufferBlock = 3,
  kDecorationBinding = 33,
  kDecorationDescriptorSet = 34,
  kStorageUniformConstant = 0,
  kStorageUniform = 2,
  kStoragePushConstant = 9,
  kStorageStorageBuffer = 12,
  kDimBuffer = 5,
  kDimSubpassData = 6,
};

}  // namespace

bool Reflect(const std::vector<uint32_t>& spirv, ShaderReflection* out, std::string* error) {
  auto fail = [&](const char* what) {
    if (error) *error = what;
    return false;
  };
  if (spirv.size() < 5 || spirv[0] != 0x07230203u) return fail("not SPIR-V");
  struct Type {
    uint32_t op = 0;
    uint32_t a = 0, b = 0, c = 0;  // image: dim, sampled; array: element, length id; pointer: storage, type
  };
  std::unordered_map<uint32_t, Type> types;
  std::unordered_map<uint32_t, uint32_t> constants;
  struct Decorations {
    size_t set_word = 0, binding_word = 0;
    bool block = false, buffer_block = false;
  };
  std::unordered_map<uint32_t, Decorations> decorations;
  struct Variable {
    uint32_t id, pointer_type, storage;
  };
  std::vector<Variable> variables;
  out->bindings.clear();
  out->entry.clear();
  out->sample_count_constant = false;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16, op = spirv[i] & 0xFFFF;
    if (!words || i + words > spirv.size()) return fail("bad instruction");
    const uint32_t* w = &spirv[i];
    switch (op) {
      case kOpEntryPoint: {
        static constexpr VkShaderStageFlagBits kModels[] = {
            VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
            VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
            VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
        if (out->entry.empty() && words > 3) {
          if (w[1] < 6) out->stage = kModels[w[1]];
          const char* name = reinterpret_cast<const char*>(&w[3]);
          out->entry.assign(name, strnlen(name, (words - 3) * 4));
        }
        break;
      }
      case kOpTypeImage:
        types[w[1]] = {op, w[3], w[7]};
        break;
      case kOpTypeSampler:
      case kOpTypeSampledImage:
      case kOpTypeStruct:
        types[w[1]] = {op, words > 2 ? w[2] : 0};
        break;
      case kOpTypeArray:
        types[w[1]] = {op, w[2], w[3]};
        break;
      case kOpTypeRuntimeArray:
        types[w[1]] = {op, w[2]};
        break;
      case kOpTypePointer:
        types[w[1]] = {op, w[2], w[3]};
        break;
      case kOpConstant:
        if (words >= 4) constants[w[2]] = w[3];
        break;
      case kOpVariable:
        variables.push_back({w[2], w[1], w[3]});
        break;
      case kOpDecorate:
        if (words >= 3) {
          Decorations& d = decorations[w[1]];
          if (w[2] == kDecorationDescriptorSet && words >= 4) d.set_word = i + 3;
          if (w[2] == kDecorationBinding && words >= 4) d.binding_word = i + 3;
          if (w[2] == kDecorationBlock) d.block = true;
          if (w[2] == kDecorationBufferBlock) d.buffer_block = true;
          if (w[2] == kDecorationSpecId && words >= 4 && w[3] == 0) out->sample_count_constant = true;
        }
        break;
      default:
        break;
    }
    i += words;
  }
  for (const Variable& v : variables) {
    if (v.storage != kStorageUniformConstant && v.storage != kStorageUniform &&
        v.storage != kStorageStorageBuffer) {
      if (v.storage == kStoragePushConstant) return fail("push constants");
      continue;
    }
    auto d = decorations.find(v.id);
    if (d == decorations.end() || !d->second.binding_word) continue;
    ShaderBinding b;
    b.set_word = d->second.set_word;
    b.binding_word = d->second.binding_word;
    b.set = b.set_word ? spirv[b.set_word] : 0;
    b.binding = spirv[b.binding_word];
    auto pointer = types.find(v.pointer_type);
    if (pointer == types.end() || pointer->second.op != kOpTypePointer) return fail("variable type");
    uint32_t type_id = pointer->second.b;
    // Arrays of descriptors.
    for (auto t = types.find(type_id); t != types.end();) {
      if (t->second.op == kOpTypeArray) {
        auto length = constants.find(t->second.b);
        b.count *= length != constants.end() ? length->second : 1;
      } else if (t->second.op == kOpTypeRuntimeArray && v.storage == kStorageUniformConstant) {
        return fail("unbounded descriptor array");
      } else {
        break;
      }
      type_id = t->second.a;
      t = types.find(type_id);
    }
    auto t = types.find(type_id);
    if (t == types.end()) return fail("descriptor type");
    if (v.storage == kStorageUniformConstant) {
      if (t->second.op == kOpTypeSampler) {
        b.type = VK_DESCRIPTOR_TYPE_SAMPLER;
      } else if (t->second.op == kOpTypeImage) {
        const bool storage = t->second.b == 2;
        if (t->second.a == kDimSubpassData) return fail("input attachment");
        if (t->second.a == kDimBuffer) {
          b.type = storage ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
        } else {
          b.type = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        }
      } else if (t->second.op == kOpTypeSampledImage) {
        b.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      } else {
        return fail("uniform constant of another type");
      }
    } else if (v.storage == kStorageUniform) {
      const auto block = decorations.find(type_id);
      const bool buffer_block = block != decorations.end() && block->second.buffer_block;
      b.type = buffer_block ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    } else {
      b.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    out->bindings.push_back(b);
  }
  return true;
}

}  // namespace renderer::vulkan
