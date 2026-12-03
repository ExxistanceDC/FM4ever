// The command thread on a physical core of its own (Linux): command_core.h.
#include "live/command_core.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#if defined(__linux__)

#include <dirent.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fmt/format.h>
#include <rex/logging.h>

namespace renderer::live {

namespace {

std::string ReadSmallFile(const char* path) {
  std::string text;
  if (FILE* f = std::fopen(path, "rb")) {
    char buffer[256];
    const size_t n = std::fread(buffer, 1, sizeof(buffer), f);
    text.assign(buffer, n);
    std::fclose(f);
  }
  return text;
}

std::vector<uint32_t> CpusOf(const cpu_set_t& set) {
  std::vector<uint32_t> cpus;
  for (uint32_t cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
    if (CPU_ISSET(cpu, &set)) cpus.push_back(cpu);
  }
  return cpus;
}

cpu_set_t SetOf(const std::vector<uint32_t>& cpus) {
  cpu_set_t set;
  CPU_ZERO(&set);
  for (uint32_t cpu : cpus) {
    if (cpu < CPU_SETSIZE) CPU_SET(cpu, &set);
  }
  return set;
}

std::string ListText(const std::vector<uint32_t>& cpus) {
  std::string text;
  for (uint32_t cpu : cpus) text += fmt::format("{}{}", text.empty() ? "" : ",", cpu);
  return text;
}

// The threads of this process, ascending.
std::vector<int> ThreadIds() {
  std::vector<int> ids;
  if (DIR* dir = opendir("/proc/self/task")) {
    while (const dirent* entry = readdir(dir)) {
      if (entry->d_name[0] >= '0' && entry->d_name[0] <= '9') {
        ids.push_back(std::atoi(entry->d_name));
      }
    }
    closedir(dir);
  }
  std::sort(ids.begin(), ids.end());
  return ids;
}

}  // namespace

void CommandCore::Start() {
  self_ = int(syscall(SYS_gettid));
  if (const char* v = FM4_TEST_ENV("FM4_DEBUG_COMMAND_CORE"); v && v[0] == '0') {
    REXLOG_INFO("[shadow] command thread core: off" FM4_TEST_NOTE(" (FM4_DEBUG_COMMAND_CORE=0)"));
    return;
  }
  cpu_set_t set;
  CPU_ZERO(&set);
  if (sched_getaffinity(0, sizeof(set), &set) == 0) allowed_ = CpusOf(set);
  const std::vector<uint32_t> online =
      ParseCpuList(ReadSmallFile("/sys/devices/system/cpu/online"));
  const RecordingPlacement recording =
      recording_thread_ ? recording_placement_ : RecordingPlacement::kNone;
  plan_ = PlanCommandCore(
      allowed_, online,
      [](uint32_t cpu) {
        const std::string path =
            fmt::format("/sys/devices/system/cpu/cpu{}/topology/thread_siblings_list", cpu);
        return ParseCpuList(ReadSmallFile(path.c_str()));
      },
      recording);
  if (!plan_.apply) {
    REXLOG_INFO("[shadow] command thread core: not reserved ({})", plan_.why);
    return;
  }
  const cpu_set_t own = SetOf({plan_.cpu});
  if (sched_setaffinity(0, sizeof(own), &own) != 0) {
    REXLOG_WARN("[shadow] command thread core: not reserved (the affinity was refused: {})",
                std::strerror(errno));
    return;
  }
  active_ = true;
  // The split's recording thread: its own CPU.
  std::string recording_text;
  if (plan_.recording_cpu >= 0) {
    const cpu_set_t set = SetOf({uint32_t(plan_.recording_cpu)});
    if (sched_setaffinity(recording_thread_, sizeof(set), &set) == 0) {
      recording_text = fmt::format("; the recording thread on CPU {}{}", plan_.recording_cpu,
                                   plan_.recording_core == plan_.core
                                       ? " (the sibling)"
                                       : fmt::format(", its core's CPUs ({}) kept free",
                                                     ListText(plan_.recording_core)));
    } else {
      recording_text = fmt::format("; the recording thread not placed ({})", std::strerror(errno));
    }
    if (!plan_.recording_why.empty()) recording_text += " - " + plan_.recording_why;
  }
  const size_t moved = Sweep();
  REXLOG_INFO("[shadow] command thread core: the command thread on CPU {}, its core's CPUs ({}) "
              "kept free of the game's other threads (on {}); {} threads moved{}",
              plan_.cpu, ListText(plan_.core), ListText(plan_.rest), moved, recording_text);
}

size_t CommandCore::Sweep() {
  const std::vector<int> ids = ThreadIds();
  size_t moved = 0;
  const cpu_set_t rest = SetOf(plan_.rest);
  for (int id : ids) {
    if (id == self_ || (recording_thread_ && id == recording_thread_ && plan_.recording_cpu >= 0) ||
        std::binary_search(seen_.begin(), seen_.end(), id)) {
      continue;
    }
    // A thread made by one already placed has the other threads' CPUs; one with the process's CPUs
    // (made before the start) or the command thread's single CPU (made by it) goes off the core. A
    // thread that chose its own CPUs keeps them.
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(id, sizeof(set), &set) != 0) continue;  // gone meanwhile
    const std::vector<uint32_t> cpus = CpusOf(set);
    auto within = [&](const std::vector<uint32_t>& core) {
      return !cpus.empty() && std::all_of(cpus.begin(), cpus.end(), [&](uint32_t c) {
        return std::binary_search(core.begin(), core.end(), c);
      });
    };
    // (Or the recording thread's single CPU, made by it.)
    const bool on_core = within(plan_.core) || within(plan_.recording_core);
    if ((cpus == allowed_ || on_core) && sched_setaffinity(id, sizeof(rest), &rest) == 0) ++moved;
  }
  seen_ = ids;
  return moved;
}

}  // namespace renderer::live

#endif
