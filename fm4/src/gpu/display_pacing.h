// The display's cadence for VSYNC ON, shared by the
// Direct3D 12 present hook (gpu\framegen.cpp) and the Vulkan one (gpu\low_latency.cpp), on every platform.
//
// With VSYNC ON and the display's refresh a whole multiple N (1-4) of the game's frame rate (60 on a 60 / 59.94 /
// 120 / 180 / 240 Hz display), the game loop is paced by every N-th vblank of the display instead of the guest
// vblank's 60.000 Hz host clock (game\loop_rate.cpp, Pacing::kDisplay; each iteration advances its measured time,
// so the game's speed is unchanged), and each frame's present is placed on the display's grid: at N >= 2 it waits
// for a mid-refresh slot N refreshes after the last (the phase lock, which also holds each frame for N
// refreshes where the API has no sync interval N), at N = 1 it goes as drawn. The loop's start is steered so the
// frames arrive with the most margin. The grid: Windows, a thread on IDXGIOutput::WaitForVBlank of the game's
// display (either graphics API); elsewhere, the times the Vulkan presents were shown (VK_KHR_present_wait), since
// 0.7.7's only with fm4_present_grid_from_presents (under gamescope they are no refresh grid).
// Since 0.7.7 (gpu\display_pacing_plan.h) the slot while the loop follows the display is planned from the
// vblank the frame before goes up at, and the frames arrive earlier before it: the GPU work has 1.2 to 1.7 refreshes
// at N >= 2 as the GPU's measured frames need (one in 0.7.6) and 0.95 of the refresh at N = 1 (half in 0.7.6).
#pragma once

#include <cstdint>

#include "gpu/display_pacing_plan.h"

namespace fm4::display_pacing {

int64_t QpcNow();
double QpcPerMs();
inline double QpcMs(int64_t ticks) { return double(ticks) / QpcPerMs(); }
// Waits until QPC `until`: a high-resolution timer to about half a millisecond before, then spins.
void WaitUntilQpc(int64_t until);

// The exact refresh rate of the game's display (Hz; 0 unknown), read every 2 s on a thread of its own (Windows:
// QueryDisplayConfig's fraction, so 119.88 and 120 are told apart; elsewhere SDL's mode). Any thread, never waits.
double ExactRefresh();
// The same, asked now (a display query: milliseconds). Windows only; 0 elsewhere.
double QueryExactRefresh();
// The refreshes a frame at `frame_hz` takes on a display at `refresh_hz` when that is a whole number from 1 to 4
// within 0.5 %, else 0.
uint32_t CadenceInterval(double refresh_hz, double frame_hz);

// The display's vblank grid: the QPC of one vblank, the QPC ticks between two (0: no grid), the newest vblank seen.
struct Grid {
  double origin = 0.0;
  double period = 0.0;
  int64_t newest = 0;
};
// The grid now; asking keeps its source running (it idles 2 s after the last ask). Any thread.
Grid DisplayGrid();
// A grid that is there and has seen a vblank in the last 100 ms.
bool GridFresh(const Grid& grid, int64_t now);
// A present was shown at QPC `t` (the Vulkan hook's VK_KHR_present_wait waits): the grid's samples where the
// platform has no vblank wait of its own (or with the development build's fm4_debug_vblank_from_presents).
void NotePresentShown(int64_t t);
// Whether the grid comes from the shown presents (NotePresentShown) here.
bool GridFromPresents();
// Whether the display's vblank grid is used here (ShownPresentGridUsed): always on Windows; on Linux and
// the Deck only with fm4_present_grid_from_presents, else no grid - the game loop on the vblank, presents as drawn.
bool DisplayGridUsed();

// The loop's side (game\loop_rate.cpp): the grid, N and the start offset after a vblank (QPC ticks) while the present
// path offers the cadence, else false. Game thread, each loop iteration.
struct LoopCadence {
  double origin = 0.0, period = 0.0, offset = 0.0;
  uint32_t n = 0;
  int slip = 0;  // refreshes the loop's start moves from now on (+ later), taken by this call
};
bool GetLoopCadence(LoopCadence* out);

// A frame's GPU time (the native renderer's, every frame it finishes; the GPU thread): how early the plan has frames
// arrive (LeadFor).
void NoteGpuFrame(double gpu_ms);

// The present path's side: one per presenter, called on its presenting thread before each present.
class Pacer {
 public:
  struct Frame {
    uint32_t n = 0;          // the refreshes a frame (CadenceInterval) with VSYNC ON; 0: not a whole fraction / off
    bool new_frame = false;  // the guest output's first present
    bool ui = false;         // a UI paint (the UI thread's): left alone
    bool vrr = false;        // the display refreshes with VRR now: no grid to follow
  };
  struct Outcome {
    int64_t hold = 0;  // QPC ticks the present was held
    int late = 0, early = 0;  // the slot's re-anchors
    bool locked = false;      // the slot was used
    bool display = false;     // the loop is paced by the display
  };
  // `who` names the API in the log lines ("Direct3D 12", "Vulkan").
  explicit Pacer(const char* who) : who_(who) {}
  Outcome Before(const Frame& f);

 private:
  Outcome Lock(const Frame& f, bool display, const Grid& grid, int64_t now);
  Outcome PlanDisplay(const Frame& f, const Grid& grid, int64_t now);
  void ResetPlan() {
    planner_.Reset();
    steer_.Reset();
    lead_ = 0.0;
  }

  const char* who_;
  // The slot planned from the vblank the frame before goes up at (fm4_present_display_plan) and the loop's steering;
  // the plan's logged cadence.
  SlotPlanner planner_;
  PhaseSteer steer_;
  uint32_t plan_logged_n_ = 0;
  // The arrival's lead now (refreshes; moves toward LeadFor's a little each frame), the one last logged and when.
  double lead_ = 0.0, lead_logged_ = 0.0;
  int64_t lead_logged_at_ = 0;
  // The slot: the grid point of the last locked present, its interval and time; the logged state (0 none, 1 waiting
  // for vblanks, 2 locked, 3 off with VRR, 4 the loop paced by the display, 5 the same with the plan).
  int64_t lock_j_ = 0, lock_last_call_ = 0;
  uint32_t lock_n_ = 0;
  bool lock_anchored_ = false;
  int lock_state_ = 0;
  int early_run_ = 0;
  // The phase control: whether it has a first error, and the averaged error (refreshes).
  bool phase_init_ = false;
  double phase_error_ = 0.0;
};

}  // namespace fm4::display_pacing
