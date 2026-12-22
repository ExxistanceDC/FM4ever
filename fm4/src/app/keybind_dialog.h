// The KEY BINDINGS screen: A on My Profile >
// OPTIONS > KEYBOARD + MOUSE's KEY BINDINGS row opens it over the page,
// in FM4's pop-up look (app\popup_look.h). In both builds since stage 5.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::keybind_dialog {

void Initialize(rex::ui::WindowedAppContext* context);

// Opens the screen on the UI thread (any thread; nothing if it is up already). The game's pad is blocked while it
// shows; it saves the bindings itself (fm4_keys_* in fm4.user.toml) and the keyboard follows them at once.
void Open();

// Test aid (development build, fm4_debug_keybind_shots = seconds): opens the screen that long after the start over
// whatever shows, steps through its states (each tab, PRESS A KEY, the clash, UNBOUND, the leave warning, Esc held,
// RESET, the mouse's side buttons and wheel) with a screenshot of each, and closes; it saves nothing and reads no
// input.
void StartDebugTrigger();

// The page beneath blurred while the screen shows (GitHub issue 167):
// how far the blur is in (1 while the screen is up, else 0: nothing runs) and its reach as a share of the frame's
// height, for the native renderer's Executor::BlurBackdrop (no darkening there: the screen draws its own scrim).
// Asked at each of the game's frames (any thread); BackdropShown tells the screen what that frame got, so it darkens
// the page flat where the blur is not there (the older renderer path, or the frame before the first blurred one).
struct Backdrop {
  float strength = 0.0f, radius = 0.0f;
};
Backdrop BackdropNow();
void BackdropShown(float strength);

}  // namespace fm4::keybind_dialog
