// The keyboard's bindings as a table of actions (see key_bindings.h).
#include "app/key_bindings.h"

#include <algorithm>
#include <cctype>

namespace fm4::keyboard_pad {
namespace {

// The actions' indices in their tables (the order the tables below list them in).
enum MenuAction : size_t {
  kListUp, kListDown, kSelect, kBackOut, kPadX, kPadY, kLb, kRb, kLt, kRt, kView, kMenuButton, kLsPress, kRsPress,
  kDpadUpAction, kDpadDownAction, kDpadLeftAction, kDpadRightAction,
  kLsUp, kLsDown, kLsLeft, kLsRight, kRsUp, kRsDown, kRsLeft, kRsRight, kMenuCount
};
enum CameraAction : size_t { kCamUp, kCamDown, kZoomIn, kZoomOut, kRollLeft, kRollRight, kCameraCount };

constexpr Effect Press(uint16_t buttons) { return {buttons, Axis::kNone, 0}; }
constexpr Effect Push(Axis axis, int8_t direction) { return {0, axis, direction}; }

// MENUS: the pad's 24 controls, labelled by the control (a menu's X / Y / Back / Start mean something else per
// screen), and the menus' Page Up / Page Down (the right stick's up / down: the long lists that scroll by it,
// GitHub issue 65). Order: the old menu table's.
constexpr Action kMenuActions[] = {
    {"list_up", "LIST UP", Push(Axis::kRightY, 1)},
    {"list_down", "LIST DOWN", Push(Axis::kRightY, -1)},
    {"a", "SELECT", Press(kA), Guard::kNeedsKey},
    {"b", "BACK", Press(kB), Guard::kNeedsKey},
    {"x", "X BUTTON", Press(kX)},
    {"y", "Y BUTTON", Press(kY)},
    {"lb", "LEFT BUMPER", Press(kLeftShoulder)},
    {"rb", "RIGHT BUMPER", Press(kRightShoulder)},
    {"lt", "LEFT TRIGGER", Push(Axis::kLeftTrigger, 1)},
    {"rt", "RIGHT TRIGGER", Push(Axis::kRightTrigger, 1)},
    {"back", "BACK BUTTON", Press(kBack)},
    {"start", "START", Press(kStart)},
    {"ls_press", "LEFT STICK PRESS", Press(kLeftThumb)},
    {"rs_press", "RIGHT STICK PRESS", Press(kRightThumb)},
    {"dpad_up", "D-PAD UP", Press(kDpadUp), Guard::kNeedsKey},
    {"dpad_down", "D-PAD DOWN", Press(kDpadDown), Guard::kNeedsKey},
    {"dpad_left", "D-PAD LEFT", Press(kDpadLeft), Guard::kNeedsKey},
    {"dpad_right", "D-PAD RIGHT", Press(kDpadRight), Guard::kNeedsKey},
    {"ls_up", "LEFT STICK UP", Push(Axis::kLeftY, 1)},
    {"ls_down", "LEFT STICK DOWN", Push(Axis::kLeftY, -1)},
    {"ls_left", "LEFT STICK LEFT", Push(Axis::kLeftX, -1)},
    {"ls_right", "LEFT STICK RIGHT", Push(Axis::kLeftX, 1)},
    {"rs_up", "RIGHT STICK UP", Push(Axis::kRightY, 1)},
    {"rs_down", "RIGHT STICK DOWN", Push(Axis::kRightY, -1)},
    {"rs_left", "RIGHT STICK LEFT", Push(Axis::kRightX, -1)},
    {"rs_right", "RIGHT STICK RIGHT", Push(Axis::kRightX, 1)},
};
static_assert(std::size(kMenuActions) == kMenuCount);

// RACE: the 19 driving actions, each with its control in FM4's default CONTROLLER layout, and MOUSE CAMERA. Under another layout the
// keys press the control that layout gives the action (app\drive_layout.h), so an action stays
// itself whatever the page says. Steer left before steer right: with both pressed in one read the right one counts as
// pressed last, as the old table had it.
constexpr Action kRaceActions[] = {
    {"accelerate", "GAS", Push(Axis::kRightTrigger, 1), Guard::kEssential},
    {"brake", "BRAKE", Push(Axis::kLeftTrigger, 1), Guard::kEssential},
    {"steer_left", "STEER LEFT", Push(Axis::kLeftX, -1), Guard::kEssential},
    {"steer_right", "STEER RIGHT", Push(Axis::kLeftX, 1), Guard::kEssential},
    {"handbrake", "HANDBRAKE", Press(kA)},
    {"shift_up", "SHIFT UP", Press(kB)},
    {"shift_down", "SHIFT DOWN", Press(kX)},
    {"clutch", "CLUTCH", Press(kLeftShoulder)},
    {"camera", "CHANGE VIEW", Press(kBack)},
    {"look_forward", "LOOK FORWARD", Push(Axis::kRightY, 1)},
    {"look_back", "LOOK BACK", Push(Axis::kRightY, -1)},
    {"look_left", "LOOK LEFT", Push(Axis::kRightX, -1)},
    {"look_right", "LOOK RIGHT", Push(Axis::kRightX, 1)},
    {"look_straight_back", "LOOK STRAIGHT BACK", Press(kRightShoulder)},
    {"rewind", "REWIND", Press(kY)},
    {"pause", "PAUSE", Press(kStart), Guard::kEssential},
    {"telemetry_up", "TELEMETRY UP", Press(kDpadUp)},
    {"telemetry_down", "TELEMETRY DOWN", Press(kDpadDown)},
    {"heat", "HEAT DAMAGE", Press(kRightThumb)},
    // Held, the mouse turns the camera round the car (GitHub issue 81; game\race_mouse_camera.h). No pad
    // control: the mapper reads its keys itself (Mapper::Update), so the race's pad table has no entry for them.
    {"mouse_camera", "MOUSE CAMERA (HOLD)", Effect{}},
};
static_assert(std::size(kRaceActions) == kRaceMouseCamera + 1);

// CAMERAS (photo mode, the Extreme Camera, Autovista): its own actions; MENUS' pad controls act there too.
constexpr Action kCameraActions[] = {
    {"up", "MOVE UP", Push(Axis::kRightTrigger, 1)},
    {"down", "MOVE DOWN", Push(Axis::kLeftTrigger, 1)},
    {"zoom_in", "ZOOM IN", Press(kDpadUp)},
    {"zoom_out", "ZOOM OUT", Press(kDpadDown)},
    {"roll_left", "ROLL LEFT", Press(kDpadLeft)},
    {"roll_right", "ROLL RIGHT", Press(kDpadRight)},
};
static_assert(std::size(kCameraActions) == kCameraCount);

constexpr KeyList K(uint8_t a = 0, uint8_t b = 0, uint8_t c = 0) {
  KeyList list;
  for (uint8_t k : {a, b, c}) {
    if (k) list.keys[list.count++] = k;
  }
  return list;
}

using key::Letter;
using key::Numpad;

// The templates (FM2023's two presets as mapped them; H heat / damage, T and the arrows' telemetry
// FM4ever's own). MENUS and CAMERAS: one for both layouts.
constexpr KeyList kMenuKeys[] = {
    K(key::kPageUp), K(key::kPageDown),
    K(key::kEnter, key::kSpace), K(key::kEscape, key::kBackspace, key::kRightMouse),
    K(Letter('F')), K(Letter('R')), K(key::kLeftBracket), K(key::kRightBracket),
    K(key::kMinus, key::kNumpadSubtract), K(key::kEquals, key::kNumpadAdd),
    K(Letter('C')), K(Letter('V')), K(key::kSemicolon), K(key::kQuote),
    K(key::kUp), K(key::kDown), K(key::kLeft), K(key::kRight),
    K(Letter('W')), K(Letter('S')), K(Letter('A')), K(Letter('D')),
    K(Letter('I')), K(Letter('K')), K(Letter('J')), K(Letter('L')),
};
static_assert(std::size(kMenuKeys) == kMenuCount);

constexpr KeyList kCameraKeys[] = {
    K(key::kPageUp), K(key::kPageDown), K(Letter('Z')), K(Letter('X')), K(Letter('Q')), K(Letter('E')),
};
static_assert(std::size(kCameraKeys) == kCameraCount);

// RACE: [action][layout] - the numpad layout (FM2023's default), the no-numpad layout.
constexpr KeyList kRaceKeys[][2] = {
    {K(Letter('W')), K(Letter('W'))},                    // accelerate
    {K(Letter('S')), K(Letter('S'))},                    // brake
    {K(Letter('A')), K(Letter('A'))},                    // steer_left
    {K(Letter('D')), K(Letter('D'))},                    // steer_right
    {K(Numpad(0)), K(key::kSpace)},                      // handbrake
    {K(Numpad(9)), K(key::kPageDown)},                   // shift_up
    {K(Numpad(7)), K(key::kPageUp)},                     // shift_down
    {K(Numpad(8)), K(key::kShift)},                      // clutch
    {K(key::kTab), K(key::kEnter)},                      // camera
    {K(key::kEnter), K(key::kUp)},                       // look_forward
    {K(Numpad(2)), K(key::kDown)},                       // look_back
    {K(Numpad(4)), K(key::kLeft)},                       // look_left
    {K(Numpad(6)), K(key::kRight)},                      // look_right
    {K(Numpad(2)), K(key::kDown)},                       // look_straight_back (shares look back's key)
    {K(Letter('R')), K(Letter('R'))},                    // rewind
    {K(key::kEscape), K(key::kEscape)},                  // pause
    {K(key::kUp, Letter('T')), K(Letter('T'))},          // telemetry_up
    {K(key::kDown), K(key::kBackspace)},                 // telemetry_down (no numpad: telemetry's exit)
    {K(Letter('H')), K(Letter('H'))},                    // heat
    {K(key::kRightMouse), K(key::kRightMouse)},          // mouse_camera (the right button does nothing else here)
};
static_assert(std::size(kRaceKeys) == std::size(kRaceActions));

struct KeyNameEntry {
  uint8_t key;
  const char* name;
};
// The SDK's names (rex/ui/keybinds.cpp ParseVirtualKey), the first of a key written; then the numpad's '.', which
// the driver reads but the SDK does not name.
constexpr KeyNameEntry kKeyNames[] = {
    {0x01, "LMB"}, {0x02, "RMB"}, {0x04, "MMB"}, {0x05, "X1"}, {0x06, "X2"}, {0x0A, "WheelUp"}, {0x0B, "WheelDown"},
    {0x08, "Backspace"}, {0x09, "Tab"}, {0x0D, "Return"}, {0x10, "Shift"}, {0x11, "Control"}, {0x12, "Alt"},
    {0x13, "Pause"}, {0x14, "CapsLock"}, {0x1B, "Escape"}, {0x20, "Space"}, {0x21, "PageUp"}, {0x22, "PageDown"},
    {0x23, "End"}, {0x24, "Home"}, {0x25, "Left"}, {0x26, "Up"}, {0x27, "Right"}, {0x28, "Down"},
    {0x2C, "PrintScreen"}, {0x2D, "Insert"}, {0x2E, "Delete"},
    {0x30, "0"}, {0x31, "1"}, {0x32, "2"}, {0x33, "3"}, {0x34, "4"}, {0x35, "5"}, {0x36, "6"}, {0x37, "7"},
    {0x38, "8"}, {0x39, "9"},
    {0x41, "A"}, {0x42, "B"}, {0x43, "C"}, {0x44, "D"}, {0x45, "E"}, {0x46, "F"}, {0x47, "G"}, {0x48, "H"},
    {0x49, "I"}, {0x4A, "J"}, {0x4B, "K"}, {0x4C, "L"}, {0x4D, "M"}, {0x4E, "N"}, {0x4F, "O"}, {0x50, "P"},
    {0x51, "Q"}, {0x52, "R"}, {0x53, "S"}, {0x54, "T"}, {0x55, "U"}, {0x56, "V"}, {0x57, "W"}, {0x58, "X"},
    {0x59, "Y"}, {0x5A, "Z"},
    {0x5B, "LWin"}, {0x5C, "RWin"}, {0x5D, "Apps"},
    {0x60, "Numpad0"}, {0x61, "Numpad1"}, {0x62, "Numpad2"}, {0x63, "Numpad3"}, {0x64, "Numpad4"},
    {0x65, "Numpad5"}, {0x66, "Numpad6"}, {0x67, "Numpad7"}, {0x68, "Numpad8"}, {0x69, "Numpad9"},
    {0x6A, "NumpadStar"}, {0x6B, "NumpadPlus"}, {0x6D, "NumpadMinus"}, {0x6E, "NumpadPeriod"},
    {0x6F, "NumpadSlash"},
    {0x70, "F1"}, {0x71, "F2"}, {0x72, "F3"}, {0x73, "F4"}, {0x74, "F5"}, {0x75, "F6"}, {0x76, "F7"},
    {0x77, "F8"}, {0x78, "F9"}, {0x79, "F10"}, {0x7A, "F11"}, {0x7B, "F12"}, {0x7C, "F13"}, {0x7D, "F14"},
    {0x7E, "F15"}, {0x7F, "F16"}, {0x80, "F17"}, {0x81, "F18"}, {0x82, "F19"}, {0x83, "F20"}, {0x84, "F21"},
    {0x85, "F22"}, {0x86, "F23"}, {0x87, "F24"},
    {0x90, "NumLock"}, {0x91, "ScrollLock"},
    {0xBA, "Semicolon"}, {0xBB, "Plus"}, {0xBC, "Comma"}, {0xBD, "Minus"}, {0xBE, "Period"}, {0xBF, "Slash"},
    {0xC0, "Backtick"}, {0xDB, "LBracket"}, {0xDC, "Backslash"}, {0xDD, "RBracket"}, {0xDE, "Quote"},
    // Read too, never written.
    {0x0D, "Enter"}, {0x0D, "NumpadEnter"}, {0x1B, "Esc"}, {0xBB, "Equals"}, {0x11, "Ctrl"},
};

bool SameText(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

std::string_view Trim(std::string_view s) {
  const size_t start = s.find_first_not_of(" \t");
  if (start == std::string_view::npos) return {};
  return s.substr(start, s.find_last_not_of(" \t") - start + 1);
}

std::vector<std::string_view> Split(std::string_view s, char by) {
  std::vector<std::string_view> parts;
  for (size_t at = 0;;) {
    const size_t next = s.find(by, at);
    parts.push_back(s.substr(at, next == std::string_view::npos ? std::string_view::npos : next - at));
    if (next == std::string_view::npos) return parts;
    at = next + 1;
  }
}

// Adds an action's keys to a mapper table: a key already there gets the buttons too, and the axis when it has none
// (a key with a second axis gets a second entry). An action with no pad control (MOUSE CAMERA) adds nothing.
void AddKeys(std::vector<Binding>& table, const KeyList& keys, const Effect& effect) {
  if (!effect.buttons && effect.axis == Axis::kNone) return;
  for (uint8_t k : keys.view()) {
    Binding* found = nullptr;
    for (Binding& b : table) {
      if (b.key == k) {
        found = &b;
        break;
      }
    }
    if (!found) {
      table.push_back({k, effect.buttons, effect.axis, effect.direction});
      continue;
    }
    found->buttons |= effect.buttons;
    if (effect.axis == Axis::kNone || (found->axis == effect.axis && found->direction == effect.direction)) continue;
    if (found->axis == Axis::kNone) {
      found->axis = effect.axis;
      found->direction = effect.direction;
    } else {
      table.push_back({k, 0, effect.axis, effect.direction});
    }
  }
}

KeyList Without(KeyList keys, const KeyList& taken) {
  for (uint8_t k : taken.view()) keys.Remove(k);
  return keys;
}

}  // namespace

std::span<const Action> Actions(Group group) {
  switch (group) {
    case Group::kRace:
      return kRaceActions;
    case Group::kCameras:
      return kCameraActions;
    default:
      return kMenuActions;
  }
}

int FindAction(Group group, std::string_view id) {
  const std::span<const Action> actions = Actions(group);
  for (size_t i = 0; i < actions.size(); ++i) {
    if (SameText(actions[i].id, id)) return int(i);
  }
  return -1;
}

const char* CvarName(Group group) {
  switch (group) {
    case Group::kRace:
      return "fm4_keys_race";
    case Group::kCameras:
      return "fm4_keys_camera";
    default:
      return "fm4_keys_menu";
  }
}

bool KeyList::Has(uint8_t key) const { return std::find(keys.begin(), keys.begin() + count, key) != keys.begin() + count; }

bool KeyList::Add(uint8_t key) {
  if (count >= kMaxKeys || Has(key)) return false;
  keys[count++] = key;
  return true;
}

void KeyList::Remove(uint8_t key) {
  const auto end = keys.begin() + count;
  const auto at = std::find(keys.begin(), end, key);
  if (at == end) return;
  std::copy(at + 1, end, at);
  keys[--count] = 0;
}

bool KeyList::operator==(const KeyList& other) const {
  return count == other.count && std::equal(keys.begin(), keys.begin() + count, other.keys.begin());
}

KeyList TemplateKeys(Group group, Layout layout, size_t action) {
  switch (group) {
    case Group::kRace:
      return action < std::size(kRaceKeys) ? kRaceKeys[action][layout == Layout::kNoNumpad ? 1 : 0] : KeyList{};
    case Group::kCameras:
      return action < std::size(kCameraKeys) ? kCameraKeys[action] : KeyList{};
    default:
      return action < std::size(kMenuKeys) ? kMenuKeys[action] : KeyList{};
  }
}

std::string_view KeyName(uint8_t key) {
  for (const KeyNameEntry& e : kKeyNames) {
    if (e.key == key) return e.name;
  }
  return {};
}

std::optional<uint8_t> ParseKey(std::string_view name) {
  for (const KeyNameEntry& e : kKeyNames) {
    if (SameText(e.name, name)) return e.key;
  }
  return std::nullopt;
}

bool Reserved(uint8_t key) {
  return (key >= 0x70 && key <= 0x87) || key == 0x12 || key == 0x13 || key == 0x14 || key == 0x2C ||
         (key >= 0x5B && key <= 0x5D) || key == 0x90 || key == 0x91;
}

Overrides::Overrides() {
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) actions[size_t(g)].resize(Actions(g).size());
}

size_t Overrides::Count(Group group) const {
  const auto& list = actions[size_t(group)];
  return size_t(std::count_if(list.begin(), list.end(), [](const auto& o) { return o.has_value(); }));
}

size_t Overrides::Count() const { return Count(Group::kMenus) + Count(Group::kRace) + Count(Group::kCameras); }

std::vector<std::string> ParseOverrides(Group group, std::string_view text, Overrides* out) {
  std::vector<std::string> problems;
  auto& slots = out->actions[size_t(group)];
  std::fill(slots.begin(), slots.end(), std::nullopt);
  const std::string where = std::string(CvarName(group)) + ": ";
  std::vector<bool> named(slots.size(), false);
  for (std::string_view entry : Split(text, ';')) {
    entry = Trim(entry);
    if (entry.empty()) continue;
    const std::string quoted = "'" + std::string(entry) + "'";
    const size_t equals = entry.find('=');
    if (equals == std::string_view::npos) {
      problems.push_back(where + quoted + " has no '=' (action=Key,Key); skipped");
      continue;
    }
    const std::string_view id = Trim(entry.substr(0, equals));
    const int action = FindAction(group, id);
    if (action < 0) {
      problems.push_back(where + quoted + ": no action '" + std::string(id) + "' here; skipped");
      continue;
    }
    if (named[size_t(action)]) {
      problems.push_back(where + quoted + ": '" + std::string(id) + "' is named twice; the first kept");
      continue;
    }
    named[size_t(action)] = true;
    KeyList keys;
    std::string fault;
    const std::string_view list = Trim(entry.substr(equals + 1));
    if (!list.empty()) {
      for (std::string_view name : Split(list, ',')) {
        name = Trim(name);
        const std::optional<uint8_t> key = ParseKey(name);
        if (name.empty()) {
          fault = "an empty key";
        } else if (!key) {
          fault = "no key named '" + std::string(name) + "'";
        } else if (Reserved(*key)) {
          fault = std::string(KeyName(*key)) + " is kept for FM4ever and the window";
        } else if (keys.Has(*key)) {
          fault = std::string(KeyName(*key)) + " twice";
        } else if (!keys.Add(*key)) {
          fault = "more than " + std::to_string(kMaxKeys) + " keys";
        }
        if (!fault.empty()) break;
      }
    }
    if (!fault.empty()) {
      problems.push_back(where + quoted + ": " + fault + "; skipped (" + Actions(group)[size_t(action)].id +
                         " keeps its keys)");
      continue;
    }
    slots[size_t(action)] = keys;
  }
  return problems;
}

std::string FormatOverrides(Group group, const Overrides& overrides) {
  std::string out;
  const std::span<const Action> actions = Actions(group);
  for (size_t i = 0; i < actions.size(); ++i) {
    const std::optional<KeyList>& keys = overrides.at(group, i);
    if (!keys) continue;
    if (!out.empty()) out += ';';
    out += actions[i].id;
    out += '=';
    for (size_t k = 0; k < keys->count; ++k) {
      if (k) out += ',';
      out += KeyName(keys->keys[k]);
    }
  }
  return out;
}

BindingSet::BindingSet(Overrides overrides, std::vector<std::string>* problems) : overrides_(std::move(overrides)) {
  // Each context's keys in force: an override's own, else the template's less the keys overrides took there.
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    const std::span<const Action> actions = Actions(g);
    std::vector<uint8_t> taken;  // every key an override names in this context
    for (size_t i = 0; i < actions.size(); ++i) {
      if (const auto& o = overrides_.at(g, i)) taken.insert(taken.end(), o->keys.begin(), o->keys.begin() + o->count);
    }
    for (Layout layout : {Layout::kNumpad, Layout::kNoNumpad}) {
      std::vector<KeyList>& keys = keys_[size_t(g)][size_t(layout)];
      keys.resize(actions.size());
      for (size_t i = 0; i < actions.size(); ++i) {
        if (const auto& o = overrides_.at(g, i)) {
          keys[i] = *o;
          continue;
        }
        keys[i] = TemplateKeys(g, layout, i);
        for (uint8_t k : taken) keys[i].Remove(k);
      }
      // No lock-out: an action that must keep a key and has none gets its template's back, taken from whichever
      // actions hold them (until every such action has one; their templates share no key, so this ends).
      for (bool again = true; again;) {
        again = false;
        for (size_t i = 0; i < actions.size(); ++i) {
          if (actions[i].guard != Guard::kNeedsKey || keys[i].count) continue;
          keys[i] = TemplateKeys(g, layout, i);
          for (size_t j = 0; j < actions.size(); ++j) {
            if (j != i) keys[j] = Without(keys[j], keys[i]);
          }
          if (problems && layout == Layout::kNumpad) {
            problems->push_back(std::string(CvarName(g)) + ": " + actions[i].id + " (" + actions[i].label +
                                ") cannot be without a key; its own keys kept");
          }
          again = true;
        }
      }
    }
  }

