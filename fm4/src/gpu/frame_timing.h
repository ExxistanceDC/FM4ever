// Frame timing: the game's frame rate, measured at its swaps on the GPU command processor thread,
// and the host's present rate (the presenter's presents: what RTSS counts, twice the game's on a
// 120 Hz display while the presenter repaints at the display's rate). It feeds the [fps] log lines
// (fm4_fps_report_seconds) and the performance overlay (fm4_perf_overlay, PC DISPLAY row 7).
// Measurement only: nothing here changes the game's timing. The game's present interval is
// gpu\render_rate.h's (included for GamePresentInterval).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "gpu/render_rate.h"

namespace rex::system {
class IGraphicsSystem;
}

namespace fm4::gpu {

// Registers the measurement with the graphics system. Call before the native renderer is
// registered: observers see a swap in that order, so a frame is counted before the renderer asks
// for the overlay of the frame it ends.
void InstallFrameTiming(rex::system::IGraphicsSystem* graphics);

// The performance overlay's lines for the frame being swapped - the game's frame rate
// and average frame time over the last second and its 1% low over the last 10 s (frame_stats.h,
// as RUN BENCHMARK counts it); then the GPU time and the command processor thread's CPU time a
// frame, the render resolution and upscaler ("{RENDER}", which the renderer fills in), the cap the
// game runs to, VSync as applied now and the display's VRR state where the driver reports it -
// or false while
// fm4_perf_overlay is off (GPU command processor thread). The numbers change twice a second.
bool PerfOverlayLines(std::vector<std::string>* lines);

// GPU command processor thread, at every swap while the native renderer runs: what the frame that
// ended cost it (the GPU's time and the thread's CPU time, ms), for the overlay.
void NotePerfOverlayFrameCost(double gpu_ms, double cpu_ms);

// The game's frame rate over the last second of swaps (0 while unknown); any thread.
double GameFrameRate();

// GPU thread: the game's simulation steps (vblanks, 1/59.94 s each) between the frame it executes
// and the frame shown before it - 2 at a steady 30 fps, 3 or 4 when the game's render thread skipped
// frames to keep up; 0 while unknown. Ask during the frame (before its swap is over).
uint32_t GameFrameSteps();

// GPU thread: the game step (the game thread's frame index, *(queue+0x38)+8 as the render thread
// executes it) of the frame it executes - the frame's identity for frame generation and the latency
// markers (gpu\framegen.cpp); 0 while unknown. Ask during the frame.
uint32_t GameStepOfGpuFrame();

}  // namespace fm4::gpu
