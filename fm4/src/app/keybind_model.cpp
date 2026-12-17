// The KEY BINDINGS screen's logic (see keybind_model.h).
#include "app/keybind_model.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace fm4::keyboard_pad {
namespace {

std::span<const Action> ActionsOf(Group group) { return Actions(group); }

size_t Index(Group group, const char* id) {
  const int i = FindAction(group, id);
  return i < 0 ? 0 : size_t(i);
}

KeyList Without(KeyList keys, const KeyList& taken) {
  for (uint8_t k : taken.view()) keys.Remove(k);
  return keys;
}

}  // namespace

std::string CapLabel(uint8_t key) {
  if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return std::string(1, char(key));
  if (key >= 0x60 && key <= 0x69) return "NUM " + std::string(1, char('0' + (key - 0x60)));
  switch (key) {
    case 0x01: return "LMB";
    case 0x02: return "RMB";
    case 0x04: return "MMB";
    case 0x05: return "MOUSE BACK";
    case 0x06: return "MOUSE FORWARD";
    case 0x0A: return "WHEEL UP";
    case 0x0B: return "WHEEL DOWN";
    case 0x08: return "BACKSPACE";
    case 0x09: return "TAB";
    case 0x0D: return "ENTER";
    case 0x10: return "SHIFT";
    case 0x11: return "CTRL";
    case 0x1B: return "ESC";
    case 0x20: return "SPACE";
    case 0x21: return "PG UP";
    case 0x22: return "PG DN";
    case 0x23: return "END";
    case 0x24: return "HOME";
    case 0x25: return "LEFT";
    case 0x26: return "UP";
    case 0x27: return "RIGHT";
    case 0x28: return "DOWN";
    case 0x2D: return "INS";
    case 0x2E: return "DEL";
    case 0x6A: return "NUM *";
    case 0x6B: return "NUM +";
    case 0x6D: return "NUM -";
    case 0x6E: return "NUM .";
    case 0x6F: return "NUM /";
    case 0xBA: return ";";
    case 0xBB: return "=";
    case 0xBC: return ",";
    case 0xBD: return "-";
    case 0xBE: return ".";
    case 0xBF: return "/";
    case 0xC0: return "`";
    case 0xDB: return "[";
    case 0xDC: return "\\";
    case 0xDD: return "]";
    case 0xDE: return "'";
    default: break;
  }
  // A reserved key or one the table has no cap for: its name, in capitals.
  std::string name(KeyName(key));
  for (char& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
  return name.empty() ? "?" : name;
}

size_t ChangedCount(const BindingSet& set, Layout layout) {
  size_t changed = 0;
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    for (size_t i = 0; i < ActionsOf(g).size(); ++i) {
      if (!(set.Keys(g, layout, i) == TemplateKeys(g, layout, i))) ++changed;
    }
  }
  return changed;
}

std::vector<TabRow> TabRows(Group tab) {
  std::vector<TabRow> rows;
  auto action = [&](Group g, const char* id) { rows.push_back({TabRow::Kind::kAction, g, Index(g, id), nullptr}); };
  switch (tab) {
    case Group::kMenus:
      for (const char* id : {"a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start", "ls_press", "rs_press",
                             "dpad_up", "dpad_down", "dpad_left", "dpad_right", "ls_up", "ls_down", "ls_left",
                             "ls_right", "rs_up", "rs_down", "rs_left", "rs_right", "list_up", "list_down"}) {
        action(Group::kMenus, id);
      }
      break;
    case Group::kRace:
      for (size_t i = 0; i < ActionsOf(Group::kRace).size(); ++i) rows.push_back({TabRow::Kind::kAction, tab, i});
      break;
    case Group::kCameras:
      for (size_t i = 0; i < ActionsOf(Group::kCameras).size(); ++i) {
        rows.push_back({TabRow::Kind::kAction, tab, i});
      }
      rows.push_back({TabRow::Kind::kHeading, Group::kMenus, 0, "FROM MENUS - CHANGE THESE IN THE MENUS TAB"});
      // In a free camera the left stick moves the camera and the right stick turns it.
      for (const auto& [id, label] : {std::pair{"ls_up", "MOVE FORWARD"}, std::pair{"ls_down", "MOVE BACK"},
                                      std::pair{"ls_left", "MOVE LEFT"}, std::pair{"ls_right", "MOVE RIGHT"},
                                      std::pair{"rs_up", "LOOK UP"}, std::pair{"rs_down", "LOOK DOWN"},
                                      std::pair{"rs_left", "LOOK LEFT"}, std::pair{"rs_right", "LOOK RIGHT"}}) {
        rows.push_back({TabRow::Kind::kInherited, Group::kMenus, Index(Group::kMenus, id), label});
      }
      break;
  }
  return rows;
}

// ---- BindingsEditor ------------------------------------------------------------------------------

