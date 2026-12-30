# fm4 - Forza Motorsport 4 static recompilation.
#
# SDK boilerplate lives in generated/rexglue.cmake (written by `rexglue init`).

cmake_minimum_required(VERSION 3.25)
project(fm4 LANGUAGES CXX)
if(WIN32)
    enable_language(RC)  # FM4ever.exe's version resource
endif()

# The player-facing name and version: the exe is FM4ever.exe, the window title
# "FM4ever <version>". The project keeps its short name fm4 inside: fm4.toml, fm4.user.toml, the
# logs and the default user folder are named after the app's name (ReXApp), not the exe.
# The one version: the window titles, the logs, crash reports, both exes' properties, the
# saved benchmark results and the release (release.json, the zip's name)
# all take it from here. Three parts, major.minor.patch (the Windows version resources need them). The
# tester builds ran 0.4.x up to 0.4.12; the first public release is 0.7.0. Bump
# it before each release.
# A hotfix may have a fourth part (0.7.9.1), the Windows version resources' fourth number.
set(FM4EVER_VERSION 0.8.0)
string(REPLACE "." ";" _fm4ever_parts "${FM4EVER_VERSION}")
list(GET _fm4ever_parts 0 FM4EVER_VERSION_MAJOR)
list(GET _fm4ever_parts 1 FM4EVER_VERSION_MINOR)
list(GET _fm4ever_parts 2 FM4EVER_VERSION_PATCH)
list(LENGTH _fm4ever_parts _fm4ever_part_count)
set(FM4EVER_VERSION_TWEAK 0)
if(_fm4ever_part_count GREATER 3)
    list(GET _fm4ever_parts 3 FM4EVER_VERSION_TWEAK)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Line tables in release builds (a PDB on Windows) so host crash addresses resolve to recompiled
# functions (sub_XXXXXXXX) and generated source lines.
add_compile_options(-gline-tables-only)
if(WIN32)
    add_compile_options(-gcodeview)
    # /DEBUG alone would switch lld-link to /OPT:NOREF,NOICF.
    add_link_options(LINKER:/DEBUG LINKER:/OPT:REF LINKER:/OPT:ICF)
    # The debug-file record names the PDB alone (FM4ever.pdb), not the build folder.
    add_link_options(LINKER:/pdbaltpath:%_PDB%)
endif()
# No build-machine folder in what ships (the release check): __FILE__ (the SDK's log and
# assert macros, inlined into FM4ever's code) is written relative to the repository root, e.g.
# fm4\src\app\text_entry.cpp. The macros only: the PDBs keep their absolute source paths, so a
# debugger on this PC still finds the sources (the PDBs don't ship). The SDK is built with the same
# map; the game code has setup's own (setup/core/src/gamebuild.cpp).
get_filename_component(_fm4_repo_root ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${_fm4_repo_root}/=>")

# Clang alone for the game code: the generated code is freestanding
# (fm4_manifest.toml) and fm4ever-gamebuild builds fm4_game.dll and the
# two facade DLLs instead of CMake. On (stage 2); off compiles the same
# freestanding code with CMake and the full toolchain (the stage-1 build).
if(NOT WIN32)
    # The Linux build (scripts\build\linux\Build-Linux.ps1): fm4ever-gamebuild makes Windows DLLs
    # only, so CMake builds the same freestanding code into fm4_game.so.
    set(FM4_GAME_FREESTANDING OFF CACHE BOOL "" FORCE)
endif()
option(FM4_GAME_FREESTANDING "Build the game code with Clang alone, as FM4Ever Setup does" ON)
if(FM4_GAME_FREESTANDING)
    set(REXGLUE_EXTERNAL_GUEST_BUILD ON)  # generated/dll_targets.cmake: no CMake targets for the facades
endif()
# The Linux build without CMake's game code (scripts\build\linux\Build-LinuxSetup.ps1): the hook slots and exports
# only, which setup's Linux plan builds the game code with; no fm4_game.so and no facades. FM4ever is the same.
option(FM4_LINUX_SLOTS_ONLY "Linux: build the hook slots, not fm4_game.so and the facades" OFF)
if(FM4_LINUX_SLOTS_ONLY)
    if(FM4_GAME_FREESTANDING)
        message(FATAL_ERROR "FM4_LINUX_SLOTS_ONLY is for the Linux build")
    endif()
    set(REXGLUE_EXTERNAL_GUEST_BUILD ON)
endif()
# The game code's CPU levels this tree builds (Windows): both (the default: bin\ gets this PC's, the kit and
# expected.json both), or host (this PC's alone: a development or test tree that is never packaged).
set(FM4_GAME_LEVELS both CACHE STRING "CPU levels of the game code: both, or host (this PC's only; no kit)")
set_property(CACHE FM4_GAME_LEVELS PROPERTY STRINGS both host)
if(NOT FM4_GAME_LEVELS MATCHES "^(both|host)$")
    message(FATAL_ERROR "FM4_GAME_LEVELS is both or host, not ${FM4_GAME_LEVELS}")
endif()
# The generated code must already be in the manifest's form when the build files are made (its
# dll_targets.cmake decides which targets exist): code generated before fm4_manifest.toml said
# freestanding is regenerated now, once.
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/fm4_manifest.toml _fm4_manifest_fs REGEX "^freestanding *= *true")
if(_fm4_manifest_fs AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/generated/default/fm4_pch.h)
    file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/generated/default/fm4_pch.h _fm4_pch_fs
        REGEX "Freestanding \\(\\[project\\] freestanding = true\\)" LIMIT_COUNT 1)
    if(NOT _fm4_pch_fs)
        find_package(rexglue 0.10.0 CONFIG REQUIRED)
        get_target_property(_fm4_rexglue rex::rexglue LOCATION)
        message(STATUS "fm4: regenerating the game code in its freestanding form (${_fm4_rexglue})")
        execute_process(COMMAND ${_fm4_rexglue} codegen ${CMAKE_CURRENT_SOURCE_DIR}/fm4_manifest.toml
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} OUTPUT_QUIET ERROR_QUIET
            RESULT_VARIABLE _fm4_codegen_rc)
        if(NOT _fm4_codegen_rc EQUAL 0)
            message(FATAL_ERROR "fm4: the code generator failed (${_fm4_codegen_rc})")
        endif()
    endif()
endif()
include(generated/rexglue.cmake)
if(CMAKE_CROSSCOMPILING)
    # The SDK's code generator is a program of the target (Linux) here and cannot run: a host
    # program that checks the generated code (written by the Windows build) stands in for it,
    # and writes nothing (scripts\build\linux\codegen_check.c, built by Build-Linux.ps1).
    if(NOT FM4_CODEGEN_CHECK)
        message(FATAL_ERROR "A cross build needs FM4_CODEGEN_CHECK (scripts\\build\\linux\\Build-Linux.ps1)")
    endif()
    set_target_properties(rex::rexglue PROPERTIES IMPORTED_LOCATION "${FM4_CODEGEN_CHECK}"
        IMPORTED_LOCATION_RELEASE "${FM4_CODEGEN_CHECK}")
endif()

# The recompiled game code as its own DLL, fm4_game.dll in bin\ beside
# FM4ever.exe: the first step towards FM4Ever Setup building the game code
# on the player's PC while FM4ever.exe holds only FM4ever's code. Its
# hooks reach the game code through slots (scripts\build\hook_slots.py).
# On by default; off links the game code into the exe as before.
option(FM4_GAME_DLL "Build the recompiled game code as fm4_game.dll" ON)
if(FM4_GAME_FREESTANDING AND NOT FM4_GAME_DLL)
    message(FATAL_ERROR "FM4_GAME_FREESTANDING needs FM4_GAME_DLL")
endif()
# Two builds: the development build (ON: the development copy
# and every agent's test run) and the end-user build (OFF), which leaves the developer tools out -
# not only off: F10 frame dumps, Shift+F10 frame sequences, F9 thread profiling, the hitch report,
# the frame-rate and frame-pacing lines, and the separate crash files (fm4-crash-*.txt and the
# minidump; a crash's report goes into the log, when the player has it on). The game code
# (fm4_game.dll, the hook set) is the same in both.
option(FM4EVER_DEV_TOOLS "Build the developer tools in; OFF = the end-user build" ON)
# Features not released yet (kept out of tester and public builds for a while). OFF by
# default: every package (tester zips are the development flavour) builds without them, and
# scripts\build\ReleaseFiles.ps1 refuses a tree configured ON; only the development tree's
# out\fm4 turns it on (cmake -DFM4EVER_UNRELEASED=ON out\fm4). A definition of the renderer's
# executor library, so the exe, the renderer and fpk all see the same value. With it on the
# exe says so in its log ("FM4EVER_UNRELEASED_BUILD"), the needle of the release checks.
option(FM4EVER_UNRELEASED "Build the unreleased features in; OFF for every package" OFF)
# A logging test build: a development build whose hitch report is on without a setting
# (frames over 50 ms; fm4_hitch_report_ms still overrides), for a tester's play session on an
# install whose config files are left alone, and every frame's times beside the log (the pass CSV,
# the game's threads', and on Linux the Steam Deck's clocks and power ten times a second:
# fm4-frames-<time>-pass.csv, -game.csv, -clocks.csv). It says so in the log's first lines. OFF
# everywhere else; needs FM4EVER_DEV_TOOLS.
option(FM4EVER_LOGGING_BUILD "A development build with the hitch report on by default" OFF)
if(FM4EVER_LOGGING_BUILD AND NOT FM4EVER_DEV_TOOLS)
    message(FATAL_ERROR "FM4EVER_LOGGING_BUILD needs FM4EVER_DEV_TOOLS")
