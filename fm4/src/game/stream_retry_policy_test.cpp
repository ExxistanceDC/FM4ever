// Unit test of the track texture retry policy (game\stream_retry_policy.h): built only when asked
// for, then run:
//   cmake --build out\fm4 --target fm4_stream_retry_policy_test
//   out\fm4\fm4_stream_retry_policy_test.exe        (exit code 0 = every case passed)
#include <cstdint>
#include <cstdio>
#include <vector>

#include "game/stream_retry_policy.h"

using namespace fm4::stream_retry;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

void Delays() {
  Expect("delay 0", static_cast<long long>(RetryDelay(0) * 1000), 250);
  Expect("delay 1", static_cast<long long>(RetryDelay(1) * 1000), 500);
  Expect("delay 2", static_cast<long long>(RetryDelay(2) * 1000), 1000);
  Expect("delay 3", static_cast<long long>(RetryDelay(3) * 1000), 2000);
  Expect("delay 40", static_cast<long long>(RetryDelay(40) * 1000), 2000);
}

void Picks() {
  constexpr uint64_t MB = 1u << 20;
  std::vector<Pending> p = {
      {static_cast<uint32_t>(1 * MB), 1.0, 0},    // due
      {static_cast<uint32_t>(4 * MB), 5.0, 0},    // not due yet
      {static_cast<uint32_t>(2 * MB), 0.5, 1},    // due
      {static_cast<uint32_t>(MB / 2), 0.0, 0},    // due
  };
  // Nothing fits: no free bytes over the margin.
  Expect("no room", static_cast<long long>(PickRetries(p, 2.0, 1 * MB, 1 * MB).size()), 0);
  // Room for all the due ones (3.5 MB) over a 1 MB margin.
  std::vector<size_t> all = PickRetries(p, 2.0, 5 * MB, 1 * MB);
  Expect("all due", static_cast<long long>(all.size()), 3);
  Expect("all due 0", static_cast<long long>(all[0]), 0);
  Expect("all due 1", static_cast<long long>(all[1]), 2);
  Expect("all due 2", static_cast<long long>(all[2]), 3);
  // Room for 2.5 MB: the first (1 MB) and, skipping the 2 MB one, the last (0.5 MB).
  std::vector<size_t> some = PickRetries(p, 2.0, 3 * MB + MB / 2, 1 * MB);
  Expect("budget", static_cast<long long>(some.size()), 2);
  Expect("budget 0", static_cast<long long>(some[0]), 0);
  Expect("budget 1", static_cast<long long>(some[1]), 3);
  // Before anything is due.
  Expect("early", static_cast<long long>(PickRetries(p, -1.0, 100 * MB, 0).size()), 0);
  // The not-yet-due one once due.
  Expect("later", static_cast<long long>(PickRetries(p, 6.0, 100 * MB, 0).size()), 4);
  // Unknown size (0) is always within the budget.
  std::vector<Pending> unknown = {{0, 0.0, 0}};
  Expect("unknown size", static_cast<long long>(PickRetries(unknown, 0.0, 0, 1 * MB).size()), 1);
}

}  // namespace

int main() {
  Delays();
  Picks();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("stream retry policy: all checks passed\n");
  return 0;
}
