// The game loop's own rate. FM4's game thread runs
// one iteration a vblank (60 a second): its main loop sub_822F74A0 waits on the vblank event unless
// the options' `unlockframerate` is set, and passes the measured time as dt to everything it updates.
// PC DISPLAY > FRAME RATE 120 / UNLIMITED (fm4_frame_rate) skips that wait in the menus and races
// and paces the loop with its own timer instead (UNLIMITED: the display's rate with VSYNC ON, else
// the render thread's pace), with a dt measured to the microsecond; replays stay at 60, and photo
// mode and a race's loading screen on the vblank. The vblank itself is never changed ("guest timing is sacred").
//
// Also the probes that measure what an iteration costs (fm4_debug_loop_cost_seconds): the main
// loop's work and its thread's CPU time, the render thread's frames and CPU time.
#pragma once

#include <cstdint>

namespace fm4::game {

// Whether the game loop runs faster than the vblank now (paced by FM4ever). Any thread.
bool GameLoopAboveVblank();
// Whether the game loop is paced by the display's refreshes now instead of the guest vblank (VSYNC ON at a
// whole fraction of the refresh; gpu\framegen.h GetLoopCadence). Any thread.
bool GameLoopDisplayPaced();
// The game loop's iterations so far (one a game frame, counted as each ends). Any thread.
uint64_t GameLoopIterations();
// The game thread's host thread id (the thread that runs the main loop; 0 before its first
// iteration ends). Any thread.
uint32_t GameLoopThreadId();
// Whether the main loop's session is loading now (its loaded flag not yet set: from the load's
// start to the hand-over, its loading screen up all along). Any thread.
bool SessionLoading();

// The frame rate the game is held to now (the performance overlay's CAP): the vblank's
// 60 or, while the render thread draws every other frame, 30; the pacing timer's rate (120, or the
// display's refresh with UNLIMITED and VSYNC ON); 0 = none (UNLIMITED with VSYNC OFF, the
// benchmark's run). Any thread.
int GameLoopCapFps();
// The same as a frame period in ms (the pacing timer's exact one; the vblank's 16.7 or 33.3); 0 = none.
// Any thread.
double GameLoopFramePeriodMs();

// The render thread's frame execution (sub_822E50F8; gpu\frame_timing.cpp's hook): around each
// call - the render queue (r3) and the game frame's index it executes (*(queue+0x38)+8; 0 none) -
// and whether the frame was drawn (swapped) or skipped. The probes, UNLIMITED's backpressure, and
// FM4PresentInterval's one immediate present a game frame.
void RenderExecuteBegin(uint32_t queue, uint32_t index);
void RenderExecuteEnd(bool drawn);

// The menus' 3D camera (sub_824BBF20's parameter block; game\aspect.cpp's hook, render thread):
// with fm4_debug_loop_camera_log its shots are logged - how long each lasted and how fast the
// camera moved - the clock that shows whether the scene runs at the same speed at 60 and 120.
void NoteMenuCamera(const uint8_t* base, uint32_t params);

// A scripted press (app\scripted_input.cpp) at its script time: with fm4_debug_burst, screenshots
// follow at fixed times after it - a UI animation's frames at 60 and 120 compared side by side.
void OnScriptedPress(double at_seconds);

// Game thread, from the per-view camera sync's hook (game\photo_camera.cpp, sub_822CA758; r3 = the
// view's record): with fm4_debug_loop_race_log, the main view's eye and speed ten times a second.
void NoteRaceCamera(const uint8_t* base, uint32_t view);

// Render thread, from CCarPresentation::SetTireTransform's hook (game\debug_camera.cpp,
// sub_822E4DC8): with fm4_debug_loop_race_log, every car's position five times a second in a race.
void NoteCarTransform(const uint8_t* base, uint32_t presentation, uint32_t wheel);

}  // namespace fm4::game
