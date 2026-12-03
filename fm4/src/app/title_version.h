// FM4ever's version in the title screen's bottom-right corner: "FM4ever 0.7.0" in FM4's font B at the
// button bars' label size (popup_look's label face), in the title's own small-text grey (144, its "Press A
// to start the game." line's), in the dark corner past the car panel (app\title_version_layout.h). The
// development build's longer text runs over the panel's white edge there, so the corner shows the short one
// in every build (the mode select's bar shows the longer one, app\options_prompt.cpp). It fades in with
// quit_dialog's B row (after the game's own line), hides while the QUIT GAME? confirm shows or a movie
// plays, and goes with the title (A, or SKIP LOGOS AND TITLE, which never shows it). Below 16:9 (the Deck)
// the title has no dark corner and it is not shown (title_version_layout.h). F12 screenshots include it.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::title_version {

// ReXApp::OnPostSetup: the app context it is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// The title came up (any thread, game\quit_game.cpp): it opens if it is not up; it closes itself once the title has
// gone.
void Show();

}  // namespace fm4::title_version
