// Shaders for the Vulkan backend: the DXBC the executor makes (the SDK's
// translator, the SDK's texture load and resolve shaders, the geometry shaders)
// converted to SPIR-V with dxbc-spirv at pipeline creation, and what the backend
// reads from and changes in any SPIR-V module - its descriptor bindings.
//
// Bindings. Every module comes with D3D's register numbering: descriptor set = register space,
// binding = (kind << 16) | register, kind 0 constant buffers (b), 1 shader resources (t), 2
// unordered access (u), 3 samplers (s). dxbc-spirv writes that through the resource mapping here;
// DXC writes it for FM4ever's own HLSL with -fvk-{b,t,u,s}-shift (renderer\CMakeLists.txt). At pipeline
// creation the backend finds each register in the pipeline layout (the D3D12 root signature it
// was described with) and rewrites the module's set and binding numbers to the one descriptor set
// it builds per draw.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "vulkan/vk.h"

namespace renderer::vulkan {

enum class RegisterKind : uint32_t { kCbv = 0, kSrv = 1, kUav = 2, kSampler = 3 };
constexpr uint32_t kRegisterKindShift = 16;

// What the converter may declare (the device's float controls; VK_KHR_shader_float_controls is
// core since Vulkan 1.2).
struct ConverterOptions {
  bool round_rte_f16 = false, round_rte_f32 = false, round_rtz_f16 = false, round_rtz_f32 = false;
  bool denorm_preserve_f16 = false, denorm_preserve_f32 = false;
  bool denorm_flush_f16 = false, denorm_flush_f32 = false;
  bool zero_inf_nan_f16 = false, zero_inf_nan_f32 = false;
};

// The outputs of a converted stage, which the next stage's inputs are matched against by
// semantic (D3D links stages by semantic name and index; SPIR-V by location).
struct StageOutputs;
struct StageOutputsDeleter {
  void operator()(StageOutputs* outputs) const;
};
using StageOutputsPtr = std::unique_ptr<StageOutputs, StageOutputsDeleter>;

struct ConvertedShader {
  std::vector<uint32_t> spirv;
  StageOutputsPtr outputs;
  VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
  std::string entry = "main";  // the entry point's name
};

// Converts one DXBC shader. `previous`: the outputs of the stage before (a geometry or pixel
// shader), or null. False with `error` set if the converter refused it.
bool ConvertDxbc(const void* dxbc, size_t size, const StageOutputs* previous,
                 const ConverterOptions& options, ConvertedShader* out, std::string* error);

// The location of the output with this semantic (case-insensitive) in a converted stage's outputs;
// false if there is none. And the first location past every output's.
bool OutputLocation(const StageOutputs* outputs, const char* name, uint32_t index, uint32_t* location);
uint32_t OutputLocationEnd(const StageOutputs* outputs);

// A converted stage's outputs as bytes (the SPIR-V cache's records, spirv_cache.h) and back (null
// from bytes that do not parse).
std::vector<uint8_t> SerializeOutputs(const StageOutputs* outputs);
StageOutputsPtr DeserializeOutputs(const uint8_t* data, size_t size);
// What a conversion's output depends on besides its DXBC and the stage before: dxbc-spirv's
// version (FM4_DXBC_SPIRV_VERSION, from bootstrap\toolchain.json), ConvertDxbc's own choices
// (kConversionVersion: raise it with any change to them) and the device's float controls.
constexpr uint32_t kConversionVersion = 1;
uint64_t ConverterStamp(const ConverterOptions& options);

// The descriptors a SPIR-V module declares, with where their set and binding numbers are.
struct ShaderBinding {
  uint32_t set = 0, binding = 0;  // as the module declares them
  VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
  uint32_t count = 1;  // array elements
  size_t set_word = 0, binding_word = 0;  // the OpDecorate literal's word index (0: none)
  RegisterKind kind() const { return RegisterKind(binding >> kRegisterKindShift); }
  uint32_t reg() const { return binding & ((1u << kRegisterKindShift) - 1); }
};
struct ShaderReflection {
  std::vector<ShaderBinding> bindings;
  VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
  std::string entry;  // the (first) entry point's name
  bool sample_count_constant = false;  // specialization constant 0 (dxbc-spirv: the sample count)
};
// False if the module is not SPIR-V or declares something the backend does not bind.
bool Reflect(const std::vector<uint32_t>& spirv, ShaderReflection* out, std::string* error);

}  // namespace renderer::vulkan
