// Keyboard and mouse as a controller: the SDK's keyboard driver on (mnk_mode) with FM4ever's own
// mapping (app\keyboard_pad.h) given to it (SDK patch 129), which knows what is on the screen - driving, a free
// camera (photo mode, the Extreme Camera, Autovista) or the menus. The KEYBOARD + MOUSE page's rows set it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

#include "app/key_bindings.h"
#include "app/keybind_model.h"

namespace fm4::keyboard_input {

// From the input system's factory, before the first read: the keyboard device on (unless a config turned
// mnk_mode off), the key bindings read and the mapping in place.
void Install();

// The key bindings again from fm4_keys_menu / fm4_keys_race / fm4_keys_camera (after they are set, e.g.
// by the bindings screen); a bad entry is logged and skipped. The next pad read uses them. Any thread.
void ReloadBindings();

// The key bindings in force (the KEYBOARD LAYOUT templates and the player's overrides). Any thread; the set stays
// valid while held.
std::shared_ptr<const keyboard_pad::BindingSet> CurrentBindings();

// Which keys the keyboard's prompts show now (stage B): 0 the menus, 1 a race with the numpad layout, 2 a race with
// the no-numpad layout, 3 a free camera (photo mode, the Extreme Camera, Autovista) - what is on the screen, as the
// keys follow it. Any thread; reads no input.
int PromptSet();

// FM4ever's own pages and the keys. While the keyboard is the pad (mnk_mode on, the default; not
// the SDK's raw-keystroke passthrough) its keys reach the pages as the pad, by the bindings, so the pages read no
// fixed key beside it: a rebound key acts there as in the game's menus, the old key no longer. Otherwise the pages
// read their fixed keys (Enter, Esc, the arrows ...) themselves.
bool KeyboardIsPad();
// No MENUS binding uses the key (a page's own extra key, such as the benchmark results' X and Y letters, acts only
// then). The current KEYBOARD LAYOUT's bindings.
bool MenuKeyFree(uint8_t key);
// The mouse wheel on a page that scrolls with it (the standings, achievements, KEY BINDINGS):
// `scroll` (up positive, in notches or the window's units) less the direction a MENUS binding takes (WheelUp /
// WheelDown), which then has it - its press reaches the page as the pad, as a rebound key's does. Without the
// keyboard's pad the page has the wheel.
float FreeWheel(float scroll);
// A MENUS action's keys in force (by its id, e.g. "list_up"; none for an unknown id).
keyboard_pad::KeyList MenuKeys(std::string_view action);

// The KEY BINDINGS row's value: how many actions are off the KEYBOARD LAYOUT's template keys now. Any thread.
size_t ChangedCount();

// "Press a key" for the KEY BINDINGS screen. While a capture runs the keyboard's pad is idle (a key pressed for it
// does nothing else), and the keyboard driver's keys feed it on each read of the pad (FeedCapture feeds it instead
// without the keyboard's pad, from what the page sees). Keys held when it ends stay out of the pad until let go. UI
// thread for Begin / Take / End; the reads on any thread.
void BeginCapture();
void EndCapture();
// The capture's latest event (taken once), and how far Esc is held towards being the key (0..1).
keyboard_pad::KeyCapture::Event TakeCaptureEvent();
float CaptureEscHeld();
// Without the keyboard's pad (mnk_mode off): the keys as the page reads them, 256 by virtual-key number.
void FeedCapture(const bool* keys);

// While one lives, the keyboard is the menus' keyboard whatever is under it, as while one of FM4ever's pages owns
// the controller (host_input::BlockGuest) or the guide shows: for a page that leaves the game's input alone but
// reads the menu keys (the game's message boxes, app\text_entry.cpp). Any thread; they nest.
class MenuKeysPage {
 public:
  MenuKeysPage();
  ~MenuKeysPage();
  MenuKeysPage(const MenuKeysPage&) = delete;
  MenuKeysPage& operator=(const MenuKeysPage&) = delete;
};

}  // namespace fm4::keyboard_input
