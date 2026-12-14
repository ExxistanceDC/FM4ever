// The unit test of the present slot's plan (gpu\display_pacing_plan.h): the planner's rules, and a model of
// the swap chain with the game loop steered as the present path steers it, comparing 0.7.6's slot with the plan under
// two ways a swap chain can put frames up:
//  - "next vblank": a frame goes up at the first vblank after its call once its GPU work is
//    done (measured on this PC, a window: sync interval 2 did not hold a frame called early);
//  - "held": as above, but not before n refreshes after the frame before went up (sync interval n as the flip queue of
//    a display the game has to itself may count it).
// A call while a frame has not gone up makes that frame give way (DXGI_PRESENT_RESTART).
// The model's numbers go into; they are a model, not a measurement. Build: cmake --build
// out\fm4 --target fm4_display_pacing_test, then out\fm4\fm4_display_pacing_test.exe.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>

#include "gpu/display_pacing_plan.h"

using fm4::display_pacing::PhaseSteer;
using fm4::display_pacing::SlotPlanner;
using fm4::display_pacing::SlotTimingFor;

namespace {

int g_failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what);
  }
}

bool Near(double a, double b) { return std::abs(a - b) < 1e-9; }

// The grid is used on Windows (its own vblank wait) and elsewhere only when asked for.
void GridGate() {
  Check(fm4::display_pacing::ShownPresentGridUsed(true, false), "Windows: the grid used");
  Check(fm4::display_pacing::ShownPresentGridUsed(true, true), "Windows, asked for: the grid used");
  Check(!fm4::display_pacing::ShownPresentGridUsed(false, false), "Linux / the Deck by default: no grid");
  Check(fm4::display_pacing::ShownPresentGridUsed(false, true), "Linux / the Deck, asked for: the grid used");
}

void PlannerRules() {
  Check(Near(SlotTimingFor(2).after, 1.3) && Near(SlotTimingFor(2).lead, 0.5), "n 2: called at 1.3, lead 0.5+");
  Check(Near(fm4::display_pacing::LeadFor(2, 0.0, 0.18), 0.5), "a light GPU: 0.7.6's half a refresh");
  Check(Near(fm4::display_pacing::LeadFor(2, 1.0, 0.18), 1.1 + 0.18 - 0.7), "a GPU at a refresh: its time, margin");
  Check(Near(fm4::display_pacing::LeadFor(2, 2.0, 0.18), 1.0), "a GPU too slow: a refresh at most");
  Check(Near(fm4::display_pacing::LeadFor(1, 1.0, 0.18), 0.25), "n 1: fixed");
  Check(Near(SlotTimingFor(3).after, 2.3), "n 3: three tenths into the last refresh");
  Check(Near(SlotTimingFor(1).after, 0.3) && Near(SlotTimingFor(1).lead, 0.25), "n 1: 0.3 / 0.25");

  // A start, then a steady cadence: each call three tenths into the refresh before the frame's vblank.
  SlotPlanner p;
  SlotPlanner::Plan a = p.PlanFrame(10.6, 2, 0.5);
  Check(a.fresh && Near(a.call, 11.3) && a.due == 12, "a start: the next slot, due the vblank after");
  SlotPlanner::Plan b = p.PlanFrame(12.3, 2, 0.5);
  Check(!b.fresh && Near(b.call, 13.3) && b.due == 14, "on time: held to 1.3 after 12");
  // Late by most of a refresh: called at once, still due at 16.
  SlotPlanner::Plan c = p.PlanFrame(15.6, 2, 0.5);
  Check(Near(c.call, 15.6) && c.due == 16, "late, still due n after the frame before");
  // Called a fifth of a refresh before its vblank: cannot make it.
  SlotPlanner::Plan d = p.PlanFrame(17.8, 2, 0.5);
  Check(d.due == 19, "called too close to its vblank: the next one");
  // Early by a frame (two close together): waits for its slot.
  SlotPlanner::Plan e = p.PlanFrame(18.4, 2, 0.5);
  Check(!e.fresh && Near(e.call, 20.3) && e.due == 21, "a frame early waits for its slot");
  // Far ahead (more than a frame past the lead): a new start.
  SlotPlanner::Plan g = p.PlanFrame(18.5, 2, 0.5);
  Check(g.fresh, "the plan far ahead of the frames: a new start");
  // One refresh a frame.
  SlotPlanner q;
  q.PlanFrame(5.0, 1, 0.25);
  SlotPlanner::Plan h = q.PlanFrame(6.05, 1, 0.25);
  Check(Near(h.call, 6.3) && h.due == 7, "n 1: called three tenths into the refresh");

  // The steering: a refresh off two frames in a row slips the loop; fine steps otherwise.
  PhaseSteer st;
  int slip = 0;
  st.Step(-1.0, true, 2, &slip);
  Check(slip == 0, "one frame a refresh off: no slip yet");
  st.Step(-1.0, true, 2, &slip);
  Check(slip == 1, "two frames a refresh early: the loop a refresh later");
  double step = 0.0;
  for (int i = 0; i < 3; ++i) step = st.Step(0.2, true, 2, &slip);
  Check(step == 0.0, "the frames after a slip are not measured");
  step = st.Step(0.2, true, 2, &slip);
  Check(step > 0.0 && slip == 0, "late a little: a fine step earlier");
}

