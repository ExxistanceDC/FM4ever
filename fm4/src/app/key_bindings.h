// The keyboard's bindings as a table of actions: what each
// action does to the pad, its keys in the two KEYBOARD LAYOUT templates (FM2023's "WASD and NumPad" and "WASD No
// NumPad"), and the player's overrides on top, saved in fm4.user.toml as one readable string per context:
//
//   fm4_keys_menu   = "a=Return,Space,G;list_up=PageUp"
//   fm4_keys_race   = "accelerate=W,Up;handbrake=Space;pause="
//   fm4_keys_camera = "zoom_in=Z;roll_left=Q"
//
// "action=Key,Key" (up to three keys) replaces the template's keys of that action; "action=" leaves it without a key
// on purpose. A key an override takes is dropped from the template keys of the other actions in that context, so
// the override wins. Keys are physical keys: the SDK's keyboard driver reads SDL scancodes and gives each
// position a Windows virtual-key number (sdl_virtual_key.cpp), so "W" is the key under the left hand whatever the
// keyboard's layout prints on it; the names are the SDK's ParseVirtualKey names. Pure logic, no SDK or game state:
// app\keyboard_input.cpp reads the strings, keyboard_pad_test.cpp checks it.
//
// The contexts the player edits are MENUS, RACE and CAMERAS. The mapper's four (keyboard_pad.h Context) come from
// them: the menus from MENUS; a race from RACE; a free camera from CAMERAS' own actions plus MENUS' pad controls
// (not its LIST UP / DOWN); the car view's FREE LOOK from MENUS (its D-pad and stick keys all turn the right stick
// there) plus CAMERAS' UP / DOWN.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/keyboard_pad.h"

namespace fm4::keyboard_pad {

enum class Group : uint8_t { kMenus, kRace, kCameras };
constexpr size_t kGroupCount = 3;
constexpr size_t kMaxKeys = 3;  // keys an action can have

// What an action's keys do to the pad: buttons, and / or an axis pushed fully in `direction`.
struct Effect {
  uint16_t buttons = 0;
  Axis axis = Axis::kNone;
  int8_t direction = 0;
};

enum class Guard : uint8_t {
  kNone,
  kNeedsKey,   // MENUS' A, B and D-pad: never left without a key (no lock-out); a config that does so is refused
  kEssential,  // RACE's gas, brake, steering and pause: the bindings screen warns before leaving one without a key
};

struct Action {
  const char* id;     // its name in fm4.user.toml
  const char* label;  // its row's words
  Effect effect;
  Guard guard = Guard::kNone;
};

// The actions of a context, in the table's order.
std::span<const Action> Actions(Group group);
// RACE's MOUSE CAMERA (HOLD), the last RACE action: held, the mouse turns the camera round the car (GitHub
// issue 81). It drives no pad control, so the mapper's race table has no entry for its keys.
constexpr size_t kRaceMouseCamera = 19;
// An action's index by its id (any case), -1 if there is none.
int FindAction(Group group, std::string_view id);
// The fm4.user.toml key of a context's overrides: fm4_keys_menu, fm4_keys_race, fm4_keys_camera.
const char* CvarName(Group group);

struct KeyList {
  std::array<uint8_t, kMaxKeys> keys{};
  uint8_t count = 0;

  bool Has(uint8_t key) const;
  bool Add(uint8_t key);  // false when full or already there
  void Remove(uint8_t key);
  std::span<const uint8_t> view() const& { return {keys.data(), count}; }
  std::span<const uint8_t> view() const&& = delete;  // a temporary's keys would dangle (keep the list first)
  bool operator==(const KeyList& other) const;
};

// An action's keys in a KEYBOARD LAYOUT template (MENUS and CAMERAS are the same in both).
KeyList TemplateKeys(Group group, Layout layout, size_t action);

// Keys by name: the SDK's ParseVirtualKey names ("W", "Return", "Escape", "LBracket", "Numpad0", "RMB", the side
// buttons "X1" / "X2", the wheel's "WheelUp" / "WheelDown" ...), and on reading also Enter, Esc, Equals, Ctrl and
// NumpadEnter. Any case.
std::string_view KeyName(uint8_t key);  // empty for a key without a name
std::optional<uint8_t> ParseKey(std::string_view name);
// Keys no action can take (F1-F24, Alt, the Windows and menu keys, Print Screen, Pause, Caps / Num / Scroll Lock):
// FM4ever's own keys and the window's.
bool Reserved(uint8_t key);

// The player's overrides: per context and action, the keys that replace the template's (none: the template's).
struct Overrides {
  std::array<std::vector<std::optional<KeyList>>, kGroupCount> actions;

  Overrides();
  std::optional<KeyList>& at(Group group, size_t action) { return actions[size_t(group)][action]; }
  const std::optional<KeyList>& at(Group group, size_t action) const { return actions[size_t(group)][action]; }
  size_t Count(Group group) const;
  size_t Count() const;
};

// Reads a context's string into `out`, replacing that context's overrides. An entry that cannot be read (no '=', an
// unknown action or key, a reserved key, a key twice, more than kMaxKeys keys, an action named twice) is skipped,
// its action keeping the template's keys; each skip is a line of the returned list, for the log.
std::vector<std::string> ParseOverrides(Group group, std::string_view text, Overrides* out);
// A context's string, the actions in the table's order.
std::string FormatOverrides(Group group, const Overrides& overrides);

// The keys in force: the templates with the overrides on top, for both layouts, and the mapper's tables made from
// them. Immutable once made, so one can be shared between threads.
class BindingSet {
 public:
  // `problems` gets a line for each override refused here (one that leaves a kNeedsKey action without a key).
  explicit BindingSet(Overrides overrides, std::vector<std::string>* problems = nullptr);

  // The templates alone (no override).
  static const BindingSet& Defaults();

  // The mapper's table: each key once with all it does, in the old tables' order where the templates hold.
  std::span<const Binding> Table(Context context, Layout layout) const;
  // An action's keys in force.
  const KeyList& Keys(Group group, Layout layout, size_t action) const;
  // The key does something in that context (it has an entry in the mapper's table).
  bool Binds(Context context, Layout layout, uint8_t key) const;
  // The warning and title screens' extra START key: A's first key
  // in force, the key A's prompt shows (Enter on the templates).
  uint8_t StartScreensKey(Layout layout) const;
  const Overrides& overrides() const { return overrides_; }
  // Every action on its template's keys in this layout (the KEYBOARD + MOUSE page keeps its keyboard picture then).
  bool IsDefault(Layout layout) const;

 private:
  Overrides overrides_;
  std::array<std::array<std::vector<KeyList>, 2>, kGroupCount> keys_;  // [group][layout][action]
  std::array<std::array<std::vector<Binding>, 2>, 4> tables_;          // [Context][layout]
};

}  // namespace fm4::keyboard_pad
