// BASE RESOLUTION's steps at the screen's shape and how a
// value saved before them maps onto them. Plain arithmetic, no SDK: app\user_settings.cpp uses it,
// fm4_graphics_presets_test checks it.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace fm4::settings {

// INTERNAL RESOLUTION's saved values (fm4_renderer_resolution_scale): 0 MATCH DISPLAY, 1 DEFAULT (1280x720), 2-4 that
// many times 720 rows, and with the exact scales 5 = 1.5 times (1080 rows) and 6 = 2.5 times (1800 rows) - after 2-4 so
// that no saved value changes meaning.
inline constexpr int kInternalResolutionMax = 6;
struct Rows {
  uint32_t p = 1, q = 1;  // rows = 720 * p / q
};
// The rows of setting 2-6 (others: 1x). Without the exact scales 5 and 6 draw the next whole step up: 2 and 3.
inline Rows InternalResolutionRows(int setting, bool exact) {
  if (setting == 5) return exact ? Rows{3, 2} : Rows{2, 1};
  if (setting == 6) return exact ? Rows{5, 2} : Rows{3, 1};
  if (setting >= 2 && setting <= 4) return Rows{uint32_t(setting), 1};
  return Rows{};
}
// The menu's choices as saved values, in the menu's order: MATCH DISPLAY, DEFAULT, then the sizes smallest first
// (with the exact scales 1080, 1440, 1800, 2160, 2880 rows; without them 1440, 2160, 2880).
inline std::vector<int> InternalResolutionOrder(bool exact) {
  if (exact) return {0, 1, 5, 2, 6, 3, 4};
  return {0, 1, 2, 3, 4};
}
// A saved value's place in that list (a value the list lacks, 5 or 6 without the exact scales, at the step it draws).
inline int InternalResolutionChoice(int value, bool exact) {
  if (!exact && value == 5) value = 2;
  if (!exact && value == 6) value = 3;
  const std::vector<int> order = InternalResolutionOrder(exact);
  for (size_t i = 0; i < order.size(); ++i) {
    if (order[i] == value) return int(i);
  }
  return value < 0 ? 0 : 1;  // (out of range: DEFAULT, as the setting's range check does)
}

// fm4_renderer_base_resolution's settings 1-5 - ULTRA QUALITY, QUALITY, BALANCED, PERFORMANCE, ULTRA PERFORMANCE - as
// the share of the output drawn per side (the upscalers' usual modes; ULTRA QUALITY the player's, so the
// earlier 75-87 % choices keep their meaning); 0 is FULL.
inline constexpr double kExactSceneShares[] = {1.0, 0.77, 2.0 / 3.0, 0.58, 0.5, 1.0 / 3.0};
inline constexpr int kExactSteps = 5;

// The step for a BASE RESOLUTION saved before the steps (fm4_renderer_fsr_scene_scale): `share` is the share per side
// its menu showed (the percentage: 50 % is 0.5), 0 or less for FULL or a raster that did not apply. The nearest step
// below FULL - a scene the player chose to draw smaller stays smaller - or FULL for FULL.
inline int StepForShare(double share) {
  if (!(share > 0.0)) return 0;
  int best = 1;
  for (int s = 2; s <= kExactSteps; ++s) {
    if (std::abs(share - kExactSceneShares[s]) < std::abs(share - kExactSceneShares[best])) best = s;
  }
  return best;
}

}  // namespace fm4::settings