// ---- The model ----

struct Scenario {
  const char* name;
  uint32_t n;
  double gpu_mean, gpu_sd;     // GPU time a frame from its arrival (refreshes)
  double spike_p, spike_size;  // a share of frames with more GPU work (refreshes, up to)
  double hitch_p;              // a share of game-loop iterations with a hitch of 0.5-3 refreshes
};

struct Result {
  int frames = 0, late = 0, late_on_time = 0, dropped = 0;  // late_on_time: called on time (its GPU work late)
  double latency = 0.0;                                     // mean arrival -> up (refreshes)
  double hold = 0.0;                                        // mean wait of the presenting thread (refreshes)
};

struct SwapChain {
  struct Frame {
    uint32_t id;
    double call, done, arrival, target;  // target: the vblank it should go up at (n after the one before)
  };
  uint32_t n = 2;
  bool held = false;  // the "held" kind (sync interval n counted from the last flip)
  int64_t last_flip = -1000;
  uint32_t last_id = 0;
  std::deque<Frame> queue;
  Result* r = nullptr;

  void Call(const Frame& f) {
    if (!queue.empty()) {
      r->dropped += int(queue.size());
      queue.clear();
    }
    queue.push_back(f);
  }
  void Vblank(int64_t k) {
    if (queue.empty()) return;
    const Frame& f = queue.front();
    const int64_t earliest = last_flip + (held ? int64_t(n) : 1);
    if (f.call < double(k) && f.done <= double(k) && k >= earliest) {
      const int64_t on = k - last_flip;
      if (last_id && on > int64_t(n) && on < 64) {
        ++r->late;
        if (f.call < double(last_flip + int64_t(n)) - 0.25) ++r->late_on_time;
      }
      r->latency += double(k) - f.arrival;
      ++r->frames;
      last_flip = k;
      last_id = f.id;
      queue.pop_front();
    }
  }
};

