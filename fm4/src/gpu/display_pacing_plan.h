// The present slot's plan for VSYNC ON at a whole number of refreshes a
// frame (gpu\display_pacing.h). Pure arithmetic on the display's vblank
// grid in refreshes (vblank k at time k), so that it is unit-tested
// with a model of the swap chain (gpu\display_pacing_test.cpp).
//
// Why (GitHub issue 50, 0.7.6): a frame's GPU work must be done by the vblank it goes up at. 0.7.6 steered each frame
// to arrive a refresh before that vblank and called Present() half a refresh before it, so the GPU had one refresh
// from the frame's arrival (8.3 ms at 120 Hz; half a refresh at 60 on a 60 Hz screen). The reporter's 2080 Ti needed
// ~8 ms of 8.3: frames went up a refresh late, "called on time, 4.2 ms before the refresh it missed", one every 3-20
// s. Measured on this PC: in a window the swap chain put a frame up at the first vblank after its call
// (the desktop composing: the second; sync interval 2 did not hold a frame called early), so where the call goes
// decides the vblank, and the GPU's time is how long before the call the frame arrives plus the rest of that refresh.
// The plan now has frames arrive earlier and calls early in the last refresh before their vblank, each call planned
// from the vblank the frame before goes up at.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fm4::display_pacing {

// Where a frame's Present() goes, `after` the vblank the frame before it goes up at (refreshes), and how far before
// that the game loop steers the frame's arrival at the least (`lead`; LeadFor). The frame's GPU work then has lead +
// (n - after) refreshes, and the presenting thread waits `lead`.
//  - n >= 2: the call three tenths into the last refresh before the frame's vblank (0.7.6: the middle), the frame
//    arriving half a refresh to a refresh earlier: the GPU work has 1.2 to 1.7 refreshes (10-14.2 ms at 120 Hz;
//    0.7.6 one).
//  - n = 1: three tenths into the refresh, arriving a twentieth after its start: the GPU work has 0.95 of the refresh
//    (15.8 ms at 60 Hz; 0.7.6 presented each frame as drawn at the middle of a refresh: half).
// The call never closer than three tenths of a refresh after a vblank, so a jitter does not put it before one.
struct SlotTiming {
  double after = 0.5;
  double lead = 0.5;
};

// Whether the display's vblank grid is used at all (0.7.7). Windows has a vblank wait of its own
// (IDXGIOutput::WaitForVBlank), and there a grid from the shown presents is only the development build's test aid,
// asked for: always used. Elsewhere (Linux, the Deck) the grid could come only from the times the presents were shown
// (VK_KHR_present_wait), and under gamescope those are no refresh grid: measured on the Deck, at 90 Hz nine in
// ten sat 11-20 ms off any 90 Hz grid, and at 60 Hz the grid fitted to them ran at 59.86-59.90 Hz against gamescope's
// 60.000, following the game loop it paced. With the loop on it the game fell to a steady 20 fps for seconds at a time
// and flipped between it and the vblank every few seconds. So there it is used only when asked for
// (fm4_present_grid_from_presents); without it the loop keeps the Xbox 360's vblank and each frame is presented as drawn,
// as in 0.7.6 on the Deck.
inline bool ShownPresentGridUsed(bool windows, bool asked_for) { return windows || asked_for; }

inline SlotTiming SlotTimingFor(uint32_t n) {
  if (n <= 1) return {0.3, 0.25};
  return {double(n) - 0.7, 0.5};
}

// The lead at n >= 2 for a GPU whose frames take up to `gpu` refreshes (the 98th percentile of the last ~2 s: the
// 95th left the model's 3 % of heavier frames late; 0 not known), `margin` refreshes kept spare: the GPU work's time a
// tenth over that plus the margin, from 0.7.6's half a refresh up to a refresh. Not more than needed: the presenting thread is the GPU command thread, and the game's
// render thread waits for the previous swap, so a long wait takes from the next frame's slack - with a whole refresh
// at 60 on 120 Hz (measured in a window, the 5080 at ~4 ms) the frames' arrivals spread more (99th
// percentile 19.2 ms against 18.3, 31 frames over 20 ms in 90 s against 7). n = 1: SlotTimingFor's.
inline double LeadFor(uint32_t n, double gpu, double margin) {
  const SlotTiming t = SlotTimingFor(n);
  if (n <= 1) return t.lead;
  return std::clamp(gpu * 1.1 + margin - (double(n) - t.after), t.lead, 1.0);
}

