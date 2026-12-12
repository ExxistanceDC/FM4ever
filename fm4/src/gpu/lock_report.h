// Where the game's threads wait (development build, Windows): with
// fm4_debug_wait_report = <frames> in the config, every that many frames the log gets
//   [waits]       the SDK's global critical region: the game thread's waits for it (their length by
//                 bucket, how often other threads got in first) by the holder it found - thread,
//                 what it was doing (guest code, a write fault, host code) and the function it took the
//                 region in - then the other threads' waits and the longest holders;
//   [faults]      the access faults on watched pages (the GPU's write watches): per thread and
//                 faulting guest function, their number and time in the handler;
//   [lzx-stats]   the game's LZX decoder: per thread the calls, bytes in and out, decode and scan time
//                 (game\lzx_stats.h).
// Functions are named from the PDBs (the game code's from bin\fm4_game.pdb, gpu\thread_profiler.h).
// Turns the lines into tables. Off (0, the default) the SDK counts
// nothing: its lock and fault handler run as without it.
#pragma once

namespace rex::system {
class IGraphicsSystem;
}

namespace fm4::gpu::lock_report {

// At start-up (gpu\shadow_capture.cpp): switches the counters on when fm4_debug_wait_report is set.
void Install(rex::system::IGraphicsSystem* graphics);
// The game is closing: the window so far, written at once (gpu\thread_profiler.h FinishReportsAtClose).
void Finish();

}  // namespace fm4::gpu::lock_report
