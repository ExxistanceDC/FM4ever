# FM4ever Setup: the setup app next to the game (FM4ever-Setup.exe) and its shared core.
# Added from fm4/CMakeLists.txt, so it builds into the same tree and lands next to FM4ever.exe.
# Building the target fm4ever_setup never rebuilds FM4ever.exe.

set(FM4SETUP_SDK ${CMAKE_CURRENT_SOURCE_DIR}/../sdk/rexglue-sdk/thirdparty)

# The shared core: no UI, no SDL. Reads content\inventory.json, scans, checks, installs.
add_library(fm4ever_setup_core STATIC
    core/src/arcade.cpp
    core/src/car_fixes.cpp
    core/src/convert.cpp
    core/src/curl_https.cpp
    core/src/desktop_entry.cpp
    core/src/download_address.cpp
    core/src/dlss_import.cpp
    core/src/fm4_files.cpp
    core/src/gamebuild.cpp
    core/src/game_language.cpp
    core/src/music_folder.cpp
    core/src/game_version.cpp
    core/src/https_download.cpp
    core/src/inventory.cpp
    core/src/install.cpp
    core/src/jobs.cpp
    core/src/json.cpp
    core/src/launch_check.cpp
    core/src/layout.cpp
    core/src/online.cpp
    core/src/pack_folder.cpp
    core/src/packs_move.cpp
    core/src/ports_record.cpp
    core/src/process.cpp
    core/src/program_copy.cpp
    core/src/release_download.cpp
    core/src/release_partial.cpp
    core/src/release_update.cpp
    core/src/save360.cpp
    core/src/save_restore.cpp
    core/src/scan.cpp
    core/src/setup_notes.cpp
    core/src/sha1.cpp
    core/src/sha256.cpp
    core/src/signature.cpp
    core/src/state.cpp
    core/src/steam_shortcuts.cpp
    core/src/studio_kit.cpp
    core/src/stfs.cpp
    core/src/uninstall.cpp
    core/src/update_check.cpp
    core/src/update_flow.cpp
    core/src/update_record.cpp
    core/src/xiso.cpp
    core/src/zip.cpp
)
target_include_directories(fm4ever_setup_core PUBLIC core/include)
# miniz 3.0.2 (MIT, setup/thirdparty/miniz, from https://github.com/richgel999/miniz/releases/tag/3.0.2):
# inflating zipped disc images and packages. Its notice is in THIRD-PARTY-NOTICES.txt.
enable_language(C)
# How many jobs run at once: the one copy of the rule, native/fm4jobs.c, also in fm4native for the scripts.
target_sources(fm4ever_setup_core PRIVATE native/fm4jobs.c)
target_include_directories(fm4ever_setup_core PRIVATE native)
# The Photo Studio's step (core/src/studio_kit.cpp): the LZX decoder and encoder of fm4native, built in (not exported).
target_sources(fm4ever_setup_core PRIVATE native/fm4lzx.c native/fm4lzxenc.c)
# The fixes of FM4's own car models (core/src/car_fixes.cpp): the table and the model edit, built in (not exported).
target_sources(fm4ever_setup_core PRIVATE native/fm4carfix.c)
target_compile_definitions(fm4ever_setup_core PRIVATE FM4NATIVE_STATIC)
add_library(fm4ever_miniz STATIC thirdparty/miniz/miniz.c)
target_include_directories(fm4ever_miniz SYSTEM PUBLIC thirdparty/miniz)
target_compile_definitions(fm4ever_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_TIME MINIZ_NO_ARCHIVE_WRITING_APIS)
target_link_libraries(fm4ever_setup_core PRIVATE fm4ever_miniz)
# Monocypher 4.0.3 (BSD-2-Clause or CC0-1.0, setup/thirdparty/monocypher, unmodified from
# https://monocypher.org/download/monocypher-4.0.3.tar.gz, whose published SHA-512 matched; the same bytes
# as the GitHub release): Ed25519 for release signatures (core/src/signature.cpp). Its notice is in
# THIRD-PARTY-NOTICES.txt.
add_library(fm4ever_monocypher STATIC thirdparty/monocypher/monocypher.c thirdparty/monocypher/monocypher-ed25519.c)
target_include_directories(fm4ever_monocypher SYSTEM PUBLIC thirdparty/monocypher)
target_link_libraries(fm4ever_setup_core PRIVATE fm4ever_monocypher)
# The one key a release must be signed with: the public half of the player's signing key. The one
# place for it, built into setup; nothing replaces it at run time, no setting, environment variable or file.
set(FM4EVER_RELEASE_PUBLIC_KEY "3cac349b3e88cb0df2df3be178cd23724bd1df9cd7c5d2604832f632c79daba4")
if(NOT FM4EVER_RELEASE_PUBLIC_KEY MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "FM4EVER_RELEASE_PUBLIC_KEY must be 64 lower-case hex digits")
endif()
string(LENGTH "${FM4EVER_RELEASE_PUBLIC_KEY}" _fm4_key_length)
if(NOT _fm4_key_length EQUAL 64)
    message(FATAL_ERROR "FM4EVER_RELEASE_PUBLIC_KEY must be 64 lower-case hex digits")
