// The command thread on a physical
// core of its own (Linux).
//
// On the Steam Deck (4 cores, 2 logical CPUs each) another thread of the game ran on the command
// thread's SMT sibling for about a third of its time, and there the command thread retired ~22 %
// fewer instructions a cycle. In the game the command thread takes one logical CPU of the last
// core, and every other thread of the game keeps off that core (both its logical CPUs). The CPUs
// come from the topology in sysfs; nothing changes without SMT, with fewer than 4 cores, or when
// the process's CPUs are restricted already (taskset, a launcher). FM4_DEBUG_COMMAND_CORE=0 turns
// it off. Host threads only: what the guest sees, and its timing, stay the same. In the Deck's
// benchmark replay: 58.3 -> 59.5 frames/s, 93 -> 97 % of frames within one vblank.
//
// PlanCommandCore and ParseCpuList are plain functions (the unit tests run them anywhere);
// CommandCore applies the plan (Linux only, live\command_core.cpp).
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace renderer::live {

// A sysfs CPU list ("0-3,6,8-9", a trailing newline allowed) as CPU numbers, ascending, without
// repeats; empty if malformed.
inline std::vector<uint32_t> ParseCpuList(std::string_view list) {
  std::vector<uint32_t> cpus;
  while (!list.empty() && (list.back() == '\n' || list.back() == ' ')) list.remove_suffix(1);
  size_t at = 0;
  auto number = [&](uint32_t& value) {
    const size_t start = at;
    value = 0;
    while (at < list.size() && list[at] >= '0' && list[at] <= '9' && at - start < 6) {
      value = value * 10 + uint32_t(list[at++] - '0');
    }
    return at > start;
  };
  while (at < list.size()) {
    uint32_t first = 0, last = 0;
    if (!number(first)) return {};
    last = first;
    if (at < list.size() && list[at] == '-') {
      ++at;
      if (!number(last) || last < first) return {};
    }
    for (uint32_t cpu = first; cpu <= last; ++cpu) cpus.push_back(cpu);
    if (at < list.size()) {
      if (list[at] != ',') return {};
      ++at;
      if (at == list.size()) return {};
    }
  }
  std::sort(cpus.begin(), cpus.end());
  cpus.erase(std::unique(cpus.begin(), cpus.end()), cpus.end());
  return cpus;
}

// Where the split command thread's recording thread goes (live\split_recording.h):
// not placed, on the command thread's SMT sibling, or alone on a core of its own (its other logical
// CPUs kept free too).
enum class RecordingPlacement : uint32_t { kNone = 0, kSibling = 1, kOwnCore = 2 };

struct CommandCorePlan {
  bool apply = false;
  uint32_t cpu = 0;             // the command thread's logical CPU
  std::vector<uint32_t> core;   // that core's logical CPUs: no other thread of the game runs there
  std::vector<uint32_t> rest;   // the CPUs of the game's other threads
  std::string why;              // when !apply: why not
  // The recording thread's logical CPU (-1: not placed) and the core it keeps (kOwnCore: none of
  // the game's other threads there either; kSibling: `core`).
  int32_t recording_cpu = -1;
  std::vector<uint32_t> recording_core;
  std::string recording_why;  // a placement asked for and not made: why
};

// `allowed`: the process's CPUs; `online`: the system's (both ascending); `siblings(cpu)`: the
// logical CPUs of that CPU's core, ascending (empty if unknown). The core taken is the last one
// with two or more logical CPUs, all of them the process's (on a hybrid CPU without SMT on its
// efficiency cores: the last performance core). `recording`: the recording thread's place too - the
// command core's second logical CPU, or the first logical CPU of the next such core before it.
inline CommandCorePlan PlanCommandCore(
    const std::vector<uint32_t>& allowed, const std::vector<uint32_t>& online,
    const std::function<std::vector<uint32_t>(uint32_t)>& siblings,
    RecordingPlacement recording = RecordingPlacement::kNone) {
  CommandCorePlan plan;
  if (allowed.empty() || online.empty()) {
    plan.why = "the CPU topology is unknown";
    return plan;
  }
  if (allowed != online) {
    plan.why = "the process runs on some of the CPUs only (set by the user or a launcher)";
    return plan;
  }
  std::vector<std::vector<uint32_t>> cores;
  for (uint32_t cpu : allowed) {
    std::vector<uint32_t> core = siblings(cpu);
    if (core.empty() || !std::binary_search(core.begin(), core.end(), cpu)) core = {cpu};
    if (std::find(cores.begin(), cores.end(), core) == cores.end()) {
      cores.push_back(std::move(core));
    }
  }
  if (cores.size() < 4) {
    plan.why = "fewer than 4 cores";
    return plan;
  }
  auto eligible = [&](const std::vector<uint32_t>& core) {
    return core.size() >= 2 && std::all_of(core.begin(), core.end(), [&](uint32_t c) {
             return std::binary_search(allowed.begin(), allowed.end(), c);
           });
  };
  for (auto it = cores.rbegin(); it != cores.rend(); ++it) {
    const std::vector<uint32_t>& core = *it;
    if (!eligible(core)) continue;
    plan.apply = true;
    plan.cpu = core.front();
    plan.core = core;
    if (recording == RecordingPlacement::kOwnCore) {
      auto other = std::find_if(std::next(it), cores.rend(), eligible);
      if (other != cores.rend()) {
        plan.recording_cpu = int32_t(other->front());
        plan.recording_core = *other;
      } else {
        plan.recording_why = "no second core with two logical CPUs: on the sibling instead";
        recording = RecordingPlacement::kSibling;
      }
    }
    if (recording == RecordingPlacement::kSibling) {
      plan.recording_cpu = int32_t(core[1]);
      plan.recording_core = core;
    }
    for (uint32_t cpu : allowed) {
      if (!std::binary_search(core.begin(), core.end(), cpu) &&
          !std::binary_search(plan.recording_core.begin(), plan.recording_core.end(), cpu)) {
        plan.rest.push_back(cpu);
      }
    }
    return plan;
  }
  plan.why = "no SMT (one logical CPU a core)";
  return plan;
}

#if defined(__linux__)
// Applies PlanCommandCore's plan to the running process. All calls on the command thread.
class CommandCore {
 public:
  // At every swap. The first plans, places the command thread and every other thread of the game,
  // and logs the outcome once; then about once a second (every 64 swaps) the threads made since
  // keep off the core (a thread made by the command thread inherits its single CPU).
  void OnSwap() {
    if (!started_) {
      started_ = true;
      Start();
    } else if (active_ && ++swaps_ % 64 == 0) {
      Sweep();
    }
  }
  // The split command thread's recording thread and where it goes; before the
  // first OnSwap (later calls change nothing).
  void SetRecordingThread(int thread, uint32_t placement) {
    if (started_) return;
    recording_thread_ = thread;
    recording_placement_ = RecordingPlacement(placement);
  }

 private:
  void Start();
  // The threads not looked at yet: off the core, unless they chose their own CPUs. Returns how
  // many moved.
  size_t Sweep();
  bool started_ = false;
  bool active_ = false;
  uint32_t swaps_ = 0;
  int self_ = 0;
  int recording_thread_ = 0;
  RecordingPlacement recording_placement_ = RecordingPlacement::kNone;
  CommandCorePlan plan_;
  std::vector<uint32_t> allowed_;
  std::vector<int> seen_;  // the threads looked at, ascending
};
#endif

}  // namespace renderer::live
