// My Profile > ACHIEVEMENTS: the title's
// achievements in the My Profile screen's right-hand pane, in the frame of the game's own pages
// (OPPONENTS' CATEGORIES / STATS column and BIO panel): one row per achievement in the game's order
// in the main column (its picture, name and gamerscore; a locked one greyed), and past the divider
// the focused one's DETAILS (its picture, name, gamerscore, description, and the unlock date in the
// system's short date format, or LOCKED), the totals at the panel's foot. It shows while the game's
// My Profile menu is in its ACHIEVEMENTS column (game\achievements_menu.cpp), as the game's own
// pages show in theirs: the menu, its breadcrumb and button bar, B back and the Back button's home
// are the game's. Up / down (D-pad, left stick, arrow keys, the mouse wheel) move the focus, LB / RB
// (Page Up / Page Down) a page.
// Everything comes from the player's own game files and unlock record at run time (the SDK's
// achievement catalogue, read from the executable's XDBF resource).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/game_ui_art.h"

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::achievements_page {

// ReXApp::OnPostSetup: the app context the page is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// Shows the page (any thread): My Profile entered its ACHIEVEMENTS column. Does nothing while it
// shows.
void Open();

// Takes the page away (any thread): the column was left. It fades out.
void Close();

// My Profile's input ran while its menu is in the column (any thread; every frame): the page shows
// only while it does, so it goes with the screen (the Back button's home, or anything else).
void Alive();

// Whether the page is on screen (any thread). Screenshots (F12) show it as it is drawn.
bool Showing();

// Development build: fm4_debug_achievements_page opens the page by itself (a test aid).
void StartDebugTrigger();

// The achievements as the page lists them, for the in-game guide's ACHIEVEMENTS: the SDK's catalogue
// (the executable's order, or a content pack's table) with the player's unlocks. Any thread.
struct Achievement {
  uint32_t id = 0, image_id = 0, gamerscore = 0;
  std::string name;  // in the game's upper case
  std::string description, locked_description;
  bool unlocked = false;
  std::string status;  // "UNLOCKED <date>" (the system's short date) or "LOCKED"
};
std::vector<Achievement> List();

// Their pictures in one atlas: entry i's at cell 2i (as it is) and 2i + 1 (grey, for a locked one), each
// kPictureSize square inside a kPictureCell cell (a 1-texel apron), kPictureColumns cells a row. False when none
// could be read. Any thread.
inline constexpr int kPictureSize = 64, kPictureCell = kPictureSize + 2, kPictureColumns = 16;
struct Pictures {
  game_ui_art::Image image;
  std::vector<bool> present;  // by entry
};
bool ListPictures(const std::vector<Achievement>& list, Pictures* out);

}  // namespace fm4::achievements_page
