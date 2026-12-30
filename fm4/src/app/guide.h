// The in-game guide (the design): an overlay like
// the Xbox 360's Guide. A compact card in the middle of the screen with three pages, MUSIC / SETTINGS / GAME, moved
// between with LB / RB: the player's own music (app\custom_music.h), MUSIC VOLUME, GAME VOLUME (FM4's own MASTER
// VOLUME), CUSTOM MUSIC, the game's OPTIONS, the main menu, a screenshot, QUIT GAME. The achievement pop-up's colours on
// FM4's own shapes (app\popup_look.h), Setup's red 4EVER mark in the header.
//
// Opened with F1, with BACK + START together on a pad (app\guide_chord.h) and with the pad's Home button where the game
// receives it; B or the same chord closes it. The game's pad is blocked while it shows, and the game is told the
// system UI is up (XN_SYS_UI), as the SDK's own dialogs do. Music buttons on every page: LT / RT previous / next song,
// Y play / pause, X stop.
#pragma once

#include <memory>

#include "app/game_ui_art.h"

struct ImDrawList;

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::guide {

// ReXApp::OnPostSetup: the app context the guide opens on; registers F1 and the pad chord.
void Initialize(rex::ui::WindowedAppContext* context);

// Opens the guide (any thread); does nothing while it shows or while another of FM4ever's dialogs owns the pad.
void Open();
// Opens it, or closes it when it shows (F1, the chord). Any thread.
void Toggle();

// True while the guide shows, and for a moment after it closes (the press that closed it is not a new one). Any
// thread.
bool Showing();

// The blurred backdrop under the guide: how far it is faded in (0..1, over 0.15 s as
// the guide opens and closes), the blur's reach as a share of the frame's height (1.2
// %) and its darkening (20 %). Asked by the native renderer at each of the game's
// frames (any thread); BackdropShown tells the guide what that frame got, so the guide
// darkens the game itself only where the blur is not there (the older renderer path).
struct Backdrop {
  float strength = 0.0f, radius = 0.0f, dim = 0.0f;
};
Backdrop BackdropNow();
void BackdropShown(float strength);

// FM4ever's other overlays drawn over the game (the mode select's OPTIONS prompt, the title's
// version and quit row, GAMEPLAY's credit line, the ACHIEVEMENTS page) would show sharp over
// the guide's blurred backdrop: they fade out with it. How much of them shows: 1 with the
// guide away, 0 under it, between over its 0.15 s fade. Any thread. (The performance read-out
// is blurred with the frame; an achievement pop-up stays on top: it is news.)
float BehindVisibility();
// Multiplies by BehindVisibility the alpha of what `draw` got from `first_vertex` on. UI thread.
void FadeBehind(ImDrawList* draw, int first_vertex);

// Setup's red 4EVER logo, cut to its ink (the guide's header, the new version's notice); null in a build without it.
// Any thread; decoded once.
std::shared_ptr<const game_ui_art::Image> LogoImage();

}  // namespace fm4::guide
