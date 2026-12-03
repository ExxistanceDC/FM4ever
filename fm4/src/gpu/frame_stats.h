// Frame-time figures shared by RUN BENCHMARK's results (game\benchmark.cpp) and the performance
// overlay (gpu\frame_timing.cpp), so both say the same thing by the same name.
#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <numeric>
#include <vector>

namespace fm4::gpu {

// The "x% low" (fraction 0.01 for 1%): the average frame rate of the slowest x% of the frames -
// their mean frame time, as frames a second; at least the one slowest frame. 0 with no frames.
inline double LowFps(std::vector<double> frame_ms, double fraction) {
  if (frame_ms.empty()) return 0.0;
  std::sort(frame_ms.begin(), frame_ms.end(), std::greater<>());
  const size_t k = std::max<size_t>(1, size_t(double(frame_ms.size()) * fraction));
  const double mean = std::accumulate(frame_ms.begin(), frame_ms.begin() + ptrdiff_t(k), 0.0) /
                      double(k);
  return mean > 0 ? 1000.0 / mean : 0.0;
}

}  // namespace fm4::gpu
