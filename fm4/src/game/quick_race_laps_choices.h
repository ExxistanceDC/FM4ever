// The lap counts Quick Race's LAPS row offers (the player's range): 1 to 10 one
// at a time, then 15, 20, 25, 30, 40, 50, 60, 75 (the top of the game's own Split Screen LAPS spinner,
// sub_8265D928(1, 0x4B, 1) on its lobby page). The track's own count (Tracks.QuickRaceLapCount) is
// always among them: a count outside the list is put in at its place. Header-only for the unit test
// (quick_race_laps_test.cpp).
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace fm4::quick_race_laps {

inline constexpr int kChoices[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 20, 25, 30, 40, 50, 60, 75};

// The counts offered for a track whose own count is `own` (0 or less: none known), ascending.
inline std::vector<int> Choices(int own) {
  std::vector<int> out(std::begin(kChoices), std::end(kChoices));
  if (own > 0 && std::find(out.begin(), out.end(), own) == out.end()) {
    out.insert(std::lower_bound(out.begin(), out.end(), own), own);
  }
  return out;
}

// The index of `laps` in `choices`; a count not offered gives the nearest offered one below it (the
// first when there is none below).
inline int IndexOf(const std::vector<int>& choices, int laps) {
  int index = 0;
  for (size_t i = 0; i < choices.size(); ++i) {
    if (choices[i] <= laps) index = int(i);
  }
  return index;
}

// A step left (-1) or right (+1) from `index`; the ends stay (FM4's own lists do not wrap).
inline int Step(const std::vector<int>& choices, int index, int direction) {
  if (choices.empty()) return 0;
  return std::clamp(index + direction, 0, int(choices.size()) - 1);
}

}  // namespace fm4::quick_race_laps
