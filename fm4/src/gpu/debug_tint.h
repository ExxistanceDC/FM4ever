// Debug tint (the development build only): fm4_debug_tint_shaders lists shader microcode
// hashes whose draws the native renderer draws tinted magenta, to find which draw made a pixel. The
// setting is read twice a second, so the F4 settings overlay can change it while the game runs.
// Offline, fpk render takes the same list as FPK_TINT_SHADERS.
#pragma once

#if FM4EVER_DEV_TOOLS
namespace fm4::debug_tint {

// Starts following the setting (once; a thread of its own).
void Start();

}  // namespace fm4::debug_tint
#endif