// One run: `plan` the new plan, else 0.7.6's. 0.7.6 (display mode): n >= 2, the slot at the middle of a refresh n
// after the last call, a late frame going at once up to half a refresh past it, two frames waiting more than a refresh
// and a quarter moving it a refresh earlier, the loop steered to arrive half a refresh before the slot (its error
// taken within a refresh); n = 1, presented as drawn, the loop steered to arrive at the middle of a refresh.
Result Run(const Scenario& sc, bool plan, bool held, uint32_t seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> unit(0.0, 1.0);
  std::uniform_real_distribution<double> uni(0.0, 1.0);
  Result r;
  SwapChain sw;
  sw.n = sc.n;
  sw.held = held;
  sw.r = &r;
  const uint32_t n = sc.n;
  const double cap = 0.02 / 8.333;  // the offset's fine step at most 0.02 ms a frame, at 120 Hz
  double offset = 0.3;              // the loop's start after its vblank (refreshes)
  int64_t loop_j = 100;
  double loop_end = 0.0, gpu_done = 0.0;
  int64_t next_vblank = 0;
  SlotPlanner planner;
  PhaseSteer steer;
  bool anchored = false;
  int64_t lock_j = 0;
  double last_call = 0.0;
  int early_run = 0;
  bool phase_init = false;
  double phase_err = 0.0;
  const double pipeline = 0.9;  // the loop's start to the frame's arrival at the present (refreshes)
  uint32_t id = 0;
  double holds = 0.0;
  double gpu_ring[128] = {};
  double lead = 0.0;
  for (int k = 0; k < 20000; ++k) {
    double due = double(loop_j) + offset;
    double start = std::max(due, loop_end);
    if (start - due > 0.5 * n) {
      loop_j = int64_t(std::ceil(start - offset));
      due = double(loop_j) + offset;
      start = std::max(due, loop_end);
    }
    double work = 0.35 + 0.05 * std::abs(unit(rng));
    if (uni(rng) < sc.hitch_p) work += 0.5 + 2.5 * uni(rng);
    loop_end = start + work;
    loop_j += n;
    // The presenting thread (the GPU command thread) records a frame only after its last present's wait.
    double arrival = start + pipeline + 0.04 * unit(rng) + (work > 1.0 ? work - 0.4 : 0.0);
    arrival = std::max(arrival, last_call + 0.4);  // ~3.5 ms of recording at 120 Hz (the reporter's)
    double gpu = sc.gpu_mean + sc.gpu_sd * unit(rng);
    if (uni(rng) < sc.spike_p) gpu += sc.spike_size * uni(rng);
    gpu_done = std::max(arrival, gpu_done) + std::max(0.05, gpu);
    while (double(next_vblank) <= arrival) sw.Vblank(next_vblank++);
    double call = arrival;
    int slip = 0;
    if (plan) {
      // The lead from the GPU's last 128 frames (their 98th percentile, 1.5 ms spare), as the present path's.
      gpu_ring[k % 128] = std::max(0.05, gpu);
      double sorted[128];
      const int have = std::min(k + 1, 128);
      std::copy(gpu_ring, gpu_ring + have, sorted);
      std::nth_element(sorted, sorted + have * 98 / 100, sorted + have);
      const double want = fm4::display_pacing::LeadFor(n, have >= 16 ? sorted[have * 98 / 100] : 0.0, 1.5 / 8.333);
      lead = lead <= 0.0 ? want : lead + std::clamp(want - lead, -0.003, 0.003);
      const bool measured = planner.anchored();
      const double err = measured ? arrival - (planner.NextSlot() - lead) : 0.0;
      const SlotPlanner::Plan p = planner.PlanFrame(arrival, n, lead);
      call = p.call;
      const double step = steer.Step(err, measured && !p.fresh, n, &slip);
      offset -= std::clamp(step, -cap, cap);
    } else if (n >= 2) {
      double error = arrival - std::floor(arrival);
      error -= std::floor(error + 0.5);
      if (!phase_init) {
        phase_init = true;
        phase_err = error;
      } else {
        phase_err += 0.05 * (error - phase_err);
      }
      offset -= std::clamp(phase_err * 0.05, -cap, cap);
      int64_t j;
      if (!anchored || arrival - last_call > 4.0 * n) {
        j = int64_t(std::ceil(arrival - 0.5));
      } else {
        j = lock_j + n;
        double wait = double(j) + 0.5 - arrival;
        int late = 0;
        while (wait < -0.5) {
          ++j;
          ++late;
          wait += 1.0;
        }
        early_run = !late && wait > 1.25 ? early_run + 1 : 0;
        if (early_run >= 2) {
          --j;
          early_run = 0;
        }
      }
      call = std::max(arrival, double(j) + 0.5);
      lock_j = j;
      anchored = true;
    } else {
      double error = arrival - std::floor(arrival) - 0.5;
      error -= std::floor(error + 0.5);
      if (!phase_init) {
        phase_init = true;
        phase_err = error;
      } else {
        phase_err += 0.05 * (error - phase_err);
      }
      offset -= std::clamp(phase_err * 0.05, -cap, cap);
    }
    holds += call - arrival;
    last_call = call;
    loop_j += slip;
    while (double(next_vblank) <= call) sw.Vblank(next_vblank++);
    sw.Call({++id, call, std::max(gpu_done, call), arrival, 0.0});
  }
  if (r.frames) r.latency /= r.frames;
  r.hold = holds / 20000.0;
  return r;
}

