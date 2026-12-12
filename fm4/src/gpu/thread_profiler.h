// StartProcessProfile (below): the same for every thread of the process, started by a key (F9).
//
// ThreadProfiler: a sampling profiler for the GPU command processor thread (where the SDK parses
// PM4, the backends draw and the observers - frame recorder, native renderer - run). From the
// swap of a chosen frame on, a thread of its own samples that thread's host call stack about once
// a millisecond (suspend, read the context, unwind with the modules' .pdata, resume) for a number
// of seconds, then logs the functions it was in most: self (innermost frame) and total (anywhere
// on the stack), symbolized with DbgHelp (the PDBs next to the modules). Focus functions (name
// substrings) get their time split by the functions they call directly.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <rex/system/interfaces/gpu_observer.h>

namespace fm4::gpu {

class ThreadProfiler : public rex::system::IGpuObserver {
 public:
  ThreadProfiler(uint64_t start_frame, double seconds, std::string focus);
  ~ThreadProfiler() override;
  void OnSwap(const rex::system::GpuSwapInfo& swap) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

// Every thread of the process, sampled the same way (one at a time, each about every 5 ms) for
// `seconds`; then the log gets each thread's CPU time over the window and the functions its samples
// were in - for a waiting thread, what it waits in. The threads using the most CPU come first, and
// the guest thread that swaps frames (VdSwap on its stack) is always listed. From any thread; a
// second call while sampling is ignored.
void StartProcessProfile(double seconds);

// The given threads (id, label), sampled the same way about once a millisecond each for `seconds`,
// every sample with its QPC time; then written to `path` for a development script
// (what the game's threads did inside the slow frames only, game\frame_probe.h). Lines
// "s,<QPC ms>,<label>,<function id>;<function id>;..." (innermost first), then
// "f,<function id>,<module!function>". From any thread; a second call while sampling is ignored.
void StartStackDump(std::string path, double seconds,
                    std::vector<std::pair<uint32_t, std::string>> threads);

// The game is closing (Fm4App::OnWindowCloseRequested): the wait counters' window so far
// (gpu\lock_report.h), and any profile or stack dump still sampling stops there and writes its report
// before the game quits (up to a minute). Development build; the Linux build has none of it.
void FinishReportsAtClose();

// For the development reports, any thread: the function at a code address
// ("module!function", the game code's from bin\fm4_game.pdb), the address as "module.dll+0xRVA", and
// a thread's name (its description; empty if it has none).
std::string CodeName(uint64_t address);
std::string CodeModuleOffset(uint64_t address);
std::string ThreadName(uint32_t thread_id);

}  // namespace fm4::gpu
