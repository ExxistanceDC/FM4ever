# NVIDIA Streamline's MIT parts, built from source for FM4ever: sl.interposer,
# sl.common, sl.reflex and sl.pcl. The DLSS frame-generation plugin (sl.dlss_g.dll) and its model
# (nvngx_dlssg.dll) have no source; the player brings NVIDIA's own (FM4ever Setup, DLSS).
#
# Driven by scripts\build\Build-Streamline.ps1, which prepares SL_SRC (a copy of Tools\streamline
# with patches\streamline\*.patch applied and the Vulkan headers placed where the sources look)
# and configures this project with MSVC (cl), the compiler NVIDIA builds Streamline with.
#
# Mirrors the "Production" configuration of Streamline's premake.lua (v2.14.1) for these four
# modules, without the Vulkan low-latency library (NvLowLatencyVk, Reflex SDK licence: FM4ever is
# D3D12 only) and without the shader compiler slang (the one D3D11 copy shader is compiled with
# the Windows SDK's fxc).
cmake_minimum_required(VERSION 3.25)
project(fm4_streamline LANGUAGES C CXX RC)

set(SL_SRC "" CACHE PATH "Prepared Streamline source tree")
set(SL_GIT_COMMIT "" CACHE STRING "Streamline commit (full)")
set(SL_GIT_TAG "" CACHE STRING "Streamline tag")
set(SL_OUT "" CACHE PATH "Folder the DLLs are copied into")
if(NOT EXISTS "${SL_SRC}/include/sl.h")
  message(FATAL_ERROR "SL_SRC does not hold a Streamline tree: ${SL_SRC}")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "Streamline is built with MSVC (cl)")
endif()

set(ART "${SL_SRC}/_artifacts")
file(MAKE_DIRECTORY "${ART}/json" "${ART}/shaders")

