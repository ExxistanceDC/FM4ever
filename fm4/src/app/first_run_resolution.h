// A new install's INTERNAL RESOLUTION, picked from the graphics card. Only on a truly fresh
// install - fm4.user.toml sets none of the settings' keys (setup's profile lines do not count) -
// and never on a Steam Deck (its first run starts on PRESET STEAM DECK, app\graphics_presets.h).
// An install that has run keeps what it has (app\first_run_pick.h KindOfStart):
//   - with no profile yet, before the first frame, a guess by the card (app\first_run_pick.h), at most the screen's
//     own resolution, for this run only (nothing saved yet: a crash before the pick leaves the install fresh);
//   - the opening race's first 10 s of GPU time (the renderer's per-frame timestamps), and the pick from it: the
//     largest choice up to the screen's resolution predicted within 10 ms, at least DEFAULT (720p). Saved to
//     fm4.user.toml once measured, applied when the race's world goes or the next loading screen comes - never
//     mid-race. PC GRAPHICS then shows it, and nothing changes it again;
//   - with a profile there already (setup's Xbox 360 import), the run as fm4.toml sets it: a career reaches the mode
//     select before any race and the card's guess is saved then, unmeasured; a profile that goes to the opening race
//     (a first start cut short) is measured there as above.
#pragma once

#include <filesystem>

namespace rex::system {
class IGraphicsSystem;
}

namespace fm4::first_run {

// fm4_app.cpp, before Start: the signed-in profile's folder (<user data>\<xuid>\4D530910); a save folder under it
// (00000001) means a profile is there already.
void SetProfileFolder(const std::filesystem::path& folder);

// gpu\shadow_capture.cpp, before the native renderer is made (UI thread): on a new install, INTERNAL RESOLUTION
// becomes the card's guess for this run.
void Start(rex::system::IGraphicsSystem* graphics);

// GPU thread, every frame the native renderer finishes: that frame's GPU time. Outside a new install's first start
// only an atomic load.
void OnFrame(double gpu_ms);

// Guest UI thread, every frame the mode select takes input (game\quit_game.cpp).
void OnModeSelect();

}  // namespace fm4::first_run