endif()
# A test build of setup: a test key, a test repository and version, and a release served from a folder
# instead of the network, so the update can be proved before the real releases page exists. Compile time only, off by
# default, and refused in the project's own build trees: nothing at run time selects any of it. The release
# scripts refuse an exe that holds the test marker, or any key but the one above.
option(FM4EVER_SETUP_UPDATE_TEST "A test build of setup: never in a release" OFF)
if(FM4EVER_SETUP_UPDATE_TEST)
    get_filename_component(_fm4_setup_repo ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
    string(FIND "${CMAKE_BINARY_DIR}/" "${_fm4_setup_repo}/" _fm4_binary_in_repo)
    if(_fm4_binary_in_repo EQUAL 0)
        message(FATAL_ERROR "FM4EVER_SETUP_UPDATE_TEST belongs in a scratch build tree, not in ${CMAKE_BINARY_DIR}")
    endif()
    if(NOT "${FM4EVER_UPDATE_TEST_KEY}" MATCHES "^[0-9a-f]+$" OR "${FM4EVER_UPDATE_TEST_SERVE}" STREQUAL "" OR
       NOT "${FM4EVER_UPDATE_TEST_VERSION}" MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+(\\.[0-9]+)?$")
        message(FATAL_ERROR "FM4EVER_SETUP_UPDATE_TEST needs FM4EVER_UPDATE_TEST_KEY, FM4EVER_UPDATE_TEST_SERVE and FM4EVER_UPDATE_TEST_VERSION")
    endif()
    string(LENGTH "${FM4EVER_UPDATE_TEST_KEY}" _fm4_key_length)
    if(NOT _fm4_key_length EQUAL 64 OR FM4EVER_UPDATE_TEST_KEY STREQUAL FM4EVER_RELEASE_PUBLIC_KEY)
        message(FATAL_ERROR "FM4EVER_UPDATE_TEST_KEY must be a test key: 64 lower-case hex digits, not the real one")
    endif()
    set(FM4EVER_RELEASE_PUBLIC_KEY "${FM4EVER_UPDATE_TEST_KEY}")
    set(FM4EVER_VERSION "${FM4EVER_UPDATE_TEST_VERSION}")
    string(REPLACE "." ";" _fm4ever_parts "${FM4EVER_VERSION}")
    list(GET _fm4ever_parts 0 FM4EVER_VERSION_MAJOR)
    list(GET _fm4ever_parts 1 FM4EVER_VERSION_MINOR)
    list(GET _fm4ever_parts 2 FM4EVER_VERSION_PATCH)
    list(LENGTH _fm4ever_parts _fm4ever_part_count)
    set(FM4EVER_VERSION_TWEAK 0)
    if(_fm4ever_part_count GREATER 3)
        list(GET _fm4ever_parts 3 FM4EVER_VERSION_TWEAK)
    endif()
    target_sources(fm4ever_setup_core PRIVATE core/src/update_test_transport.cpp)
    target_compile_definitions(fm4ever_setup_core PUBLIC FM4EVER_UPDATE_TEST=1)
    target_compile_definitions(fm4ever_setup_core PRIVATE FM4EVER_UPDATE_TEST_SERVE="${FM4EVER_UPDATE_TEST_SERVE}")
endif()
target_compile_definitions(fm4ever_setup_core PRIVATE FM4EVER_RELEASE_PUBLIC_KEY="${FM4EVER_RELEASE_PUBLIC_KEY}")
target_include_directories(fm4ever_setup_core SYSTEM PRIVATE ${FM4SETUP_SDK}/tomlplusplus/include)
target_compile_features(fm4ever_setup_core PUBLIC cxx_std_23)
if(WIN32)
    target_compile_definitions(fm4ever_setup_core PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX)
    target_link_libraries(fm4ever_setup_core PUBLIC shell32 ole32)  # the Documents folder (uninstall)
    # The DLSS line (core/src/dlss_import.cpp): version resources, Authenticode, the GPU's vendor.
    target_link_libraries(fm4ever_setup_core PUBLIC version wintrust crypt32 dxgi)
    # The update checker's HTTPS request (core/src/update_check.cpp): a system DLL.
    target_link_libraries(fm4ever_setup_core PUBLIC winhttp)
    # Steam's folder from the registry, read only (core/src/steam_shortcuts.cpp).
    target_link_libraries(fm4ever_setup_core PUBLIC advapi32)
else()
    # The update check's libcurl, loaded at run time (core/src/curl_https.cpp): dlopen only, no libcurl
    # at link time.
    target_link_libraries(fm4ever_setup_core PUBLIC ${CMAKE_DL_LIBS})
endif()

# The game-code build's command-line side: the dev build makes fm4_game.dll and the facade DLLs
# with it, with the plan setup uses on the player's PC (core/src/gamebuild.cpp).
add_executable(fm4ever_gamebuild tools/gamebuild_main.cpp)
target_link_libraries(fm4ever_gamebuild PRIVATE fm4ever_setup_core)


































# The app: FM4ever-Setup.exe next to FM4ever.exe. SDL3 (the SDK's static build) and Dear ImGui
# (compiled here from the SDK's source tree) on SDL's GPU API: the SDK's SDL has no 2D renderer.
find_package(SDL3 CONFIG REQUIRED)
set(FM4SETUP_IMGUI ${FM4SETUP_SDK}/imgui)

# The player's logo (data\art\installer\4ever_logo.png, not in git, before it
# FM4ever_logo.png at the repository root) is embedded at configure time;
# without it the app shows the name alone. A changed logo re-runs the configure
# step. (build folders configured before the logo changed kept the old path in
# the earlier FM4SETUP_LOGO, and the Linux setup showed the old logo)
set(FM4SETUP_LOGO_PNG ${CMAKE_CURRENT_SOURCE_DIR}/../data/art/installer/4ever_logo.png CACHE FILEPATH
    "The logo FM4ever Setup shows (the player's art, not in git)")
set(_fm4setup_logo_h ${CMAKE_CURRENT_BINARY_DIR}/generated/fm4ever_logo_png.h)
if(EXISTS ${FM4SETUP_LOGO_PNG})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${FM4SETUP_LOGO_PNG})
    file(READ ${FM4SETUP_LOGO_PNG} _fm4setup_hex HEX)
    string(LENGTH "${_fm4setup_hex}" _fm4setup_len)
    math(EXPR _fm4setup_bytes "${_fm4setup_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _fm4setup_array "${_fm4setup_hex}")
    file(CONFIGURE OUTPUT ${_fm4setup_logo_h} CONTENT
"// Generated from ${FM4SETUP_LOGO_PNG} by setup/CMakeLists.txt. Not in git.
#pragma once
#include <cstddef>
static const unsigned char kLogoPng[] = {${_fm4setup_array}};
static const size_t kLogoPngSize = ${_fm4setup_bytes};
")
else()
    file(CONFIGURE OUTPUT ${_fm4setup_logo_h} CONTENT
"// No logo: ${FM4SETUP_LOGO_PNG} is missing.
#pragma once
#include <cstddef>
static const unsigned char kLogoPng[] = {0};
static const size_t kLogoPngSize = 0;
")
endif()

add_executable(fm4ever_setup WIN32
    app/main.cpp
    app/setup_app.cpp
    ${FM4SETUP_IMGUI}/imgui.cpp
    ${FM4SETUP_IMGUI}/imgui_draw.cpp
    ${FM4SETUP_IMGUI}/imgui_tables.cpp
    ${FM4SETUP_IMGUI}/imgui_widgets.cpp
    ${FM4SETUP_IMGUI}/backends/imgui_impl_sdl3.cpp
    ${FM4SETUP_IMGUI}/backends/imgui_impl_sdlgpu3.cpp
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The AppImage's start: the program copied out of the read-only image before setup runs.
    target_sources(fm4ever_setup PRIVATE app/appimage_launcher.cpp)
endif()
target_include_directories(fm4ever_setup PRIVATE app ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(fm4ever_setup SYSTEM PRIVATE
    ${FM4SETUP_IMGUI} ${FM4SETUP_IMGUI}/backends ${FM4SETUP_SDK}/stb)
target_link_libraries(fm4ever_setup PRIVATE fm4ever_setup_core SDL3::SDL3-static)
# Next to FM4ever.exe (which sets no output directory of its own: the build tree's root).
set_target_properties(fm4ever_setup PROPERTIES OUTPUT_NAME FM4ever-Setup
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
# The list of packs it reads, in bin\ beside it (fm4setup::BinFolder): copied whenever content\inventory.json
# changes, not only when setup relinks (a regenerated list stayed behind on a data-only change).
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/bin/inventory.json
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/../content/inventory.json ${CMAKE_BINARY_DIR}/bin/inventory.json
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../content/inventory.json
    VERBATIM)
add_custom_target(fm4ever_setup_inventory DEPENDS ${CMAKE_BINARY_DIR}/bin/inventory.json)
add_dependencies(fm4ever_setup fm4ever_setup_inventory)
# The converter's slow parts as a small C library (fm4native.dll / .so / .dylib, no "lib" prefix on any
# platform): plain portable C, no Python headers, loaded with ctypes. native/fm4lzx.c, the LZX decoder of
# Forza's zips for fzip.py; native/fm4arcade.c, the arcade cars' inner loops for model3car.py;
# native/fm4track.c, the track importers' inner loops (scripts\data\track_native.py); native/fm4newer.c, the
# newer Forza cars' (fm23car.py, scripts\data\newer_native.py); native/fm4lzxenc.c, the LZX encoder of the
# track zips (fzip.py); native/fm4sound.c, FM2023's engine sounds (fm23sound.py, scripts\data\sound_native.py,
# its Vorbis decoding has no Python twin, so those sounds need the library); native/fm4jobs.c, how many jobs
# run at once (scripts\data\jobcount.py; setup's core compiles it too); native/fm4livery.c, the livery masks
# made from a port's own body (scripts\data\liverymask.py); native/fm4logos.c, the make logos without their
# white card in the shared strings pack (scripts\data\makelogos.py); native/fm4cars.c, the Forza Horizon / FH2
# and FM3 car converters' loops (scripts\data\car_native.py, those converters require the library when it is
# there); native/fm4fields.c, the career races' extra AI opponents from the installed cars
# (scripts\data\event_fields.py); native/fm4carfix.c, the fixes of FM4's own car models (setup's core runs it,
# proves it). Without it the scripts run their Python: the same bytes, slower. Floating point as Python does
# it: no fused multiply-adds. libvorbis 1.3.7 and libogg 1.3.5 (BSD-3-Clause, setup/thirdparty/libvorbis and
# libogg: the decoder's files of https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.gz, SHA-256
# 0e982409a9c3fc82ee06e08205b1355e5c6aa4c3 6bca58146ef399621b0ce5ab, and .../ogg/libogg-1.3.5.tar.gz,
# 0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f 4799b664, unmodified; ogg/config_types.h is
# FM4ever's, as configure writes it): FM2023's FMOD Vorbis for fm4sound.c. Strict IEEE as fm4native (no
# -ffast-math, libvorbis's own build default): the same bits on every compiler. Their notices are in
# THIRD-PARTY-NOTICES.txt.
add_library(fm4ever_vorbis STATIC
    thirdparty/libogg/src/bitwise.c thirdparty/libogg/src/framing.c
    thirdparty/libvorbis/lib/analysis.c thirdparty/libvorbis/lib/bitrate.c thirdparty/libvorbis/lib/block.c
    thirdparty/libvorbis/lib/codebook.c thirdparty/libvorbis/lib/envelope.c thirdparty/libvorbis/lib/floor0.c
    thirdparty/libvorbis/lib/floor1.c thirdparty/libvorbis/lib/info.c thirdparty/libvorbis/lib/lpc.c
    thirdparty/libvorbis/lib/lsp.c thirdparty/libvorbis/lib/mapping0.c thirdparty/libvorbis/lib/mdct.c
    thirdparty/libvorbis/lib/psy.c thirdparty/libvorbis/lib/registry.c thirdparty/libvorbis/lib/res0.c
    thirdparty/libvorbis/lib/sharedbook.c thirdparty/libvorbis/lib/smallft.c thirdparty/libvorbis/lib/synthesis.c
    thirdparty/libvorbis/lib/window.c)
target_include_directories(fm4ever_vorbis SYSTEM PUBLIC thirdparty/libogg/include thirdparty/libvorbis/include
    thirdparty/libvorbis/lib)
set_target_properties(fm4ever_vorbis PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(fm4ever_vorbis PRIVATE -ffp-contract=off -fno-fast-math -w)
elseif(MSVC)
    target_compile_options(fm4ever_vorbis PRIVATE /fp:precise /w)
endif()
# libvorbis's own float M_PI on every platform. lib/os.h defines M_PI as (3.1415926536f) only when the
# system has none: MSVC's <math.h> has none, glibc's and Apple's have a double one, and mdct_init's (M_PI/n)*(...)
# then makes other MDCT tables, which fm4sound_selftest refuses (the FM2023 cars keep their donors' sounds).
# native/vorbis_float_pi.h, force-included into this target alone, includes <math.h> and defines the float M_PI
# first, so every system builds the Windows build's tables and libvorbis's files stay unmodified. libvorbis's other
# uses of M_PI (envelope.c, lsp.c) take the same float everywhere too; libogg has none.
set(FM4EVER_VORBIS_PI ${CMAKE_CURRENT_SOURCE_DIR}/native/vorbis_float_pi.h)
if(MSVC)  # cl and clang-cl
    target_compile_options(fm4ever_vorbis PRIVATE "SHELL:/FI\"${FM4EVER_VORBIS_PI}\"")
else()
    target_compile_options(fm4ever_vorbis PRIVATE "SHELL:-include \"${FM4EVER_VORBIS_PI}\"")
endif()
if(NOT WIN32)
    target_link_libraries(fm4ever_vorbis PRIVATE m)
endif()
add_library(fm4native SHARED native/fm4lzx.c native/fm4arcade.c native/fm4track.c native/fm4newer.c native/fm4lzxenc.c





    native/fm4sound.c native/fm4jobs.c native/fm4livery.c native/fm4logos.c native/fm4cars.c native/fm4carfiles.c native/fm4fields.c
    native/fm4carfix.c)




set_target_properties(fm4native PROPERTIES PREFIX "" C_STANDARD 99 C_STANDARD_REQUIRED ON C_VISIBILITY_PRESET hidden)
target_compile_definitions(fm4native PRIVATE FM4JOBS_SHARED)
target_link_libraries(fm4native PRIVATE fm4ever_vorbis)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(fm4native PRIVATE -ffp-contract=off -fno-fast-math)
endif()
if(NOT WIN32)
    target_link_libraries(fm4native PRIVATE m)
endif()
add_dependencies(fm4ever_setup fm4native)
# The car converter next to it: the embeddable Python (Tools\python-embed), the converter scripts
# (fm4native beside fzip.py) and the bundled car-select pictures and logos (scripts\build\stage_converter.py;
# only changes copied).
find_program(FM4SETUP_PYTHON NAMES python python3)
# A cross build (Linux from Windows, scripts\build\linux\Build-LinuxSetup.ps1) stages its converter in its own
# package script: the host's Python and stage_converter.py's Windows Python are not the target's.
if(CMAKE_CROSSCOMPILING)
    set(FM4SETUP_PYTHON "")
endif()
if(FM4SETUP_PYTHON)
    add_custom_command(TARGET fm4ever_setup POST_BUILD
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build/stage_converter.py
            $<TARGET_FILE_DIR:fm4ever_setup> --native $<TARGET_FILE:fm4native>
        VERBATIM)
    # and on every build of the tree, so a converter-only change is staged without a relink (about
    # 3 s when nothing changed)
    add_custom_target(fm4ever_setup_stage ALL
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build/stage_converter.py
            $<TARGET_FILE_DIR:fm4ever_setup> --native $<TARGET_FILE:fm4native>
        VERBATIM)
    add_dependencies(fm4ever_setup_stage fm4ever_setup fm4native)
endif()
# FM4ever's one version (FM4EVER_VERSION in fm4/CMakeLists.txt) in the window title and the
# exe's properties.
target_compile_definitions(fm4ever_setup PRIVATE FM4EVER_VERSION_STRING="${FM4EVER_VERSION}")
# The update checker: where setup asks for the latest release, and the page it opens. The one
# place for the address: the public repository. It is built into FM4ever-Setup.exe, so a move of the
# repository needs a setup release that points at the new place (GitHub redirects a renamed or transferred
# repository meanwhile). <host>/<owner>/<repository>. (A plain variable, not a cache entry, so an edit here
# reaches every build tree.)
set(FM4EVER_RELEASES_REPO "github.com/ExxistanceDC/FM4ever")
if(FM4EVER_SETUP_UPDATE_TEST)
    set(FM4EVER_RELEASES_REPO "github.com/fm4ever-test/fm4ever")  # never asked: the test transport answers from a folder
endif()
if(NOT FM4EVER_RELEASES_REPO MATCHES "^([^/]+)/([^/]+)/([^/]+)$")
    message(FATAL_ERROR "FM4EVER_RELEASES_REPO must be <host>/<owner>/<repository>")
endif()
# GitHub's API lives on api.<host>: https://api.github.com/repos/<owner>/<repository>/releases/latest.
set(FM4EVER_RELEASES_API "https://api.${CMAKE_MATCH_1}/repos/${CMAKE_MATCH_2}/${CMAKE_MATCH_3}/releases/latest")
set(FM4EVER_RELEASES_PAGE "https://${CMAKE_MATCH_1}/${CMAKE_MATCH_2}/${CMAKE_MATCH_3}/releases")
target_compile_definitions(fm4ever_setup PRIVATE
    FM4EVER_RELEASES_API="${FM4EVER_RELEASES_API}" FM4EVER_RELEASES_PAGE="${FM4EVER_RELEASES_PAGE}")
# A release's files may only come from this repository's downloads. Compile-time only.
target_compile_definitions(fm4ever_setup_core PRIVATE FM4EVER_RELEASES_REPO="${FM4EVER_RELEASES_REPO}")
# The development build's test hooks in setup (the split; the made-up release reply).
target_compile_definitions(fm4ever_setup PRIVATE FM4EVER_DEV_TOOLS=$<BOOL:${FM4EVER_DEV_TOOLS}>)
if(WIN32)
    # FM4everGameStamp: the gamecode.stamp form this setup writes for the game it finds (fm4setup/game_code_stamp.h's
    # kGameCodeStampForm); FM4ever.exe offers no setup that lacks it (game_code_message.cpp).
    set(_fm4setup_rc "#include <winver.h>\n")
    if(FM4EVER_SETUP_ICO)
        # Its own icon, the game's art in black on white (made by the parent's
        # fm4ever_icon target). Windows takes the window's and taskbar's icon from it.
        string(APPEND _fm4setup_rc "1 ICON \"${FM4EVER_SETUP_ICO}\"\n")
    endif()
    string(APPEND _fm4setup_rc
"VS_VERSION_INFO VERSIONINFO
FILEVERSION ${FM4EVER_VERSION_MAJOR},${FM4EVER_VERSION_MINOR},${FM4EVER_VERSION_PATCH},${FM4EVER_VERSION_TWEAK}
PRODUCTVERSION ${FM4EVER_VERSION_MAJOR},${FM4EVER_VERSION_MINOR},${FM4EVER_VERSION_PATCH},${FM4EVER_VERSION_TWEAK}
FILEFLAGSMASK VS_FFI_FILEFLAGSMASK
FILEFLAGS 0
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_APP
FILESUBTYPE VFT2_UNKNOWN
BEGIN
  BLOCK \"StringFileInfo\"
  BEGIN
    BLOCK \"040904b0\"
    BEGIN
      VALUE \"ProductName\", \"FM4ever\"
      VALUE \"FileDescription\", \"FM4ever Setup\"
      VALUE \"ProductVersion\", \"${FM4EVER_VERSION}\"
      VALUE \"FileVersion\", \"${FM4EVER_VERSION}\"
      VALUE \"InternalName\", \"fm4ever_setup\"
      VALUE \"OriginalFilename\", \"FM4ever-Setup.exe\"
      VALUE \"FM4everGameStamp\", \"2\"
    END
  END
  BLOCK \"VarFileInfo\"
  BEGIN
    VALUE \"Translation\", 0x409, 1200
  END
END
")
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/fm4ever_setup.rc CONTENT "${_fm4setup_rc}")
    target_sources(fm4ever_setup PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated/fm4ever_setup.rc)
    if(FM4EVER_SETUP_ICO)
        add_dependencies(fm4ever_setup fm4ever_icon)
        set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/generated/fm4ever_setup.rc PROPERTIES
            OBJECT_DEPENDS ${FM4EVER_SETUP_ICO})
    endif()
endif()

# Checks of the core against the project's own files (ctest -R fm4ever_setup).
add_executable(fm4ever_setup_tests tests/core_tests.cpp)
# miniz: the test zips; Monocypher: the update tests sign their made-up releases with a key of their own.
target_link_libraries(fm4ever_setup_tests PRIVATE fm4ever_setup_core fm4ever_miniz fm4ever_monocypher)
target_include_directories(fm4ever_setup_tests PRIVATE native)  # fm4jobs.h: the job-count rule's table of cases
add_test(NAME fm4ever_setup_core
    COMMAND fm4ever_setup_tests ${CMAKE_CURRENT_SOURCE_DIR}/.. $ENV{TEMP}/fm4ever_setup_tests)
# The game's version check and its notice's record (core/src/launch_check.cpp), with made-up servers: no network.
add_executable(fm4ever_launch_check_tests tests/launch_check_tests.cpp)
target_link_libraries(fm4ever_launch_check_tests PRIVATE fm4ever_setup_core)
if(WIN32)
    target_link_libraries(fm4ever_launch_check_tests PRIVATE ws2_32)
endif()
add_test(NAME fm4ever_launch_check COMMAND fm4ever_launch_check_tests $ENV{TEMP}/fm4ever_launch_check_tests)
# libvorbis's float M_PI wins over a system's double one (native/vorbis_float_pi.h): mdct.c built as
# fm4ever_vorbis builds it, after a double M_PI defined as glibc's <math.h> does, makes the tables fm4sound expects.
add_executable(fm4ever_vorbis_pi_test tests/vorbis_pi_test.c thirdparty/libvorbis/lib/mdct.c)
target_include_directories(fm4ever_vorbis_pi_test PRIVATE thirdparty/libogg/include thirdparty/libvorbis/include
    thirdparty/libvorbis/lib)
if(MSVC)
    target_compile_options(fm4ever_vorbis_pi_test PRIVATE /fp:precise /w
        "SHELL:/FI\"${CMAKE_CURRENT_SOURCE_DIR}/tests/vorbis_double_pi.h\"" "SHELL:/FI\"${FM4EVER_VORBIS_PI}\"")
else()
    target_compile_options(fm4ever_vorbis_pi_test PRIVATE -ffp-contract=off -fno-fast-math -w
        "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/tests/vorbis_double_pi.h\"" "SHELL:-include \"${FM4EVER_VORBIS_PI}\"")
endif()
if(NOT WIN32)
    target_link_libraries(fm4ever_vorbis_pi_test PRIVATE m)
endif()
add_test(NAME fm4ever_setup_vorbis_pi COMMAND fm4ever_vorbis_pi_test)
# The converters' installs replace a pack only once the new copy is complete (scripts\data\pack_install.py).
if(FM4SETUP_PYTHON)
    add_test(NAME fm4ever_setup_pack_install
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/pack_install.py --self-test
            $ENV{TEMP}/fm4ever_setup_pack_install)
    # The builders that read the content store take only FM4's and FM4ever's packages (scripts\data\store_packs.py).
    add_test(NAME fm4ever_setup_store_packs
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/store_packs.py --self-test
            $ENV{TEMP}/fm4ever_setup_store_packs)






    # The newer Forza cars' C against its Python, on random inputs (scripts\data\newer_native.py, native\fm4newer.c).
    add_test(NAME fm4ever_setup_newer_native
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/newer_native.py selftest 60)
    set_tests_properties(fm4ever_setup_newer_native PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")
    # The livery masks' C against its Python, on random inputs (scripts\data\liverymask.py, native\fm4livery.c).
    add_test(NAME fm4ever_setup_livery_native
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/liverymask.py selftest 200)
    set_tests_properties(fm4ever_setup_livery_native PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")







    # The make logos' C against its Python on made-up images and textures, then the logos made from this PC's game
    # files against the recorded results (skipped where the files aren't; scripts\data\makelogos.py, native\fm4logos.c).
    add_test(NAME fm4ever_setup_logos_native
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/makelogos.py selftest 40 --sources)
    set_tests_properties(fm4ever_setup_logos_native PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")
    # The career races' extra AI opponents: the C against the Python on made-up car sets, then on this PC's FM4
    # database and ports (skipped where they aren't; event_fields.py, native\fm4fields.c).
    add_test(NAME fm4ever_setup_fields_native
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/event_fields.py selftest 300 --real)
    set_tests_properties(fm4ever_setup_fields_native PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")
    # FM2023's engine sounds' C against its Python, on random inputs, and the decoder's table check (sound_native.py,
    # native\fm4sound.c).
    add_test(NAME fm4ever_setup_sound_native
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/sound_native.py selftest 40)
    set_tests_properties(fm4ever_setup_sound_native PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")
    # The LZX encoder's C against its Python, both decoders reading it back, on made-up inputs (fzip.py, native\fm4lzxenc.c).
    add_test(NAME fm4ever_setup_lzx_native
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/fzip.py lzxselftest 24)
    set_tests_properties(fm4ever_setup_lzx_native PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")
    # How many jobs run at once: the C (native\fm4jobs.c) and jobcount.py's Python twin against the table of cases
    # (scripts\data\jobcount_cases.json).
    add_test(NAME fm4ever_setup_jobcount
        COMMAND ${FM4SETUP_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/data/jobcount.py selftest)
    set_tests_properties(fm4ever_setup_jobcount PROPERTIES ENVIRONMENT "FM4_NATIVE_LIB=$<TARGET_FILE:fm4native>")
endif()