endif()
# A logging test build with the command thread split in two: on without a
# setting, the recording thread alone on a core of its own (Linux), both
# threads' times per frame in fm4-frames-<time>-split.csv. OFF everywhere else.
option(FM4EVER_LOGGING_SPLIT "A logging test build with the split command thread on" OFF)
if(FM4EVER_LOGGING_SPLIT AND NOT FM4EVER_LOGGING_BUILD)
    message(FATAL_ERROR "FM4EVER_LOGGING_SPLIT needs FM4EVER_LOGGING_BUILD")
endif()
# Which one, in words, for both exes' properties.
if(FM4EVER_DEV_TOOLS)
    set(FM4EVER_BUILD_KIND "development build")
else()
    set(FM4EVER_BUILD_KIND "end-user build")
endif()
# The SDK's test switches (rex/test_switches.h, read by the SDK's rex_app.cpp, compiled into this exe)
# follow the flavour: the end-user build reads none and carries none of their names. rexruntime is the
# same in both flavours.
set(REXGLUE_TEST_SWITCHES ${FM4EVER_DEV_TOOLS})

if(FM4_GAME_DLL)
    set(FM4_GAME_SOURCES ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES})
    # rexglue_setup_target() then links no game code into the exe.
    set(REXGLUE_ENTRYPOINT_GENERATED_SOURCES "")
endif()

enable_testing()
# Native renderer library (and its unit tests). The Linux build has it on Vulkan only
# (FM4_RENDERER_LIVE_VULKAN, scripts\build\linux\Build-Linux.ps1);
# fm4_renderer_present = false there draws with the SDK's own Vulkan GPU path instead.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../renderer ${CMAKE_CURRENT_BINARY_DIR}/renderer)

set(FM4_SOURCES
    src/main.cpp
    src/fm4_app.cpp
    src/app/achievement_toast.cpp
    src/app/achievement_toast_art.cpp
    src/app/achievements_page.cpp
    src/app/arcade_code.cpp
    src/app/benchmark_report.cpp
    src/app/benchmark_results.cpp
    src/app/bin_folder.cpp
    src/app/dlc_achievements.cpp
    src/app/drive_layout.cpp
    src/app/dualsense_feel.cpp
    src/app/game_font.cpp
    src/app/game_font_files.cpp
    src/app/game_ui_art.cpp
    src/app/graphics_presets.cpp
    src/app/crash_handler.cpp
    src/app/custom_music.cpp
    src/app/file_query_debug.cpp
    src/app/first_run_pick.cpp
    src/app/first_run_resolution.cpp
    src/app/gameplay_credit.cpp
    src/app/rerate_percent.cpp
    src/app/game_code_cpu.cpp
    src/app/game_code_message.cpp
    src/app/gpu_check.cpp
    src/app/grid_scroll_bar.cpp
    src/app/guide.cpp
    src/app/guide_chord.cpp
    src/app/host_input.cpp
    src/app/impulse_feel.cpp
    src/app/binding_pictures.cpp
    src/app/key_bindings.cpp
    src/app/key_caps.cpp
    src/app/key_prompt_art.cpp
    src/app/key_prompt_shots.cpp
    src/app/key_prompts.cpp
    src/app/keybind_dialog.cpp
    src/app/keybind_model.cpp
    src/app/keyboard_input.cpp
    src/app/keyboard_pad.cpp
    src/app/laps_dialog.cpp
    src/app/log_cleanup.cpp
    src/app/log_privacy.cpp
    src/app/pad_glyphs.cpp
    src/app/pad_style.cpp
    src/app/popup_look.cpp
    src/app/quit_dialog.cpp
    src/app/room_dialog.cpp
    src/app/save_backup.cpp
    src/app/scripted_input.cpp
    src/app/shot_raster.cpp
    src/app/single_instance.cpp
    src/app/options_prompt.cpp
    src/app/startup_summary.cpp
    src/app/system_info.cpp
    src/app/system_load.cpp
    src/app/text_entry.cpp
    src/app/title_version.cpp
    src/app/update_notice.cpp
    src/app/user_settings.cpp
    src/app/version_text.cpp
    src/app/window_place.cpp
    src/game/achievements_menu.cpp
    src/game/ai_field_probe.cpp
    src/game/ai_speed_probe.cpp
    src/game/ambient_check.cpp
    src/game/arcade_cars.cpp
    src/game/aspect.cpp
    src/game/badge_toast.cpp
    src/game/benchmark.cpp
    src/game/bigshot.cpp
    src/game/camera_cuts.cpp
    src/game/car_tokens.cpp
    src/game/card_ratings.cpp
    src/game/car_detail.cpp
    src/game/car_shadow.cpp
    src/game/chase_camera_ground.cpp
    src/game/race_mouse_camera.cpp
    src/game/controller_layout.cpp
    src/game/controller_lines.cpp
    src/game/controller_options.cpp
    src/game/copy_announce.cpp
    src/game/enhancements.cpp
    src/game/event_field_log.cpp
    src/game/event_unlock.cpp
    src/game/extreme_camera.cpp
    src/game/fov.cpp
    src/game/gameplay_rules.cpp
    src/game/rerate.cpp
    src/game/frame_probe.cpp
    src/game/debug_camera.cpp
    src/game/garage.cpp
    src/game/gauge_axis.cpp
    src/game/grid_size.cpp
    src/game/howto_keyboard.cpp
    src/game/kbm_keyboard.cpp
    src/game/guest_debug.cpp
    src/game/guest_memory.cpp
    src/game/loop_rate.cpp
    src/game/lzx_guard.cpp
    src/game/makes.cpp
    src/game/mix_declick.cpp
    src/game/mix_frame_hook.cpp
    src/game/audio_threads.cpp
    src/game/stutter_log.cpp
    src/game/save_timing.cpp
    src/game/sql_probe.cpp
    src/game/race_end_test.cpp
    src/game/block_deflate.cpp
    src/game/block_deflate_core.cpp
    src/game/new_car_marks.cpp
    src/game/content_order_verify.cpp
    src/game/nine_gears.cpp
    src/game/mode_select.cpp
    src/game/mode_select_options.cpp
    src/game/guide_game.cpp
    src/game/movie_skip.cpp
    src/game/multiscreen.cpp
    src/game/my_profile_stats.cpp
    src/game/offline_achievements.cpp
    src/game/offline_achievements_text.cpp
    src/game/optimize_log.cpp
    src/game/pad_effects.cpp
    src/game/page_jump.cpp
    src/game/paint_name.cpp
    src/game/paint_room.cpp
    src/game/pause_standings.cpp
    src/game/panorama.cpp
    src/game/particle_rate.cpp
    src/game/pause_hud_row.cpp
    src/game/pc_settings_menu.cpp
    src/game/photo_camera.cpp
    src/game/photo_hud.cpp
    src/game/port_labels.cpp
    src/game/power_units.cpp
    src/game/prompt_keys.cpp
    src/game/prompt_strings.cpp
    src/game/pvs_counts.cpp
    src/game/pvs_fixes.cpp
    src/game/quick_race_laps.cpp
    src/game/quit_game.cpp
    src/game/rear_wheel.cpp
    src/game/driver_hands.cpp
    src/game/driver_view.cpp
    src/game/reflection_rate.cpp
    src/game/render_wait.cpp
    src/game/rim_paint.cpp
    src/game/color_settings.cpp
    src/game/scene_tiling.cpp
    src/game/small_rim.cpp
    src/game/split_guest.cpp
    src/game/stream_log.cpp
    src/game/stream_retry.cpp
    src/game/stripe_fix.cpp
    src/game/thumbnail_render.cpp
    src/game/time_of_day_labels.cpp
    src/game/title_skip.cpp
    src/game/view_light_guard.cpp
    src/game/track_lod_guard.cpp
    src/game/track_textures.cpp
    src/game/ui_sound.cpp
    src/game/wheel_blur.cpp
    src/game/wheel_fix.cpp
    src/gpu/cpu_read_trace.cpp
    src/gpu/display_pacing.cpp
    src/gpu/frame_timing.cpp
    src/gpu/hdr_display.cpp
    src/gpu/low_latency.cpp
    src/gpu/port_label_art.cpp
    src/gpu/render_rate.cpp
    src/gpu/screenshot.cpp
    src/gpu/shader_loads.cpp
    src/gpu/shadow_capture.cpp
    src/gpu/survey.cpp
    src/gpu/vrr_status.cpp
    src/gpu/wide_art.cpp
    # Setup's small JSON reader (header-only setup/core/include beside it): the source game labels read the
    # installed bin\inventory.json with it (game\port_labels.cpp).
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/json.cpp
    # The version check at the game's start (app\update_notice.cpp), Setup's own code for it.
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/curl_https.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/download_address.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/https_download.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/launch_check.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/online.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/setup_notes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/update_check.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/update_record.cpp
)
# The repository it asks: setup/CMakeLists.txt's, the one place for it.
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../setup/CMakeLists.txt _fm4_releases_repo REGEX "^set\\(FM4EVER_RELEASES_REPO \"[^\"]+\"\\)")
if(NOT _fm4_releases_repo MATCHES "^set\\(FM4EVER_RELEASES_REPO \"([^\"]+)\"\\)")
    message(FATAL_ERROR "no FM4EVER_RELEASES_REPO in setup/CMakeLists.txt")
endif()
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/update_check.cpp PROPERTIES
    COMPILE_DEFINITIONS FM4EVER_RELEASES_REPO="${CMAKE_MATCH_1}")
# NVIDIA Streamline: LOW LATENCY and DLSS frame generation. Its MIT headers as
# scripts\build\Build-Streamline.ps1 leaves them (Tools\streamline's with patches\streamline applied:
# 0002 makes them build as C++23); FM4ever's own build of its DLLs is loaded at run time
# (gpu\streamline.cpp).
set(FM4_STREAMLINE_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/../out/sl/src/include)
if(WIN32 AND EXISTS ${FM4_STREAMLINE_INCLUDE}/sl.h)
    list(APPEND FM4_SOURCES src/gpu/streamline.cpp src/gpu/framegen.cpp src/gpu/framegen_fsr.cpp)
    set(FM4_HAS_STREAMLINE 1)
