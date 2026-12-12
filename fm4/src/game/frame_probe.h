// Per-frame timing of the game's own threads (development build only,
// FM4EVER_DEV_TOOLS): where a slow frame's time went on the guest side,
// beside the command thread's per-frame pass CSV (FM4_DEBUG_GPU_PASS_CSV).
//
// FM4_DEBUG_GAME_FRAME_CSV=<file>: one row per frame the GPU thread swaps, its `frame` the pass
// CSV's - the render frame it executed (the game's render thread, XThreadF16C: the time between its
// frame executions with the loop iterations that found no frame, its waits for the GPU and its own
// work; the execution's wall, CPU and waits) and the game thread's loop iteration that fed it
// (XThread97B0: its work, CPU and the wait before it, which is FM4LoopPace's pacing). Times are QPC
// milliseconds, the clock of the stack samples below.
//
// FM4_DEBUG_SLOW_SAMPLES=<file>[@<seconds>,<duration>]: the host call stacks of the game thread,
// the render thread and the GPU thread, each about once a millisecond, with their QPC times, for
// a development script to sum up inside the slow frames only - while RUN BENCHMARK measures,
// from <seconds> after the first frame for <duration> seconds; <file>@scene:<hex
// id>,<duration> starts as the UI goes to that scene (scene:CF, the race's results).
//
// The hooks the probe needs (the render loop's iteration sub_822DADD8, D3D's wait for the GPU
// sub_822B06B8 and its spin sub_826EDE50) are in both builds (the hook set is one); in the end-user
// build they call the original and render_wait.h's sleeps.
#pragma once

#include <cstdint>
#include <string>

namespace fm4::game::probe {

// Game thread, FM4LoopPace: an iteration of the main loop ended at `end`; its work started at
// `work_start` after the previous one ended at `previous_end` (QPC ticks; 0 unknown) and took
// `cpu_ms` of the thread's CPU.
void GameIteration(int64_t previous_end, int64_t work_start, int64_t end, double cpu_ms);

// Render thread, around its frame execution (sub_822E50F8): the render frame it builds (its swaps
// so far) and whether the execution swapped.
void ExecuteBegin(uint32_t render_frame);
void ExecuteEnd(bool drawn);

// Render thread, FM4PresentInterval inside a frame execution: the present interval the frame's
// Present hands to D3D (1 = the vblank, 0x80000000 = immediate) and whether the hook kept 1 only
// because the game loop had not counted another iteration yet.
void Present(uint32_t interval, bool kept_for_iteration);

// GPU command thread, at the end of each frame the native renderer counted (its frame number, the
// pass CSV's): writes the rows of the frames whose render frame is complete.
void GpuFrame(uint64_t frame);

// A logging test build (FM4EVER_LOGGING_BUILD), once at start-up before the game's
// threads run: the CSV above as <base>-game.csv without the variable, and on Linux the Steam Deck's
// own clocks and power ten times a second as <base>-clocks.csv (the APU's gpu_metrics table, read
// only; its qpc_ms is the CSV's clock, its unix_ms the log's).
void LogTo(const std::string& base);

// The step probe, for a measuring session by hand: with fm4_debug_step_probe on, at
// start-up (before the game's threads run) the CSV above as <base>-game.csv, and at each F9
// (ProfileStarted, with the all-thread profile's length) the stack samples above as
// <base>-samples-<n>.txt for that long. Reads them with the log.
void InstallStepProbe(const std::string& base);
void ProfileStarted(double seconds);

}  // namespace fm4::game::probe