BindingsEditor::BindingsEditor(const BindingSet& saved, Layout layout) : saved_(saved.overrides()), layout_(layout) {
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    auto& keys = keys_[size_t(g)];
    keys.resize(ActionsOf(g).size());
    for (size_t i = 0; i < keys.size(); ++i) keys[i] = saved.Keys(g, layout, i);
  }
  at_start_ = keys_;
}

bool BindingsEditor::Changed(Group group, size_t action) const {
  return !(Keys(group, action) == TemplateKeys(group, layout_, action));
}

bool BindingsEditor::Shared(Group group, size_t action) const {
  const auto& keys = keys_[size_t(group)];
  for (uint8_t k : keys[action].view()) {
    for (size_t j = 0; j < keys.size(); ++j) {
      if (j != action && keys[j].Has(k)) return true;
    }
  }
  return false;
}

bool BindingsEditor::Dirty() const { return keys_ != at_start_; }

KeyList BindingsEditor::Inherited(size_t menu_action) const {
  KeyList keys = Keys(Group::kMenus, menu_action);
  for (const KeyList& camera : keys_[size_t(Group::kCameras)]) keys = Without(keys, camera);
  return keys;
}

BindingsEditor::Check BindingsEditor::Try(Group group, size_t action, size_t slot, uint8_t key) const {
  Check check;
  if (KeyName(key).empty()) {
    check.verdict = Verdict::kNotAKey;
    return check;
  }
  if (Reserved(key)) {
    check.verdict = Verdict::kReserved;
    return check;
  }
  const auto& keys = keys_[size_t(group)];
  const KeyList& own = keys[action];
  if (own.Has(key)) {
    check.verdict = Verdict::kSame;
    return check;
  }
  (void)slot;
  const std::span<const Action> actions = ActionsOf(group);
  size_t last_key_holder = SIZE_MAX;
  for (size_t j = 0; j < keys.size(); ++j) {
    if (j == action || !keys[j].Has(key)) continue;
    check.holders.push_back(j);
    if (actions[j].guard == Guard::kNeedsKey && keys[j].count == 1 && last_key_holder == SIZE_MAX) last_key_holder = j;
  }
  if (last_key_holder != SIZE_MAX) {
    check.verdict = Verdict::kLastKey;
    check.holders.erase(std::find(check.holders.begin(), check.holders.end(), last_key_holder));
    check.holders.insert(check.holders.begin(), last_key_holder);
    return check;
  }
  check.verdict = check.holders.empty() ? Verdict::kTake : Verdict::kClash;
  return check;
}

void BindingsEditor::Take(Group group, size_t action, size_t slot, uint8_t key) {
  auto& keys = keys_[size_t(group)];
  for (size_t j = 0; j < keys.size(); ++j) {
    if (j != action) keys[j].Remove(key);
  }
  KeyList& own = keys[action];
  if (own.Has(key)) return;
  if (slot < own.count) {
    own.keys[slot] = key;
  } else {
    own.Add(key);
  }
}

bool BindingsEditor::CanClear(Group group, size_t action, size_t slot) const {
  const KeyList& own = Keys(group, action);
  if (slot >= own.count) return false;
  return !(ActionsOf(group)[action].guard == Guard::kNeedsKey && own.count == 1);
}

BindingsEditor::ClearResult BindingsEditor::Clear(Group group, size_t action, size_t slot) {
  KeyList& own = keys_[size_t(group)][action];
  if (slot >= own.count) return ClearResult::kEmpty;
  if (ActionsOf(group)[action].guard == Guard::kNeedsKey && own.count == 1) return ClearResult::kNeedsKey;
  own.Remove(own.keys[slot]);
  return ClearResult::kCleared;
}

void BindingsEditor::Reset(Group group, size_t action) {
  auto& keys = keys_[size_t(group)];
  const KeyList mine = TemplateKeys(group, layout_, action);
  keys[action] = mine;
  // The template's keys back from whichever actions hold them; a template key two actions share (Num 2) stays with
  // the other one too when it is that one's template key as well.
  for (size_t j = 0; j < keys.size(); ++j) {
    if (j == action) continue;
    const KeyList own = TemplateKeys(group, layout_, j);
    for (uint8_t k : mine.view()) {
      if (!own.Has(k)) keys[j].Remove(k);
    }
  }
  KeepNeedsKey(group, 0);
}

void BindingsEditor::KeepNeedsKey(Group group, int depth) {
  // An action that must keep a key and lost its last one to a reset gets its own template keys back (their
  // templates share no key, so this ends; the depth is a guard only).
  if (depth > 8) return;
  const std::span<const Action> actions = ActionsOf(group);
  for (size_t i = 0; i < actions.size(); ++i) {
    if (actions[i].guard != Guard::kNeedsKey || Keys(group, i).count) continue;
    auto& keys = keys_[size_t(group)];
    keys[i] = TemplateKeys(group, layout_, i);
    for (size_t j = 0; j < keys.size(); ++j) {
      if (j != i) keys[j] = Without(keys[j], keys[i]);
    }
    KeepNeedsKey(group, depth + 1);
    return;
  }
}

