# Native renderer. Game-agnostic; built as part of the fm4 project, which
# adds this directory.
#   fm4_renderer_ir  frame IR (FramePacket) and its serialization; plain C++, no SDK dependency
#   fm4_renderer     capture from the executed command stream (SDK IGpuObserver)

# The build's flavour (fm4\CMakeLists.txt FM4EVER_DEV_TOOLS): the development build (ON) or the
# end-user build (OFF), for every target here. The end-user build reads none of the renderer's test
# aids from the environment and leaves their names out (gfx\test_aids.h, FM4_TEST_ENV).
if(NOT DEFINED FM4EVER_DEV_TOOLS)
    set(FM4EVER_DEV_TOOLS ON)
endif()
add_compile_definitions(FM4EVER_DEV_TOOLS=$<BOOL:${FM4EVER_DEV_TOOLS}>)

add_library(fm4_renderer_ir STATIC
    ir/frame_packet.cpp
    ir/frame_sequence.cpp
)
target_include_directories(fm4_renderer_ir PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fm4_renderer_ir PUBLIC cxx_std_23)

add_library(fm4_renderer STATIC
    capture/frame_recorder.cpp
    capture/memory_tracker.cpp
    exec/draw_registers.cpp
    exec/frontbuffer.cpp
)
target_link_libraries(fm4_renderer PUBLIC fm4_renderer_ir rex::runtime PRIVATE rex::xxhash)

# fm4_renderer_transforms: what a draw's transforms say, for the upscaler's motion and the
# real-wheel blur (exec\draw_transforms.h); plain C++.
add_library(fm4_renderer_transforms STATIC exec/draw_transforms.cpp)
target_include_directories(fm4_renderer_transforms PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fm4_renderer_transforms PUBLIC cxx_std_23)

# fm4_renderer_store: the pipeline store on disk (exec\pipeline_store.h) and its crash guard
# (exec\pipeline_guard.h); plain C++ and xxhash, so the unit tests can cover them without
# Direct3D.
add_library(fm4_renderer_store STATIC exec/pipeline_store.cpp exec/pipeline_guard.cpp)
target_include_directories(fm4_renderer_store PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fm4_renderer_store PUBLIC cxx_std_23)
target_link_libraries(fm4_renderer_store PRIVATE rex::xxhash)

# fm4_renderer_gfx: the graphics API layer under
# the executor (gfx\): plain C++, the same for
# every API; d3d12\ and vulkan\ implement it.
add_library(fm4_renderer_gfx STATIC
    gfx/command_list.cpp
    gfx/device.cpp
    gfx/gpu_profiler.cpp
)
target_include_directories(fm4_renderer_gfx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fm4_renderer_gfx PUBLIC cxx_std_23)

# fm4_renderer_exec: the native executor and everything it runs - EDRAM, textures,
# pipelines and their cache, the passes, wide art, the upscaler's front end - on the
# gfx layer, for every API. pipelines.cpp, textures.cpp and framegen_passes.cpp spell
# their canonical codes with D3D12 / DXGI names (exec\d3d12_codes.h: d3d12\native.h on
# Windows, the same numbers elsewhere). fm4_renderer_d3d12: the Direct3D 12 backend
# (device, command list, texture pool, snapshot reader, FSR and DLSS), Windows only.
# Without Windows (the Linux build) the executor runs on the Vulkan backend only: FSR
# 3.1 from vulkan\upscale_fsr.cpp and DLSS from vulkan\upscale_dlss.cpp where they are
# built in, no frame generation (exec\upscale_vulkan_only.cpp), and the few Win32
# calls (timers, the clock) are fm4's app\win32_shim.h. The unreleased features
# (fm4\CMakeLists.txt FM4EVER_UNRELEASED): one value for the executor, the live
# renderer, fpk and the exe (they share the executor's class layout). Off, none of
# their sources, shaders or tests is built.
if(NOT DEFINED FM4EVER_UNRELEASED)
    set(FM4EVER_UNRELEASED OFF)
