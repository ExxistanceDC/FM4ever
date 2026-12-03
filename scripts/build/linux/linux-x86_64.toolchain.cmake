# Cross-compiling for Linux x86-64 from Windows: Tools\llvm's clang and ld.lld against the
# SteamOS 3.7 sysroot in Tools\linux-sysroot (bootstrap\toolchain.json, linux-sysroot). Used by
# scripts\build\linux\Build-Linux.ps1 for the SDK and for fm4:
#
#   cmake -S <src> -B <build> -G Ninja --toolchain scripts/build/linux/linux-x86_64.toolchain.cmake
#
# Built against glibc 2.40; FM4ever's binaries ask for at most GLIBC_2.38 and GLIBCXX_3.4.32 (GCC 13.2) at run time.

get_filename_component(_fm4_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(FM4_LINUX_SYSROOT "${_fm4_root}/Tools/linux-sysroot")
if(NOT EXISTS "${FM4_LINUX_SYSROOT}/usr/lib/libc.so.6")
    message(FATAL_ERROR "No Linux sysroot in ${FM4_LINUX_SYSROOT}: run "
        "bootstrap\\Install-Toolchain.ps1 -Only linux-sysroot")
endif()

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_SYSROOT "${FM4_LINUX_SYSROOT}")

set(_fm4_llvm "${_fm4_root}/Tools/llvm/bin")
set(CMAKE_C_COMPILER "${_fm4_llvm}/clang.exe")
set(CMAKE_CXX_COMPILER "${_fm4_llvm}/clang++.exe")
set(CMAKE_ASM_COMPILER "${_fm4_llvm}/clang.exe")
set(CMAKE_C_COMPILER_TARGET x86_64-pc-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-linux-gnu)
set(CMAKE_ASM_COMPILER_TARGET x86_64-pc-linux-gnu)
set(CMAKE_LINKER_TYPE LLD)
set(CMAKE_AR "${_fm4_llvm}/llvm-ar.exe" CACHE FILEPATH "")
set(CMAKE_RANLIB "${_fm4_llvm}/llvm-ranlib.exe" CACHE FILEPATH "")
set(CMAKE_NM "${_fm4_llvm}/llvm-nm.exe" CACHE FILEPATH "")
set(CMAKE_OBJCOPY "${_fm4_llvm}/llvm-objcopy.exe" CACHE FILEPATH "")
set(CMAKE_OBJDUMP "${_fm4_llvm}/llvm-objdump.exe" CACHE FILEPATH "")
set(CMAKE_STRIP "${_fm4_llvm}/llvm-strip.exe" CACHE FILEPATH "")
set(CMAKE_READELF "${_fm4_llvm}/llvm-readelf.exe" CACHE FILEPATH "")

# Libraries and headers from the sysroot only; programs (python, the code generator) from the host; packages
# (the SDK's install) from anywhere.
set(CMAKE_FIND_ROOT_PATH "${FM4_LINUX_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

# pkg-config for the sysroot (SDL3 finds PipeWire, PulseAudio and D-Bus with it): the venv's pkgconf.
set(PKG_CONFIG_EXECUTABLE "${_fm4_root}/Tools/py/Scripts/pkgconf.exe" CACHE FILEPATH "")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${FM4_LINUX_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR} "${FM4_LINUX_SYSROOT}/usr/lib/pkgconfig;${FM4_LINUX_SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")

# The sysroot has no symbolic links: the soname files of what SDL3 dlopens (bootstrap\linux_sysroot.py).
include("${FM4_LINUX_SYSROOT}/sonames.cmake")
