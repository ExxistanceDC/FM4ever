// The benchmark: PC GRAPHICS > RUN BENCHMARK plays a replay of
// the Amalfi Coast with a full grid, measures every frame of a
// fixed window, and shows the results. See benchmark.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <rex/ppc/context.h>

namespace fm4::benchmark {

// The signed-in profile's save folder (<content root>\<xuid>\<title>): a run leaves its files as
// they were (ReXApp::OnPostSetup).
void SetProfileFolder(const std::filesystem::path& folder);

// The RUN BENCHMARK row is on (fm4_benchmark_row) and its replay package is there (any thread).
bool Available();

// The host folder of the profile's "replay" package while a run loads its replay - the benchmark's
// own package, so the game's replay theater sees only that replay and the player's MY REPLAYS is
// not touched - else empty (the content manager's path override, ReXApp::OnPostSetup).
std::filesystem::path ReplayPackagePath(uint32_t content_type, const std::string& file_name);

// SAVE on the RUN BENCHMARK row (guest thread, CHudOptions' SAVE, after the page saved and was
// closed): starts the run from `profile_screen`, the CMyProfile that opened the page.
void Start(PPCContext& ctx, uint8_t* base, uint32_t profile_screen);

// CamMgr::SetActiveCamera's camera type (game\camera_cuts.cpp): while the benchmark's replay plays,
// the replay's TV cameras (types 12-14) become the chase camera (type 0, FollowCam), the same
// view on every run; any other type, or no run, is returned as it is.
uint32_t ReplayCamera(uint32_t type);

// A run is under way (from Start until the race has been left).
bool Active();

// The run's replay is drawn every game frame: from the replay's start until its window
// has been measured (or the run ends any other way), gpu\render_rate.cpp draws every game frame
// and game\loop_rate.cpp paces the loop as in a race, by the FRAME RATE and VSYNC
// (before it, as UNLIMITED with VSYNC off). Any thread.
bool DrawsEveryFrame();
// A run with fm4_benchmark_uncapped off (development: as earlier) keeps the replay at the
// Xbox 360's 30 fps whatever FRAME RATE says (gpu\render_rate.cpp). Any thread.
bool PinsReplayRate();

// fm4_benchmark_autorun: the game boots straight into the benchmark (game\movie_skip.cpp skips every
// movie as soon as it plays).
bool AutorunMovies();

// ForzaUI::CMainMenu's per-frame input (sub_82554410, hooked in game\thumbnail_render.cpp), before
// it runs: the unattended run's walk presses on the career menu only once it takes input.
void OnMainMenuInput(uint8_t* base, uint32_t screen);

// PC GRAPHICS's input (game\pc_settings_menu.cpp): true once when the page has just been opened
// again by a run that is ending, so the focus goes back to RUN BENCHMARK.
bool TakeReturnFocus();

// The benchmark's synthetic pad (app\scripted_input.cpp): while a run drives, the buttons and the
// right trigger it holds; false when no run is under way (the pad is then not connected).
bool PadState(uint16_t* buttons, uint8_t* right_trigger);

// The recorder's inputs, on the GPU command processor thread. At every swap: its time (steady
// clock, ns) and the presents to the display since the last swap (gpu\frame_timing.cpp); then what
// the frame cost the renderer (gpu\shadow_capture.cpp, after OnSwap for the same swap).
bool Recording();
void OnSwap(int64_t time_ns, const std::vector<int64_t>& present_times_ns);
struct FrameCost {
  double wall_ms = 0, cpu_ms = 0, record_ms = 0, submit_ms = 0, gpu_ms = 0, draws = 0;
};
void OnFrameCost(const FrameCost& cost);

}  // namespace fm4::benchmark
