// The command thread's core (live\command_core.h): sysfs CPU lists, and which core is taken on the
// Steam Deck, a desktop, a hybrid CPU, and where nothing is changed.
#include <cstdint>
#include <map>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "live/command_core.h"

using renderer::live::CommandCorePlan;
using renderer::live::ParseCpuList;
using renderer::live::PlanCommandCore;
using renderer::live::RecordingPlacement;
using Cpus = std::vector<uint32_t>;

namespace {
// Sibling lists as sysfs gives them, per CPU.
CommandCorePlan Plan(const Cpus& allowed, const Cpus& online,
                     const std::map<uint32_t, Cpus>& siblings,
                     RecordingPlacement recording = RecordingPlacement::kNone) {
  return PlanCommandCore(
      allowed, online,
      [&](uint32_t cpu) {
        const auto it = siblings.find(cpu);
        return it == siblings.end() ? Cpus{} : it->second;
      },
      recording);
}
// N cores with two logical CPUs each, numbered as Linux does on AMD (0,1 / 2,3 ...) or Intel
// (0,N / 1,N+1 ...).
std::map<uint32_t, Cpus> Smt(uint32_t cores, bool interleaved) {
  std::map<uint32_t, Cpus> siblings;
  for (uint32_t c = 0; c < cores; ++c) {
    const Cpus pair = interleaved ? Cpus{2 * c, 2 * c + 1} : Cpus{c, c + cores};
    for (uint32_t cpu : pair) siblings[cpu] = pair;
  }
  return siblings;
}
Cpus Range(uint32_t count) {
  Cpus cpus;
  for (uint32_t c = 0; c < count; ++c) cpus.push_back(c);
  return cpus;
}
}  // namespace

TEST_CASE("command core reads sysfs CPU lists") {
  CHECK(ParseCpuList("0-7\n") == Cpus{0, 1, 2, 3, 4, 5, 6, 7});
  CHECK(ParseCpuList("6-7") == Cpus{6, 7});
  CHECK(ParseCpuList("0,4") == Cpus{0, 4});
  CHECK(ParseCpuList("8-9,0-1,3") == Cpus{0, 1, 3, 8, 9});
  CHECK(ParseCpuList("5") == Cpus{5});
  CHECK(ParseCpuList("").empty());
  CHECK(ParseCpuList("1-").empty());
  CHECK(ParseCpuList("3-1").empty());
  CHECK(ParseCpuList("1,").empty());
  CHECK(ParseCpuList("a").empty());
}

TEST_CASE("command core takes the Steam Deck's last core") {
  const CommandCorePlan plan = Plan(Range(8), Range(8), Smt(4, true));
  REQUIRE(plan.apply);
  CHECK(plan.cpu == 6u);
  CHECK(plan.core == Cpus{6, 7});
  CHECK(plan.rest == Cpus{0, 1, 2, 3, 4, 5});
}

TEST_CASE("command core places the split's recording thread on the Steam Deck") {
  // On the command thread's sibling (CPU 7), or alone on core 2 (CPU 4, 5 free).
  const CommandCorePlan sibling = Plan(Range(8), Range(8), Smt(4, true), RecordingPlacement::kSibling);
  REQUIRE(sibling.apply);
  CHECK(sibling.cpu == 6u);
  CHECK(sibling.recording_cpu == 7);
  CHECK(sibling.recording_core == Cpus{6, 7});
  CHECK(sibling.rest == Cpus{0, 1, 2, 3, 4, 5});
  const CommandCorePlan own = Plan(Range(8), Range(8), Smt(4, true), RecordingPlacement::kOwnCore);
  REQUIRE(own.apply);
  CHECK(own.cpu == 6u);
  CHECK(own.core == Cpus{6, 7});
  CHECK(own.recording_cpu == 4);
  CHECK(own.recording_core == Cpus{4, 5});
  CHECK(own.rest == Cpus{0, 1, 2, 3});
  CHECK(own.recording_why.empty());
  // Not asked: nothing for it.
  const CommandCorePlan none = Plan(Range(8), Range(8), Smt(4, true));
  CHECK(none.recording_cpu == -1);
  CHECK(none.recording_core.empty());
}

TEST_CASE("command core puts the recording thread on the sibling without a second SMT core") {
  // 4 performance cores, the last one alone with SMT here: 0-3 single, 4/5 and 6/7 pairs.
  std::map<uint32_t, Cpus> siblings;
  for (uint32_t cpu = 0; cpu < 4; ++cpu) siblings[cpu] = {cpu};
  siblings[4] = siblings[5] = {4, 5};
  siblings[6] = siblings[7] = {6, 7};
  const CommandCorePlan two = Plan(Range(8), Range(8), siblings, RecordingPlacement::kOwnCore);
  REQUIRE(two.apply);
  CHECK(two.recording_cpu == 4);
  CHECK(two.rest == Cpus{0, 1, 2, 3});
  siblings[4] = {4};
  siblings[5] = {5};
  const CommandCorePlan one = Plan(Range(8), Range(8), siblings, RecordingPlacement::kOwnCore);
  REQUIRE(one.apply);
  CHECK(one.recording_cpu == 7);
  CHECK(one.recording_core == Cpus{6, 7});
  CHECK_FALSE(one.recording_why.empty());
}

TEST_CASE("command core takes the last core where siblings are numbered apart") {
  const CommandCorePlan plan = Plan(Range(16), Range(16), Smt(8, false));
  REQUIRE(plan.apply);
  CHECK(plan.cpu == 7u);
  CHECK(plan.core == Cpus{7, 15});
  CHECK(plan.rest.size() == 14u);
  CHECK(plan.rest.front() == 0u);
  CHECK(plan.rest.back() == 14u);
}

TEST_CASE("command core takes the last core with SMT on a hybrid CPU") {
  // 4 performance cores with SMT (0-7), then 8 efficiency cores of one logical CPU (8-15).
  std::map<uint32_t, Cpus> siblings = Smt(4, true);
  for (uint32_t cpu = 8; cpu < 16; ++cpu) siblings[cpu] = {cpu};
  const CommandCorePlan plan = Plan(Range(16), Range(16), siblings);
  REQUIRE(plan.apply);
  CHECK(plan.cpu == 6u);
  CHECK(plan.core == Cpus{6, 7});
  CHECK(plan.rest.size() == 14u);
}

TEST_CASE("command core changes nothing where it does not apply") {
  // No SMT.
  std::map<uint32_t, Cpus> single;
  for (uint32_t cpu = 0; cpu < 8; ++cpu) single[cpu] = {cpu};
  CHECK_FALSE(Plan(Range(8), Range(8), single).apply);
  // Fewer than 4 cores.
  CHECK_FALSE(Plan(Range(6), Range(6), Smt(3, true)).apply);
  CHECK_FALSE(Plan(Range(4), Range(4), Smt(2, true)).apply);
  // The process's CPUs restricted (taskset, a launcher).
  CHECK_FALSE(Plan(Range(6), Range(8), Smt(4, true)).apply);
  CHECK_FALSE(Plan({0, 2, 4, 6}, Range(8), Smt(4, true)).apply);
  // No topology.
  CHECK_FALSE(Plan(Range(8), {}, Smt(4, true)).apply);
  CHECK_FALSE(Plan({}, Range(8), Smt(4, true)).apply);
  // Unknown siblings count as one CPU a core.
  CHECK_FALSE(Plan(Range(8), Range(8), {}).apply);
}