else()
    set(FM4_HAS_STREAMLINE 0)
endif()
if(FM4EVER_DEV_TOOLS)
    list(APPEND FM4_SOURCES src/app/pad_check.cpp)  # [padcheck] log, F8 trigger test
    list(APPEND FM4_SOURCES src/gpu/debug_tint.cpp)  # fm4_debug_tint_shaders
    # The decrypted-save dump (fm4_debug_secure_stream_dump). The end-user build has the same hook,
    # calling through only, so both builds fill the same fm4_game.dll slots.
    list(APPEND FM4_SOURCES src/game/secure_stream_debug.cpp)
else()
    list(APPEND FM4_SOURCES src/game/secure_stream_pass.cpp)
endif()








if(NOT WIN32)
    # The Linux build: the native renderer on Vulkan (gpu/shadow_capture.cpp, the glue,
    # is in), the game's shader loads (their two hooks are in fm4_game.so's slots: setup rebuilds the game code when
    # they change), the achievements page and the QUIT GAME title (their texts with stb_truetype, src/app/cpu_text.cpp),
    # the crash reports (signals). The display, its modes and refresh rate and the window's place come from SDL
    # (src/app/display_sdl.cpp, src/app/window_place_sdl.cpp). The wide pictures and screenshots read and write their
    # PNGs with stb_image and SDL there (gpu/wide_art.cpp, gpu/screenshot.cpp). HDR: gpu/hdr_display.cpp
    # asks the Vulkan surface. Left out: what only Windows has (VRR, the CPU read trace) and the Windows-only
    # developer tools; src/app/linux_stubs.cpp answers their calls.
    list(REMOVE_ITEM FM4_SOURCES
        src/app/window_place.cpp
        src/gpu/cpu_read_trace.cpp
        src/gpu/vrr_status.cpp)
    list(APPEND FM4_SOURCES src/app/linux_stubs.cpp src/app/cpu_text.cpp src/app/display_sdl.cpp
        src/app/window_place_sdl.cpp src/app/sdl_sound.cpp)
