// Per-section object counters (development build only).
// fm4_debug_pvs_counts turns them on; see pvs_counts.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::pvs_counts {

#if FM4EVER_DEV_TOOLS
bool On();
// Around the track's per-frame visibility, sub_822D85A0 (game\guest_memory.cpp's hook, game thread):
// Before with the call's registers (track r3, time budget f1), After once it has returned.
void Before(const PPCContext& ctx, const uint8_t* base);
void After(const uint8_t* base, uint32_t track);
#else
constexpr bool On() { return false; }
inline void Before(const PPCContext&, const uint8_t*) {}
inline void After(const uint8_t*, uint32_t) {}
#endif

}  // namespace fm4::pvs_counts
