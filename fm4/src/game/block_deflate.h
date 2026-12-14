// The race-time database blocks deflated natively (GitHub issue 49; -13).
// A base-port fix, on in every build; fm4_native_block_deflate = false (hidden) gives the game's own deflate back.
//
// While a race is loaded FM4 keeps its database (the profile's tables in it) as 128 KB deflated blocks with four of
// them unpacked; a statement that needs another block first deflates a written one again (sub_828543D0 ->
// sub_828542C0). The game's deflate takes 48-196 ms a block, so with a big garage every statement after a race paid
// for one to five of them: several seconds after CONTINUE. Those blocks never leave memory and only the game's
// inflater reads them back, so they are deflated here natively (block_deflate_core.h: miniz, a 32 KB window as the
// game's inflater keeps, every stream inflated again and compared before it is used; any doubt: the game's deflate).
//
// Only the blocks: the deflate (sub_82CA7DB8) has one caller, CCompressionStream's write sub_8296A070, and the native
// path is taken only when that write was called from sub_828542C0 (the return address 0x82854384 in its frame), the
// function that packs a database block; the save's chunks are written through sub_828582E8's stream and keep the
// game's deflate and bytes. The game's clock is not touched: only how long the work takes changes.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::block_deflate {

// game\save_timing.cpp's hook of sub_82CA7DB8, before the original: true when this call was a database block and was
// deflated natively (its result, 1, in r3; the length written where the game's would be), else false and the
// original runs.
bool Deflate(PPCContext& ctx, uint8_t* base);

// The go-to-scene hook: one line with the blocks packed since the last one, when there were any.
void LogSummary();

// Seconds since a race load last put the database into compressed mode with a budget (the sub_8285BC38 hook); -1
// before the first. For the development test fm4_debug_race_save_test (game\garage.cpp).
double SecondsSinceRaceBudget();

}  // namespace fm4::block_deflate
