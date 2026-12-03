// The game's render thread sleeps while it waits instead of spinning.
// Both of its waits keep their own tests: a hook only puts the thread to
// sleep between two of them until something they read may have changed.
//
// - A pass of the render loop (sub_822DADD8) that finds no frame queued (its AcquireFrame comes
//   back empty, or the idle path's Sleep(0)) is followed at once by the next; after such a pass the
//   hooks sleep until the game thread queues a frame or posts the render thread a request
//   (render_wait.cpp lists the writers), then the next pass runs as before.
// - D3D's wait for the GPU calls a polling turn (sub_826EDE50) between its tests of a fence or
//   counter the GPU side writes; before a turn the hook sleeps until the SDK's command processor
//   or the guest's GPU interrupt callback writes guest memory again (rex/graphics/gpu_writes.h).
//
// fm4_debug_render_spin = spin (development build) keeps the original spinning for A/B runs.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::game::render_wait {

// The render loop's pass starts (sub_822DADD8's entry; r3 = the render thread object) and ends
// (after it returns: sleeps when its AcquireFrame found nothing queued).
void PassStart(uint32_t render_thread);
void PassEnd(uint8_t* base);

// D3D's wait for the GPU starts (sub_822B06B8's entry, before its first test; `caller` = its
// return address) and ends.
void GpuWaitStart(uint32_t caller);
void GpuWaitEnd();

// Around a turn of the GPU wait's poll (sub_826EDE50; its caller has just tested and failed).
void BeforeGpuTurn(PPCContext& ctx, uint8_t* base);
void AfterGpuTurn();

}  // namespace fm4::game::render_wait