# _artifacts/gitVersion.h (tools\gitVersion.bat writes the same from git).
string(SUBSTRING "${SL_GIT_COMMIT}" 0 10 SL_GIT_SHORT)
file(WRITE "${ART}/gitVersion.h.in"
"#ifndef _GIT_VERSION_HEADER
#define _GIT_VERSION_HEADER
#define GIT_LAST_COMMIT \"SHA: @SL_GIT_SHORT@\"
#define GIT_LAST_COMMIT_TAG \"@SL_GIT_TAG@\"
#define GIT_LAST_COMMIT_SHORT \"@SL_GIT_SHORT@\"
#endif
")
configure_file("${ART}/gitVersion.h.in" "${ART}/gitVersion.h" @ONLY)

# A file as a C array <name> and its length <name>_len (tools\bin2cheader.ps1's layout).
function(sl_bin2c input output name)
  file(READ "${input}" hex HEX)
  string(LENGTH "${hex}" hex_len)
  math(EXPR byte_count "${hex_len} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " bytes "${hex}")
  file(WRITE "${output}" "unsigned char ${name}[] = {\n${bytes}\n};\nunsigned int ${name}_len = ${byte_count};\n")
endfunction()

foreach(plugin common reflex pcl)
  sl_bin2c("${SL_SRC}/source/plugins/sl.${plugin}/${plugin}.json" "${ART}/json/${plugin}_json.h"
           "${plugin}_json")
endforeach()

# The D3D11 copy kernel (sl.chi\d3d11.cpp includes it; FM4ever never uses D3D11, it only has to
# compile). cs_5_0 DXBC, as premake's slang step targets sm_5_0.
# fxc does not know slang's [[vk::binding]] and [shader] attributes: compiled from a copy without.
find_program(FXC fxc REQUIRED)
file(READ "${SL_SRC}/shaders/copy.hlsl" copy_hlsl)
string(REGEX REPLACE "\\[\\[vk::binding\\([0-9]+\\)\\]\\]" "" copy_hlsl "${copy_hlsl}")
string(REGEX REPLACE "\\[shader\\(\"compute\"\\)\\]" "" copy_hlsl "${copy_hlsl}")
file(WRITE "${ART}/shaders/copy_fxc.hlsl" "${copy_hlsl}")
execute_process(COMMAND "${FXC}" /nologo /T cs_5_0 /E main /O3 /Fo "${ART}/shaders/copy.cs"
                        "${ART}/shaders/copy_fxc.hlsl"
                RESULT_VARIABLE fxc_result OUTPUT_QUIET)
if(NOT fxc_result EQUAL 0)
  message(FATAL_ERROR "fxc failed on shaders/copy.hlsl")
endif()
sl_bin2c("${ART}/shaders/copy.cs" "${ART}/shaders/copy_cs.h" "copy_cs")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

set(SL_COMMON_DEFINES SL_SDK WIN32 WIN64 _CONSOLE NOMINMAX _MBCS NDEBUG SL_ENABLE_TIMING=0
                      SL_ENABLE_PROFILING=0 SL_PRODUCTION FM4EVER_NO_OTA)
set(SL_COMMON_INCLUDES "${SL_SRC}" "${SL_SRC}/external/json/include" "${SL_SRC}/external/nvapi"
                       "${SL_SRC}/external/vulkan/include")
set(SL_NVAPI_LIB "${SL_SRC}/external/nvapi/amd64/nvapi64.lib")
set(SL_NGX_LIB "${SL_SRC}/external/ngx-sdk/lib/Windows_x86_64/nvsdk_ngx_d.lib")

# The source paths compiled into the DLLs (__FILE__ in Streamline's logging and asserts) are made
# relative to the repository's root (SL_TRIM, Build-Streamline.ps1): the shipped DLLs name no folder
# of the PC they were built on (the release's privacy check).
set(SL_TRIM_OPTIONS "")
if(SL_TRIM)
  file(TO_NATIVE_PATH "${SL_TRIM}/" SL_TRIM_NATIVE)
  set(SL_TRIM_OPTIONS "/d1trimfile:${SL_TRIM_NATIVE}")
endif()

function(sl_target_setup target)
  target_compile_definitions(${target} PRIVATE ${SL_COMMON_DEFINES})
  target_include_directories(${target} PRIVATE ${SL_COMMON_INCLUDES})
  target_compile_options(${target} PRIVATE /EHsc /MP /Zc:__cplusplus /bigobj /O2 /Zi
                                           /wd4005 /wd4244 /wd4267 /wd4996 ${SL_TRIM_OPTIONS})
  if(NOT target STREQUAL "sl_compute")
    target_link_options(${target} PRIVATE /DEBUG /OPT:REF /OPT:ICF /pdbaltpath:%_PDB%)
  endif()
endfunction()

# Static library of sl.chi (premake's sl.compute), linked into sl.common.
add_library(sl_compute STATIC
  "${SL_SRC}/source/platforms/sl.chi/d3d12.cpp"
  "${SL_SRC}/source/platforms/sl.chi/d3d11.cpp"
  "${SL_SRC}/source/platforms/sl.chi/vulkan.cpp"
  "${SL_SRC}/source/platforms/sl.chi/vknvll2.cpp"
  "${SL_SRC}/source/platforms/sl.chi/generic.cpp"
  "${SL_SRC}/source/core/sl.security/secureLoadLibrary.cpp")
sl_target_setup(sl_compute)

# sl.interposer
file(GLOB SL_INTERPOSER_SOURCES
  "${SL_SRC}/source/core/sl.interposer/*.cpp"
  "${SL_SRC}/source/core/sl.interposer/d3d11/*.cpp"
  "${SL_SRC}/source/core/sl.interposer/d3d12/*.cpp"
  "${SL_SRC}/source/core/sl.interposer/dxgi/*.cpp"
  "${SL_SRC}/source/core/sl.interposer/vulkan/*.cpp"
  "${SL_SRC}/source/core/sl.api/*.cpp"
  "${SL_SRC}/source/core/sl.param/*.cpp"
  "${SL_SRC}/source/core/sl.log/*.cpp"
  "${SL_SRC}/source/core/sl.exception/*.cpp"
  "${SL_SRC}/source/core/sl.ota/*.cpp"
  "${SL_SRC}/source/core/sl.security/*.cpp"
  "${SL_SRC}/source/core/sl.plugin-manager/*.cpp")
list(FILTER SL_INTERPOSER_SOURCES EXCLUDE REGEX "pluginManagerEntry\\.cpp$")
# The interposer's secureLoadLibrary.cpp includes the plugins' hashes, so it is compiled through a
# file of its own that depends on them (the plugins compile the same source without).
list(FILTER SL_INTERPOSER_SOURCES EXCLUDE REGEX "secureLoadLibrary\\.cpp$")
file(WRITE "${CMAKE_BINARY_DIR}/interposer_secure_load.cpp"
     "#include \"source/core/sl.security/secureLoadLibrary.cpp\"\n")
set_source_files_properties("${CMAKE_BINARY_DIR}/interposer_secure_load.cpp" PROPERTIES
  OBJECT_DEPENDS "${ART}/fm4ever_trusted_plugins.h")
add_library(sl_interposer SHARED ${SL_INTERPOSER_SOURCES}
  "${CMAKE_BINARY_DIR}/interposer_secure_load.cpp"
  "${SL_SRC}/source/core/sl.interposer/interposer.rc")
sl_target_setup(sl_interposer)
target_compile_definitions(sl_interposer PRIVATE SL_INTERPOSER VK_USE_PLATFORM_WIN32_KHR
                                                 SL_ENABLE_EXCEPTION_HANDLING)
target_link_options(sl_interposer PRIVATE "/DEF:${SL_SRC}/source/core/sl.interposer/exports.def")
target_link_libraries(sl_interposer PRIVATE dbghelp "${SL_NVAPI_LIB}" bcrypt version)
set_target_properties(sl_interposer PROPERTIES OUTPUT_NAME "sl.interposer")

# Files every plugin builds (premake's pluginBasicSetup).
file(GLOB SL_PLUGIN_BASE_SOURCES
  "${SL_SRC}/source/core/sl.security/*.cpp"
  "${SL_SRC}/source/core/sl.ota/*.cpp"
  "${SL_SRC}/source/core/sl.plugin/*.cpp")

function(sl_plugin name)
  file(GLOB plugin_sources "${SL_SRC}/source/plugins/sl.${name}/*.cpp")
  add_library(sl_${name} SHARED ${SL_PLUGIN_BASE_SOURCES} ${plugin_sources} ${ARGN}
              "${SL_SRC}/source/plugins/sl.${name}/plugin.rc")
  sl_target_setup(sl_${name})
  target_link_libraries(sl_${name} PRIVATE "${SL_NVAPI_LIB}")
  set_target_properties(sl_${name} PROPERTIES OUTPUT_NAME "sl.${name}")
endfunction()

sl_plugin(common "${SL_SRC}/source/core/sl.extra/extra.cpp")
target_compile_definitions(sl_common PRIVATE SL_COMMON_PLUGIN)
target_link_libraries(sl_common PRIVATE sl_compute "${SL_NGX_LIB}" delayimp d3d12 dxgi dxguid
                                        version)
sl_plugin(reflex)
sl_plugin(pcl)

# The plugins first; their SHA-256 go into the interposer, which loads a plugin only when it is
# signed by NVIDIA or is one of these files (patches\streamline: FM4ever's own signing system, as
# Streamline's README asks of builds from source).
add_custom_command(
  OUTPUT "${ART}/fm4ever_trusted_plugins.h"
  COMMAND "${CMAKE_COMMAND}" -DOUT=${ART}/fm4ever_trusted_plugins.h
          "-DFILES=$<TARGET_FILE:sl_common>;$<TARGET_FILE:sl_reflex>;$<TARGET_FILE:sl_pcl>"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/trusted_plugins.cmake"
  DEPENDS sl_common sl_reflex sl_pcl "${CMAKE_CURRENT_SOURCE_DIR}/trusted_plugins.cmake"
  VERBATIM)
add_custom_target(sl_trusted_plugins DEPENDS "${ART}/fm4ever_trusted_plugins.h")
add_dependencies(sl_interposer sl_trusted_plugins)

if(SL_OUT)
  add_custom_target(sl_copy ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${SL_OUT}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_FILE:sl_interposer>
            $<TARGET_FILE:sl_common> $<TARGET_FILE:sl_reflex> $<TARGET_FILE:sl_pcl> "${SL_OUT}"
    DEPENDS sl_interposer sl_common sl_reflex sl_pcl
    VERBATIM)
endif()
