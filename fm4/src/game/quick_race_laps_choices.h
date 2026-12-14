// The choices of Quick Race's settings dialog (app\laps_dialog.cpp), header-only for the unit test
// (quick_race_laps_test.cpp):
//   LAPS (every count, GitHub issue 17): 1 to 75, one at a time (75 the top of the
//     game's own Split Screen LAPS spinner, sub_8265D928(1, 0x4B, 1) on its lobby page). The track's own count
//     (Tracks.QuickRaceLapCount) is always among them: a count outside the range is put in at its place. A held
//     left / right steps by one, then by five once held a while (HeldSteps).
//   GRID (GitHub issue 16; down to 2 cars since the follow-up, GitHub issue 64): a field of 2 to
//     16 (MAX) cars, shown as NUMBER OF OPPONENTS 1 to 15 (11 the DEFAULT, the Xbox 360's 12 cars), opening on
//     ENHANCEMENTS > GRID SIZE's; another number is that Quick Race's alone (game\grid_size.cpp).
//   Y DEFAULTS puts LAPS at its DEFAULT and GRID at GRID SIZE's field (Defaults).
//   Hot Lap (GitHub issue 52): LAPS opens on UNLIMITED (kUnlimited), the Xbox 360's endless session and
//     its DEFAULT, first in the list before 1 (one step right gives 1 lap); a number ends the session after it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace fm4::quick_race_laps {

inline constexpr int kFewestLaps = 1, kMostLaps = 75;
// Hot Lap's UNLIMITED: no count passed to the hot-lap builder (the game's own endless session).
inline constexpr int kUnlimited = 0;

// The counts offered for a track whose own count is `own` (0 or less: none known), ascending; with `unlimited`
// (Hot Lap) kUnlimited first.
inline std::vector<int> Choices(int own, bool unlimited = false) {
  std::vector<int> out;
  out.reserve(size_t(kMostLaps) + 2);
  if (unlimited) out.push_back(kUnlimited);
  for (int laps = kFewestLaps; laps <= kMostLaps; ++laps) out.push_back(laps);
  if (own > 0 && std::find(out.begin(), out.end(), own) == out.end()) {
    out.insert(std::lower_bound(out.begin(), out.end(), own), own);
  }
  return out;
}

// The count marked DEFAULT and opened on when nothing is chosen: UNLIMITED in Hot Lap, else the track's own.
constexpr int DefaultLaps(int own, bool unlimited) { return unlimited ? kUnlimited : own; }

// The choice held for the track from the kept count `laps`: 0 when it is the mode's DEFAULT (nothing chosen), else
// `laps`. In Hot Lap 0 is UNLIMITED itself, so the track's own count kept there is a choice like any number.
constexpr int Chosen(int laps, int own, bool unlimited) { return laps == DefaultLaps(own, unlimited) ? 0 : laps; }

// The count the dialog opens on: the held choice `chosen` (0: none), else the DEFAULT.
constexpr int Opening(int chosen, int own, bool unlimited) { return chosen > 0 ? chosen : DefaultLaps(own, unlimited); }

// The count the hot-lap builder is given for a circuit: the held choice, else none (0: UNLIMITED, the game's own
// endless session; the 360's Hot Lap).
constexpr int HotLapCount(int chosen) { return chosen > 0 ? chosen : kUnlimited; }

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

// A step of `size` counts: 1 as Step; a larger one goes to the next count in that direction that is a multiple
// of `size` (13 -> 15 -> 20 right, 13 -> 10 -> 5 left), else to that end. The ends stay.
inline int StepBy(const std::vector<int>& choices, int index, int direction, int size) {
  if (choices.empty()) return 0;
  const int last = int(choices.size()) - 1;
  index = std::clamp(index, 0, last);
  if (size <= 1) return Step(choices, index, direction);
  for (int i = index + direction; i >= 0 && i <= last; i += direction) {
    if (choices[size_t(i)] % size == 0) return i;
  }
  return direction < 0 ? 0 : last;
}

