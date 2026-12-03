// The game's shaders as it creates them (shader_loads.h).
//
// Object layouts, from the code that loads the shaders for a draw (sub_82343170 and sub_826F24B8,
// which write the IM_LOAD packets) and from the creation functions themselves:
//   pixel shader (XGRegisterPixelShader sub_826EC448: Common = 7): +0x18 the microcode's physical
//     memory; +0x28 the shader's cached part as created, whose word at +0x18 (object +0x40) is the
//     offset from the object of the program record: +0x28 the program's offset in the physical
//     memory, +0x2C its size in bytes.
//   vertex shader (XGRegisterVertexShader sub_826ECA88: Common = 6): +0x20 the physical memory;
//     +0x368 flags (0x20: a second pass, 0x40: bound); +0x380 + 8 * pass the offset from the object
//     of the pass's record: +0x368 the program's offset, +0x36C its size in bytes.
// The GPU address is the guest's own conversion (sub_826F24B8): the low 29 bits, plus 0x1000 for
// the 0xE0000000 view.
#include "gpu/shader_loads.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_set>
#include <utility>

#include <xxhash.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_shader_loads, false, "FM4",
                    "Test runs: log every shader the game creates (vertex shaders when bound "
                    "to their vertex layout) with the hash its draws will carry")
    .debug_only();
#endif

REX_EXTERN(__imp__sub_826EC998);
REX_EXTERN(__imp__sub_826F2610);

namespace {

constexpr uint32_t kMaxShaderDwords = 0xFFFF;  // IM_LOAD's size field

std::atomic<bool> g_enabled{false};
std::mutex g_mutex;
std::unordered_set<uint64_t> g_seen;  // hash * 2 + stage, every shader taken so far
std::vector<renderer::exec::ShaderLoad> g_pending;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  return rex::memory::load_and_swap<uint32_t>(base + address);
}

bool Enabled() {
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_shader_loads)) return true;
#endif
  return g_enabled.load(std::memory_order_relaxed);
}

// The program at `address` (a guest virtual address of physical memory), `bytes` long, as the GPU
// will load it.
void Note(uint32_t stage, uint32_t address, uint32_t bytes) {
  const uint32_t dwords = bytes / 4;
  if (!dwords || dwords > kMaxShaderDwords) return;
  const uint32_t physical = (address & 0x1FFFFFFF) + (((address >> 20) + 0x200) & 0x1000);
  rex::memory::Memory* memory = rex::system::kernel_state()->memory();
  memory->ProvidePhysicalMemory(physical, dwords * 4);
  const auto* ucode = memory->TranslatePhysical<const uint32_t*>(physical);
  const uint64_t hash = XXH3_64bits(ucode, size_t(dwords) * 4);
  {
    std::lock_guard lock(g_mutex);
    if (!g_seen.insert(hash * 2 + stage).second) return;
    renderer::exec::ShaderLoad& load = g_pending.emplace_back();
    load.hash = hash;
    load.stage = stage;
    load.ucode.resize(dwords);
    for (uint32_t i = 0; i < dwords; ++i) load.ucode[i] = rex::byte_swap(ucode[i]);
  }
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_shader_loads)) {
    REXLOG_INFO("[shaders] created {} shader {:016X} ({} dwords)", stage ? "pixel" : "vertex",
                hash, dwords);
  }
#endif
}

}  // namespace

// D3DDevice_CreatePixelShader(function): returns the shader (0 when out of memory).
REX_HOOK_RAW(sub_826EC998) {
  __imp__sub_826EC998(ctx, base);
  const uint32_t shader = ctx.r3.u32;
  if (!shader || !Enabled()) return;
  const uint32_t program = shader + Load32(base, shader + 0x40);
  Note(1, Load32(base, shader + 0x18) + Load32(base, program + 0x28), Load32(base, program + 0x2C));
}

// D3DVertexShader_Bind(shader, flags, vertex declaration, stream strides, pixel shader): the
// microcode patched for the declaration, in place.
REX_HOOK_RAW(sub_826F2610) {
  const uint32_t shader = ctx.r3.u32;
  __imp__sub_826F2610(ctx, base);
  if (!shader || !Enabled()) return;
  const uint32_t passes = (Load32(base, shader + 0x368) & 0x20) ? 2 : 1;
  const uint32_t memory = Load32(base, shader + 0x20);
  for (uint32_t pass = 0; pass < passes; ++pass) {
    const uint32_t program = shader + Load32(base, shader + 0x380 + 8 * pass);
    Note(0, memory + Load32(base, program + 0x368), Load32(base, program + 0x36C));
  }
}

namespace fm4::gpu::shader_loads {

void Enable() { g_enabled.store(true, std::memory_order_relaxed); }

void Take(std::vector<renderer::exec::ShaderLoad>& out) {
  std::lock_guard lock(g_mutex);
  if (g_pending.empty()) return;
  if (out.empty()) {
    out.swap(g_pending);
    return;
  }
  for (renderer::exec::ShaderLoad& load : g_pending) out.push_back(std::move(load));
  g_pending.clear();
}

}  // namespace fm4::gpu::shader_loads
