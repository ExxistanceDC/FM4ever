// When to ask again for a track texture whose load failed for lack of room (stream_retry.cpp).
// Pure logic, unit-tested by stream_retry_policy_test.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fm4::stream_retry {

struct Pending {
  uint32_t need = 0;       // bytes the failed allocation asked for (0 when not known)
  double next_try = 0.0;   // seconds, the earliest time to ask again
  uint32_t tries = 0;      // retries made so far
};

// The wait before retry number `tries` + 1: 0.25 s, 0.5 s, 1 s, then every 2 s.
inline double RetryDelay(uint32_t tries) {
  const double d = 0.25 * static_cast<double>(1u << std::min<uint32_t>(tries, 3));
  return std::min(d, 2.0);
}

// The pending loads to ask for again now: due, oldest first in list order, while their sizes fit in the free
// bytes minus `margin` (each retry allocates; asking for more than fits only fails again).
inline std::vector<size_t> PickRetries(const std::vector<Pending>& pending, double now, uint64_t free_bytes,
                                       uint64_t margin) {
  std::vector<size_t> picked;
  uint64_t budget = free_bytes > margin ? free_bytes - margin : 0;
  for (size_t i = 0; i < pending.size(); ++i) {
    const Pending& p = pending[i];
    if (p.next_try > now) continue;
    if (p.need > budget) continue;
    budget -= p.need;
    picked.push_back(i);
  }
  return picked;
}

}  // namespace fm4::stream_retry
