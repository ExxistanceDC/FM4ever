// "QUIT GAME?" (game\quit_game.cpp): the confirm, in the look of the game's own popups
// (as its BUY CAR?: the window darkened, a condensed title over a two-tone rule, the message, the
// button bar with the game's button pictures). A (or Enter) quits, B (or Escape) goes back; the
// game's pad is blocked while it shows. A yes waits for any save in progress, then closes the
// window as the player's close does.
#pragma once

#include "app/game_ui_art.h"

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::quit_dialog {

// A popup title in the game's look, drawn into a picture: white capitals `cap` pixels tall in Windows'
// Bahnschrift Bold Condensed (else Arial Bold; on Linux FM4's own bold condensed face, else Liberation
// Sans Bold). The pop-ups' text when the player's game fonts cannot be read (app\popup_look.cpp). Any thread.
struct TitleArt {
  game_ui_art::Image image;
  int baseline = 0, left = 0;  // the picture's baseline row and text origin column
  int cap = 0, em = 0;         // the capitals' height drawn and the font's em, in pixels
};
bool RenderTitle(const wchar_t* text, float cap, TitleArt* out);

// ReXApp::OnPostSetup: the app context the dialog is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// Opens the confirm (any thread); does nothing while it shows. `answer_yes` (test runs only,
// fm4_debug_quit_during_save): it answers YES by itself at once.
void Open(bool answer_yes = false);

// The title screen's "(B) Press B to quit.":
// one row under the game's own "Press A to start the game." line, left-aligned with it, in
// its look; it fades in after the game's line has, hides while the confirm shows or a movie plays,
// and goes with the title. Any thread; does nothing while it shows.
void ShowTitlePrompt();

// True while the confirm shows, and for a moment after it closes (so the B that answered NO does
// not open it again on the title screen).
bool Active();

}  // namespace fm4::quit_dialog
