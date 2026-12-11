// A new install's first-run INTERNAL RESOLUTION: the guess by the
// graphics card before the first frame, and the pick from the opening race's measured GPU time. Plain data and
// arithmetic, no SDK: app\first_run_resolution.cpp runs it in the game, fm4_first_run_pick_test checks it.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::first_run {

// INTERNAL RESOLUTION's values (fm4_renderer_resolution_scale): 0 MATCH DISPLAY, 1 DEFAULT (1280x720, the Xbox
// 360's), 2-4 that many times 720 rows.
constexpr int kMatchDisplay = 0, kDefault = 1;

// The GPU-time budget a pick must keep in the opening race, ms a frame: a 16.7 ms frame over the 1.25x margin the
// heaviest measured scenes need (13.3 ms), lowered to 10 so their 1 % slowest frames (1.2-1.3x the mean) stay inside
// 16.7 too.
constexpr double kBudgetMs = 10.0;

// The guess by card: the rows (720 times this, 1-3) a graphics card of that name and video memory starts its opening
// race at, before anything is measured, and in words why. Unknown cards 1 (720p).
struct CardGuess {
  int scale = 1;
  std::string why;
};
CardGuess GuessByCard(std::string_view name, double memory_gb);

// The MATCH DISPLAY scale of a screen `height` rows tall: the one whose 720 * scale is nearest, 1-4 (as
// app\user_settings.cpp's DisplayRenderScale).
int MatchScale(int height);

// GPU time at `pixels` (width * height drawn) over 1280x720's, interpolated by pixel count between the measured
// points; 0 past the last measured point (not predicted). At or under 1280x720's pixels 1.
double CostFactor(int64_t pixels);

// An INTERNAL RESOLUTION choice the pick may take and the size it draws.
struct Choice {
  int setting = kDefault;  // fm4_renderer_resolution_scale
  int scale = 1;           // rows: 720 * scale (1080 and 1800 rows: 2 and 3, their card class)
  int width = 1280, height = 720;
  int64_t pixels() const { return int64_t(width) * height; }
};
// The choices at or under the screen's resolution, smallest first: DEFAULT, the sizes 2-4 under the screen's MATCH
// DISPLAY scale `match_scale`, then MATCH DISPLAY itself (the screen's own resolution; none apart when it is 1).
// `columns(scale)`: the columns per guest column INTERNAL RESOLUTION draws at that scale (the screen's shape).
std::vector<Choice> Choices(int match_scale, const std::function<int(int scale)>& columns);
// The same with the exact scales: MATCH DISPLAY is the screen's own size (`match_width` x `match_height`, the
// frame at ASPECT RATIO's shape), offered when it is more than 1280x720; the sizes 1080, 1440, 1800, 2160, 2880 rows
// (settings 5, 2, 6, 3, 4) are offered under its rows, `width_at(setting)` pixels wide (the screen's shape), smallest
// first. For the card's guess 1080 rows count as 2, 1800 as 3, MATCH DISPLAY as MatchScale(match_height).
std::vector<Choice> ExactChoices(int match_width, int match_height, const std::function<int(int setting)>& width_at);

// What a start does (only a truly fresh install counts as new). `settings_saved`: the
// fm4.user.toml in use sets a key the settings pages own - a saved page, or the window's place, which every normal
// quit writes (setup's own lines, the profile to play as, do not count); `profile_exists`: the signed-in profile
// has a save folder.
enum class StartKind {
  kNone,             // an install that has run: left as it is, nothing guessed or written
  kGuessAndMeasure,  // fresh, no profile yet: the card's guess for this run, the opening race measured
  kMeasureOnly,      // fresh settings with a profile already there (setup's Xbox 360 import, or a first start cut
                     // short): the run as fm4.toml sets it; the opening race measured if it comes, the card's guess
                     // saved if the mode select comes first
};
StartKind KindOfStart(bool settings_saved, bool profile_exists);

// The opening race's guess: the largest choice with at most `card_scale` rows that CostFactor knows; DEFAULT at least.
Choice GuessChoice(const std::vector<Choice>& choices, int card_scale);

// The pick: the largest choice whose predicted GPU time (`measured_ms` at `measured_pixels`, times CostFactor's ratio)
// is at most kBudgetMs; DEFAULT when none is (the floor). `predicted_ms` the pick's, `why` in words.
struct Pick {
  Choice choice;
  double predicted_ms = 0;
  std::string why;
};
Pick PickChoice(const std::vector<Choice>& choices, double measured_ms, int64_t measured_pixels);

}  // namespace fm4::first_run
