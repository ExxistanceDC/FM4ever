# FM4ever Setup on its own (the Linux build, scripts\build\linux\Build-LinuxSetup.ps1): setup\ as a top-level
# project, without FM4ever (fm4\CMakeLists.txt adds setup\ on Windows only). Used for the Linux cross build against
# the SDK's Linux install (SDL3) and, with the same file, for a Windows check build in a scratch tree. The
# development build of setup on Windows stays out\fm4's (fm4\CMakeLists.txt).
#
#   cmake -S scripts/build/linux/setup-project -B <build> -G Ninja [--toolchain linux-x86_64.toolchain.cmake]
#         -DCMAKE_PREFIX_PATH=<sdk install>
cmake_minimum_required(VERSION 3.25)
project(fm4ever_setup_project LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(_fm4_repo_root ${CMAKE_CURRENT_SOURCE_DIR}/../../../.. ABSOLUTE)

# FM4ever's one version: read from fm4\CMakeLists.txt, so there is still one place for it.
file(STRINGS ${_fm4_repo_root}/fm4/CMakeLists.txt _fm4_version_line REGEX "^set\\(FM4EVER_VERSION [0-9.]+\\)")
string(REGEX REPLACE "^set\\(FM4EVER_VERSION ([0-9.]+)\\)$" "\\1" FM4EVER_VERSION "${_fm4_version_line}")
if(NOT FM4EVER_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+(\\.[0-9]+)?$")
    message(FATAL_ERROR "no FM4EVER_VERSION in fm4/CMakeLists.txt")
endif()
string(REPLACE "." ";" _fm4ever_parts "${FM4EVER_VERSION}")
list(GET _fm4ever_parts 0 FM4EVER_VERSION_MAJOR)
list(GET _fm4ever_parts 1 FM4EVER_VERSION_MINOR)
list(GET _fm4ever_parts 2 FM4EVER_VERSION_PATCH)
list(LENGTH _fm4ever_parts _fm4ever_part_count)
set(FM4EVER_VERSION_TWEAK 0)
if(_fm4ever_part_count GREATER 3)
    list(GET _fm4ever_parts 3 FM4EVER_VERSION_TWEAK)
endif()

# The end-user flavour of setup: no development test hooks.
option(FM4EVER_DEV_TOOLS "Setup's development test hooks" OFF)

# No build-machine folder in what ships (the release check), as fm4\CMakeLists.txt does.
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${_fm4_repo_root}/=>")

enable_testing()
add_subdirectory(${_fm4_repo_root}/setup ${CMAKE_CURRENT_BINARY_DIR}/setup)
