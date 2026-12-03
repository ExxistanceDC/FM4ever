// Whether the display the game shows on is refreshing with variable refresh rate (G-SYNC) right
// now, for the performance overlay and the present path (framegen.cpp takes its no-wait path only
// with VRR on). Windows has no general query for it; NVIDIA's driver reports it per display (NVAPI,
// loaded at run time from the driver). Other GPUs, and Linux, report kUnknown and the overlay leaves
// the field out.
#pragma once

namespace fm4::gpu {

enum class VrrState {
  kUnknown,      // no driver query (not NVIDIA, or NVAPI failed)
  kUnsupported,  // the display can't do VRR (or it is off in the driver)
  kOff,          // it can, but isn't refreshing with VRR now
  kOn,           // it is
};

// The latest state, polled twice a second on a thread of its own while callers keep asking (any
// thread; cheap). The first calls return kUnknown until the first poll.
VrrState CurrentVrrState();

}  // namespace fm4::gpu