void Model() {
  const Scenario scenarios[] = {
      {"60 on 120 Hz, GPU 4 ms a frame", 2, 0.48, 0.05, 0.02, 0.3, 0.005},
      {"60 on 120 Hz, GPU ~7.5 ms (the reporter's)", 2, 0.90, 0.07, 0.03, 0.5, 0.005},
      {"the same, no game-loop hitches", 2, 0.90, 0.07, 0.03, 0.5, 0.0},
      {"60 on 120 Hz, GPU ~11 ms", 2, 1.30, 0.10, 0.03, 0.5, 0.005},
      {"60 on 60 Hz, GPU ~10 ms", 1, 0.60, 0.05, 0.03, 0.3, 0.005},
      {"120 on 120 Hz, GPU ~5 ms", 1, 0.62, 0.05, 0.03, 0.3, 0.005},
  };
  std::printf("%-44s %-11s %-6s %6s %9s %8s %8s %6s\n", "model (20000 frames x 4 seeds)", "swap chain", "slot", "late",
              "(on time)", "dropped", "latency", "hold");
  for (const Scenario& sc : scenarios) {
    for (int held = 0; held < 2; ++held) {
      Result sum[2];
      for (int plan = 0; plan < 2; ++plan) {
        for (uint32_t seed = 1; seed <= 4; ++seed) {
          const Result r = Run(sc, plan != 0, held != 0, seed * 7919u);
          sum[plan].frames += r.frames;
          sum[plan].late += r.late;
          sum[plan].late_on_time += r.late_on_time;
          sum[plan].dropped += r.dropped;
          sum[plan].latency += r.latency / 4.0;
          sum[plan].hold += r.hold / 4.0;
        }
        std::printf("%-44s %-11s %-6s %6d %9d %8d %7.2fr %5.2fr\n", sc.name, held ? "held" : "next vblank",
                    plan ? "0.7.7" : "0.7.6", sum[plan].late, sum[plan].late_on_time, sum[plan].dropped,
                    sum[plan].latency, sum[plan].hold);
      }
      // The plan not worse in late plus dropped frames (a GPU slower than either budget aside: within a sixth); where
      // the GPU needs about 0.7.6's budget (one refresh at n >= 2, half at n = 1), far fewer frames called on time go
      // up late (the rest are the model's game-loop hitches, late in both).
      const int old_bad = sum[0].late + sum[0].dropped, new_bad = sum[1].late + sum[1].dropped;
      const double old_budget = sc.n >= 2 ? 1.0 : 0.5;  // 0.7.6's GPU time from a frame's arrival (refreshes)
      Check(sc.gpu_mean > 1.1 * old_budget ? new_bad * 6 <= old_bad * 7 + 8 : new_bad <= old_bad + 8, sc.name);
      if (sc.gpu_mean >= 0.85 * old_budget && sc.gpu_mean <= 1.1 * old_budget) {
        Check(sum[1].late_on_time * 3 <= sum[0].late_on_time + sum[0].dropped + 4,
              "a GPU near the old budget: far fewer frames late though called on time");
      }
    }
  }
}

}  // namespace

int main() {
  GridGate();
  PlannerRules();
  Model();
  if (g_failures) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("fm4_display_pacing_test: all passed\n");
  return 0;
}
