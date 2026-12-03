// The game's shaders as it creates them:
// pass-through hooks on the XDK's shader creation, so the native renderer can build the pipelines
// of the shipped key list that use a shader while the game is still loading, instead of when a draw
// first needs one.
//
// FM4 creates a pixel shader with D3DDevice_CreatePixelShader (sub_826EC998: the microcode's
// physical part copied into its own physical memory, the object made by XGRegisterPixelShader,
// sub_826EC448) and readies a vertex shader for its vertex layout with D3DVertexShader_Bind
// (sub_826F2610), which patches its vertex fetches in place. What the GPU later loads with IM_LOAD
// (sub_82343170 for both, sub_826F24B8 for a vertex shader drawn without a bind) is that memory, so
// its XXH3 is the hash the draws carry. A vertex shader drawn without a bind is patched into the
// command stream at the draw; it is not seen here.
//
// Off until the renderer enables it: the hooks then only call the game's functions.
#pragma once

#include <vector>

#include "exec/pipeline_cache.h"

namespace fm4::gpu::shader_loads {

// From now on, shaders the game creates are kept for Take. Any thread.
void Enable();
// The shaders created since the last call, each once (by stage and hash). Any thread (the
// renderer's draw thread, at every swap).
void Take(std::vector<renderer::exec::ShaderLoad>& out);

}  // namespace fm4::gpu::shader_loads
