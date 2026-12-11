// Track texture streaming log (development build only).
// fm4_debug_track_streaming turns it on; see stream_log.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::stream_log {

#if FM4EVER_DEV_TOOLS
// The track's texture slots and stream objects are made (sub_8292F918).
void OnTrackLoad(const uint8_t* base, uint32_t track);
// After the track's per-frame visibility (sub_822D85A0), on the game thread.
void OnVisibility(const uint8_t* base, uint32_t track);
// Around a track texture file load: sub_82868370 (.bix, block at texture+0) or sub_828684F0 (.bin, block
// at texture+4).
void OnLoadBegin(const uint8_t* base, uint32_t texture, uint32_t path, bool whole_file, const PPCContext& ctx);
void OnLoadEnd(const uint8_t* base, uint32_t result);
// Test aid (fm4_debug_track_streaming_fail): true when this load is to fail as if streamingGPU had no room
// (the caller then skips the loader and returns 0 with no block).
bool InjectFailure(const uint8_t* base, uint32_t path);
// Every sub_822B1850 allocation (tag, size, address or 0); only one made inside a load above is kept.
void OnAlloc(uint32_t tag, uint32_t size, uint32_t result);
#else
inline void OnTrackLoad(const uint8_t*, uint32_t) {}
inline void OnVisibility(const uint8_t*, uint32_t) {}
inline void OnLoadBegin(const uint8_t*, uint32_t, uint32_t, bool, const PPCContext&) {}
inline void OnLoadEnd(const uint8_t*, uint32_t) {}
inline bool InjectFailure(const uint8_t*, uint32_t) { return false; }
inline void OnAlloc(uint32_t, uint32_t, uint32_t) {}
#endif

}  // namespace fm4::stream_log
