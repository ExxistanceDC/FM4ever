// The keyboard's prompts follow the key bindings (see key_prompts.h).
#include "app/key_prompts.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <span>

namespace fm4::key_prompts {
namespace {

using kp::Group;
using kp::Slot;

const kp::BindingSet& BindingsOf(const Sources& s) { return s.bindings ? *s.bindings : kp::BindingSet::Defaults(); }

void AddUnique(std::vector<uint8_t>* out, std::span<const uint8_t> keys) {
  for (uint8_t k : keys) {
    if (std::find(out->begin(), out->end(), k) == out->end()) out->push_back(k);
  }
}

bool IsListAction(std::string_view id) { return id == "list_up" || id == "list_down"; }

// MENUS' keys of a control (not LIST UP / DOWN, which push the right stick for the long lists only).
std::vector<uint8_t> MenuKeys(Slot slot, const Sources& s, kp::Layout layout) {
  std::vector<uint8_t> out;
  const std::span<const kp::Action> actions = kp::Actions(Group::kMenus);
  for (size_t i = 0; i < actions.size(); ++i) {
    if (IsListAction(actions[i].id) || kp::SlotOf(actions[i].effect) != slot) continue;
    const kp::KeyList& keys = BindingsOf(s).Keys(Group::kMenus, layout, i);
    AddUnique(&out, keys.view());
  }
  return out;
}

kp::Layout RaceLayoutOf(Set set) { return set == Set::kRaceNoNumpad ? kp::Layout::kNoNumpad : kp::Layout::kNumpad; }

std::vector<uint8_t> CameraKeys(Slot slot, const Sources& s, bool own_only) {
  std::vector<uint8_t> out, taken;
  const std::span<const kp::Action> actions = kp::Actions(Group::kCameras);
  for (size_t i = 0; i < actions.size(); ++i) {
    const kp::KeyList& keys = BindingsOf(s).Keys(Group::kCameras, s.layout, i);
    AddUnique(&taken, keys.view());
    if (kp::SlotOf(actions[i].effect) == slot) AddUnique(&out, keys.view());
  }
  if (own_only) return out;
  for (uint8_t k : MenuKeys(slot, s, s.layout)) {
    if (std::find(taken.begin(), taken.end(), k) == taken.end()) AddUnique(&out, {&k, 1});
  }
  return out;
}

std::vector<uint8_t> RaceKeys(Set set, Slot slot, const Sources& s) {
  const kp::Layout layout = RaceLayoutOf(set);
  std::vector<uint8_t> out;
  bool default_has = false;
  const std::span<const kp::Action> actions = kp::Actions(Group::kRace);
  for (size_t i = 0; i < actions.size(); ++i) {
    const Slot home = kp::SlotOf(actions[i].effect);
    if (home == Slot::kNone) continue;  // MOUSE CAMERA: no pad control, no prompt
    default_has = default_has || home == slot;
    const Slot target =
        s.race_layout && i < s.race_layout->target.size() ? s.race_layout->target[i] : home;
    if (target == slot) AddUnique(&out, BindingsOf(s).Keys(Group::kRace, layout, i).view());
  }
  if (!out.empty() || default_has) return out;
  // A control no RACE action has in the default layout (the D-pad's left / right ...): the menus' key, as the sets.
  return MenuKeys(slot, s, layout);
}

Recipe Single(std::vector<uint8_t> keys, Canvas canvas) {
  Recipe r;
  r.canvas = canvas;
  if (!keys.empty()) {
    r.kind = Recipe::Kind::kKey;
    r.keys = {keys.front()};
  }
  return r;
}

Recipe Cluster(Set set, std::initializer_list<Slot> slots, const Sources& s, Canvas canvas) {
  std::vector<uint8_t> keys;
  for (Slot slot : slots) {
    const std::vector<uint8_t> k = KeysOf(set, slot, s);
    if (!k.empty()) keys.push_back(k.front());  // a direction without a key is left out
  }
  Recipe r;
  r.canvas = canvas;
  if (keys.size() == 1) {
    r.kind = Recipe::Kind::kKey;
  } else if (keys.size() > 1) {
    r.kind = Recipe::Kind::kCluster;
  }
  r.keys = std::move(keys);
  return r;
}

constexpr std::initializer_list<Slot> kLeftStick = {Slot::kLeftUp, Slot::kLeftLeft, Slot::kLeftDown, Slot::kLeftRight};
constexpr std::initializer_list<Slot> kRightStick = {Slot::kRightUp, Slot::kRightLeft, Slot::kRightDown,
                                                     Slot::kRightRight};
constexpr std::initializer_list<Slot> kDpad = {Slot::kDpadUp, Slot::kDpadLeft, Slot::kDpadDown, Slot::kDpadRight};

bool IsRace(Set set) { return set == Set::kRace || set == Set::kRaceNoNumpad; }

// ---- Keys' faces and words ----

struct Named {
  uint8_t key;
  Face::Kind kind;
  const char* id;
  const char32_t* text;
  const char* word;  // in a sentence
  const char32_t* wide = nullptr;
};
constexpr Named kNamed[] = {
    {0x01, Face::Kind::kMouse, "lmb", U"LMB", "Left Mouse"},
    {0x02, Face::Kind::kMouse, "rmb", U"RMB", "Right Mouse"},
    {0x04, Face::Kind::kMouse, "mmb", U"MMB", "Middle Mouse"},
    // The side buttons and the wheel: a mouse picture on a square (the button or the wheel lit,
    // an arrow for the way), the whole words on a wide key.
    {0x05, Face::Kind::kMouse, "mouse_back", U"MOUSE BACK", "Mouse Back", U"MOUSE BACK"},
    {0x06, Face::Kind::kMouse, "mouse_forward", U"MOUSE FORWARD", "Mouse Forward", U"MOUSE FORWARD"},
    {0x0A, Face::Kind::kMouse, "wheel_up", U"WHEEL UP", "Wheel Up", U"WHEEL UP"},
    {0x0B, Face::Kind::kMouse, "wheel_down", U"WHEEL DOWN", "Wheel Down", U"WHEEL DOWN"},
    {0x08, Face::Kind::kWord, "backspace", U"BKSP", "Backspace", U"BACKSPACE"},
    {0x09, Face::Kind::kWord, "tab", U"TAB", "Tab", U"TAB"},
    {0x0D, Face::Kind::kWord, "enter", U"ENTER", "Enter", U"ENTER"},
    {0x10, Face::Kind::kWord, "shift", U"SHIFT", "Shift", U"SHIFT"},
    {0x11, Face::Kind::kWord, "ctrl", U"CTRL", "Ctrl", U"CTRL"},
    {0x1B, Face::Kind::kWord, "esc", U"ESC", "Esc"},
    {0x20, Face::Kind::kWord, "space", U"SPACE", "Space", U"SPACE"},
    {0x21, Face::Kind::kWord, "pgup", U"PG UP", "Page Up"},
    {0x22, Face::Kind::kWord, "pgdn", U"PG DN", "Page Down"},
    {0x23, Face::Kind::kWord, "end", U"END", "End"},
    {0x24, Face::Kind::kWord, "home", U"HOME", "Home"},
    {0x25, Face::Kind::kArrow, "left", U"←", "Left"},
    {0x26, Face::Kind::kArrow, "up", U"↑", "Up"},
    {0x27, Face::Kind::kArrow, "right", U"→", "Right"},
    {0x28, Face::Kind::kArrow, "down", U"↓", "Down"},
    {0x2D, Face::Kind::kWord, "ins", U"INS", "Insert"},
    {0x2E, Face::Kind::kWord, "del", U"DEL", "Delete"},
    {0x60, Face::Kind::kWord, "num0", U"NUM 0", "Num 0", U"NUM 0"},
    {0x61, Face::Kind::kNumpad, "num1", U"1", "Num 1"},
    {0x62, Face::Kind::kNumpad, "num2", U"2", "Num 2"},
    {0x63, Face::Kind::kNumpad, "num3", U"3", "Num 3"},
    {0x64, Face::Kind::kNumpad, "num4", U"4", "Num 4"},
    {0x65, Face::Kind::kNumpad, "num5", U"5", "Num 5"},
    {0x66, Face::Kind::kNumpad, "num6", U"6", "Num 6"},
    {0x67, Face::Kind::kNumpad, "num7", U"7", "Num 7"},
    {0x68, Face::Kind::kNumpad, "num8", U"8", "Num 8"},
    {0x69, Face::Kind::kNumpad, "num9", U"9", "Num 9"},
    {0x6A, Face::Kind::kNumpad, "num_star", U"*", "Num *"},
    {0x6B, Face::Kind::kNumpad, "num_plus", U"+", "Num +"},
    {0x6D, Face::Kind::kNumpad, "num_minus", U"–", "Num -"},
    {0x6E, Face::Kind::kNumpad, "num_period", U".", "Num ."},
    {0x6F, Face::Kind::kNumpad, "num_slash", U"/", "Num /"},
};

const Named* NamedOf(uint8_t key) {
  for (const Named& n : kNamed) {
    if (n.key == key) return &n;
  }
  return nullptr;
}

std::string Hex(char32_t c) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string out;
  const int digits = c < 0x100 ? 2 : c < 0x10000 ? 4 : 6;
  for (int i = digits - 1; i >= 0; --i) out.push_back(kDigits[(c >> (i * 4)) & 0xF]);
  return out;
}

void Utf8(char32_t c, std::string* out) {
  if (c < 0x80) {
    out->push_back(char(c));
  } else if (c < 0x800) {
    out->push_back(char(0xC0 | (c >> 6)));
    out->push_back(char(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    out->push_back(char(0xE0 | (c >> 12)));
    out->push_back(char(0x80 | ((c >> 6) & 0x3F)));
    out->push_back(char(0x80 | (c & 0x3F)));
  } else {
    out->push_back(char(0xF0 | (c >> 18)));
    out->push_back(char(0x80 | ((c >> 12) & 0x3F)));
    out->push_back(char(0x80 | ((c >> 6) & 0x3F)));
    out->push_back(char(0x80 | (c & 0x3F)));
  }
}

char32_t CharacterOf(uint8_t key, const CharLabels& labels) {
  if (!IsCharacterKey(key)) return 0;
  const char32_t c = labels ? labels(key) : 0;
  return c ? c : UsCharacter(key);
}

}  // namespace

const char* SetName(Set set) {
  static constexpr const char* kNames[] = {"keyboard", "keyboard_race", "keyboard_race_nonumpad", "keyboard_camera"};
  return kNames[size_t(set) < kSetCount ? size_t(set) : 0];
}

const char* PictureFile(Picture picture) {
  static constexpr const char* kFiles[] = {"a.png",       "b.png",      "x.png",          "y.png",
                                           "start.png",   "back.png",   "lt.png",         "rt.png",
                                           "rb.png",      "ls.png",     "rs.png",         "dpad.png",
                                           "dpad_lr.png", "hud_dpad_left.png", "hud_dpad_updown.png",
                                           "tab_lb.png",  "tab_lbh.png", "tab_rb.png",    "tab_rbh.png",
                                           "wide/a.png",  "lb.png"};
  static_assert(std::size(kFiles) == kPictureCount);
  return size_t(picture) < kPictureCount ? kFiles[size_t(picture)] : "";
}

std::vector<uint8_t> KeysOf(Set set, Slot slot, const Sources& sources) {
  switch (set) {
    case Set::kRace:
    case Set::kRaceNoNumpad:
      return RaceKeys(set, slot, sources);
    case Set::kCamera:
      return CameraKeys(slot, sources, false);
    default:
      return MenuKeys(slot, sources, sources.layout);
  }
}

Recipe RecipeOf(Set set, Picture picture, const Sources& s) {
  const bool race = IsRace(set);
  // The HUD's D-pads and the tab labels: the menus' keys, but a race's own D-pad up / down.
  auto menus = [&](Slot slot) { return MenuKeys(slot, s, race ? RaceLayoutOf(set) : s.layout); };
  switch (picture) {
    case Picture::kA: return Single(KeysOf(set, Slot::kA, s), Canvas::kSquare);
    case Picture::kB: return Single(KeysOf(set, Slot::kB, s), Canvas::kSquare);
    case Picture::kX: return Single(KeysOf(set, Slot::kX, s), Canvas::kSquare);
    case Picture::kY: return Single(KeysOf(set, Slot::kY, s), Canvas::kSquare);
    case Picture::kStart: return Single(KeysOf(set, Slot::kStart, s), Canvas::kSquare);
    case Picture::kBack: return Single(KeysOf(set, Slot::kBack, s), Canvas::kSquare);
    case Picture::kLt: return Single(KeysOf(set, Slot::kLeftTrigger, s), Canvas::kSquare);
    case Picture::kRt: return Single(KeysOf(set, Slot::kRightTrigger, s), Canvas::kSquare);
    case Picture::kRb: return Single(KeysOf(set, Slot::kRightShoulder, s), Canvas::kSquare);
    case Picture::kLb: return Single(KeysOf(set, Slot::kLeftShoulder, s), Canvas::kSquare);
    case Picture::kLongA: return Single(KeysOf(set, Slot::kA, s), Canvas::kWide);
    case Picture::kLs:
      // A race's left stick is its steering pair.
      return race ? Cluster(set, {Slot::kLeftLeft, Slot::kLeftRight}, s, Canvas::kSquare)
                  : Cluster(set, kLeftStick, s, Canvas::kSquare);
    case Picture::kRs:
      // The numpad race's right stick: look left / back / right (Enter, looking forward, not on it; the pick).
      return set == Set::kRace ? Cluster(set, {Slot::kRightLeft, Slot::kRightDown, Slot::kRightRight}, s, Canvas::kSquare)
                               : Cluster(set, kRightStick, s, Canvas::kSquare);
    case Picture::kDpad:
      // The free camera's D-pad: its zoom pair; a race's: telemetry (the no-numpad race's up only, T).
      if (set == Set::kMenus) return Cluster(set, kDpad, s, Canvas::kSquare);
      if (set == Set::kRaceNoNumpad) return Single(KeysOf(set, Slot::kDpadUp, s), Canvas::kSquare);
      return Cluster(set, {Slot::kDpadUp, Slot::kDpadDown}, s, Canvas::kSquare);
    case Picture::kDpadLr: return Cluster(set, {Slot::kDpadLeft, Slot::kDpadRight}, s, Canvas::kSquare);
    case Picture::kHudDpadLeft:
      return Single(race ? KeysOf(set, Slot::kDpadLeft, s) : menus(Slot::kDpadLeft), Canvas::kHud76);
    case Picture::kHudDpadUpDown: {
      if (set == Set::kRaceNoNumpad) return Single(KeysOf(set, Slot::kDpadUp, s), Canvas::kHud96);
      if (race) return Cluster(set, {Slot::kDpadUp, Slot::kDpadDown}, s, Canvas::kHud96);
      Recipe r = Cluster(Set::kMenus, {Slot::kDpadUp, Slot::kDpadDown},
                         Sources{s.bindings, s.layout, nullptr}, Canvas::kHud96);
      return r;
    }
    case Picture::kTabLb:
    case Picture::kTabLbLit:
    case Picture::kTabRb:
    case Picture::kTabRbLit: {
      const bool rb = picture == Picture::kTabRb || picture == Picture::kTabRbLit;
      Recipe r = Single(menus(rb ? Slot::kRightShoulder : Slot::kLeftShoulder), Canvas::kTab);
      r.tab = rb ? 1 : 0;
      r.lit = picture == Picture::kTabLbLit || picture == Picture::kTabRbLit;
      return r;
    }
    default:
      return {};
  }
}

std::array<Recipe, kPictureCount> RecipesOf(Set set, const Sources& sources) {
  std::array<Recipe, kPictureCount> out;
  for (size_t p = 0; p < kPictureCount; ++p) out[p] = RecipeOf(set, Picture(p), sources);
  return out;
}

bool IsCharacterKey(uint8_t key) {
  return (key >= 0x30 && key <= 0x39) || (key >= 0x41 && key <= 0x5A) || (key >= 0xBA && key <= 0xC0) ||
         (key >= 0xDB && key <= 0xDE);
}

char32_t UsCharacter(uint8_t key) {
  if ((key >= 0x30 && key <= 0x39) || (key >= 0x41 && key <= 0x5A)) return char32_t(key);
  switch (key) {
    case 0xBA: return U';';
    case 0xBB: return U'=';
    case 0xBC: return U',';
    case 0xBD: return U'-';
    case 0xBE: return U'.';
    case 0xBF: return U'/';
    case 0xC0: return U'`';
    case 0xDB: return U'[';
    case 0xDC: return U'\\';
    case 0xDD: return U']';
    case 0xDE: return U'\'';
    default: return 0;
  }
}

Face FaceOf(uint8_t key, const CharLabels& labels) {
  Face face;
  if (const char32_t c = CharacterOf(key, labels)) {
    face.kind = Face::Kind::kChar;
    face.id = "c" + Hex(c);
    face.text = c == U'-' ? U"–" : std::u32string(1, c);
    return face;
  }
  if (const Named* n = NamedOf(key)) {
    face.kind = n->kind;
    face.id = n->id;
    face.text = n->text;
    if (n->wide) {
      face.long_key = true;
      face.wide_text = n->wide;
    }
    return face;
  }
  // A key without a cap of its own (reserved keys never reach here): its name in capitals.
  const std::string_view name = kp::KeyName(key);
  for (char c : name) face.text.push_back(char32_t(std::toupper(static_cast<unsigned char>(c))));
  if (face.text.empty()) face.text = U"?";
  return face;
}

std::string ClusterId(const std::vector<uint8_t>& keys, const CharLabels& labels) {
  std::string out = "cl" + std::to_string(keys.size()) + ":";
  for (size_t i = 0; i < keys.size(); ++i) out += (i ? "." : "") + FaceOf(keys[i], labels).id;
  return out;
}

std::string WordOf(uint8_t key, bool capitals, const CharLabels& labels) {
  std::string out;
  if (const char32_t c = CharacterOf(key, labels)) {
    Utf8(c, &out);
  } else if (const Named* n = NamedOf(key)) {
    out = n->word;
  } else {
    out = std::string(kp::KeyName(key));
  }
  if (capitals) {
    for (char& ch : out) ch = char(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string ControlWord(Set set, Slot slot, bool capitals, const Sources& sources, const CharLabels& labels) {
  std::vector<uint8_t> keys;
  if (IsRace(set)) {
    keys = RaceKeys(set, slot, sources);
  } else if (set == Set::kCamera) {
    // The menus' keys a free camera leaves them (its own keys move it, not the menus' control).
    std::vector<uint8_t> taken;
    for (size_t i = 0; i < kp::Actions(Group::kCameras).size(); ++i) {
      AddUnique(&taken, BindingsOf(sources).Keys(Group::kCameras, sources.layout, i).view());
    }
    for (uint8_t k : MenuKeys(slot, sources, sources.layout)) {
      if (std::find(taken.begin(), taken.end(), k) == taken.end()) keys.push_back(k);
    }
  } else {
    keys = MenuKeys(slot, sources, sources.layout);
  }
  return keys.empty() ? std::string() : WordOf(keys.front(), capitals, labels);
}

std::string FillWords(std::string_view text, Set set, const Sources& sources, const CharLabels& labels,
                      bool* complete) {
  if (complete) *complete = true;
  struct Name {
    const char* name;
    Slot slot;
  };
  static constexpr Name kNames[] = {
      {"a", Slot::kA},           {"b", Slot::kB},
      {"x", Slot::kX},           {"y", Slot::kY},
      {"lb", Slot::kLeftShoulder}, {"rb", Slot::kRightShoulder},
      {"lt", Slot::kLeftTrigger}, {"rt", Slot::kRightTrigger},
      {"back", Slot::kBack},     {"start", Slot::kStart},
      {"ls_press", Slot::kLeftThumb}, {"rs_press", Slot::kRightThumb},
      {"dpad_up", Slot::kDpadUp}, {"dpad_down", Slot::kDpadDown},
      {"dpad_left", Slot::kDpadLeft}, {"dpad_right", Slot::kDpadRight},
      {"ls_up", Slot::kLeftUp},  {"ls_down", Slot::kLeftDown},
      {"ls_left", Slot::kLeftLeft}, {"ls_right", Slot::kLeftRight},
      {"rs_up", Slot::kRightUp}, {"rs_down", Slot::kRightDown},
      {"rs_left", Slot::kRightLeft}, {"rs_right", Slot::kRightRight},
  };
  std::string out;
  size_t at = 0;
  while (at < text.size()) {
    const size_t open = text.find('{', at);
    const size_t close = open == std::string_view::npos ? open : text.find('}', open);
    if (close == std::string_view::npos) {
      out.append(text.substr(at));
      break;
    }
    out.append(text.substr(at, open - at));
    std::string name(text.substr(open + 1, close - open - 1));
    const bool capitals = std::any_of(name.begin(), name.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
    for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    std::string word;
    if (name == "ls4" || name == "rs4") {
      const bool left = name == "ls4";
      for (Slot slot : left ? kLeftStick : kRightStick) {
        const std::string w = ControlWord(set, slot, capitals, sources, labels);
        if (w.empty()) continue;
        word += (word.empty() ? "" : " ") + w;
      }
    } else {
      for (const Name& n : kNames) {
        if (name == n.name) word = ControlWord(set, n.slot, capitals, sources, labels);
      }
    }
    if (word.empty() && complete) *complete = false;
    out += word;
    at = close + 1;
  }
  return out;
}

bool Generation::Update(const Stamp& now) {
  if (made_ && now == last_) return false;
  made_ = true;
  last_ = now;
  ++value_;
  return true;
}

}  // namespace fm4::key_prompts
