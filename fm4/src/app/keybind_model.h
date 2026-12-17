// The KEY BINDINGS screen's logic (2.4), apart from its
// drawing (app\keybind_dialog.cpp): the keys being edited, the clash / lock-out / reset rules, the overrides they
// save as, and the "press a key" capture. Pure logic, no SDK or game state: keybind_model_test.cpp checks it.
//
// The screen edits the keys in force for the KEYBOARD LAYOUT in use, action by action (up to kMaxKeys each), in
// three tabs: MENUS, RACE, CAMERAS (key_bindings.h). Its rules:
//   - a key is one action's within a tab: taking a key another action of the tab has asks first (REPLACE / CANCEL),
//     and REPLACE leaves the other without it (with no key at all it shows UNBOUND); two actions keep one key only
//     where the template gives it to both (Num 2: LOOK BACK and LOOK STRAIGHT BACK);
//   - MENUS' SELECT (A), BACK (B) and the four D-pad actions never lose their last key: not by CLEAR, not by
//     REPLACE (no lock-out; BindingSet holds to the same rule when it reads a file);
//   - the reserved keys (key_bindings.h Reserved) are refused, and a key with no name is not a key here;
//   - RESET puts an action, a tab or every tab back on the layout's template keys (taking them from whichever
//     actions hold them);
//   - leaving with an essential RACE action (gas, brake, steering, pause) unbound asks first.
// CAMERAS' rows are its own six actions; the MENUS keys that also act in a free camera are shown below them, greyed
// (Inherited): MENUS' keys less every key CAMERAS takes, as BindingSet builds the free camera's table.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/key_bindings.h"

namespace fm4::keyboard_pad {

// A key's plain cap text ("W", "NUM 0", "ENTER", "PG UP", "LMB"); stage 4 draws the real caps.
std::string CapLabel(uint8_t key);

// How many actions have keys other than the layout's template ones (the KEY BINDINGS row's "n CHANGED").
size_t ChangedCount(const BindingSet& set, Layout layout);
constexpr size_t kActionCount = 26 + 20 + 6;  // every action of the three tabs

// A tab's rows, top to bottom.
struct TabRow {
  enum class Kind : uint8_t { kAction, kHeading, kInherited };
  Kind kind = Kind::kAction;
  Group group = Group::kMenus;  // kAction: the tab's group; kInherited: MENUS
  size_t action = 0;
  const char* label = nullptr;  // kHeading's words, kInherited's name; null: the action's label
};
// MENUS: the pad's controls in the pad's order (A, B, X, Y, the shoulders, triggers, BACK, START, the stick presses,
// the D-pad, the sticks), then LIST UP / DOWN. RACE: its actions in the table's order. CAMERAS: its six actions,
// a heading, and the MENUS stick keys that act in a free camera (greyed, not editable here).
std::vector<TabRow> TabRows(Group tab);

class BindingsEditor {
 public:
  // The keys `saved` gives in `layout`, to edit.
  BindingsEditor(const BindingSet& saved, Layout layout);

  Layout layout() const { return layout_; }
  const KeyList& Keys(Group group, size_t action) const { return keys_[size_t(group)][action]; }
  // On keys other than the template's (the row's red mark).
  bool Changed(Group group, size_t action) const;
  // One of its keys is also another action's of the tab (the template's shared keys: "SHARED").
  bool Shared(Group group, size_t action) const;
  // Anything differs from the keys at the start.
  bool Dirty() const;
  // A MENUS action's keys that act in a free camera (CAMERAS' keys taken out).
  KeyList Inherited(size_t menu_action) const;

  // What putting `key` in the action's slot `slot` (0..count; count adds a key) would do.
  enum class Verdict : uint8_t {
    kTake,      // free in the tab: taken at once
    kSame,      // the action has it already: nothing to do
    kClash,     // other actions of the tab have it (`holders`): ask REPLACE / CANCEL
    kLastKey,   // it is the last key of an action that must keep one (`holders` front): refused
    kReserved,  // FM4ever's or the window's key: refused
    kNotAKey,   // no name for it: not a key the table takes
  };
  struct Check {
    Verdict verdict = Verdict::kTake;
    std::vector<size_t> holders;  // the other actions of the tab with the key, in the table's order
  };
  Check Try(Group group, size_t action, size_t slot, uint8_t key) const;
  // Puts the key there, taking it from every other action of the tab (REPLACE). Only after Try said kTake or kClash.
  void Take(Group group, size_t action, size_t slot, uint8_t key);

  enum class ClearResult : uint8_t { kCleared, kEmpty, kNeedsKey };
  // Takes the slot's key out (the keys after it move up). kNeedsKey: the action's last key, which it must keep.
  ClearResult Clear(Group group, size_t action, size_t slot);
  bool CanClear(Group group, size_t action, size_t slot) const;

  // Back to the layout's template keys: an action (its keys taken back from other actions), a tab, every tab.
  void Reset(Group group, size_t action);
  void Reset(Group group);
  void ResetAll();

  // The first essential RACE action without a key (the leave warning), if any.
  std::optional<size_t> FirstEssentialUnbound() const;

  // What to save: the overrides that give these keys (none for an action that follows its template), keeping the
  // ones of the start whose actions were not touched (so they still hold in the other layout).
  Overrides ToOverrides() const;
  size_t ChangedCount() const;

 private:
  void KeepNeedsKey(Group group, int depth);
  Overrides saved_;
  Layout layout_;
  std::array<std::vector<KeyList>, kGroupCount> keys_, at_start_;
};

// "Press a key": the next key or mouse button pressed, from the keyboard driver's key states (256, by virtual-key
// number, as the table's keys). Keys already held when it starts count only once let go (the Enter or the click
// that started it). Esc let go before kEscHold cancels; held kEscHold, it is the key (so Esc can be bound). While
// Alt is held nothing counts (Alt+Enter, Alt+Tab are the window's). A reserved key is refused (an event) and the
// capture goes on; a key with no name is passed over.
class KeyCapture {
 public:
  static constexpr double kEscHold = 1.0;  // seconds
  static constexpr uint8_t kEsc = 0x1B, kAlt = 0x12;
  enum class Kind : uint8_t { kWaiting, kKey, kCancel, kRefused };
  struct Event {
    Kind kind = Kind::kWaiting;
    uint8_t key = 0;
  };
  void Begin();  // the next Update takes the held keys as already held
  void Stop();
  bool active() const { return active_; }
  // `keys`: 256 entries. `now`: seconds, any clock.
  Event Update(const bool* keys, double now);
  // While Esc is held towards being the key: how far, 0..1 (0 otherwise).
  float EscHeld(double now) const;

 private:
  bool active_ = false, armed_ = false;
  std::array<bool, 256> ignored_{};
  double esc_since_ = -1.0;
};

}  // namespace fm4::keyboard_pad
