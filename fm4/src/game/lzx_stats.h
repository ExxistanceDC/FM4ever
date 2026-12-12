// Development counters of the game's LZX decoder (game\lzx_guard.cpp's hook on XMemDecompressStream,
// sub_82C84CC8): per host thread the calls, the compressed bytes they
// consumed, the bytes they produced, the time in the game's decoder and the time of the save-text scan
// over its output. Off unless switched on (gpu\lock_report.cpp, fm4_debug_wait_report);
// the development build only (the end-user build has neither).
#pragma once

#include <cstdint>
#include <vector>

namespace fm4::lzx_stats {

struct ThreadStats {
  uint32_t thread = 0;  // host thread (system id)
  uint64_t calls = 0, bytes_in = 0, bytes_out = 0;
  uint64_t decode_ns = 0, scan_ns = 0;
};

void Enable();
// The counters since the previous call (or since they were switched on); they start again.
std::vector<ThreadStats> Take();

}  // namespace fm4::lzx_stats
