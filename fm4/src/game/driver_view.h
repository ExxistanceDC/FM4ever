// The driver view: a second state of the cockpit view on the camera button, without the steering wheel and the driver's
// hands and with the eye closer to the gauges, for the cars of driver_view_table.inc (game\driver_view.cpp).
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::driver_view {

// Game thread, from the per-view camera sync's in-cockpit flag (game\photo_camera.cpp): the flag to pass on for the view
// of `camera`, 2 for the driver view (every reader of the flag tests it for zero only).
uint32_t CockpitFlag(const uint8_t* base, uint32_t camera, uint32_t flag);

// Render thread, round a car's playback into one view (game\car_shadow.cpp).
class Playback {
 public:
  Playback(uint8_t* base, uint32_t presentation, uint32_t view);
  ~Playback();
  Playback(const Playback&) = delete;
  Playback& operator=(const Playback&) = delete;
};
// Inside it, before the game's own playback (r3 the presentation, r5 the view): the steering column's pieces out of the
// car's dash for a driver view, and back in for any other.
void ColumnBeforePlayback(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::driver_view
