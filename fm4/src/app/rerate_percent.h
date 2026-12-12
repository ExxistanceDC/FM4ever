// The storage screen's percentage (centred in the game's own spinner ring under "Saving
// content...", no line of text added; on every start). It covers the whole profile load
// the screen shows (the patch merge, the profile's read, the one-off re-rate when due:
// game\rerate.h GetProgress). Drawn while that screen is up and the frame shows the ring
// (renderer exec\wide_art.h SpinnerAnchor), in FM4's label face B in the ring's light
// grey, sized from the ring; gone with the screen. Numbers only (no text to translate).
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::rerate_percent {

// ReXApp::OnPostSetup: the app context it is drawn on.
void Initialize(rex::ui::WindowedAppContext* context);
// The storage screen has begun (game\rerate.cpp, the game thread): the number shows from the next frame that has the
// ring.
void Show();

}  // namespace fm4::rerate_percent
