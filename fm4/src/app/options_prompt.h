// The mode select's OPTIONS prompt (game\mode_select_options.cpp): FM4ever draws it left of the
// game's own A SELECT / B BACK bar - the scene's bar has two button places, so a third item added
// the game's way is not drawn. The SELECT picture of the device in use (pad_glyphs, the style's
// back.png: the pad's Back / View button, the keyboard's C; the Xbox style the game's own) and
// "OPTIONS" in FM4's label font (app\popup_look.h), placed on the game's A icon as the renderer
// drew it in the frame shown (renderer exec\wide_art.h PromptAnchor), so it follows the bar on a
// wide screen and as it slides in. Shown while the guest offers it; F12 screenshots include it.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::options_prompt {

// ReXApp::OnPostSetup: the app context the prompt is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// The guest offers the prompt (any thread): it opens if it is not up; it closes itself once it has not been offered
// for a moment.
void Show();

}  // namespace fm4::options_prompt
