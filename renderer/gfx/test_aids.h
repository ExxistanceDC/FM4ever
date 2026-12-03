#pragma once
// The renderer's test aids read from the environment (FM4_DEBUG_*, FM4_VULKAN_*, FM4_D3D12_*,
// FPK_*, ...): read in the development build (FM4EVER_DEV_TOOLS=1) only. In the end-user build
// none is read - each acts as if unset - and their names are left out of the binary.
// renderer\CMakeLists.txt defines FM4EVER_DEV_TOOLS for every renderer target, as fm4\CMakeLists.txt
// does for the game.

#include <cstdlib>

#ifndef FM4EVER_DEV_TOOLS
#error "FM4EVER_DEV_TOOLS is not defined (renderer\\CMakeLists.txt sets it)"
#endif

// FM4_TEST_NOTE(" (FM4_DEBUG_X=1)"): a string literal naming a test aid in a message, joined to the
// literals beside it; empty in the end-user build.
#if FM4EVER_DEV_TOOLS
#define FM4_TEST_ENV(name) std::getenv(name)
#define FM4_TEST_NOTE(text) text
#else
#define FM4_TEST_ENV(name) (static_cast<void>(sizeof(name)), static_cast<const char*>(nullptr))
#define FM4_TEST_NOTE(text) ""
#endif
