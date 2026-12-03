// Diagnostic (fm4_renderer_trace_cpu_reads): which resolve output the game's CPU code reads.
//
// With the native renderer authoritative, every resolve's bytes are written back into guest
// memory (delayed by a frame for destinations resolved every frame). Nothing says which of them
// the CPU uses: after each write-back the destination's pages are made inaccessible in the three
// guest views of physical memory (0xA0000000, 0xC0000000, 0xE0000000; the renderer itself writes
// through the separate physical view), and the first touch of each page is recorded - guest
// thread, guest link register, host code address - before access is restored. The summary goes
// to the log at report intervals.
#pragma once

#include <cstdint>

namespace rex::memory {
class Memory;
}

namespace fm4::gpu {

class CpuReadTrace {
 public:
  // Installs the exception handler; lives until the process ends.
  static CpuReadTrace* Install(rex::memory::Memory* memory);

  // Command processor thread: a resolve's bytes went into guest memory.
  void OnWriteback(uint32_t address, uint32_t length, uint64_t frame, bool delayed);
  // Command processor thread, at every swap: logs new readers, and a summary every 600 frames.
  void OnSwap(uint64_t frame);

 private:
  explicit CpuReadTrace(rex::memory::Memory* memory) : memory_(memory) {}
  rex::memory::Memory* memory_;
};

}  // namespace fm4::gpu
