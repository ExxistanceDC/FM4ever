// Test aid (development build only): a race ends by itself, through the game's own finish path, with no
// driving - for timing what the game and FM4ever do when a race ends.
//
// The lap race's end condition (CNumLapsEndCondition, vtable 0x8201EDA4; default.xex 0.0.4.8, FM4ever's own
// analysis) checks the field once a frame in slot 6, sub_8247F7B8(this): for each car of the race list
// ([[[0x82DC3830] + 4] + 4] + 0x68, a vector of car pointers) that sub_82477888(this, car) still counts (a car, not
// finished: car+0x3908 clear, ...), it compares the car's progress (the double at [car+0x2DA0] + 0x48) with the
// race's lap count (this+4) and, once reached, calls sub_823F9960(manager, car, 1): the car has finished (it sets
// car+0x3908, tells the race's listeners, ...). The race's end for the player follows from that call: the results,
// the rewards, FM4ever's race-end work, the unload and the save.
//
// fm4_debug_race_end_after = N: N seconds after a lap race's end condition first checks the field, the hook makes
// the same call for every car the check still counts, in the list's order (the order the check walks), once. The
// rest of the race's end is the game's. The finish order and times are whatever they are at that moment, so test
// profiles only.
#if FM4EVER_DEV_TOOLS

#include <chrono>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"

FM4_DEV_CVAR_INT32(fm4_debug_race_end_after, 0, "FM4",
                   "Test aid: this many seconds after a lap race starts checking for finishers, every car still "
                   "racing is finished through the game's own finish call, so the race ends with no driving "
                   "(the results, the rewards and the save follow as after a real finish); it changes the "
                   "profile in use, so test profiles only. 0 = off");

REX_EXTERN(__imp__sub_8247F7B8);  // CNumLapsEndCondition: the per-frame check of the field (this)
REX_EXTERN(sub_82477888);         // the end condition counts this car (this, car) -> byte
REX_EXTERN(sub_823F9960);         // a car has finished (manager, car, reason)

namespace {

using fm4::guest::Load32;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kRaceHolder = 0x82DC3830;

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u; }

uint32_t g_condition = 0;  // the end condition being timed (the game thread only)
Clock::time_point g_first;
bool g_done = false;

void FinishEveryone(PPCContext& ctx, uint8_t* base, uint32_t condition) {
  const uint32_t holder = Load32(base, kRaceHolder);
  if (!Plausible(holder)) return;
  const uint32_t manager = Load32(base, holder + 4);  // sub_82999FA8
  if (!Plausible(manager)) return;
  const uint32_t race = Load32(base, manager + 4);  // sub_82360478, then the load
  if (!Plausible(race)) return;
  const uint32_t list = race + 0x68;  // sub_82389F58: {begin, end}
  fm4::guest::Guest g(ctx, base);
  int finished = 0, cars = 0;
  for (uint32_t at = Load32(base, list); Plausible(at) && at != Load32(base, list + 4); at += 4) {
    const uint32_t car = Load32(base, at);
    ++cars;
    if (!Plausible(car) || (g.Call(sub_82477888, {condition, car}) & 0xFF) == 0) continue;
    g.Call(sub_823F9960, {manager, car, 1});
    ++finished;
  }
  REXLOG_INFO("[race-end test] {} of {} cars finished through the game's finish call (fm4_debug_race_end_after)",
              finished, cars);
}

}  // namespace

REX_HOOK_RAW(sub_8247F7B8) {
  const int32_t after = REXCVAR_GET(fm4_debug_race_end_after);
  const uint32_t condition = ctx.r3.u32;
  __imp__sub_8247F7B8(ctx, base);
  if (after <= 0) return;
  const Clock::time_point now = Clock::now();
  if (condition != g_condition) {
    g_condition = condition;
    g_first = now;
    g_done = false;
    REXLOG_INFO("[race-end test] a lap race checks its field: every car finished in {} s", after);
  }
  if (g_done || now - g_first < std::chrono::seconds(after)) return;
  g_done = true;
  FinishEveryone(ctx, base, condition);
}

#endif  // FM4EVER_DEV_TOOLS
