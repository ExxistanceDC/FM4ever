// A setting that applies only from the next start, and what the benchmark's results say of it: the
// value the run ran with, and the saved value it changes to after a restart. Header-only, no game state, so the
// unit test (next_start_label_test.cpp) builds it alone.
#pragma once

#include <string>
#include <string_view>

namespace fm4::settings {

// The line under the description of every row that applies only from the next start
// (then for the rest of the pages' such rows). On a line of its own, in the
// description's own face, in the text engine's colour markup as FM4's string tables
// use it: the game's accent (GameStrings.str's '130 143 42 255', the yellow-green of
// its highlights; FM4's English tables hold no red). "\n" breaks the line as FM4's
// own strings do. No {font='B'} switch (it was the help bar's bold face earlier):
// with it the line's glyphs were drawn with depth test off, and when they were the
// last draws before the focused row's value box, the box (which keeps the depth-test
// state of the draw before it) covered the row's top red line (Shift+F10 seq-57139,
// PORTED TRACK RACES frames 57273-57352, OPENING LOGO SOUND 57640-57652). the pick A.
inline constexpr char kRestartRequired[] = "\n{colour='130 143 42 255'}RESTART REQUIRED";

// Whether a row with this description applies only from the next start: the menus mark every such row with
// kRestartRequired, so the mark is the list.
inline bool AppliesFromNextStart(std::string_view description) {
  constexpr std::string_view mark = kRestartRequired;
  return description.size() >= mark.size() && description.substr(description.size() - mark.size()) == mark;
}

// The value the benchmark's SETTINGS show for a row: `saved` is the menu's value now, `running` the value the game
// started with. A row that applies from the next start and was changed since shows what ran, then what a restart
// gives: "OFF (ON AFTER A RESTART)". Any other row shows its value as it is.
inline std::string ResultValue(std::string_view saved, std::string_view running, std::string_view description) {
  if (running.empty() || running == saved || !AppliesFromNextStart(description)) return std::string(saved);
  return std::string(running) + " (" + std::string(saved) + " AFTER A RESTART)";
}

}  // namespace fm4::settings