class SlotPlanner {
 public:
  struct Plan {
    double call = 0.0;   // when to call Present() (refreshes; never before the arrival)
    int64_t due = 0;     // the vblank the frame should go up at
    bool fresh = false;  // a new start: no slot before (the first frame, a gap, n changed, the frames far off)
  };

  void Reset() { *this = SlotPlanner(); }
  bool anchored() const { return anchored_; }
  uint32_t n() const { return n_; }
  // The next frame's slot (refreshes), valid while anchored.
  double NextSlot() const { return double(last_due_) + SlotTimingFor(n_).after; }

  // A new frame arrived at `now` (refreshes); `lead`: the arrival's target before the slot (LeadFor).
  Plan PlanFrame(double now, uint32_t n, double lead) {
    Plan p;
    const SlotTiming t = SlotTimingFor(n);
    bool fresh = !anchored_ || n != n_ || now - last_call_ > 4.0 * double(n);
    // The plan more than a frame ahead of its lead: start again. (A frame early by up to a frame - two close together
    // after a hitch - waits for its slot: called earlier it would go up before the frame before had its n refreshes.)
    if (!fresh && double(last_due_) + t.after - now > lead + double(n) + 0.5) fresh = true;
    const int64_t prev = fresh ? int64_t(std::ceil(now - t.after)) : last_due_;
    p.fresh = fresh;
    p.call = std::max(now, double(prev) + t.after);
    // n after the frame before, or the next vblank a quarter refresh past the call (a later call cannot make the
    // vblank just after it).
    p.due = std::max(prev + int64_t(n), int64_t(std::floor(p.call + 0.25)) + 1);
    last_due_ = p.due;
    last_call_ = p.call;
    n_ = n;
    anchored_ = true;
    return p;
  }

 private:
  bool anchored_ = false;
  uint32_t n_ = 0;
  int64_t last_due_ = 0;  // the newest planned frame's vblank
  double last_call_ = 0.0;
};

// The loop's side: from each new frame's arrival against its target (`err`, refreshes: the planned slot less the lead,
// positive late), a fine step of the loop's start offset (refreshes, to subtract) and whole-refresh slips of its start.
// A frame a refresh or more off its target two frames in a row (a start, the plan moved by a late frame, the loop
// re-anchored after a hitch) slips the loop by that many refreshes at once instead of the fine steps' seconds; after a
// slip the next frames are not measured (they were under way before it).
struct PhaseSteer {
  bool init = false;
  double avg = 0.0;
  int want = 0, run = 0, quiet = 0;

  void Reset() { *this = PhaseSteer(); }

  // measured: `err` is valid. Returns the fine step (refreshes, to subtract from the offset; 0 none) and sets *slip
  // (refreshes, + the loop starts later).
  double Step(double err, bool measured, uint32_t n, int* slip) {
    *slip = 0;
    if (quiet > 0) {
      --quiet;
      return 0.0;
    }
    if (!measured) return 0.0;
    if (std::abs(err) >= 0.75) {
      const int most = int(std::max<uint32_t>(n, 1));
      const int w = std::clamp(-int(std::lround(err)), -most, most);
      run = (w == want) ? run + 1 : 1;
      want = w;
      if (run >= 2) {
        *slip = w;
        run = 0;
        quiet = 3;
      }
      return 0.0;
    }
    run = 0;
    const double e = std::clamp(err, -0.5, 0.5);
    if (!init) {
      init = true;
      avg = e;
    } else {
      avg += 0.05 * (e - avg);
    }
    return avg * 0.05;
  }
};

}  // namespace fm4::display_pacing
