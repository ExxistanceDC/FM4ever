// FM4's own menu sounds for FM4ever's pop-ups (GitHub issue 18: "Submenu with laps makes no UI sound").
//
// FM4ever's dialogs (the LAPS dialog, the paint room's ROOM list, QUIT GAME?, the on-screen keyboard and message
// box, the achievements page, the benchmark's results) are drawn by the host, outside the game's scenes, so the game
// never sounded them. Play() hands one of the game's UI sound events to the game's own UI audio, on the game's thread
// at its next frame, the way FM4's own screens start them: through CUserInterface4's sound call, so the game's audio
// options act on them as on its own menu sounds. Which event FM4 plays for what (game\ui_sound.cpp has the evidence):
//   moving the focus a row / key          kMove       "Hscroll"         (FM4's list step; cue Move)
//   the focus at the first / last row      kMoveEnd    "GridScroll_end"  (the same step at an end; cue MoveStop)
//   a value stepped left / right           kChange     "Spinner"         (FM4's spinner rows; cue Toggle)
//   a value at its end stop                kChangeEnd  "SpinnerEnd"      (the spinner at an end; cue Error)
//   A / Enter                              kAccept     "Accept"
//   B / Escape (back, cancel, no)          kBack       "Cancel"          (cue Back)
//   a press that cannot be carried out     kError      "PopupError"      (cue Error)
//   a view switched (Y: details)           kToggleView "ToggleView"      (cue Toggle)
//   a page back / on (LB / RB)             kPageBack   "TabLeft" / kPageOn "TabRight" (FM4's list fast scroll)
//   Y: every row to its default            kReset      "Search"          (OPTIONS' RESET TO DEFAULT; cue Search)
// A held direction that repeats calls Focus / Change once per step, as FM4's lists and spinners sound once per step;
// FM4's lists and spinners do not wrap, and at an end every press (and every repeat) gives the end sound (a page
// jump at an end too: kMoveEnd).
// Any thread; cheap (a short queue). A sound not played within a moment (the game's loop not running) is dropped.
#pragma once

namespace fm4::ui_sound {

enum class Sound : int {
  kMove, kMoveEnd, kChange, kChangeEnd, kAccept, kBack, kError, kToggleView, kPageBack, kPageOn, kReset, kCount
};

void Play(Sound sound);

// The focus stepped (moved) or stayed at an end (!moved).
inline void Focus(bool moved) { Play(moved ? Sound::kMove : Sound::kMoveEnd); }
// A value stepped (changed) or stayed at its end stop (!changed).
inline void Change(bool changed) { Play(changed ? Sound::kChange : Sound::kChangeEnd); }
// The focus jumped a page back (direction < 0) or on, or stayed at an end (!moved).
inline void Page(int direction, bool moved) {
  Play(!moved ? Sound::kMoveEnd : direction < 0 ? Sound::kPageBack : Sound::kPageOn);
}
inline void Accept() { Play(Sound::kAccept); }
inline void Back() { Play(Sound::kBack); }
inline void Error() { Play(Sound::kError); }
// Every row set to its default (Y), changed or not: FM4's OPTIONS pages sound it on every press.
inline void Reset() { Play(Sound::kReset); }

}  // namespace fm4::ui_sound