// A held left or right: the press steps by one; held kDelay, it repeats by one every kOnesEvery; held kFivesAfter,
// by five every kFivesEvery. 1 to 75 held through takes about 2.7 s; a tap moves one.
struct HeldSteps {
  static constexpr double kDelay = 0.40, kOnesEvery = 0.07, kFivesAfter = 1.40, kFivesEvery = 0.09;
  bool held = false;
  double since = 0.0, next = 0.0;
  // The step this frame: 0 none, else its size (1 or 5). `now` in seconds.
  int Update(bool down, double now) {
    if (!down) {
      held = false;
      return 0;
    }
    if (!held) {
      held = true;
      since = now;
      next = now + kDelay;
      return 1;
    }
    if (now < next) return 0;
    const bool fives = now - since >= kFivesAfter;
    next = now + (fives ? kFivesEvery : kOnesEvery);
    return fives ? 5 : 1;
  }
};

// Which rows the dialog has for the focused track:
// a circuit LAPS and, in Quick Race, GRID; a point-to-point track (Tracks.RibbonConfiguration 2: the stages) in
// Quick Race GRID only, LAPS shown at 1 and greyed (the race builder runs such a track once); drag (3), soccer (4)
// and a point-to-point Hot Lap (no other cars) no dialog.
enum class Rows { kNone, kLaps, kLapsAndGrid, kGridOnly };
inline constexpr int kRibbonPointToPoint = 2;
constexpr Rows RowsFor(bool quick_race, bool circuit, int ribbon) {
  if (circuit) return quick_race ? Rows::kLapsAndGrid : Rows::kLaps;
  return quick_race && ribbon == kRibbonPointToPoint ? Rows::kGridOnly : Rows::kNone;
}

// A row step up (-1) or down (+1) among the selectable rows first..last; the ends stay (the end sound).
constexpr int StepRow(int row, int direction, int first, int last) {
  const int to = row + direction;
  return to < first ? first : to > last ? last : to;
}

// GRID: 2 to 16 cars (follow-up, GitHub issue 64, the lowest one opponent).
// The row is NUMBER OF OPPONENTS and shows the field less the player's car:
// 1 to 15, 11 marked DEFAULT (the Xbox 360's 12-car field), 15 MAX (16
// cars). The row opens on the setting's field. The fields are cars here and
// everywhere else in the code; only the row shows opponents (Opponents).
inline constexpr int kGridChoices[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
inline constexpr int kGridCount = int(sizeof(kGridChoices) / sizeof(kGridChoices[0]));
inline constexpr int kGridDefaultCars = 12;  // marked DEFAULT: the Xbox 360's Quick Race field

// The number the row shows for a field of `cars`: the opponents (every car but the player's).
constexpr int Opponents(int cars) { return cars - 1; }

// The index of field `cars` among kGridChoices; DEFAULT's (12) for a field not offered.
inline int GridIndexOf(int cars) {
  int fallback = 0;
  for (int i = 0; i < kGridCount; ++i) {
    if (kGridChoices[i] == cars) return i;
    if (kGridChoices[i] == kGridDefaultCars) fallback = i;
  }
  return fallback;
}

// The field kept from the row: `shown` cars (2-16) against the setting's `setting` cars (12-16) - 0 (no override, the
// setting applies, as for a row never touched) when they are the same, else `shown`.
constexpr int KeptGrid(int shown, int setting) { return shown == setting ? 0 : shown; }

// Y DEFAULTS (then): LAPS the track's own count `own`, marked DEFAULT - in Hot
// Lap (`unlimited`) UNLIMITED, its DEFAULT - (a fixed LAPS, a point-to-point
// track's 1, stays at `laps`); GRID the ENHANCEMENTS > GRID SIZE field `setting`
// (12-16), the number the row opens on when this track has no choice of its own
// - kept, it is no override (KeptGrid). Indices into Choices(own, unlimited) and
// kGridChoices; the dialog stays open (A keeps, B cancels as before).
struct RowValues {
  int laps = 0, grid = 0;
};
inline RowValues Defaults(const std::vector<int>& choices, int own, int laps, bool laps_fixed, int setting,
                          bool unlimited = false) {
  int to = laps;
  if (!laps_fixed && (unlimited || own > 0)) to = IndexOf(choices, DefaultLaps(own, unlimited));
  return {to, GridIndexOf(setting)};
}

}  // namespace fm4::quick_race_laps