endif()
if(NOT WIN32)
    add_library(fm4_renderer_exec STATIC
        exec/dealership.cpp
        exec/edram.cpp
        exec/executor.cpp
        exec/framegen_passes.cpp
        exec/hdr_passes.cpp
        exec/loading.cpp
        exec/overlay_font.cpp
        exec/paint.cpp
        exec/pipeline_cache.cpp
        exec/pipelines.cpp
        exec/present_passes.cpp
        exec/scaled_resolves.cpp
        exec/scene_hold.cpp
        exec/textures.cpp
        exec/upscale.cpp
        exec/upscale_vulkan_only.cpp
        exec/wheel_passes.cpp
        exec/wide_art.cpp
    )
    target_link_libraries(fm4_renderer_exec PUBLIC fm4_renderer fm4_renderer_gfx fm4_renderer_store
                          fm4_renderer_transforms PRIVATE rex::xxhash)
    target_include_directories(fm4_renderer_exec PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/src/graphics/shaders/bytecode/d3d12_5_1
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/src/graphics/shaders/bytecode/d3d12_6_0
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty/imgui
        ${CMAKE_CURRENT_SOURCE_DIR}/../fm4/src
        ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
    set_property(SOURCE exec/overlay_font.cpp APPEND PROPERTY OBJECT_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/inter/Inter-SemiBold.ttf)
    target_include_directories(fm4_renderer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../fm4/src)
endif()
if(WIN32)
    add_library(fm4_renderer_exec STATIC
        exec/dealership.cpp
        exec/edram.cpp
        exec/executor.cpp
        exec/framegen_passes.cpp
        exec/hdr_passes.cpp
        exec/loading.cpp
        exec/overlay_font.cpp
        exec/paint.cpp
        exec/pipeline_cache.cpp
        exec/pipelines.cpp
        exec/present_passes.cpp
        exec/scaled_resolves.cpp
        exec/scene_hold.cpp
        exec/textures.cpp
        exec/upscale.cpp
        exec/wheel_passes.cpp
        exec/wide_art.cpp
    )
    target_link_libraries(fm4_renderer_exec PUBLIC fm4_renderer fm4_renderer_gfx fm4_renderer_store
                          fm4_renderer_transforms PRIVATE rex::xxhash)
    add_library(fm4_renderer_d3d12 STATIC
        d3d12/command_list.cpp
        d3d12/device.cpp
        d3d12/snapshot_reader.cpp
        d3d12/texture_heaps.cpp
        d3d12/upscale_dlss.cpp
        d3d12/upscale_fsr.cpp
    )
    # The executor's upscaler front end makes the D3D12 FSR and DLSS backends (exec\upscale.h).
    target_link_libraries(fm4_renderer_d3d12 PUBLIC fm4_renderer_exec d3d12 dxgi dxguid
                          PRIVATE rex::xxhash)
    target_link_libraries(fm4_renderer_exec PUBLIC fm4_renderer_d3d12)
    # The SDK's precompiled Direct3D 12 shaders (texture loading, resolves), tracked in its source
    # tree (d3d12_6_0: DXIL ones FM4ever's SDK patches add).
    target_include_directories(fm4_renderer_exec PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/src/graphics/shaders/bytecode/d3d12_5_1
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/src/graphics/shaders/bytecode/d3d12_6_0)
    # The performance overlay's text (exec\overlay_font.cpp): stb_truetype as Dear
    # ImGui vendors it (imstb_truetype.h), and Inter SemiBold (thirdparty\inter, SIL OFL 1.1),
    # embedded with #embed.
    target_include_directories(fm4_renderer_exec PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty/imgui)
    set_property(SOURCE exec/overlay_font.cpp APPEND PROPERTY OBJECT_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/inter/Inter-SemiBold.ttf)
endif()

# FM4ever's own shaders: DXIL headers generated by DXC (Tools\dxc) at build time, and SPIR-V ones
# (<name>_spv.h, array <name>_spv) for the Vulkan backend. The SPIR-V keeps
# D3D's register numbering as vulkan\shaders.h expects it - set = space, binding = kind << 16
# | register (b 0, t 1, u 2, s 3) - and D3D's constant buffer layout and SV_Position.w; the
# backend rewrites the bindings for each pipeline.
find_program(FM4_DXC dxc HINTS ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/dxc/bin/x64 REQUIRED)
set(FM4_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(FM4_SHADER_HEADERS)
set(FM4_SPIRV_FLAGS -spirv -fspv-target-env=vulkan1.3 -fvk-use-dx-layout -fvk-use-dx-position-w
    -fvk-b-shift 0 all -fvk-t-shift 65536 all -fvk-u-shift 131072 all -fvk-s-shift 196608 all)
function(fm4_spirv_shader name source profile entry)
    set(out ${FM4_SHADER_DIR}/${name}_spv.h)
    add_custom_command(OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${FM4_SHADER_DIR}
        COMMAND ${FM4_DXC} -nologo -T ${profile} -E ${entry} -O3 ${FM4_SPIRV_FLAGS} ${ARGN}
                -Fh ${out} -Vn ${name}_spv ${source}
        DEPENDS ${source} ${CMAKE_CURRENT_SOURCE_DIR}/shaders/edram.hlsli
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_address.hlsli
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scaled_texels.hlsli
        COMMENT "DXC ${name} (SPIR-V)"
        VERBATIM)
    set(FM4_SHADER_HEADERS ${FM4_SHADER_HEADERS} ${out} PARENT_SCOPE)
endfunction()
function(fm4_shader name source profile entry)
    set(out ${FM4_SHADER_DIR}/${name}.h)
    add_custom_command(OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${FM4_SHADER_DIR}
        COMMAND ${FM4_DXC} -nologo -T ${profile} -E ${entry} -O3 ${ARGN} -Fh ${out} -Vn ${name}
                ${CMAKE_CURRENT_SOURCE_DIR}/${source}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${source}
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/edram.hlsli
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_address.hlsli
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scaled_texels.hlsli
        COMMENT "DXC ${name}"
        VERBATIM)
    fm4_spirv_shader(${name} ${CMAKE_CURRENT_SOURCE_DIR}/${source} ${profile} ${entry} ${ARGN})
    set(FM4_SHADER_HEADERS ${FM4_SHADER_HEADERS} ${out} PARENT_SCOPE)
endfunction()
# SDK patch 21's clamp of signed 16-bit resolves: its DXIL is in the SDK's d3d12_6_0 bytecode.
fm4_spirv_shader(resolve_clamp_signed_16_cs
                 ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/src/graphics/shaders/resolve_clamp_signed_16.cs.hlsl
                 cs_6_0 main)
set(dump shaders/edram_dump.hlsl)
set(load shaders/edram_load.hlsl)
fm4_shader(edram_dump_color_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=0 -D SOURCE_MSAA=0)
fm4_shader(edram_dump_color_ms_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=0 -D SOURCE_MSAA=1)
fm4_shader(edram_dump_depth_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=1 -D SOURCE_MSAA=0)
fm4_shader(edram_dump_depth_ms_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=1 -D SOURCE_MSAA=1)
fm4_shader(edram_load_vs ${load} vs_6_0 vs_main -D SOURCE_MSAA=0)
fm4_shader(edram_load_color_ps ${load} ps_6_0 ps_color -D SOURCE_MSAA=0)
fm4_shader(edram_load_color_ms_ps ${load} ps_6_0 ps_color -D SOURCE_MSAA=1)
fm4_shader(edram_load_depth_ps ${load} ps_6_0 ps_depth -D SOURCE_MSAA=0
           -D STENCIL_REFERENCE_OUTPUT=1)
fm4_shader(edram_load_depth_ms_ps ${load} ps_6_0 ps_depth -D SOURCE_MSAA=1
           -D STENCIL_REFERENCE_OUTPUT=1)
fm4_shader(edram_load_depth_only_ps ${load} ps_6_0 ps_depth_only -D SOURCE_MSAA=0)
fm4_shader(edram_load_depth_only_ms_ps ${load} ps_6_0 ps_depth_only -D SOURCE_MSAA=1)
fm4_shader(edram_load_stencil_bit_ps ${load} ps_6_0 ps_stencil_bit -D SOURCE_MSAA=0)
fm4_shader(edram_load_stencil_bit_ms_ps ${load} ps_6_0 ps_stencil_bit -D SOURCE_MSAA=1)
# The same at a rational scale (FRACTIONAL; edram.hlsli): _f.
fm4_shader(edram_dump_color_f_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=0 -D SOURCE_MSAA=0 -D FRACTIONAL=1)
fm4_shader(edram_dump_color_ms_f_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=0 -D SOURCE_MSAA=1 -D FRACTIONAL=1)
fm4_shader(edram_dump_depth_f_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=1 -D SOURCE_MSAA=0 -D FRACTIONAL=1)
fm4_shader(edram_dump_depth_ms_f_cs ${dump} cs_6_0 main -D SOURCE_DEPTH=1 -D SOURCE_MSAA=1 -D FRACTIONAL=1)
fm4_shader(edram_load_f_vs ${load} vs_6_0 vs_main -D SOURCE_MSAA=0 -D FRACTIONAL=1)
fm4_shader(edram_load_color_f_ps ${load} ps_6_0 ps_color -D SOURCE_MSAA=0 -D FRACTIONAL=1)
fm4_shader(edram_load_color_ms_f_ps ${load} ps_6_0 ps_color -D SOURCE_MSAA=1 -D FRACTIONAL=1)
fm4_shader(edram_load_depth_f_ps ${load} ps_6_0 ps_depth -D SOURCE_MSAA=0
           -D STENCIL_REFERENCE_OUTPUT=1 -D FRACTIONAL=1)
fm4_shader(edram_load_depth_ms_f_ps ${load} ps_6_0 ps_depth -D SOURCE_MSAA=1
           -D STENCIL_REFERENCE_OUTPUT=1 -D FRACTIONAL=1)
fm4_shader(edram_load_depth_only_f_ps ${load} ps_6_0 ps_depth_only -D SOURCE_MSAA=0 -D FRACTIONAL=1)
fm4_shader(edram_load_depth_only_ms_f_ps ${load} ps_6_0 ps_depth_only -D SOURCE_MSAA=1 -D FRACTIONAL=1)
fm4_shader(edram_load_stencil_bit_f_ps ${load} ps_6_0 ps_stencil_bit -D SOURCE_MSAA=0 -D FRACTIONAL=1)
fm4_shader(edram_load_stencil_bit_ms_f_ps ${load} ps_6_0 ps_stencil_bit -D SOURCE_MSAA=1 -D FRACTIONAL=1)
fm4_shader(edram_clear_f_cs shaders/edram_fill.hlsl cs_6_0 clear -D FRACTIONAL=1)
fm4_shader(edram_fill_rows_f_cs shaders/edram_fill.hlsl cs_6_0 fill_rows -D FRACTIONAL=1)
fm4_shader(scaled_fraction_downscale_cs shaders/scaled_fraction.hlsl cs_6_0 downscale -D DOWNSCALE=1)
fm4_shader(scaled_fraction_dense_cs shaders/scaled_fraction.hlsl cs_6_0 dense -D DENSE=1)
fm4_shader(scaled_verify_f_cs shaders/scaled_verify.hlsl cs_6_0 main -D FRACTIONAL=1)
# Direct resolves (edram_resolve.hlsl): per draw_util::ResolveCopyShaderIndex
# (0-8), resolution scale or not, and source - colour or depth (fast 32bpp copies only), single
# or multisampled. edram_resolve_shaders.h includes them all and lists them in kEdramResolveShaders.
set(FM4_RESOLVE_TABLE_INCLUDES "")
set(FM4_RESOLVE_TABLE_ROWS "")
# scaled: 0 no resolution scale, 1 a whole one, 2 a rational one (FRACTIONAL), 3 a
# rational one from the EDRAM buffer (BUFFER_SOURCE, in place of the SDK's scaled copies; no source
# render target, so depth 0 and msaa 0 only).
foreach(kind RANGE 8)
    foreach(scaled 0 1 2 3)
        set(scaled_defines -D RESOLVE_SCALED=1 -D FRACTIONAL=1)
        if(scaled LESS 2)
            set(scaled_defines -D RESOLVE_SCALED=${scaled})
        elseif(scaled EQUAL 3)
            list(APPEND scaled_defines -D BUFFER_SOURCE=1)
        endif()
        foreach(depth 0 1)
            if(depth AND (kind GREATER 1 OR scaled EQUAL 3))
                continue()
            endif()
            foreach(msaa 0 1)
                if(msaa AND scaled EQUAL 3)
                    continue()
                endif()
                set(name edram_resolve_${kind}_s${scaled}d${depth}m${msaa}_cs)
                fm4_shader(${name} shaders/edram_resolve.hlsl cs_6_0 main -D RESOLVE_KIND=${kind}
                           ${scaled_defines} -D SOURCE_DEPTH=${depth} -D SOURCE_MSAA=${msaa})
                string(APPEND FM4_RESOLVE_TABLE_INCLUDES "#include \"${name}.h\"\n#include \"${name}_spv.h\"\n")
                string(APPEND FM4_RESOLVE_TABLE_ROWS
                       "    {${kind}, ${scaled}, ${depth}, ${msaa}, 0, ${name}, sizeof(${name}), ${name}_spv, sizeof(${name}_spv)},\n")
                # The 32bpp copies also into the host texture
                # that samples the destination (HOST_DEST).
                if((kind EQUAL 0 OR kind EQUAL 1 OR kind EQUAL 6) AND NOT scaled EQUAL 3)
                    set(name edram_resolve_${kind}_s${scaled}d${depth}m${msaa}h_cs)
                    fm4_shader(${name} shaders/edram_resolve.hlsl cs_6_0 main -D RESOLVE_KIND=${kind}
                               ${scaled_defines} -D SOURCE_DEPTH=${depth} -D SOURCE_MSAA=${msaa}
                               -D HOST_DEST=1)
                    string(APPEND FM4_RESOLVE_TABLE_INCLUDES "#include \"${name}.h\"\n#include \"${name}_spv.h\"\n")
                    string(APPEND FM4_RESOLVE_TABLE_ROWS
                           "    {${kind}, ${scaled}, ${depth}, ${msaa}, 1, ${name}, sizeof(${name}), ${name}_spv, sizeof(${name}_spv)},\n")
                endif()
            endforeach()
        endforeach()
    endforeach()
endforeach()
# Specialised direct resolves (edram_resolve.hlsl SPECIALISED): the copies the game
# makes most, their constants fixed at compile time - per row the shader kind, depth source, samples
# log2, the render target's format, the resolve's EDRAM format, the destination format (-1: any; the
# fast copies do not read it), the sample selection and the host texture's format bits (-1: no host
# texture). From the six replay sequences: the scene's colour at
# 4x and 2x and the 1x copies of the 7e3 targets into 2_10_10_10, the reflection faces, the 16_16 copy
# at 4x, the scene's depth at 4x, the 1x copies of 8_8_8_8, 2_10_10_10, 32_FLOAT and depth, 8_8_8_8 at 2x and
# 8_8_8_8 into 8_8.
set(FM4_RESOLVE_SPECIALISATIONS
    "6 0 2 3 3 7 6 -1"     "6 0 2 3 3 7 6 0x21"
    "6 0 1 3 3 7 4 -1"     "6 0 1 3 3 7 4 0x21"
    "6 0 0 3 3 7 0 -1"     "6 0 0 3 3 7 0 0x21"
    "6 0 2 4 4 25 6 -1"
    "1 1 2 1 1 -1 0 -1"    "1 1 2 1 1 -1 0 0x24"
    "0 0 0 2 10 -1 0 -1"   "0 0 0 2 10 -1 0 0x1"
    "0 0 0 0 0 -1 0 -1"    "0 0 0 0 0 -1 0 0x22"
    "0 1 0 0 0 -1 0 -1"    "0 1 0 0 0 -1 0 0x22"
    "0 1 0 1 1 -1 0 -1"    "0 1 0 1 1 -1 0 0x24"
    "0 0 0 2 2 -1 0 -1"    "0 0 0 2 2 -1 0 0x1"
    "0 0 0 14 14 -1 0 -1"  "0 0 0 14 14 -1 0 0x20"
    "6 0 1 0 0 6 4 -1"     "6 0 1 0 0 6 4 0x22"
    "5 0 0 0 0 10 0 -1")
set(FM4_SPECIALISED_INCLUDES "")
set(FM4_SPECIALISED_ROWS "")
set(spec_index 0)
foreach(spec IN LISTS FM4_RESOLVE_SPECIALISATIONS)
    string(REPLACE " " ";" f "${spec}")
    list(GET f 0 kind)
    list(GET f 1 depth)
    list(GET f 2 samples)
    list(GET f 3 source)
    list(GET f 4 edram)
    list(GET f 5 dest)
    list(GET f 6 select)
    list(GET f 7 host_format)
    set(msaa 1)
    if(samples EQUAL 0)
        set(msaa 0)
    endif()
    set(defines -D RESOLVE_KIND=${kind} -D RESOLVE_SCALED=0 -D SOURCE_DEPTH=${depth} -D SOURCE_MSAA=${msaa}
        -D SPECIALISED=1 -D SPEC_SAMPLES_LOG2=${samples} -D SPEC_SOURCE_FORMAT=${source}
        -D SPEC_EDRAM_FORMAT=${edram} -D SPEC_SAMPLE_SELECT=${select})
    set(dest_value 0xFFFFFFFFu)
    if(NOT dest STREQUAL "-1")
        list(APPEND defines -D SPEC_DEST_FORMAT=${dest})
        set(dest_value ${dest}u)
    endif()
    set(host 0)
    set(host_value 0u)
    if(NOT host_format STREQUAL "-1")
        set(host 1)
        set(host_value ${host_format}u)
        list(APPEND defines -D HOST_DEST=1 -D SPEC_HOST_FORMAT=${host_format})
    endif()
    set(name edram_resolve_spec${spec_index}_cs)
    fm4_shader(${name} shaders/edram_resolve.hlsl cs_6_0 main ${defines})
    string(APPEND FM4_SPECIALISED_INCLUDES "#include \"${name}.h\"\n#include \"${name}_spv.h\"\n")
    string(APPEND FM4_SPECIALISED_ROWS
           "    {${kind}, ${depth}, ${samples}, ${source}, ${edram}, ${dest_value}, ${select}, ${host}, ${host_value}, ${name}, sizeof(${name}), ${name}_spv, sizeof(${name}_spv)},\n")
    math(EXPR spec_index "${spec_index} + 1")
endforeach()
file(MAKE_DIRECTORY ${FM4_SHADER_DIR})
file(CONFIGURE OUTPUT ${FM4_SHADER_DIR}/edram_resolve_specialised.h CONTENT
"// Generated by renderer\\CMakeLists.txt: the specialised direct resolve shaders (shaders\\edram_resolve.hlsl
// SPECIALISED).
#pragma once
${FM4_SPECIALISED_INCLUDES}
struct EdramResolveSpecialised {
  unsigned kind, depth, samples_log2, source_format, edram_format, dest_format, sample_select, host, host_format;
  const unsigned char* dxil;
  unsigned long long dxil_size;
  const unsigned char* spirv;
  unsigned long long spirv_size;
};
static const EdramResolveSpecialised kEdramResolveSpecialised[] = {
${FM4_SPECIALISED_ROWS}};
" @ONLY)
file(CONFIGURE OUTPUT ${FM4_SHADER_DIR}/edram_resolve_shaders.h CONTENT
"// Generated by renderer\\CMakeLists.txt: the direct resolve shaders (shaders\\edram_resolve.hlsl).
#pragma once
${FM4_RESOLVE_TABLE_INCLUDES}
struct EdramResolveShader {
  unsigned kind, scaled, depth, msaa, host;
  const unsigned char* dxil;
  unsigned long long dxil_size;
  const unsigned char* spirv;
  unsigned long long spirv_size;
};
static const EdramResolveShader kEdramResolveShaders[] = {
${FM4_RESOLVE_TABLE_ROWS}};
" @ONLY)
# Direct hand-overs (edram_load.hlsl DIRECT): a load taken straight from the render
# target holding the tiles - per pixel shader (0 colour, 1 depth + stencil reference, 2 depth only,
# 3 stencil bit), the loaded target's sample count (single or multi) and the holder's.
# edram_direct_load_shaders.h includes them and lists them in kEdramDirectLoadShaders.
set(FM4_DIRECT_LOAD_INCLUDES "")
set(FM4_DIRECT_LOAD_ROWS "")
set(FM4_DIRECT_LOAD_ENTRIES ps_color ps_depth ps_depth_only ps_stencil_bit)
foreach(kind RANGE 3)
    list(GET FM4_DIRECT_LOAD_ENTRIES ${kind} entry)
    set(depth 1)
    if(kind EQUAL 0)
        set(depth 0)
    endif()
    foreach(msaa 0 1)
        foreach(source_msaa 0 1)
            set(name edram_load_direct_${kind}_m${msaa}s${source_msaa}_ps)
            fm4_shader(${name} ${load} ps_6_0 ${entry} -D SOURCE_MSAA=${msaa} -D DIRECT=1
                       -D DIRECT_DEPTH=${depth} -D DIRECT_MSAA=${source_msaa} -D STENCIL_REFERENCE_OUTPUT=1)
            string(APPEND FM4_DIRECT_LOAD_INCLUDES "#include \"${name}.h\"\n#include \"${name}_spv.h\"\n")
            string(APPEND FM4_DIRECT_LOAD_ROWS
                   "    {${kind}, ${msaa}, ${source_msaa}, ${name}, sizeof(${name}), ${name}_spv, sizeof(${name}_spv)},\n")
        endforeach()
    endforeach()
endforeach()
file(CONFIGURE OUTPUT ${FM4_SHADER_DIR}/edram_direct_load_shaders.h CONTENT
"// Generated by renderer\\CMakeLists.txt: the direct hand-over load shaders (shaders\\edram_load.hlsl DIRECT).
#pragma once
${FM4_DIRECT_LOAD_INCLUDES}
struct EdramDirectLoadShader {
  unsigned kind, msaa, source_msaa;
  const unsigned char* dxil;
  unsigned long long dxil_size;
  const unsigned char* spirv;
  unsigned long long spirv_size;
};
static const EdramDirectLoadShader kEdramDirectLoadShaders[] = {
${FM4_DIRECT_LOAD_ROWS}};
" @ONLY)
fm4_shader(edram_unswap_cs shaders/edram_unswap.hlsl cs_6_0 main)











fm4_shader(edram_fill_cs shaders/edram_fill.hlsl cs_6_0 main)
fm4_shader(scaled_verify_cs shaders/scaled_verify.hlsl cs_6_0 main)
fm4_shader(scaled_resolve_seed_cs shaders/scaled_resolve.hlsl cs_6_0 seed)
fm4_shader(scaled_resolve_downscale_cs shaders/scaled_resolve.hlsl cs_6_0 downscale)
fm4_shader(scaled_resolve_downscale_box_cs shaders/scaled_resolve.hlsl cs_6_0 downscale_box)
fm4_shader(side_fade_cs shaders/side_fade.hlsl cs_6_0 main)
fm4_shader(text_overlay_cs shaders/text_overlay.hlsl cs_6_0 main)
fm4_shader(present_resample_cs shaders/present_resample.hlsl cs_6_0 main)
# The in-game guide's blurred backdrop: its three steps, one source.
fm4_shader(backdrop_down_cs shaders/backdrop_blur.hlsl cs_6_0 down)
fm4_shader(backdrop_blur_cs shaders/backdrop_blur.hlsl cs_6_0 blur_axis)
fm4_shader(backdrop_compose_cs shaders/backdrop_blur.hlsl cs_6_0 compose)
fm4_shader(hdr_tonemap_cs shaders/hdr_tonemap.hlsl cs_6_0 main -D COMPOSITE_MSAA=0)
fm4_shader(hdr_tonemap_ms_cs shaders/hdr_tonemap.hlsl cs_6_0 main -D COMPOSITE_MSAA=1)
fm4_shader(hdr_compose_cs shaders/hdr_compose.hlsl cs_6_0 main)
fm4_shader(hdr_coverage_cs shaders/hdr_coverage.hlsl cs_6_0 main -D SHADOW_MSAA=0)
fm4_shader(hdr_coverage_ms_cs shaders/hdr_coverage.hlsl cs_6_0 main -D SHADOW_MSAA=1)
fm4_shader(hdr_encode_cs shaders/hdr_encode.hlsl cs_6_0 main)
fm4_shader(hdr_flare_cs shaders/hdr_flare.hlsl cs_6_0 main -D SHADOW_MSAA=0)
fm4_shader(hdr_flare_ms_cs shaders/hdr_flare.hlsl cs_6_0 main -D SHADOW_MSAA=1)
fm4_shader(framegen_hudless_cs shaders/framegen.hlsl cs_6_0 hudless)
fm4_shader(framegen_inputs_cs shaders/framegen.hlsl cs_6_0 inputs)














fm4_shader(motion_vectors_cs shaders/motion_vectors.hlsl cs_6_0 main)
fm4_shader(motion_show_cs shaders/motion_vectors.hlsl cs_6_0 show)
fm4_shader(wheel_composite_vs shaders/wheel_composite.hlsl vs_6_0 vs_main)
fm4_shader(wheel_composite_ps shaders/wheel_composite.hlsl ps_6_0 ps_main -D LAYER_MSAA=0)
fm4_shader(wheel_composite_ms_ps shaders/wheel_composite.hlsl ps_6_0 ps_main -D LAYER_MSAA=1)
fm4_shader(scene_hold_copy_cs shaders/scene_hold.hlsl cs_6_0 main -D PASS=1 -D SOURCE_MSAA=0)
fm4_shader(scene_hold_copy_ms_cs shaders/scene_hold.hlsl cs_6_0 main -D PASS=1 -D SOURCE_MSAA=1)
fm4_shader(scene_hold_measure_cs shaders/scene_hold.hlsl cs_6_0 main -D PASS=2)
fm4_shader(scene_hold_hdr_cs shaders/scene_hold.hlsl cs_6_0 main -D PASS=3)
fm4_shader(scene_hold_vs shaders/scene_hold.hlsl vs_6_0 vs_main -D PASS=4)
fm4_shader(scene_hold_ps shaders/scene_hold.hlsl ps_6_0 ps_main -D PASS=4)
# The Vulkan backend's own buffer-to-image copy (SPIR-V only, vulkan\sink.cpp): per texel size,
# into a 2D layer or a 3D mip.
foreach(bytes 1 2 4 8 16)
    fm4_spirv_shader(vk_buffer_to_image_${bytes}_cs
                     ${CMAKE_CURRENT_SOURCE_DIR}/shaders/vk_buffer_to_image.hlsl cs_6_0 main
                     -D TEXEL_BYTES=${bytes} -D VOLUME=0)
    fm4_spirv_shader(vk_buffer_to_image_${bytes}_3d_cs
                     ${CMAKE_CURRENT_SOURCE_DIR}/shaders/vk_buffer_to_image.hlsl cs_6_0 main
                     -D TEXEL_BYTES=${bytes} -D VOLUME=1)
endforeach()
add_custom_target(fm4_renderer_shaders DEPENDS ${FM4_SHADER_HEADERS})
add_dependencies(fm4_renderer_exec fm4_renderer_shaders)
target_include_directories(fm4_renderer_exec PRIVATE ${FM4_SHADER_DIR})
target_compile_definitions(fm4_renderer_exec PUBLIC FM4EVER_UNRELEASED=$<BOOL:${FM4EVER_UNRELEASED}>)




if(WIN32)
    # FSR (d3d12\upscale_fsr.cpp): the FidelityFX SDK's ffx-api headers from
    # Tools\fidelityfx (bootstrap\toolchain.json); its DLLs are loaded at run time, copied into bin\
    # beside the exe by fm4\CMakeLists.txt. Without them FSR is unavailable.
    set(FM4_FFX_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/fidelityfx/Kits/FidelityFX)
    if(EXISTS ${FM4_FFX_DIR}/api/include/ffx_api.h)
        target_include_directories(fm4_renderer_d3d12 SYSTEM PRIVATE
            ${FM4_FFX_DIR}/api/include ${FM4_FFX_DIR}/upscalers/include)
        target_compile_definitions(fm4_renderer_d3d12 PRIVATE FM4_HAS_FFX=1)
    endif()

    # DLSS (d3d12\upscale_dlss.cpp): NVIDIA's NGX headers and static library (/MD) from
    # Tools\dlss (NVIDIA RTX SDKs LICENSE), linked into the exe. No
    # nvngx_dlss.dll ships: the player supplies their own, in the data root's dlss\
    # (setup\core\include\fm4setup\dlss.h, shared with FM4ever Setup, as its file-version reader). The
    # library loads NGX Core from the driver at run time, so the exe starts on any GPU.
    target_include_directories(fm4_renderer_d3d12 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
    set(FM4_DLSS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/dlss)
    if(EXISTS ${FM4_DLSS_DIR}/include/nvsdk_ngx.h)
        target_include_directories(fm4_renderer_d3d12 SYSTEM PRIVATE ${FM4_DLSS_DIR}/include)
        target_compile_definitions(fm4_renderer_d3d12 PRIVATE FM4_HAS_DLSS=1)
        target_link_libraries(fm4_renderer_d3d12 PRIVATE
            ${FM4_DLSS_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib advapi32 user32 version)
    endif()
endif()

# fm4_renderer_live: the executor inside the running game (Shadow mode). Without Windows it
# draws on the Vulkan backend only (FM4_RENDERER_LIVE_VULKAN).
add_library(fm4_renderer_live STATIC live/shadow_renderer.cpp live/split_recording.cpp)
# (xxhash: the split command thread's checks)
target_link_libraries(fm4_renderer_live PRIVATE rex::xxhash)
if(WIN32)
    target_link_libraries(fm4_renderer_live PUBLIC fm4_renderer_d3d12)
else()
    # The command thread on a physical core of its own (Linux).
    target_sources(fm4_renderer_live PRIVATE live/command_core.cpp)
    target_link_libraries(fm4_renderer_live PUBLIC fm4_renderer_exec)
    target_include_directories(fm4_renderer_live PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../fm4/src)
endif()

# fm4_renderer_vulkan: the Vulkan backend (vulkan\device.h), for fpk and the game's
# Linux build. dxbc-spirv (MIT; Tools\dxbc-spirv, bootstrap\toolchain.json) converts the DXBC at
# pipeline creation and is compiled in from its source; the Vulkan headers and the memory
# allocator are the SDK's (thirdparty); the loader is the system's, loaded at run time. Built
# when the converter's source is installed.
set(FM4_DXBC_SPIRV_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/dxbc-spirv)
if(EXISTS ${FM4_DXBC_SPIRV_DIR}/meson.build)
    # Its meson.build's SM4/5 and SPIR-V sources (not the SM3 front end).
    file(GLOB FM4_DXBC_SPIRV_SOURCES
        ${FM4_DXBC_SPIRV_DIR}/dxbc/*.cpp ${FM4_DXBC_SPIRV_DIR}/ir/*.cpp
        ${FM4_DXBC_SPIRV_DIR}/ir/passes/*.cpp ${FM4_DXBC_SPIRV_DIR}/spirv/*.cpp
        ${FM4_DXBC_SPIRV_DIR}/util/*.cpp)
    add_library(fm4_dxbc_spirv STATIC ${FM4_DXBC_SPIRV_SOURCES})
    target_compile_features(fm4_dxbc_spirv PRIVATE cxx_std_20)
    target_compile_definitions(fm4_dxbc_spirv PUBLIC DXBC_SPV_ENABLE_SM5 DXBC_SPV_ENABLE_SPIRV)
    target_compile_options(fm4_dxbc_spirv PRIVATE -w)  # its own code, built as it is
    target_include_directories(fm4_dxbc_spirv SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../Tools)

    add_library(fm4_renderer_vulkan STATIC
        vulkan/device.cpp
        vulkan/driver_cache.cpp
        vulkan/formats.cpp
        vulkan/pipelines.cpp
        vulkan/shaders.cpp
        vulkan/sink.cpp
        vulkan/spirv_cache.cpp
        vulkan/upscale_fsr.cpp
        vulkan/vk.cpp
        vulkan/vma.cpp
        vulkan/wrap_patch.cpp
    )
    target_link_libraries(fm4_renderer_vulkan PUBLIC fm4_renderer_gfx PRIVATE fm4_dxbc_spirv
                          rex::runtime rex::xxhash)
    # FSR on Vulkan registers with the executor's upscaler front end (vulkan\upscale_fsr.cpp).
    target_link_libraries(fm4_renderer_vulkan PUBLIC fm4_renderer_exec)
    # The SPIR-V cache's stamp (vulkan\shaders.h, ConverterStamp): dxbc-spirv's pinned version.
    file(READ ${CMAKE_CURRENT_SOURCE_DIR}/../bootstrap/toolchain.json FM4_TOOLCHAIN_JSON)
    string(REGEX MATCH "\"name\": *\"dxbc-spirv\", *\"version\": *\"([^\"]+)\"" FM4_DXBC_SPIRV_MATCH
           "${FM4_TOOLCHAIN_JSON}")
    if(NOT CMAKE_MATCH_1)
        message(FATAL_ERROR "dxbc-spirv's version not found in bootstrap/toolchain.json")
    endif()
    set_property(SOURCE vulkan/shaders.cpp APPEND PROPERTY COMPILE_DEFINITIONS
                 FM4_DXBC_SPIRV_VERSION="${CMAKE_MATCH_1}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 ${CMAKE_CURRENT_SOURCE_DIR}/../bootstrap/toolchain.json)

    # FSR 3.1 on Vulkan (vulkan\upscale_fsr.cpp): AMD FidelityFX SDK 1.1's FSR 3.1
    # upscaler and its Vulkan backend (MIT; Tools\fidelityfx-vk, bootstrap\toolchain.json), compiled
    # in from source for Windows and Linux. Its GLSL compute shaders become SPIR-V permutation headers
    # at build time through the SDK's own shader compiler and glslang (host tools of the same entry,
    # Windows programs: the Linux build is made from Windows), with the SDK's own permutations. The
    # D3D12 FSR stays the SDK 2.3 DLLs'.
    set(FM4_FFX_VK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/fidelityfx-vk CACHE PATH
        "FidelityFX SDK 1.1 (FSR 3.1 on Vulkan)")
    set(FM4_FFX_VK_SDK ${FM4_FFX_VK_DIR}/sdk)
    set(FM4_FFX_VK_SC ${FM4_FFX_VK_SDK}/tools/binary_store/FidelityFX_SC.exe)
    # FSR is the Linux build's only upscaler: without the SDK that build has none, so it
    # stops here rather than quietly building without it. (Windows: FSR on D3D12 stays.)
    if(NOT WIN32 AND NOT (EXISTS ${FM4_FFX_VK_SDK}/src/backends/vk/ffx_vk.cpp AND EXISTS ${FM4_FFX_VK_SC}))
        message(FATAL_ERROR "FidelityFX SDK 1.1 (FSR 3.1 on Vulkan) not found in ${FM4_FFX_VK_DIR}: "
                            "run bootstrap\\Install-Toolchain.ps1 -Only fidelityfx-vk")
    endif()
    if(EXISTS ${FM4_FFX_VK_SDK}/src/backends/vk/ffx_vk.cpp AND EXISTS ${FM4_FFX_VK_SC})
        set(gpu ${FM4_FFX_VK_SDK}/include/FidelityFX/gpu)
        set(blobs ${CMAKE_CURRENT_BINARY_DIR}/ffx_vk_shaders)
        set(FM4_FFX_VK_HEADERS)
        set(base -reflection -deps=gcc -DFFX_GPU=1
            -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0
            -DFFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0
            -DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1
            -DFFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0
            -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
            -compiler=glslang -e CS --target-env vulkan1.2 -S comp -Os -DFFX_GLSL=1
            "-DFFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE={0,1}"
            "-DFFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT={0,1}"
            "-DFFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS={0,1}"
            "-DFFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS={0,1}"
            "-DFFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH={0,1}"
            "-DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING={0,1}"
            -I${gpu} -I${gpu}/fsr3upscaler -output=${blobs})
        foreach(pass accumulate autogen_reactive debug_view luma_instability luma_pyramid prepare_inputs
                     prepare_reactivity rcas shading_change shading_change_pyramid)
            set(source ${FM4_FFX_VK_SDK}/src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_${pass}_pass.glsl)
            # The SDK's four variants (GLSL: the wave64 ones are the same code).
            foreach(variant "" _wave64 _16bit _wave64_16bit)
                set(half 0)
                if(variant MATCHES "16bit")
                    set(half 1)
                endif()
                set(header ${blobs}/ffx_fsr3upscaler_${pass}_pass${variant}_permutations.h)
                # One thread: with several, the unique shaders are listed in a different order on every run (the
                # same shaders and the same permutation -> shader mapping), so FM4ever differed between any two
                # fresh builds. ninja runs the 40 headers side by side anyway.
                add_custom_command(OUTPUT ${header}
                    COMMAND ${CMAKE_COMMAND} -E make_directory ${blobs}
                    COMMAND ${FM4_FFX_VK_SC} -num-threads=1 ${base} -name=ffx_fsr3upscaler_${pass}_pass${variant}
                            -DFFX_HALF=${half} ${source}
                    DEPENDS ${source}
                    COMMENT "FidelityFX SC ffx_fsr3upscaler_${pass}_pass${variant}"
                    VERBATIM)
                list(APPEND FM4_FFX_VK_HEADERS ${header})
            endforeach()
        endforeach()
        add_custom_target(fm4_ffx_vk_shaders DEPENDS ${FM4_FFX_VK_HEADERS})
        # The SDK's Vulkan backend lays its arrays out in the application's scratch memory one after
        # another with 4-byte alignment, but its effect-context array's type is alignas(32), and the
        # compiler stores into it with aligned 16-byte moves. Where that array lands depends on the
        # sizes before it (wchar_t names: 2 bytes on Windows, 4 on Linux): on Linux it is misaligned
        # and the first FSR context faults. A patched copy of ffx_vk.cpp is built
        # instead, AMD's file untouched (vulkan\ffx_vk_align.cmake: the two edits and why).
        include(${CMAKE_CURRENT_SOURCE_DIR}/vulkan/ffx_vk_align.cmake)
        fm4_ffx_vk_aligned_copy(${FM4_FFX_VK_SDK}/src/backends/vk/ffx_vk.cpp
                                ${CMAKE_CURRENT_BINARY_DIR}/ffx_vk_patched/ffx_vk.cpp)
        add_library(fm4_ffx_vk STATIC
            ${CMAKE_CURRENT_BINARY_DIR}/ffx_vk_patched/ffx_vk.cpp
            ${FM4_FFX_VK_SDK}/src/backends/shared/ffx_shader_blobs.cpp
            ${FM4_FFX_VK_SDK}/src/backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp
            ${FM4_FFX_VK_SDK}/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp
            ${FM4_FFX_VK_SDK}/src/shared/ffx_assert.cpp
            ${FM4_FFX_VK_SDK}/src/shared/ffx_message.cpp
            ${FM4_FFX_VK_SDK}/src/shared/ffx_breadcrumbs_list.cpp
            ${FM4_FFX_VK_SDK}/src/shared/ffx_object_management.cpp)
        add_dependencies(fm4_ffx_vk fm4_ffx_vk_shaders)
        target_compile_features(fm4_ffx_vk PRIVATE cxx_std_20)
        target_compile_options(fm4_ffx_vk PRIVATE -w)  # its own code, built as it is
        # Only the upscaler; the Vulkan functions it calls directly are the backend's own, loaded at
        # run time (vulkan\ffx_vk_shim.h, forced in), the rest through the device's vkGetDeviceProcAddr.
        target_compile_definitions(fm4_ffx_vk PRIVATE FFX_FSR3UPSCALER VK_NO_PROTOTYPES _UNICODE UNICODE)
        target_compile_options(fm4_ffx_vk PRIVATE
            "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/vulkan/ffx_vk_shim.h")
        target_include_directories(fm4_ffx_vk SYSTEM PUBLIC ${FM4_FFX_VK_SDK}/include)
        # Without Windows wchar_t has 4 bytes and the upscaler's private context outgrows the SDK's
        # fixed context size (a static_assert in ffx_fsr3upscaler.cpp): a copy of ffx_types.h with
        # twice the size goes first on the include path, for the SDK and its users alike (on Windows
        # too, so both builds are the same code).
        file(READ ${FM4_FFX_VK_SDK}/include/FidelityFX/host/ffx_types.h FM4_FFX_TYPES)
        string(REPLACE "#define FFX_SDK_DEFAULT_CONTEXT_SIZE (1024 * 128)"
                       "#define FFX_SDK_DEFAULT_CONTEXT_SIZE (1024 * 256)" FM4_FFX_TYPES_WIDE "${FM4_FFX_TYPES}")
        if(FM4_FFX_TYPES_WIDE STREQUAL FM4_FFX_TYPES)
            message(FATAL_ERROR "ffx_types.h: FFX_SDK_DEFAULT_CONTEXT_SIZE not found as expected")
        endif()
        set(FM4_FFX_TYPES_COPY ${CMAKE_CURRENT_BINARY_DIR}/ffx_vk_include/FidelityFX/host/ffx_types.h)
        if(EXISTS ${FM4_FFX_TYPES_COPY})
            file(READ ${FM4_FFX_TYPES_COPY} FM4_FFX_TYPES_OLD)
        endif()
        if(NOT FM4_FFX_TYPES_OLD STREQUAL FM4_FFX_TYPES_WIDE)
            file(WRITE ${FM4_FFX_TYPES_COPY} "${FM4_FFX_TYPES_WIDE}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                     ${FM4_FFX_VK_SDK}/include/FidelityFX/host/ffx_types.h)
        target_include_directories(fm4_ffx_vk SYSTEM BEFORE PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/ffx_vk_include)
        target_include_directories(fm4_ffx_vk SYSTEM PRIVATE
            ${FM4_FFX_VK_SDK}/src/shared ${FM4_FFX_VK_SDK}/src/backends/shared
            ${FM4_FFX_VK_SDK}/src/components ${blobs}
            ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty/vulkan-headers/include)
        target_link_libraries(fm4_renderer_vulkan PRIVATE fm4_ffx_vk)
        target_compile_definitions(fm4_renderer_vulkan PRIVATE FM4_HAS_FFX_VK=1)
    endif()
    # DLSS on Vulkan (vulkan\upscale_dlss.cpp): NGX's Vulkan API from the same SDK as the D3D12
    # one (Tools\dlss; NVIDIA RTX SDKs LICENSE), its static library linked
    # into the game - Windows' nvsdk_ngx_d.lib, Linux's libnvsdk_ngx.a. No NVIDIA library ships: the
    # player brings the DLSS model (nvngx_dlss.dll / libnvidia-ngx-dlss.so.<version>) into the data
    # root's dlss folder with FM4ever Setup. The static library loads NGX Core from the driver at run
    # time.
    set(FM4_DLSS_VK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/dlss)
    if(WIN32)
        set(FM4_DLSS_VK_LIB ${FM4_DLSS_VK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib)
    else()
        set(FM4_DLSS_VK_LIB ${FM4_DLSS_VK_DIR}/lib/Linux_x86_64/libnvsdk_ngx.a)
    endif()
    target_sources(fm4_renderer_vulkan PRIVATE vulkan/upscale_dlss.cpp)
    target_include_directories(fm4_renderer_vulkan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
    if(EXISTS ${FM4_DLSS_VK_DIR}/include/nvsdk_ngx_vk.h AND EXISTS ${FM4_DLSS_VK_LIB})
        target_include_directories(fm4_renderer_vulkan SYSTEM PRIVATE ${FM4_DLSS_VK_DIR}/include)
        target_compile_definitions(fm4_renderer_vulkan PRIVATE FM4_HAS_DLSS_VK=1)
        target_link_libraries(fm4_renderer_vulkan PRIVATE ${FM4_DLSS_VK_LIB} ${CMAKE_DL_LIBS})
        if(WIN32)
            target_link_libraries(fm4_renderer_vulkan PRIVATE version)  # the DLL's file version
        endif()
    endif()
    target_include_directories(fm4_renderer_vulkan SYSTEM PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty/vulkan-headers/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty/vulkan-memory-allocator/include)
    set_source_files_properties(vulkan/vma.cpp PROPERTIES COMPILE_OPTIONS -w)
    add_dependencies(fm4_renderer_vulkan fm4_renderer_shaders)
    target_include_directories(fm4_renderer_vulkan PRIVATE ${FM4_SHADER_DIR})
    set(FM4_RENDERER_VULKAN ON)
endif()

# The game's native renderer on the SDK's Vulkan backend as well (gpu_backend
# "vulkan"): off by default, so the game stays Direct3D 12 only until it is
# switched on. It needs an SDK built with REXGLUE_USE_VULKAN, and
# dxbc-spirv's licence in THIRD-PARTY-NOTICES.txt once a player build has it.
option(FM4_RENDERER_LIVE_VULKAN "The game's native renderer with its Vulkan backend" OFF)
if(FM4_RENDERER_LIVE_VULKAN AND FM4_RENDERER_VULKAN)
    target_link_libraries(fm4_renderer_live PUBLIC fm4_renderer_vulkan)
    target_compile_definitions(fm4_renderer_live PUBLIC FM4_RENDERER_HAS_VULKAN=1)
endif()

































option(FM4_RENDERER_TESTS "Build the renderer unit tests" ON)
if(FM4_RENDERER_TESTS)
    # Catch2 comes from the SDK's sources; the installed SDK does not ship it.
    if(NOT TARGET Catch2::Catch2WithMain)
        add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty/catch2
                         ${CMAKE_CURRENT_BINARY_DIR}/catch2 EXCLUDE_FROM_ALL)
    endif()
    add_executable(renderer_tests
        tests/command_core_test.cpp
        tests/command_list_test.cpp
        tests/dealership_layout_test.cpp
        tests/draw_transforms_test.cpp
        tests/edram_footprint_test.cpp
        tests/frame_packet_test.cpp
        tests/frame_sequence_test.cpp
        tests/hud_edge_test.cpp
        tests/loading_layout_test.cpp
        tests/paint_layout_test.cpp
        tests/index_conversion_test.cpp
        tests/pipeline_guard_test.cpp
        tests/pipeline_store_test.cpp
        tests/queue_copies_test.cpp
        tests/range_allocator_test.cpp
        tests/scale_test.cpp
        tests/split_recording_test.cpp
        tests/uploaded_table_test.cpp
        live/split_recording.cpp
    )
    target_link_libraries(renderer_tests PRIVATE fm4_renderer_ir fm4_renderer_gfx fm4_renderer_store fm4_renderer_transforms
                          Catch2::Catch2WithMain)



    if(WIN32)
        # exec\d3d12_codes.h's definitions for builds without Windows, against d3d12.h.
        target_sources(renderer_tests PRIVATE tests/d3d12_codes_test.cpp)
        target_link_libraries(renderer_tests PRIVATE fm4_renderer_gfx)
    endif()
    add_test(NAME renderer_tests COMMAND renderer_tests)
endif()
# The unit test of DLSS's render preset rule (exec/dlss_preset.h); built only when asked for:
# cmake --build out\fm4 --target fm4_dlss_preset_test, then out\fm4\fm4_dlss_preset_test.exe.
add_executable(fm4_dlss_preset_test EXCLUDE_FROM_ALL tests/dlss_preset_test.cpp)
target_include_directories(fm4_dlss_preset_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
set_target_properties(fm4_dlss_preset_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
