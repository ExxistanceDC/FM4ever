// The log's [load] line: every 10 seconds, the whole PC's CPU and GPU use and the GPU memory in use, each
// with FM4ever's own share beside it, so a tester's log shows whether other programs (a browser, a virus scan, a
// download) were taking the PC while the game ran. Totals only: never another program's name or details (testers
// post logs publicly).
//
//   [load] system CPU 85 % (FM4ever 40 %), GPU 97 % (FM4ever 90 %), GPU memory 9.1 of 12.0 GB (FM4ever 2.0),
//          shared 0.4 GB (FM4ever 0.1)
//
// CPU: percent of every logical processor together, as Task Manager counts it (Windows: GetSystemTimes and
// GetProcessTimes; Linux: /proc/stat and /proc/self/stat). GPU, the adapter FM4ever draws on, use over the 10 s as
// Task Manager counts it (the busiest engine): Windows' GPU performance counters (PDH "GPU Engine", "GPU Adapter
// Memory", "GPU Process Memory"; the card's size from DXGI). Linux: amdgpu's sysfs (gpu_busy_percent sampled each
// second, mem_info_vram_used / _total, mem_info_gtt_used) for the whole GPU and FM4ever's DRM fdinfo (its engines'
// busy time, its VRAM and GTT) for its own. What a system doesn't report is left out, said once in the log.
//
// A background thread of its own, waking each second, reads nothing while the log doesn't take info lines (DIAGNOSTIC
// LOG OFF / ERRORS ONLY in the end-user build) and starts a fresh 10 s window when it is turned up to FULL. Its cost
// is off every game thread: about half a second once for Windows' counters, then well under a millisecond a read.
#pragma once

namespace fm4::system_load {

// Once, from ReXApp::OnPostSetup (the GPU device exists by then): starts the thread.
void Start();

// The whole PC's and FM4ever's CPU use over the last second (read each second by the same thread, the
// [stutter] line); false while unknown (the log takes no info lines, or the first second).
bool LastSecondCpu(double* system_percent, double* process_percent);

}  // namespace fm4::system_load