  // The mapper's tables, each in the old table's order.
  for (Layout layout : {Layout::kNumpad, Layout::kNoNumpad}) {
    const size_t l = size_t(layout);
    const std::vector<KeyList>& menu = keys_[size_t(Group::kMenus)][l];
    const std::vector<KeyList>& race = keys_[size_t(Group::kRace)][l];
    const std::vector<KeyList>& camera = keys_[size_t(Group::kCameras)][l];

    std::vector<Binding>& m = tables_[size_t(Context::kMenu)][l];
    for (size_t i = 0; i < kMenuCount; ++i) AddKeys(m, menu[i], kMenuActions[i].effect);

    std::vector<Binding>& r = tables_[size_t(Context::kRace)][l];
    for (size_t i = 0; i < std::size(kRaceActions); ++i) AddKeys(r, race[i], kRaceActions[i].effect);

    // A free camera: CAMERAS' own actions, then MENUS' pad controls (not LIST UP / DOWN) on the keys CAMERAS left.
    std::vector<uint8_t> camera_keys;
    for (const KeyList& k : camera) camera_keys.insert(camera_keys.end(), k.keys.begin(), k.keys.begin() + k.count);
    auto inherited = [](KeyList keys, std::span<const uint8_t> skip) {
      for (uint8_t k : skip) keys.Remove(k);
      return keys;
    };
    std::vector<Binding>& f = tables_[size_t(Context::kFreeCamera)][l];
    for (size_t i = 0; i < kCameraCount; ++i) AddKeys(f, camera[i], kCameraActions[i].effect);
    for (size_t i = kSelect; i < kMenuCount; ++i) AddKeys(f, inherited(menu[i], camera_keys), kMenuActions[i].effect);

    // The car view's FREE LOOK (the dealership and the garage; the menu is hidden, so the arrows are free): MENUS'
    // D-pad and both sticks' keys turn the right stick (the left stick does nothing there - the player),
    // its other pad controls as in the menus (F leaves), and CAMERAS' UP / DOWN (the triggers) - in the old FREE
    // LOOK table's order.
    std::vector<uint8_t> look_keys;
    for (size_t i : {kCamUp, kCamDown}) {
      look_keys.insert(look_keys.end(), camera[i].keys.begin(), camera[i].keys.begin() + camera[i].count);
    }
    std::vector<Binding>& c = tables_[size_t(Context::kCarLook)][l];
    const Effect turn_up = Push(Axis::kRightY, 1), turn_down = Push(Axis::kRightY, -1),
                 turn_left = Push(Axis::kRightX, -1), turn_right = Push(Axis::kRightX, 1);
    auto add_menu = [&](size_t i, const Effect& effect) { AddKeys(c, inherited(menu[i], look_keys), effect); };
    add_menu(kDpadUpAction, turn_up);
    add_menu(kDpadDownAction, turn_down);
    add_menu(kDpadLeftAction, turn_left);
    add_menu(kDpadRightAction, turn_right);
    for (size_t i : {kSelect, kBackOut, kPadX, kPadY, kLb, kRb, kLt, kRt}) add_menu(i, kMenuActions[i].effect);
    AddKeys(c, camera[kCamUp], kCameraActions[kCamUp].effect);
    AddKeys(c, camera[kCamDown], kCameraActions[kCamDown].effect);
    for (size_t i : {kView, kMenuButton, kLsPress, kRsPress}) add_menu(i, kMenuActions[i].effect);
    add_menu(kLsUp, turn_up);
    add_menu(kLsDown, turn_down);
    add_menu(kLsLeft, turn_left);
    add_menu(kLsRight, turn_right);
    add_menu(kRsUp, turn_up);
    add_menu(kRsDown, turn_down);
    add_menu(kRsLeft, turn_left);
    add_menu(kRsRight, turn_right);
  }
}

const BindingSet& BindingSet::Defaults() {
  static const BindingSet defaults{Overrides()};
  return defaults;
}

std::span<const Binding> BindingSet::Table(Context context, Layout layout) const {
  return tables_[size_t(context)][size_t(layout)];
}

const KeyList& BindingSet::Keys(Group group, Layout layout, size_t action) const {
  return keys_[size_t(group)][size_t(layout)][action];
}

bool BindingSet::Binds(Context context, Layout layout, uint8_t key) const {
  const std::span<const Binding> table = Table(context, layout);
  return std::any_of(table.begin(), table.end(), [key](const Binding& b) { return b.key == key; });
}

uint8_t BindingSet::StartScreensKey(Layout layout) const {
  const KeyList& keys = Keys(Group::kMenus, layout, kSelect);
  return keys.count ? keys.keys[0] : 0;
}

bool BindingSet::IsDefault(Layout layout) const {
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    const std::vector<KeyList>& keys = keys_[size_t(g)][size_t(layout)];
    for (size_t i = 0; i < keys.size(); ++i) {
      if (!(keys[i] == TemplateKeys(g, layout, i))) return false;
    }
  }
  return true;
}

}  // namespace fm4::keyboard_pad
