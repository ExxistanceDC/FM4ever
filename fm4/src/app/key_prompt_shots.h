// Test aid (development build): fm4_debug_prompt_shots = <seconds>. That many seconds after the
// start, the keyboard's prompts are composed for a list of rebound keys and CONTROLLER layouts in turn (in memory:
// nothing saved, no binding changed), each shown over whatever the game shows (its own help bar, e.g. the pause
// menu's, with the keyboard's prompts) with a sheet of every prompt picture of the four sets, and the renderer's own
// screenshot taken of each (the F12 path). The end-user build has no such setting.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::key_prompt_shots {

void Start(rex::ui::WindowedAppContext* context);

}  // namespace fm4::key_prompt_shots