void BindingsEditor::Reset(Group group) {
  auto& keys = keys_[size_t(group)];
  for (size_t i = 0; i < keys.size(); ++i) keys[i] = TemplateKeys(group, layout_, i);
}

void BindingsEditor::ResetAll() {
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) Reset(g);
}

std::optional<size_t> BindingsEditor::FirstEssentialUnbound() const {
  const std::span<const Action> actions = ActionsOf(Group::kRace);
  for (size_t i = 0; i < actions.size(); ++i) {
    if (actions[i].guard == Guard::kEssential && Keys(Group::kRace, i).count == 0) return i;
  }
  return std::nullopt;
}

Overrides BindingsEditor::ToOverrides() const {
  Overrides out;
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    const auto& keys = keys_[size_t(g)];
    const size_t n = keys.size();
    // An override for: an action off its template keys, and one the start had an override for and that was not
    // touched (it keeps meaning the same in the other layout). Then any other action whose template keys those
    // overrides take (it must say its keys itself), until none is left.
    std::vector<bool> in(n, false);
    for (size_t i = 0; i < n; ++i) {
      const KeyList t = TemplateKeys(g, layout_, i);
      in[i] = !(keys[i] == t) || (saved_.at(g, i).has_value() && keys[i] == at_start_[size_t(g)][i]);
    }
    for (bool again = true; again;) {
      again = false;
      std::vector<uint8_t> taken;
      for (size_t i = 0; i < n; ++i) {
        if (in[i]) taken.insert(taken.end(), keys[i].keys.begin(), keys[i].keys.begin() + keys[i].count);
      }
      for (size_t i = 0; i < n; ++i) {
        if (in[i]) continue;
        KeyList follows = TemplateKeys(g, layout_, i);
        for (uint8_t k : taken) follows.Remove(k);
        if (!(follows == keys[i])) {
          in[i] = true;
          again = true;
        }
      }
    }
    for (size_t i = 0; i < n; ++i) {
      if (in[i]) out.at(g, i) = keys[i];
    }
  }
  return out;
}

size_t BindingsEditor::ChangedCount() const {
  size_t changed = 0;
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    for (size_t i = 0; i < keys_[size_t(g)].size(); ++i) changed += Changed(g, i) ? 1 : 0;
  }
  return changed;
}

// ---- KeyCapture ----------------------------------------------------------------------------------

void KeyCapture::Begin() {
  active_ = true;
  armed_ = true;
  esc_since_ = -1.0;
}

void KeyCapture::Stop() {
  active_ = false;
  armed_ = false;
  esc_since_ = -1.0;
}

KeyCapture::Event KeyCapture::Update(const bool* keys, double now) {
  Event event;
  if (!active_) return event;
  if (armed_) {
    for (size_t k = 0; k < 256; ++k) ignored_[k] = keys[k];
    armed_ = false;
    return event;
  }
  for (size_t k = 0; k < 256; ++k) {
    if (ignored_[k] && !keys[k]) ignored_[k] = false;
  }
  if (esc_since_ >= 0.0) {
    if (!keys[kEsc]) {
      Stop();
      event.kind = Kind::kCancel;
    } else if (now - esc_since_ >= kEscHold) {
      Stop();
      event.kind = Kind::kKey;
      event.key = kEsc;
    }
    return event;
  }
  if (keys[kAlt]) {
    // Alt and what comes with it belong to the window; Alt itself is refused once.
    const bool first = !ignored_[kAlt];
    for (size_t k = 0; k < 256; ++k) ignored_[k] = ignored_[k] || keys[k];
    if (first) {
      event.kind = Kind::kRefused;
      event.key = kAlt;
    }
    return event;
  }
  if (keys[kEsc] && !ignored_[kEsc]) {
    esc_since_ = now;
    return event;
  }
  for (size_t k = 1; k < 256; ++k) {
    if (!keys[k] || ignored_[k] || k == kEsc) continue;
    ignored_[k] = true;
    if (KeyName(uint8_t(k)).empty()) continue;
    if (Reserved(uint8_t(k))) {
      event.kind = Kind::kRefused;
      event.key = uint8_t(k);
      return event;
    }
    Stop();
    event.kind = Kind::kKey;
    event.key = uint8_t(k);
    return event;
  }
  return event;
}

float KeyCapture::EscHeld(double now) const {
  if (!active_ || esc_since_ < 0.0) return 0.0f;
  return float(std::clamp((now - esc_since_) / kEscHold, 0.0, 1.0));
}

}  // namespace fm4::keyboard_pad
