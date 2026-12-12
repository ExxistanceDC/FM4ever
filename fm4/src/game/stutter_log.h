// The log's [stutter] line (GitHub issue 50): in every build, the player's too, a line for a clearly late
// frame with what was going on in it, so a tester's log names the cause of a stutter. The development build's
// [hitch] / [loop-slow] / [load] lines are not in the player build; this one is, trimmed to what names a cause:
//
//   [stutter] frame 84600: 36.4 ms (typical 16.7); likely cause: the game thread (blocked); game thread worked
//     31.2 ms (CPU 2.1) of a 33.0 ms iteration; render thread 1.4 ms (CPU 1.2); GPU thread CPU 8.0 ms (typical
//     7.9), GPU wait 0.0 ms; pipelines 0 built, 0 waits; CPU reads of GPU results 0 (0.00 ms); textures 2 new
//     (0.3 ms); slow file opens 1 (longest 28.1 ms); song changes 1; collision sounds 6, damage updates 2, parts
//     detached 1; profile save writes 0, achievement steps 0; system CPU 31 % (FM4ever 12 %)
//
// Which frames (game\stutter_log_math.h): over 1.75 x the median of the last 60 and over 28 ms while the game ran at
// 50 fps or more; at most one line every 2 s and 100 a session. And beside it:
//   [slow open]  a file open that took 10 ms or more: the guest path, the time, the host open's part;
//   [music]      each race / menu song opened, with the time the open took (a song change);
//   [slow screen] a second (or a longer frozen stretch) whose frame rate was well under the expected
//                one (game\stutter_log_math.h SlowScreen): the scene, the rate, and the window's sums - the game
//                thread's work against its wall time, the render thread, the GPU thread and its wait, and the
//                counts (file opens, profile saves, pipelines, CPU reads of GPU results, textures, songs):
//
//   [slow screen] scene CF (world mode 3) for 6.2 s: 4.0 fps over 1.00 s (expected 60; 4 frames, longest 251.3 ms);
//     likely: the game thread (busy); game thread 4 iterations, worked 912.4 ms (CPU 901.0), longest iteration
//     250.1 ms; render thread 4 frames, 30.2 ms (CPU 22.1); GPU thread CPU 31.0 ms, GPU 40.3 ms, GPU wait 0.4 ms;
//     file opens 0 (slow 0); profile saves 0, save writes 0; pipelines 0 built, 0 waits; CPU reads of GPU results 0
//     (0.00 ms); textures 0 new (0.0 ms); song changes 0; system CPU 12 % (FM4ever 9 %)
//
// Cost: atomic counters on the paths they count (a song open, a collision sound, a damage update, a part detach, a
// profile write, an achievement step, a file open), two clock reads a game loop iteration and a render-thread frame,
// and on the GPU command thread a median of 60 numbers when a frame is over 28 ms and once a second. Nothing here
// waits or changes the game's timing; at a normal frame rate [slow screen] logs nothing.
#pragma once

#include <cstdint>

namespace rex::filesystem {
class VirtualFileSystem;
}

namespace fm4::stutter {

// Once, before the guest runs: the file-open observer ([slow open], the counts).
void Install(rex::filesystem::VirtualFileSystem* vfs);

// The GPU command thread, at every swap (ShadowRenderer::Options::on_frame_stats): the frame that ended.
struct Frame {
  uint64_t frame = 0;
  double wall_ms = 0, cpu_ms = 0;
  double gpu_wait_ms = 0;
  double pipelines_built = 0, pipeline_waits = 0;
  double readback_waits = 0, touch_waits = 0, touch_wait_ms = 0;
  double textures_new = 0, texture_create_ms = 0;
  double gpu_ms = 0;  // the GPU's time for the frame (as far as measured)
};
void OnFrame(const Frame& f);

// The game thread, at the end of each game loop iteration: the iteration's wall time (end to end), the part that
// was its work (the rest waited for the vblank or the pacing), and the work's CPU time.
void NoteGameIteration(double iteration_ms, double worked_ms, double cpu_ms);
// The game thread, as an iteration's work starts (the development build's forced late frame,
// fm4_debug_force_stutter_ms; nothing in the player build).
void GameWorkStarted();
// The guest render thread, at the end of each frame it executed: its wall and CPU time, and its waits in it
// (game\render_wait.h: the swap's wait for the previous frame, D3D's other fence waits, the other polls).
void NoteRenderFrame(double wall_ms, double cpu_ms, double swap_ms = 0.0, double fence_ms = 0.0, double poll_ms = 0.0);
// A profile file write (the game's save streams), an achievement step of FM4ever's own.
void NoteSaveWrite();
void NoteAchievementStep();
// A profile save ended (game\save_timing.cpp), its total time: counted for the [slow screen] line.
void NoteProfileSave(double total_ms);
// The UI went to a scene (the go-to-scene hook, game\title_skip.cpp's OnScene): the [slow screen] line's scene.
void NoteScene(uint32_t scene);
// The scene NoteScene last heard of (0xFFFFFFFF: none yet); any thread (game\frame_probe.cpp's sampler start).
uint32_t CurrentScene();
// Whether this is the game thread (the thread whose loop iterations NoteGameIteration hears of).
bool OnGameThread();
// A present of a frame (the Direct3D 12 present hook, gpu\framegen.cpp): how long the present path held
// it before the call (the phase lock's wait) and how long the call took. A frame the display showed a refresh or
// more late (frame statistics): whether its Present() had been called on time.
void NotePresent(double hold_ms, double call_ms);
void NoteLateFlip(bool on_time_call);

}  // namespace fm4::stutter
