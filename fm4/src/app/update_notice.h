// The notice of a new version on the mode select: "1.0.6 is now available!", in the achievement pop-up's look with
// squarer corners and Setup's 4EVER logo, at the top of the screen, gone by itself after a few seconds. It takes no input. Once for each
// version, once in a session, only for players who said yes to update checks in Setup, and only over the mode select
// itself (never over a pop-up, a movie, the in-game guide or an achievement).
//
// The version comes from the record Setup and the game share (fm4setup/update_record.h). The game makes one check of
// its own as it starts, on threads nothing ever waits for (fm4setup/launch_check.h): the mode select reads a finished
// answer, or finds none and does nothing.
#pragma once

#include <filesystem>

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::update_notice {

// The whole of it: false makes no check and shows nothing, whatever Setup's answer is.
inline constexpr bool kOn = true;

// ReXApp::OnPostSetup: starts the check of this launch. user: the user data folder.
void Initialize(rex::ui::WindowedAppContext* context, const std::filesystem::path& user);

// The mode select takes input at its top list in this frame (guest UI thread, game\mode_select_options.cpp). Two atomic
// reads when there is nothing to show.
void OnModeSelect();

}  // namespace fm4::update_notice