endif()
if(WIN32 AND FM4EVER_DEV_TOOLS)
    list(APPEND FM4_SOURCES src/gpu/thread_profiler.cpp)  # F9 (developer tools)
    list(APPEND FM4_SOURCES src/gpu/lock_report.cpp)  # fm4_debug_wait_report
    list(APPEND FM4_SOURCES src/game/state_dump.cpp)  # FM4_DEBUG_STATE_DUMP
    # Offline previews of the achievement pop-up, drawn by the game's own code; built
    # only when asked for: cmake --build out\fm4 --target fm4_toast_preview.
    add_executable(fm4_toast_preview EXCLUDE_FROM_ALL
        src/app/achievement_toast_preview.cpp src/app/achievement_toast_art.cpp)
    target_include_directories(fm4_toast_preview PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(fm4_toast_preview PRIVATE gdi32 shell32 windowscodecs ole32)
    # A check of the FM4 font reader, against the game's own text; built only when asked
    # for: cmake --build out\fm4 --target fm4_font_check.
    add_executable(fm4_font_check EXCLUDE_FROM_ALL src/app/game_font_check.cpp src/app/game_font.cpp)
    target_include_directories(fm4_font_check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endif()
# The unit test of the arcade cars' unlock codes; built only when asked for:
# cmake --build out\fm4 --target fm4_arcade_code_test, then out\fm4\fm4_arcade_code_test.exe.
add_executable(fm4_arcade_code_test EXCLUDE_FROM_ALL src/app/arcade_code_test.cpp src/app/arcade_code.cpp)
target_include_directories(fm4_arcade_code_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of PC GRAPHICS's presets and the Steam Deck's first run; built only when asked for:
# cmake --build out\fm4 --target fm4_graphics_presets_test, then out\fm4\fm4_graphics_presets_test.exe.
add_executable(fm4_graphics_presets_test EXCLUDE_FROM_ALL src/app/graphics_presets_test.cpp
    src/app/graphics_presets.cpp)
target_include_directories(fm4_graphics_presets_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the start-up graphics check's rules (src/app/gpu_check_rules.h); built only when asked for:
# cmake --build out\fm4 --target fm4_gpu_check_test, then out\fm4\fm4_gpu_check_test.exe.
add_executable(fm4_gpu_check_test EXCLUDE_FROM_ALL src/app/gpu_check_test.cpp)
target_include_directories(fm4_gpu_check_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of a new install's first-run INTERNAL RESOLUTION; built only when asked for:
# cmake --build out\fm4 --target fm4_first_run_pick_test, then out\fm4\fm4_first_run_pick_test.exe.
add_executable(fm4_first_run_pick_test EXCLUDE_FROM_ALL src/app/first_run_pick_test.cpp src/app/first_run_pick.cpp
    src/app/graphics_presets.cpp)
target_include_directories(fm4_first_run_pick_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the DualSense feel; built only when asked for:
# cmake --build out\fm4 --target fm4_dualsense_feel_test, then out\fm4\fm4_dualsense_feel_test.exe.
# The SDK's DualSense bytes (patch 94) are compiled in from its source, so the test needs no DLL.
add_executable(fm4_dualsense_feel_test EXCLUDE_FROM_ALL src/app/dualsense_feel_test.cpp
    src/app/dualsense_feel.cpp ${_fm4_repo_root}/sdk/rexglue-sdk/src/input/dualsense.cpp)
target_include_directories(fm4_dualsense_feel_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${_fm4_repo_root}/sdk/rexglue-sdk/include)
# The unit test of the per-hand arm offset; built only when asked for:
# cmake --build out\fm4 --target fm4_driver_hands_test, then out\fm4\fm4_driver_hands_test.exe.
add_executable(fm4_driver_hands_test EXCLUDE_FROM_ALL src/game/driver_hands_test.cpp)
target_include_directories(fm4_driver_hands_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the driver view's table and rules (src/game/driver_view_rules.h); built only when asked for:
# cmake --build out\fm4 --target fm4_driver_view_test, then out\fm4\fm4_driver_view_test.exe.
add_executable(fm4_driver_view_test EXCLUDE_FROM_ALL src/game/driver_view_test.cpp)
target_include_directories(fm4_driver_view_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(fm4_driver_view_test PRIVATE FM4EVER_UNRELEASED=$<BOOL:${FM4EVER_UNRELEASED}>
    FM4EVER_DEV_TOOLS=$<BOOL:${FM4EVER_DEV_TOOLS}>)
# The unit test of CAR DETAIL's choices (src/game/car_detail_rules.h); built only when asked for:
# cmake --build out\fm4 --target fm4_car_detail_test, then out\fm4\fm4_car_detail_test.exe.
add_executable(fm4_car_detail_test EXCLUDE_FROM_ALL src/game/car_detail_test.cpp)
target_include_directories(fm4_car_detail_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the mix-block de-click; built only when asked for:
# cmake --build out\fm4 --target fm4_mix_declick_test, then out\fm4\fm4_mix_declick_test.exe.
add_executable(fm4_mix_declick_test EXCLUDE_FROM_ALL src/game/mix_declick_test.cpp src/game/mix_declick.cpp)
target_include_directories(fm4_mix_declick_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The repeated-block counter; built only when asked for:
# cmake --build out\fm4 --target fm4_audio_repeat_test, then out\fm4\fm4_audio_repeat_test.exe.
add_executable(fm4_audio_repeat_test EXCLUDE_FROM_ALL src/game/audio_repeat_test.cpp)
target_include_directories(fm4_audio_repeat_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The track LOD walk's check; built only when asked for:
# cmake --build out\fm4 --target fm4_track_lod_guard_test, then out\fm4\fm4_track_lod_guard_test.exe.
add_executable(fm4_track_lod_guard_test EXCLUDE_FROM_ALL src/game/track_lod_guard_test.cpp)
target_include_directories(fm4_track_lod_guard_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The small-rim rules: shop rims at a car's own size below 14 inches; built only when asked for:
# cmake --build out\fm4 --target fm4_small_rim_test, then out\fm4\fm4_small_rim_test.exe.
add_executable(fm4_small_rim_test EXCLUDE_FROM_ALL src/game/small_rim_test.cpp)
target_include_directories(fm4_small_rim_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# A factory color's shader settings followed live (src/game/color_settings_rules.h); built only when asked for:
# cmake --build out\fm4 --target fm4_color_settings_test, then out\fm4\fm4_color_settings_test.exe.
add_executable(fm4_color_settings_test EXCLUDE_FROM_ALL src/game/color_settings_test.cpp)
target_include_directories(fm4_color_settings_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The rim colour that follows the factory paint (src/game/rim_paint_rules.h); built only when asked for:
# cmake --build out\fm4 --target fm4_rim_paint_test, then out\fm4\fm4_rim_paint_test.exe.
add_executable(fm4_rim_paint_test EXCLUDE_FROM_ALL src/game/rim_paint_test.cpp)
target_include_directories(fm4_rim_paint_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The wheel-in-arch fix's table and offsets; built only when asked for:
# cmake --build out\fm4 --target fm4_wheel_fix_test, then out\fm4\fm4_wheel_fix_test.exe.
add_executable(fm4_wheel_fix_test EXCLUDE_FROM_ALL src/game/wheel_fix_test.cpp)
target_include_directories(fm4_wheel_fix_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# My Profile's ACHIEVEMENTS column: the presses taken, the activate skipped; built only when asked for:
# cmake --build out\fm4 --target fm4_achievements_menu_test, then out\fm4\fm4_achievements_menu_test.exe.
add_executable(fm4_achievements_menu_test EXCLUDE_FROM_ALL src/game/achievements_menu_rules_test.cpp)
target_include_directories(fm4_achievements_menu_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The in-game guide's BACK + START chord and card sizes; built only when asked for:
# cmake --build out\fm4 --target fm4_guide_test, then out\fm4\fm4_guide_test.exe.
add_executable(fm4_guide_test EXCLUDE_FROM_ALL src/app/guide_chord_test.cpp src/app/guide_chord.cpp)
target_include_directories(fm4_guide_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The custom-music its decoders, from fm4/thirdparty, unmodified: dr_mp3 0.7.4, dr_flac 0.13.4 and
# dr_wav 0.14.6 (https://github.com/mackron/dr_libs at 35b5c392cc15456736c440a68dbe073178bbffe0; public domain or
# MIT-0; dr_mp3 holds minimp3, CC0) and stb_vorbis 1.25 (https://github.com/nothings/stb at
# 033efa1bcb750136ac98e997d53833b758e0089b; public domain or MIT). Cover pictures with the SDK's stb_image.
set(FM4_MUSIC_SOURCES src/app/music_codecs.cpp src/app/music_tags.cpp src/app/music_resample.cpp
    src/app/music_player.cpp)
list(APPEND FM4_SOURCES ${FM4_MUSIC_SOURCES} src/game/custom_music_hooks.cpp src/game/audio_music_row.cpp)
set_source_files_properties(src/app/music_codecs.cpp PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/dr_libs;${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/stb_vorbis"
    COMPILE_OPTIONS "-w")
set_source_files_properties(src/app/music_tags.cpp PROPERTIES INCLUDE_DIRECTORIES
    "${_fm4_repo_root}/sdk/rexglue-sdk/thirdparty/stb")
# Its unit test (tags, the resampler, the player on made-up songs); built only when asked for:
# cmake --build out\fm4 --target fm4_custom_music_test, then out\fm4\fm4_custom_music_test.exe.
add_executable(fm4_custom_music_test EXCLUDE_FROM_ALL src/app/custom_music_test.cpp ${FM4_MUSIC_SOURCES})
target_include_directories(fm4_custom_music_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the Xbox trigger-motor feel; built only when asked for:
# cmake --build out\fm4 --target fm4_impulse_feel_test, then out\fm4\fm4_impulse_feel_test.exe.
add_executable(fm4_impulse_feel_test EXCLUDE_FROM_ALL src/app/impulse_feel_test.cpp
    src/app/impulse_feel.cpp)
target_include_directories(fm4_impulse_feel_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${_fm4_repo_root}/sdk/rexglue-sdk/include)
# The unit test of the keyboard and mouse pad, its binding table and the SDK keyboard driver's
# modifier rule (SDK patch 129); built only when asked for: cmake --build out\fm4 --target fm4_keyboard_pad_test, then
# out\fm4\fm4_keyboard_pad_test.exe.
add_executable(fm4_keyboard_pad_test EXCLUDE_FROM_ALL src/app/keyboard_pad_test.cpp src/app/keyboard_pad.cpp
    src/app/key_bindings.cpp src/app/drive_layout.cpp)
target_include_directories(fm4_keyboard_pad_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${_fm4_repo_root}/sdk/rexglue-sdk/include ${_fm4_repo_root}/sdk/rexglue-sdk/thirdparty/imgui)
# The unit test of the KEY BINDINGS screen's logic (src/app/keybind_model.h); built only when asked
# for: cmake --build out\fm4 --target fm4_keybind_model_test, then out\fm4\fm4_keybind_model_test.exe.
add_executable(fm4_keybind_model_test EXCLUDE_FROM_ALL src/app/keybind_model_test.cpp src/app/keybind_model.cpp
    src/app/key_bindings.cpp src/app/keyboard_pad.cpp src/app/drive_layout.cpp)
target_include_directories(fm4_keybind_model_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the prompts that follow the key bindings (src/app/key_prompts.h and key_caps.h);
# built only when asked for: cmake --build out\fm4 --target fm4_key_prompts_test, then
# out\fm4\fm4_key_prompts_test.exe [<art folder's prompts\> [<out folder>]]. The caps' Inter is the renderer's
# (exec\overlay_font.cpp, compiled in).
add_executable(fm4_key_prompts_test EXCLUDE_FROM_ALL src/app/key_prompts_test.cpp src/app/key_prompts.cpp
    src/app/key_caps.cpp src/app/key_bindings.cpp src/app/keyboard_pad.cpp src/app/drive_layout.cpp
    src/app/binding_pictures.cpp src/app/game_font.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../renderer/exec/overlay_font.cpp)
target_include_directories(fm4_key_prompts_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../renderer ${_fm4_repo_root}/sdk/rexglue-sdk/thirdparty/imgui
    ${_fm4_repo_root}/sdk/rexglue-sdk/thirdparty/stb)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../renderer/exec/overlay_font.cpp APPEND PROPERTY OBJECT_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/../renderer/thirdparty/inter/Inter-SemiBold.ttf)
# The unit test of the log text's privacy rules (setup/core/include/fm4setup/private_text.h); built only
# when asked for: cmake --build out\fm4 --target fm4_private_text_test, then out\fm4\fm4_private_text_test.exe.
add_executable(fm4_private_text_test EXCLUDE_FROM_ALL src/app/private_text_test.cpp)
target_include_directories(fm4_private_text_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
# The unit test of INFINITE MONEY's balance rule (src/game/credits_balance.h); built only when asked for:
# cmake --build out\fm4 --target fm4_credits_balance_test, then out\fm4\fm4_credits_balance_test.exe.
add_executable(fm4_credits_balance_test EXCLUDE_FROM_ALL src/game/credits_balance_test.cpp)
target_include_directories(fm4_credits_balance_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the menus' LB / RB page jump (src/game/page_jump.h); built only when asked for:
# cmake --build out\fm4 --target fm4_page_jump_test, then out\fm4\fm4_page_jump_test.exe.
add_executable(fm4_page_jump_test EXCLUDE_FROM_ALL src/game/page_jump_test.cpp)
target_include_directories(fm4_page_jump_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The render view's lighting-row junk test (src/game/view_light_guard.h): cmake --build out\fm4 --target
# fm4_view_light_guard_test, then out\fm4\fm4_view_light_guard_test.exe [rows.txt].
add_executable(fm4_view_light_guard_test EXCLUDE_FROM_ALL src/game/view_light_guard_test.cpp)
target_include_directories(fm4_view_light_guard_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The paint room's room table (src/game/paint_room_rooms.h): cmake --build out\fm4 --target
# fm4_paint_room_rooms_test, then out\fm4\fm4_paint_room_rooms_test.exe.
add_executable(fm4_paint_room_rooms_test EXCLUDE_FROM_ALL src/game/paint_room_rooms_test.cpp)
target_include_directories(fm4_paint_room_rooms_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(fm4_paint_room_rooms_test PRIVATE FM4EVER_UNRELEASED=$<BOOL:${FM4EVER_UNRELEASED}>)
# Quick Race's LAPS choices: cmake --build out\fm4 --target fm4_quick_race_laps_test, then
# out\fm4\fm4_quick_race_laps_test.exe.
add_executable(fm4_quick_race_laps_test EXCLUDE_FROM_ALL src/game/quick_race_laps_test.cpp)
target_include_directories(fm4_quick_race_laps_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The chase cameras' bridge rule (src/game/chase_camera_ground_rules.h): cmake --build out\fm4 --target
# fm4_chase_camera_ground_test, then out\fm4\fm4_chase_camera_ground_test.exe.
add_executable(fm4_chase_camera_ground_test EXCLUDE_FROM_ALL src/game/chase_camera_ground_test.cpp)
target_include_directories(fm4_chase_camera_ground_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The race's mouse camera (src/game/race_mouse_camera_rules.h): cmake --build out\fm4 --target
# fm4_race_mouse_camera_test, then out\fm4\fm4_race_mouse_camera_test.exe.
add_executable(fm4_race_mouse_camera_test EXCLUDE_FROM_ALL src/game/race_mouse_camera_test.cpp)
target_include_directories(fm4_race_mouse_camera_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# PC GRAPHICS > MOTION BLUR's rules (src/gpu/motion_blur_rules.h): cmake --build out\fm4 --target
# fm4_motion_blur_test, then out\fm4\fm4_motion_blur_test.exe.
add_executable(fm4_motion_blur_test EXCLUDE_FROM_ALL src/gpu/motion_blur_test.cpp)
target_include_directories(fm4_motion_blur_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# ENHANCEMENTS > GRID SIZE's rules (src/game/grid_size_rules.h): cmake --build out\fm4 --target
# fm4_grid_size_test, then out\fm4\fm4_grid_size_test.exe.
add_executable(fm4_grid_size_test EXCLUDE_FROM_ALL src/game/grid_size_test.cpp)
target_include_directories(fm4_grid_size_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# GAMEPLAY's database rules (src/game/gameplay_rules.h): cmake --build out\fm4 --target
# fm4_gameplay_rules_test, then out\fm4\fm4_gameplay_rules_test.exe.
add_executable(fm4_gameplay_rules_test EXCLUDE_FROM_ALL src/game/gameplay_rules_test.cpp)
target_include_directories(fm4_gameplay_rules_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The one-off re-rate's pure parts (src/game/rerate_math.h): the percentage, FM4ever-ratings.txt's
# progress lines, the chunks: cmake --build out\fm4 --target fm4_rerate_test, then out\fm4\fm4_rerate_test.exe.
add_executable(fm4_rerate_test EXCLUDE_FROM_ALL src/game/rerate_test.cpp)
target_include_directories(fm4_rerate_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the log's profile masking (src/app/log_privacy.h); built only when asked for:
# SELECT on the mode select: when it opens OPTIONS and where its prompt goes: cmake --build out\fm4 --target
# fm4_mode_select_options_test, then out\fm4\fm4_mode_select_options_test.exe.
add_executable(fm4_mode_select_options_test EXCLUDE_FROM_ALL src/game/mode_select_options_test.cpp)
target_include_directories(fm4_mode_select_options_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The new version's notice: where it goes and when it shows (src/app/update_notice_layout.h): cmake --build out\fm4
# --target fm4_update_notice_test, then out\fm4\fm4_update_notice_test.exe.
add_executable(fm4_update_notice_test EXCLUDE_FROM_ALL src/app/update_notice_test.cpp)
target_include_directories(fm4_update_notice_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The benchmark's way back into My Profile (src/game/benchmark_walk.h): cmake --build out\fm4 --target
# fm4_benchmark_walk_test, then out\fm4\fm4_benchmark_walk_test.exe.
add_executable(fm4_benchmark_walk_test EXCLUDE_FROM_ALL src/game/benchmark_walk_test.cpp)
target_include_directories(fm4_benchmark_walk_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The benchmark results' value of a setting that applies from the next start (src/app/next_start_label.h):
# cmake --build out\fm4 --target fm4_next_start_label_test, then out\fm4\fm4_next_start_label_test.exe.
add_executable(fm4_next_start_label_test EXCLUDE_FROM_ALL src/app/next_start_label_test.cpp)
target_include_directories(fm4_next_start_label_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The offline achievements' counting rules: cmake --build out\fm4 --target fm4_offline_achievements_test,
# then out\fm4\fm4_offline_achievements_test.exe.
add_executable(fm4_offline_achievements_test EXCLUDE_FROM_ALL src/game/offline_achievements_test.cpp)
target_include_directories(fm4_offline_achievements_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# cmake --build out\fm4 --target fm4_log_privacy_test, then out\fm4\fm4_log_privacy_test.exe.
add_executable(fm4_log_privacy_test EXCLUDE_FROM_ALL src/app/log_privacy_test.cpp)
target_include_directories(fm4_log_privacy_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the characters the text entry takes (src/app/text_entry_chars.h); built only when asked for:
# cmake --build out\fm4 --target fm4_text_entry_chars_test, then out\fm4\fm4_text_entry_chars_test.exe.
add_executable(fm4_text_entry_chars_test EXCLUDE_FROM_ALL src/app/text_entry_chars_test.cpp)
target_include_directories(fm4_text_entry_chars_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the loading screen's time-of-day label sidecar (src/game/time_of_day_labels.h); built only when
# asked for: cmake --build out\fm4 --target fm4_time_of_day_labels_test, then out\fm4\fm4_time_of_day_labels_test.exe.
add_executable(fm4_time_of_day_labels_test EXCLUDE_FROM_ALL src/game/time_of_day_labels_test.cpp)
target_include_directories(fm4_time_of_day_labels_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the track texture retry policy (src/game/stream_retry_policy.h); built only when asked
# for: cmake --build out\fm4 --target fm4_stream_retry_policy_test, then out\fm4\fm4_stream_retry_policy_test.exe.
add_executable(fm4_stream_retry_policy_test EXCLUDE_FROM_ALL src/game/stream_retry_policy_test.cpp)
target_include_directories(fm4_stream_retry_policy_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the source game labels' lookup and placement (src/game/port_labels.h), with the released
# ports of content/inventory.json counted; built only when asked for: cmake --build out\fm4 --target
# fm4_port_labels_test, then out\fm4\fm4_port_labels_test.exe.
add_executable(fm4_port_labels_test EXCLUDE_FROM_ALL src/game/port_labels_test.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/src/json.cpp)
target_include_directories(fm4_port_labels_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
target_compile_definitions(fm4_port_labels_test PRIVATE
    FM4_PORT_LABELS_INVENTORY="${CMAKE_CURRENT_SOURCE_DIR}/../content/inventory.json"
    FM4EVER_UNRELEASED=$<BOOL:${FM4EVER_UNRELEASED}>)
# The unit test of the log's [load] line (src/app/system_load_math.h); built only when asked for:
# cmake --build out\fm4 --target fm4_system_load_test, then out\fm4\fm4_system_load_test.exe.
add_executable(fm4_system_load_test EXCLUDE_FROM_ALL src/app/system_load_test.cpp)
target_include_directories(fm4_system_load_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the log's [stutter] line (src/game/stutter_log_math.h), its [slow screen] line and the
# profile save's stage timing (src/game/save_timing_math.h); built only when asked for:
# cmake --build out\fm4 --target fm4_stutter_test, then out\fm4\fm4_stutter_test.exe.
add_executable(fm4_stutter_test EXCLUDE_FROM_ALL src/game/stutter_log_test.cpp)
target_include_directories(fm4_stutter_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the present slot's plan and its model of the swap chain (src/gpu/display_pacing_plan.h);
# built only when asked for: cmake --build out\fm4 --target fm4_display_pacing_test.
add_executable(fm4_display_pacing_test EXCLUDE_FROM_ALL src/gpu/display_pacing_test.cpp)
target_include_directories(fm4_display_pacing_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# miniz 3.0.2 (MIT, setup/thirdparty/miniz, the copy setup vendors): the native deflate of the race-time database
# blocks (src/game/block_deflate_core.h), in FM4ever on Windows and Linux.
enable_language(C)
add_library(fm4_miniz STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../setup/thirdparty/miniz/miniz.c)
target_include_directories(fm4_miniz SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../setup/thirdparty/miniz)
target_compile_definitions(fm4_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_TIME MINIZ_NO_STDIO
                                             MINIZ_NO_ARCHIVE_APIS)
# Its unit test (round trips, the worst cases, the fallback); built only when asked for:
# cmake --build out\fm4 --target fm4_block_deflate_test, then out\fm4\fm4_block_deflate_test.exe.
add_executable(fm4_block_deflate_test EXCLUDE_FROM_ALL src/game/block_deflate_test.cpp src/game/block_deflate_core.cpp)
target_include_directories(fm4_block_deflate_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(fm4_block_deflate_test PRIVATE fm4_miniz)
# The unit test of the make tiles' kept "new car" answers (src/game/new_car_marks_core.h); built only when
# asked for: cmake --build out\fm4 --target fm4_new_car_marks_test, then out\fm4\fm4_new_car_marks_test.exe.
add_executable(fm4_new_car_marks_test EXCLUDE_FROM_ALL src/game/new_car_marks_test.cpp)
target_include_directories(fm4_new_car_marks_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the nine-gear rules (src/game/nine_gears_rules.h): every changed compare against the
# game's for every legacy gearbox count and gear; built only when asked for: cmake --build out\fm4 --target
# fm4_nine_gears_test, then out\fm4\fm4_nine_gears_test.exe.
add_executable(fm4_nine_gears_test EXCLUDE_FROM_ALL src/game/nine_gears_test.cpp)
target_include_directories(fm4_nine_gears_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The unit test of the Linux build's SDL sounds across a restart of SDL's audio (src/app/sdl_sound.h; SDK patch 0168),
# against the SDK's SDL on Windows too; built only when asked for: cmake --build out\fm4 --target fm4_sdl_sound_test,
# then out\fm4\fm4_sdl_sound_test.exe.
if(TARGET SDL3::SDL3-static)
    add_executable(fm4_sdl_sound_test EXCLUDE_FROM_ALL src/app/sdl_sound_test.cpp src/app/sdl_sound.cpp)
    target_include_directories(fm4_sdl_sound_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(fm4_sdl_sound_test PRIVATE SDL3::SDL3-static)
endif()
# The app icon, on the exe, its window (SDL3 gives its window class the exe's first
# icon), the taskbar and Alt+Tab. The art is the player's and not in git: FM4EVER_ART_DIR
# (data\art\icon\) holds FM4ever_256.png, plus optional hand-made sizes FM4ever_<N>.png. The build
# makes FM4ever.ico from it with scripts\build\make_icon.py and the venv's python (Pillow, numpy),
# so new art only needs a rebuild; adding or removing art files re-runs the configure step (the
# glob below). Without the art, or without the venv, the exe builds with Windows' generic icon.
set(FM4EVER_ICON_RC "// No icon: no art in data\\art\\icon\\.")
set(FM4EVER_ICO "")
set(FM4EVER_SETUP_ICO "")
if(WIN32)
    set(FM4EVER_ART_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../data/art/icon CACHE PATH
        "FM4ever's icon art: FM4ever_256.png and optional FM4ever_<N>.png")
    file(GLOB _fm4ever_icon_art CONFIGURE_DEPENDS ${FM4EVER_ART_DIR}/FM4ever_*.png)
    if(EXISTS ${FM4EVER_ART_DIR}/FM4ever_256.png)
        find_program(FM4_PYTHON python PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/py/Scripts
            NO_DEFAULT_PATH)
        set(_fm4ever_py_ok 1)
        if(FM4_PYTHON)
            execute_process(COMMAND ${FM4_PYTHON} -c "import PIL, numpy"
                RESULT_VARIABLE _fm4ever_py_ok OUTPUT_QUIET ERROR_QUIET)
        endif()
        if(_fm4ever_py_ok EQUAL 0)
            set(FM4EVER_ICO ${CMAKE_CURRENT_BINARY_DIR}/FM4ever.ico)
            set(_fm4ever_make_icon ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build/make_icon.py)
            add_custom_command(OUTPUT ${FM4EVER_ICO}
                COMMAND ${FM4_PYTHON} ${_fm4ever_make_icon} build ${FM4EVER_ART_DIR} ${FM4EVER_ICO}
                DEPENDS ${_fm4ever_make_icon} ${_fm4ever_icon_art}
                COMMENT "FM4ever.ico from ${FM4EVER_ART_DIR}"
                VERBATIM)
            # The lowest icon ID is the exe's icon in Explorer and the one SDL3 takes.
            set(FM4EVER_ICON_RC "1 ICON \"${FM4EVER_ICO}\"")
            # FM4ever-Setup.exe's own: the same art in
            # black on white, told apart from the game's.
            set(FM4EVER_SETUP_ICO ${CMAKE_CURRENT_BINARY_DIR}/FM4ever-Setup.ico)
            add_custom_command(OUTPUT ${FM4EVER_SETUP_ICO}
                COMMAND ${FM4_PYTHON} ${_fm4ever_make_icon} setup ${FM4EVER_ART_DIR} ${FM4EVER_SETUP_ICO}
                DEPENDS ${_fm4ever_make_icon} ${FM4EVER_ART_DIR}/FM4ever_256.png
                COMMENT "FM4ever-Setup.ico from ${FM4EVER_ART_DIR}"
                VERBATIM)
            # For FM4ever-Setup.exe (setup/): the icons on their own, without FM4ever.exe.
            add_custom_target(fm4ever_icon DEPENDS ${FM4EVER_ICO} ${FM4EVER_SETUP_ICO})
        else()
            message(WARNING "FM4ever icon: the art is there but the venv's python with Pillow and "
                "numpy (Tools/py) is not; building without the icon")
        endif()
    endif()
endif()

# The version header (and on Windows the version resource and icon). Players and testers see
# FM4ever's own version only; the build id below maps it to the SDK's.
configure_file(src/fm4ever_version.h.in ${CMAKE_CURRENT_BINARY_DIR}/fm4ever_version.h @ONLY)
# The build's id (fm4ever_build_id.h): the short git commit, checked at every build (build_id.cmake).
find_program(FM4_GIT git)
add_custom_target(fm4_build_id
    COMMAND ${CMAKE_COMMAND} -DGIT=${FM4_GIT} -DREPO=${_fm4_repo_root}
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/fm4ever_build_id.h -P ${CMAKE_CURRENT_SOURCE_DIR}/build_id.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/fm4ever_build_id.h
    VERBATIM)
if(WIN32)
    configure_file(src/fm4ever.rc.in ${CMAKE_CURRENT_BINARY_DIR}/fm4ever.rc @ONLY)
    list(APPEND FM4_SOURCES ${CMAKE_CURRENT_BINARY_DIR}/fm4ever.rc)
    if(FM4EVER_ICO)
        # A source of the target, so the custom command runs before the resource compiler, which
        # re-runs whenever the .ico changes.
        list(APPEND FM4_SOURCES ${FM4EVER_ICO})
        set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/fm4ever.rc PROPERTIES
            OBJECT_DEPENDS ${FM4EVER_ICO})
    endif()
endif()

if(WIN32)
    add_executable(fm4 WIN32 ${FM4_SOURCES})
else()
    add_executable(fm4 ${FM4_SOURCES})
endif()
set_target_properties(fm4 PROPERTIES OUTPUT_NAME FM4ever)
add_dependencies(fm4 fm4_build_id)
target_include_directories(fm4 PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
# The in-game guide's logo (src/app/guide.cpp): Setup's red 4EVER mark (data\art\installer\4ever_logo.png,
# the player's art, not in git), embedded when it is there; without it the guide's header shows GUIDE alone.
set(_fm4_guide_logo_png ${CMAKE_CURRENT_SOURCE_DIR}/../data/art/installer/4ever_logo.png)
if(EXISTS ${_fm4_guide_logo_png})
    # (Not added to CMAKE_CONFIGURE_DEPENDS here: setup/CMakeLists.txt, in the same build, already does, and ninja
    # refuses the file twice.)
    file(READ ${_fm4_guide_logo_png} _fm4_guide_logo_hex HEX)
    string(LENGTH "${_fm4_guide_logo_hex}" _fm4_guide_logo_len)
    math(EXPR _fm4_guide_logo_bytes "${_fm4_guide_logo_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _fm4_guide_logo_array "${_fm4_guide_logo_hex}")
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/fm4ever_guide_logo_png.h CONTENT
"// Generated from data/art/installer/4ever_logo.png by fm4/CMakeLists.txt. Not in git.
#pragma once
#include <cstddef>
static const unsigned char kGuideLogoPng[] = {${_fm4_guide_logo_array}};
static const size_t kGuideLogoPngSize = ${_fm4_guide_logo_bytes};
")
else()
    file(REMOVE ${CMAKE_CURRENT_BINARY_DIR}/fm4ever_guide_logo_png.h)
endif()
if(NOT WIN32)
    # stb_image, as the SDK vendors it: the PNG reader of src/app/linux_stubs.cpp (WIC on Windows).
    target_include_directories(fm4 SYSTEM PRIVATE ${_fm4_repo_root}/sdk/rexglue-sdk/thirdparty/stb)
    # The window's icon (src/app/display_sdl.cpp; the exe's icon resource on Windows): the player's art
    # (data\art\icon\FM4ever_256.png, not in git), embedded when it is there.
    set(_fm4_icon_png ${CMAKE_CURRENT_SOURCE_DIR}/../data/art/icon/FM4ever_256.png)
    if(EXISTS ${_fm4_icon_png})
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_fm4_icon_png})
        file(READ ${_fm4_icon_png} _fm4_icon_hex HEX)
        string(LENGTH "${_fm4_icon_hex}" _fm4_icon_len)
        math(EXPR _fm4_icon_bytes "${_fm4_icon_len} / 2")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _fm4_icon_array "${_fm4_icon_hex}")
        file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/fm4ever_icon_png.h CONTENT
"// Generated from data/art/icon/FM4ever_256.png by fm4/CMakeLists.txt. Not in git.
#pragma once
#include <cstddef>
#include <cstdint>
static const uint8_t kIconPng[] = {${_fm4_icon_array}};
static const size_t kIconPngSize = ${_fm4_icon_bytes};
")
    endif()
endif()
# The install layout, header-only and shared with the setup app.
target_include_directories(fm4 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../setup/core/include)
target_compile_definitions(fm4 PRIVATE FM4EVER_DEV_TOOLS=$<BOOL:${FM4EVER_DEV_TOOLS}>
                           FM4EVER_LOGGING_BUILD=$<BOOL:${FM4EVER_LOGGING_BUILD}>
                           FM4EVER_LOGGING_SPLIT=$<BOOL:${FM4EVER_LOGGING_SPLIT}>)
target_compile_definitions(fm4 PRIVATE FM4_HAS_STREAMLINE=${FM4_HAS_STREAMLINE})
if(FM4_HAS_STREAMLINE)
    target_include_directories(fm4 SYSTEM PRIVATE ${FM4_STREAMLINE_INCLUDE})
endif()
# AMD FSR frame generation (gpu\framegen_fsr.cpp): the FidelityFX SDK's ffx-api and frame
# generation headers from Tools\fidelityfx; its DLLs are loaded at run time (copied below).
set(FM4_FFX_KIT ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/fidelityfx/Kits/FidelityFX)
if(WIN32 AND EXISTS ${FM4_FFX_KIT}/framegeneration/include/ffx_framegeneration.h)
    target_include_directories(fm4 SYSTEM PRIVATE ${FM4_FFX_KIT}/api/include
                               ${FM4_FFX_KIT}/framegeneration/include)
    target_compile_definitions(fm4 PRIVATE FM4_HAS_FFX_FG=1)
else()
    target_compile_definitions(fm4 PRIVATE FM4_HAS_FFX_FG=0)
endif()

# Xenos (Xenia-derived) GPU emulation: the device FM4ever's own renderer runs beside, and the compatibility renderer.
rexglue_setup_target(fm4 GPU_PLUGINS xenos)

# The program folder's bin\ (setup/core/include/fm4setup/install_layout.h, BinFolder): the development tree has a
# release's layout. Beside FM4ever.exe stay what Windows loads with it (rexruntime.dll, the VC++ runtime); the game
# code, the GPU plugin, FSR's and Streamline's DLLs and the pipeline key list go in bin\, where the exe loads them
# from (src/app/bin_folder.h). The SDK's own POST_BUILD copy of the GPU plugin still lands beside the exe; the exe
# never loads that one while bin\ has its own.
set(FM4_BIN_DIR ${CMAKE_CURRENT_BINARY_DIR}/bin)
file(MAKE_DIRECTORY ${FM4_BIN_DIR})

if(FM4_GAME_DLL)
    # The hooks are read from FM4ever.exe's own objects (every sub_XXXXXXXX they define), the mid-asm
    # hooks from the generated code; hook_slots.py writes the DLL's slots and the exe's side.
    get_filename_component(_fm4_llvm_bin ${CMAKE_CXX_COMPILER} DIRECTORY)
    find_program(FM4_LLVM_NM llvm-nm HINTS ${_fm4_llvm_bin} REQUIRED)
    find_program(FM4_GAME_PYTHON NAMES python python3
        HINTS ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/py/Scripts REQUIRED)
    set(_fm4_slots_dir ${CMAKE_CURRENT_BINARY_DIR}/game_dll)
    set(_fm4_hook_slots ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build/hook_slots.py)
    # Linux: fm4_game.so, an ELF shared object, with its exports in a version script (fm4_game.map).
    set(_fm4_slots_elf)
    set(_fm4_slots_map)
    if(NOT WIN32)
        set(_fm4_slots_elf --elf)
        set(_fm4_slots_map ${_fm4_slots_dir}/fm4_game.map)
    endif()
    add_custom_command(
        OUTPUT ${_fm4_slots_dir}/hook_slots.stamp
        BYPRODUCTS ${_fm4_slots_dir}/fm4_game_slots.cpp ${_fm4_slots_dir}/fm4_game_hooks.cpp ${_fm4_slots_map}
        COMMAND ${FM4_GAME_PYTHON} ${_fm4_hook_slots} --nm ${FM4_LLVM_NM} ${_fm4_slots_elf}
            --generated ${REXGLUE_ENTRYPOINT_INCLUDE_DIR} --out ${_fm4_slots_dir}
            --stamp ${_fm4_slots_dir}/hook_slots.stamp "$<TARGET_OBJECTS:fm4>"
        DEPENDS ${_fm4_hook_slots} "$<TARGET_OBJECTS:fm4>"
            ${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/codegen.build.stamp
        COMMENT "Hook slots for fm4_game.dll"
        COMMAND_EXPAND_LISTS
        VERBATIM)

    if(FM4_GAME_FREESTANDING)
        # Clang + lld alone, with the plan FM4Ever Setup uses on the player's PC (fm4ever-gamebuild,
        # setup/core/src/gamebuild.cpp): fm4_game.dll and the two facade DLLs, byte-identical to what
        # setup builds, and their hashes for setup to check against (game_dll/expected.json). Both
        # CPU levels: x86-64-v2 in work\, x86-64-v3 in work-v3\, and the level this PC
        # runs in bin\, as setup would put it there (with fm4_game.lib, which the exe links).
        find_program(FM4_CLANG clang HINTS ${_fm4_llvm_bin} NO_DEFAULT_PATH REQUIRED)
        find_program(FM4_LLD_LINK lld-link HINTS ${_fm4_llvm_bin} NO_DEFAULT_PATH REQUIRED)
        execute_process(COMMAND ${FM4_CLANG} -print-resource-dir OUTPUT_VARIABLE _fm4_clang_resource
            OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
        get_filename_component(_fm4_sdk_include ${rexglue_DIR}/../../../include ABSOLUTE)
        set(_fm4_game_work ${_fm4_slots_dir}/work)
        set(_fm4_game_work_v3 ${_fm4_slots_dir}/work-v3)
        # FM4_GAME_LEVELS host: only the level this PC runs is built (it goes to bin\, the same bytes as in a build
        # of both); no other level's DLLs, expected.json with this level alone, and no kit (gamebuild\), so the tree
        # can't be packaged (scripts\build\ReleaseFiles.ps1 refuses it).
        if(FM4_GAME_LEVELS STREQUAL "host")
            set(_fm4_game_levels --levels host)
        else()
            set(_fm4_game_levels --levels both)
        endif()
        # The code generator rewrites codegen.build.stamp (and fm4_manifest.toml, after it) on every run, so it runs
        # in every build and a dependency on that stamp reran the game-code build every time. Its per-module
        # codegen.stamp (the inputs' fingerprint and the outputs) changes only when the generated code can: copied
        # here only when it differs (restat), it is what the game-code build waits for.
        set(_fm4_codegen_copies)
        set(_fm4_codegen_copy_cmds)
        foreach(_fm4_module default xmediafacade_default speechfacade_default)
            list(APPEND _fm4_codegen_copies ${_fm4_slots_dir}/codegen-${_fm4_module}.stamp)
            list(APPEND _fm4_codegen_copy_cmds COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/generated/${_fm4_module}/codegen.stamp
                ${_fm4_slots_dir}/codegen-${_fm4_module}.stamp)
        endforeach()
        add_custom_command(
            OUTPUT ${_fm4_codegen_copies}
            ${_fm4_codegen_copy_cmds}
            DEPENDS ${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/codegen.build.stamp
            COMMENT "The code generator's stamps"
            VERBATIM)
        # Reruns when the hook slots or the generated code change, and when a source, header, the compiler, the
        # linker or the runtime library the last run read changes (its DEPFILE).
        add_custom_command(
            OUTPUT ${_fm4_slots_dir}/gamebuild.stamp
            BYPRODUCTS ${FM4_BIN_DIR}/fm4_game.dll ${FM4_BIN_DIR}/fm4_game.lib
                ${FM4_BIN_DIR}/fm4_XMediaFacade_default.dll
                ${FM4_BIN_DIR}/fm4_SpeechFacade_default.dll
                ${_fm4_slots_dir}/expected.json
            COMMAND $<TARGET_FILE:fm4ever_gamebuild> --clang ${FM4_CLANG} --lld ${FM4_LLD_LINK}
                --clang-include ${_fm4_clang_resource}/include --sdk-include ${_fm4_sdk_include}
                --runtime-lib $<TARGET_LINKER_FILE:rex::runtime>
                --generated ${CMAKE_CURRENT_SOURCE_DIR}/generated --slots ${_fm4_slots_dir}/fm4_game_slots.cpp
                --work ${_fm4_game_work} --work-v3 ${_fm4_game_work_v3} --dest ${FM4_BIN_DIR} ${_fm4_game_levels}
                --expected-out ${_fm4_slots_dir}/expected.json
                --depfile ${_fm4_slots_dir}/gamebuild.d --depfile-target ${_fm4_slots_dir}/gamebuild.stamp
            COMMAND ${CMAKE_COMMAND} -E touch ${_fm4_slots_dir}/gamebuild.stamp
            DEPENDS ${_fm4_slots_dir}/hook_slots.stamp ${_fm4_codegen_copies} fm4ever_gamebuild
            DEPFILE ${_fm4_slots_dir}/gamebuild.d
            COMMENT "fm4_game.dll and the facade DLLs (Clang alone)"
            VERBATIM)
        add_custom_target(fm4_game ALL
            DEPENDS ${_fm4_slots_dir}/hook_slots.stamp ${_fm4_slots_dir}/gamebuild.stamp)
        add_dependencies(fm4_game fm4_codegen)
        # What setup builds with, next to it (gamebuild\): the compiler, the linker and the headers
        # this build read, the code generator, FM4ever's function map and partitions, the hook slots and
        # the hashes (scripts\build\stage_gamebuild.py; only changed files are copied). Both levels only.
        if(NOT FM4_GAME_LEVELS STREQUAL "host")
            add_custom_target(fm4_gamebuild_kit ALL
                COMMAND ${FM4_GAME_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build/stage_gamebuild.py
                    --dest ${CMAKE_CURRENT_BINARY_DIR}/gamebuild --work ${_fm4_game_work} --work ${_fm4_game_work_v3}
                    --llvm-bin ${_fm4_llvm_bin} --clang-resource ${_fm4_clang_resource}
                    --sdk-include ${_fm4_sdk_include} --runtime-lib $<TARGET_LINKER_FILE:rex::runtime>
                    --codegen $<TARGET_FILE:rex::rexglue> --config ${CMAKE_CURRENT_SOURCE_DIR}/config
                    --generated ${CMAKE_CURRENT_SOURCE_DIR}/generated
                    --slots ${_fm4_slots_dir}/fm4_game_slots.cpp --expected ${_fm4_slots_dir}/expected.json
                    --version ${FM4EVER_VERSION}
                VERBATIM)
            add_dependencies(fm4_gamebuild_kit fm4_game)
        endif()
    elseif(FM4_LINUX_SLOTS_ONLY)
        # Only the hook slots and the exports (fm4_game_slots.cpp, fm4_game.map), for setup's Linux plan
        # (scripts\build\linux\Build-LinuxSetup.ps1 builds the game code with it, for the kit's hashes): CMake's own
        # fm4_game.so and facades are not built.
        add_custom_target(fm4_game ALL DEPENDS ${_fm4_slots_dir}/hook_slots.stamp)
        add_dependencies(fm4_game fm4_codegen)
    else()
        # The stamp attaches the command to this target; its .cpp outputs are byproducts, rewritten
        # only when they change, so an unchanged hook set does not relink the DLL.
        add_library(fm4_game SHARED ${FM4_GAME_SOURCES} ${_fm4_slots_dir}/fm4_game_slots.cpp
            ${_fm4_slots_dir}/hook_slots.stamp)
        target_include_directories(fm4_game PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${REXGLUE_ENTRYPOINT_INCLUDE_DIR})
        target_link_libraries(fm4_game PRIVATE rex::runtime)
        rexglue_apply_recomp_settings(fm4_game "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/fm4_pch.h")
        rexglue_apply_target_settings(fm4_game)
        add_dependencies(fm4_game fm4_codegen)
        # In bin\ with the facade DLLs (their targets from generated/dll_targets.cmake), as setup puts them.
        foreach(_fm4_game_target fm4_game fm4_XMediaFacade_default fm4_SpeechFacade_default)
            if(TARGET ${_fm4_game_target})
                set_target_properties(${_fm4_game_target} PROPERTIES
                    RUNTIME_OUTPUT_DIRECTORY ${FM4_BIN_DIR} ARCHIVE_OUTPUT_DIRECTORY ${FM4_BIN_DIR})
            endif()
        endforeach()
        if(NOT WIN32)
            # Linux: one folder. fm4_game.so and the facades beside FM4ever, where the SDK looks
            # for a recompiled module's library (<name>.so) and where FM4ever's run path ($ORIGIN) finds fm4_game.so;
            # the GPU plugin and the runtime are there too.
            foreach(_fm4_game_target fm4_game fm4_XMediaFacade_default fm4_SpeechFacade_default)
                if(TARGET ${_fm4_game_target})
                    set_target_properties(${_fm4_game_target} PROPERTIES PREFIX ""
                        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                        INSTALL_RPATH "$ORIGIN" BUILD_WITH_INSTALL_RPATH ON)
                endif()
            endforeach()
            # ThinLTO (Build-Linux.ps1 -Lto) is for the host code: the game code keeps setup's kind of build.
            foreach(_fm4_game_target fm4_game fm4_XMediaFacade_default fm4_SpeechFacade_default)
                if(TARGET ${_fm4_game_target})
                    set_target_properties(${_fm4_game_target} PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
                endif()
            endforeach()
            # Only what FM4ever calls is exported; the game code's own calls bind inside the library.
            target_link_options(fm4_game PRIVATE LINKER:--version-script=${_fm4_slots_map})
            set_property(TARGET fm4_game APPEND PROPERTY LINK_DEPENDS ${_fm4_slots_map})
        endif()
    endif()

    # The exe's side: a static library the app's log call pulls in (not one of fm4's own objects,
    # which the hook list is read from). Its source comes from the hook-slot command (part of
    # fm4_game).
    add_library(fm4_game_hooks STATIC ${_fm4_slots_dir}/fm4_game_hooks.cpp)
    target_link_libraries(fm4_game_hooks PRIVATE rex::runtime)
    add_dependencies(fm4_game_hooks fm4_game)

    # FM4ever.exe links both by file, not as target dependencies: those would make the exe's objects
    # wait for fm4_game's hook-slot command, which reads them (a cycle). Only the exe's link waits.
    # fm4_game.dll and its import library are in bin\.
    if(WIN32)
        set(_fm4_game_link ${FM4_BIN_DIR}/fm4_game.lib)
        target_link_libraries(fm4 PRIVATE ${_fm4_game_link})
    else()
        # Linux: not linked. FM4ever opens fm4_game.so itself at start and looks up every name
        # (hook_slots.py --elf writes the table into fm4_game_hooks.cpp), so a missing or stale game code gets
        # FM4ever's own message rather than the system loader's stop before any of our code, as delay-load does on
        # Windows. The exe still relinks after it, so a development build's pair stays together.
        set(_fm4_game_link ${CMAKE_CURRENT_BINARY_DIR}/fm4_game.so)
        if(FM4_LINUX_SLOTS_ONLY)
            set(_fm4_game_link)  # no fm4_game.so in this tree
        endif()
        target_link_libraries(fm4 PRIVATE ${CMAKE_DL_LIBS})
    endif()
    target_link_libraries(fm4 PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_STATIC_LIBRARY_PREFIX}fm4_game_hooks${CMAKE_STATIC_LIBRARY_SUFFIX})
    set_property(TARGET fm4 APPEND PROPERTY LINK_DEPENDS
        ${_fm4_game_link}
        ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_STATIC_LIBRARY_PREFIX}fm4_game_hooks${CMAKE_STATIC_LIBRARY_SUFFIX})
    target_compile_definitions(fm4 PRIVATE FM4_GAME_DLL=1)
    if(WIN32)
        # Delay-loaded, so a DLL that is missing or lacks a name
        # the exe needs gets FM4ever's own message (src/app/game_code_message.cpp) rather than Windows' "Entry Point
        # Not Found". hook_slots.py's Connect() resolves every name before main().
        target_link_options(fm4 PRIVATE LINKER:/DELAYLOAD:fm4_game.dll)
        target_link_libraries(fm4 PRIVATE delayimp)
    endif()
endif()
# The SDK stages its DLLs with POST_BUILD copies, which only run when FM4ever.exe relinks; the GPU
# plugin is loaded at run time, so an SDK change inside it alone would leave a stale copy next to
# FM4ever.exe. Copy the SDK's DLLs on every build (copy_if_different is a no-op when up to date).
# Their PDBs go along where the SDK's install has them (SDK patch 83), so the thread profiler
# (DbgHelp looks next to each DLL) names the SDK's functions. Looked for when this
# file is configured: an SDK installed with PDBs later needs a reconfigure to pick them up.
# The runtime beside the exe (it is one of the exe's imports), the GPU plugin in bin\.
foreach(_fm4_sdk_target rex::runtime rex::gpu-xenos)
    string(MAKE_C_IDENTIFIER ${_fm4_sdk_target} _fm4_sdk_id)
    set(_fm4_sdk_pdb_${_fm4_sdk_id})
    get_target_property(_fm4_sdk_dll ${_fm4_sdk_target} IMPORTED_LOCATION_RELEASE)
    if(_fm4_sdk_dll)
        string(REGEX REPLACE "\\.dll$" ".pdb" _fm4_sdk_pdb "${_fm4_sdk_dll}")
        if(EXISTS "${_fm4_sdk_pdb}")
            set(_fm4_sdk_pdb_${_fm4_sdk_id} "${_fm4_sdk_pdb}")
        endif()
    endif()
endforeach()
add_custom_target(fm4_sdk_dlls ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:rex::runtime> ${_fm4_sdk_pdb_rex__runtime} $<TARGET_FILE_DIR:fm4>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:rex::gpu-xenos> ${_fm4_sdk_pdb_rex__gpu_xenos} ${FM4_BIN_DIR}
    VERBATIM)
add_dependencies(fm4_sdk_dlls fm4)

# FSR's DLLs (AMD FidelityFX SDK, MIT, the upscaler and frame generation), loaded at
# run time from bin\.
set(FM4_FFX_BIN ${CMAKE_CURRENT_SOURCE_DIR}/../Tools/fidelityfx/Kits/FidelityFX/signedbin)
if(WIN32 AND EXISTS ${FM4_FFX_BIN}/amd_fidelityfx_loader_dx12.dll)
    add_custom_target(fm4_ffx_dlls ALL
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${FM4_FFX_BIN}/amd_fidelityfx_loader_dx12.dll
            ${FM4_FFX_BIN}/amd_fidelityfx_upscaler_dx12.dll
            ${FM4_FFX_BIN}/amd_fidelityfx_framegeneration_dx12.dll ${FM4_BIN_DIR}
        VERBATIM)
    add_dependencies(fm4_ffx_dlls fm4)
endif()
# DLSS's model, nvngx_dlss.dll, is not copied next to the exe any more: FM4ever ships
# none, the player brings their own (the data root's dlss\, FM4ever Setup's DLSS line). Only NGX's
# headers and static library from Tools\dlss are built in (renderer\CMakeLists.txt).
# NVIDIA Streamline's MIT parts built from source (scripts\build\Build-Streamline.ps1
# into out\sl\bin): the interposer and the common, Reflex and latency-marker plugins, loaded at run
# time from bin\ on NVIDIA GPUs (gpu\streamline.cpp). The frame-generation plugin and
# model are the player's own, in the data root's dlss\ (FM4ever Setup's DLSS line).
set(FM4_SL_BIN ${CMAKE_CURRENT_SOURCE_DIR}/../out/sl/bin)
if(WIN32 AND EXISTS ${FM4_SL_BIN}/sl.interposer.dll)
    add_custom_target(fm4_streamline_dlls ALL
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${FM4_SL_BIN}/sl.interposer.dll ${FM4_SL_BIN}/sl.common.dll
            ${FM4_SL_BIN}/sl.reflex.dll ${FM4_SL_BIN}/sl.pcl.dll ${FM4_BIN_DIR}
        VERBATIM)
    add_dependencies(fm4_streamline_dlls fm4)
endif()

# The third-party notices next to FM4ever.exe, so that any copy of
# the build folder carries them. A development tool writes the file from the components'
# own licence files; its --check says when an SDK update has made it stale. The folder is named
# directly (FM4ever.exe's, as the exe sets no output directory of its own), not through
# $<TARGET_FILE_DIR:fm4>, which would make the copy wait for the exe to link.
add_custom_target(fm4_notices ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/../THIRD-PARTY-NOTICES.txt ${CMAKE_CURRENT_BINARY_DIR}
    VERBATIM)

# The pipeline key list in bin\, where FM4ever.exe reads it:
# shader hashes and pipeline state merged from many sessions,
# no game data. Named directly, as the notices are.
add_custom_target(fm4_pipeline_keys ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/shipped/pipeline-keys.fm4pkey ${FM4_BIN_DIR}
    VERBATIM)

include(paint_names.cmake)  # the paint-name table in bin\ and its unit test: a file of its own, see there

# The setup app: FM4ever-Setup.exe next to FM4ever.exe, its own targets.
if(WIN32)  # not in the Linux build yet (the Linux setup)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../setup ${CMAKE_CURRENT_BINARY_DIR}/setup)
endif()

target_link_libraries(fm4 PRIVATE fm4_renderer)
target_link_libraries(fm4 PRIVATE fm4_miniz)  # the race-time database blocks' deflate (src/game/block_deflate_core.cpp)
target_link_libraries(fm4 PRIVATE rex::xxhash)  # the shaders' hashes (src/gpu/shader_loads.cpp)
target_link_libraries(fm4 PRIVATE fm4_renderer_live)  # Shadow mode (fm4_renderer_shadow)
if(FM4_RENDERER_LIVE_VULKAN)
    # The SDK's Vulkan provider (gpu\shadow_capture.cpp) includes RenderDoc's header.
    get_filename_component(_fm4_sdk_headers ${rexglue_DIR}/../../../include ABSOLUTE)
    target_include_directories(fm4 SYSTEM PRIVATE ${_fm4_sdk_headers}/renderdoc)
elseif(NOT WIN32)
    message(FATAL_ERROR "The Linux build needs FM4_RENDERER_LIVE_VULKAN (its native renderer is Vulkan's)")
endif()

if(WIN32)
    if(FM4EVER_DEV_TOOLS)
        target_link_libraries(fm4 PRIVATE dbghelp)  # MiniDumpWriteDump (src/app/crash_handler.cpp)
    endif()
    target_link_libraries(fm4 PRIVATE windowscodecs ole32)  # WIC PNG encoder (src/gpu/screenshot.cpp)
    target_link_libraries(fm4 PRIVATE shcore)  # GetDpiForMonitor (src/app/window_place.cpp)
    target_link_libraries(fm4 PRIVATE winmm)  # PlaySound (src/app/achievement_toast.cpp)
    target_link_libraries(fm4 PRIVATE dwmapi)  # DWMWA_CLOAKED (src/gpu/vrr_status.cpp)
    # DXGI adapters, Windows' version (src/app/system_info.cpp)
    target_link_libraries(fm4 PRIVATE dxgi advapi32)
    target_link_libraries(fm4 PRIVATE pdh)  # GPU performance counters (src/app/system_load.cpp)
    # The version check's HTTPS: loaded when it is first needed, so a PC where it can't be only has no check.
    target_link_libraries(fm4 PRIVATE winhttp delayimp)
    target_link_options(fm4 PRIVATE LINKER:/DELAYLOAD:winhttp.dll)
endif()
