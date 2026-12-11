// Track textures whose load failed for lack of room are asked for again (base port); see
// stream_retry.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::stream_retry {

// Every sub_822B1850 allocation (tag, size, address or 0); a streamingGPU failure inside a resource load is kept.
void OnAlloc(uint32_t tag, uint32_t size, uint32_t result);
// Test aid (development build): the running load counts as one that found no room.
void NoteNoRoom(uint32_t size);
// A track's texture slots were made: nothing of the previous track is retried.
void Clear();
// After the track's per-frame visibility (sub_822D85A0), on the game thread: asks again for what is due.
void Update(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::stream_retry
