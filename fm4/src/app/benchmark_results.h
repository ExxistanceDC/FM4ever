// The benchmark's results page (game\benchmark.cpp): an ImGui page in FM4's look (the
// panels of the text entry pop-ups), over black (the run's replay paused under it).
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::benchmark_results {

struct Results {
  std::string when;     // " "
  std::string summary;  // the line under the title: what ran, how long, when
  double seconds = 0;   // measured
  size_t frames = 0;
  bool complete = true;  // the whole window was measured
  // LOAD's base: the game's frame time at its rate (33.3 in a replay at 30), or with every frame
  // drawn the measured mean frame.
  double budget_ms = 0;
  int replay_fps = 30;     // the rate the replay was drawn at: 30 (Xbox 360), 60, -1 every frame
  bool every_frame = false;  // The replay drawn every game frame
  double slow_ms = 0;      // a frame over this is slow (1.5 x budget at 30; 2 x median every frame)
  double graph_line_ms[2] = {};  // the graph's two reference lines (red, grey)
  // What it ran at: the player's PC DISPLAY > FRAME RATE as the page shows it (DEFAULT,
  // 60, 120, UNLIMITED, ...) and VSYNC; the most frames a second the game allowed (0 no limit, -1
  // not known); the two as the page words them ("FRAME RATE 60, VSYNC ON"); and, when the run had
  // a limit, how to measure without one (else empty).
  std::string frame_rate;
  bool vsync = false;
  int cap_fps = -1;
  std::string rate_line;
  std::string max_note;
  std::string replay;      // the replay's track ("the Amalfi Coast")
  int window_seconds = 0;  // the window it measures (fm4_benchmark_seconds)
  // The game's frames.
  double frame_ms_mean = 0, fps = 0;
  double low1_ms = 0, low1_fps = 0, low01_fps = 0;  // the slowest 1% / 0.1% of the frames
  double p50_ms = 0, p95_ms = 0, p99_ms = 0, max_ms = 0;
  size_t slow_frames = 0;  // over slow_ms
  // The start (the first 15 s).
  double start_fps = 0, start_low1_fps = 0, start_gpu_ms = 0, start_cpu_ms = 0;
  // Per frame: the renderer's GPU time (upscaling included when on), the
  // GPU command processor thread's CPU time, and the whole process's CPU time (every thread).
  double gpu_ms = 0, gpu_p95_ms = 0, cpu_ms = 0, cpu_p95_ms = 0, process_cpu_ms = 0;
  std::string gpu_extra;  // what the GPU time holds that was on: "FSR 3.1.5 included", or empty
  // LOAD: the busier of GPU and the render thread's CPU as a share of budget_ms (capped: 95th
  // percentiles; uncapped: means); load_by names it ("GPU" / "CPU").
  double load_pct = 0;
  std::string load_by;
  double possible_fps = 0;  // 1000 / the slower of GPU and CPU (means)
  double present_rate = 0;  // images sent to the display per second
  // Frame generation: whether its setting was on, and the images a second it showed
  // (drawn and generated) and of them generated; 0 when it did not run.
  bool framegen_on = false;
  double shown_rate = 0, generated_rate = 0;
  std::vector<float> frame_ms;  // for the graph
  std::string settings_line;    // the settings that matter, one line
  std::vector<std::pair<std::string, std::string>> settings;  // every setting: NAME, VALUE
  std::string hardware;  // GPU and CPU
  // The run before, if any (history.csv).
  bool has_previous = false;
  std::string previous_when;
  double previous_fps = 0, previous_frame_ms = 0, previous_low1_fps = 0, previous_gpu_ms = 0,
         previous_cpu_ms = 0;
  std::string previous_note;  // runs measured another way (rate, VSync, replay), not compared
  std::string profile;               // what the run did to the profile
  std::string file;                  // the results file
  std::vector<std::string> details;  // the DETAILS view's lines
};

// ReXApp::OnPostSetup: the app context the page is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// Opens the page (any thread); it closes on A, B, Enter or Escape (Y switches to the details; X
// saves the results as a text file in the screenshots folder), the guest's pad blocked
// while it shows.
void Show(Results results);
bool Showing();

// The loading screen over the benchmark's walks through the menus (any thread): FM4's own, the one
// it shows going back to the menus, drawn from the game's pictures over the whole window so the
// player does not see the menus being driven; `text` is its line (empty: as it was). HideCover
// fades it out.
void ShowCover(std::string_view text = {});
void HideCover();

// Quits the game cleanly: the window closes as if the player had closed it (any thread; the
// unattended benchmark, fm4_benchmark_autorun_exit, and the controller's quit).
void RequestQuit();

}  // namespace fm4::benchmark_results
