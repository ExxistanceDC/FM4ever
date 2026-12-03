// FM4ever Setup: the install's steps side by side on every core. One budget of worker slots and memory is
// shared by everything that runs at once (the game code's compilers, the ported cars' and tracks' converters), and a
// pool runs a list of jobs within it, the longest first, handing each job's output back in list order, so the logs
// read as a run one job after another. Portable C++ (std::thread): the same on Windows, Linux and macOS.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace fm4setup {

class JobBudget {
 public:
  // slots: jobs at once (at least 1); memory: bytes they may hold together.
  JobBudget(int slots, uint64_t memory);
  JobBudget(const JobBudget&) = delete;
  JobBudget& operator=(const JobBudget&) = delete;

  // A slot and `memory` bytes now, or false: never while a job waits in Acquire (the waiting ones go first, so a large
  // job is not passed over for ever by smaller ones).
  bool TryAcquire(uint64_t memory);
  // Waits its turn (first come, first served) for a slot and `memory` bytes; false when `stop` turned true first. A job
  // larger than the whole budget gets it when nothing else holds any (it then runs alone, rather than never).
  bool Acquire(uint64_t memory, const std::atomic<bool>* stop = nullptr);
  void Release(uint64_t memory);

  int slots() const { return slots_; }
  uint64_t memory() const { return memory_; }
  int InUse() const;

 private:
  bool FitsLocked(uint64_t memory) const;
  const int slots_;
  const uint64_t memory_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<uint64_t> waiting_;  // tickets of the Acquire calls waiting, in arrival order
  uint64_t next_ticket_ = 0;
  int used_ = 0;
  uint64_t mem_used_ = 0;
};

// The jobs setup runs at once on this PC: every logical core. `requested` > 0 (setup's --jobs=N) overrides it; 1 runs
// every step one after another, as setup did earlier. The rule is the one the scripts use (setup\native\fm4jobs.c,
// fm4jobs_count; scripts\data\jobcount.py calls it through fm4native).
int InstallJobs(int requested = 0);
// The memory those jobs may hold together: the memory free now less 1 GB kept free (at least 512 MB;
// fm4jobs_budget_memory).
uint64_t InstallJobMemory();

// The expected peaks the budget
// counts (measured on this PC).
inline constexpr uint64_t kCompileJobBytes = 600ull << 20;  // one clang (GameBuildJobs' figure)
inline constexpr uint64_t kLinkJobBytes = 600ull << 20;
inline constexpr uint64_t kCodegenJobBytes = 1300ull << 20;

struct PoolJob {
  uint64_t memory = 0;   // its expected peak
  double seconds = 0;    // its expected time: the longest start first (list order among equals)
  // Runs the job on a worker thread: `line` takes each line of its output. Returns its exit code.
  std::function<int(const std::function<void(const std::string&)>& line)> run;
};

struct PoolResult {
  bool ran = false;  // false: not started (stopped first)
  int code = -1;
  double seconds = 0;
  std::vector<std::string> lines;
};

// Runs the jobs, at most max_at_once at a time (0: the budget's slots), each when the budget has room for it, the
// longest first. `release` gets each job's result in list order (job k once it and every job before it have ended),
// `ended` (optional) as each job ends, in any order; both on the calling thread. `live` (optional) gets each line as
// it comes, on the job's thread. Once `stop` turns true no more jobs start; the running ones run to their end (a
// converter checks its own stop file). Returns every job's result.
std::vector<PoolResult> RunPool(std::vector<PoolJob>& jobs, JobBudget& budget, int max_at_once,
                                const std::atomic<bool>* stop,
                                const std::function<void(size_t, const PoolResult&)>& release,
                                const std::function<void(size_t, const PoolResult&)>& ended = {},
                                const std::function<void(size_t, const std::string&)>& live = {});

}  // namespace fm4setup
