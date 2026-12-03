// Small helpers for diagnosing guest code from hooks.
#pragma once

#include <cstdint>
#include <string>

#include <rex/ppc/context.h>

namespace fm4 {

// Guest return addresses, innermost first: ctx.lr (the hook's caller), then the saved LR of each
// frame on the back chain. Xenon frames store the back chain at 0(r1) and the caller's LR at
// back_chain - 8 (`mflr r12; stw r12, -8(r1)` before `stwu r1, -N(r1)`).
std::string GuestCallStack(const PPCContext& ctx, const uint8_t* base, int max_frames = 8);

// Whether `bytes` (at most a page) at a guest address are mapped and readable (Windows; elsewhere
// always true).
bool GuestReadable(const uint8_t* base, uint32_t address, uint32_t bytes = 4);

// Reads a NUL-terminated guest string (clamped to max_len).
std::string GuestString(const uint8_t* base, uint32_t address, size_t max_len = 260);

}  // namespace fm4
