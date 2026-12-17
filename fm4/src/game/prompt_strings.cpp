// The game's sentences that name an Xbox button, in the controller style in use: with a
// PlayStation or Nintendo style, "Press A to start the game." reads "Press Cross to start the game." /
// "Press B to start the game.", "PRESS THE BACK BUTTON TO CHANGE YOUR VIEW." names CREATE / MINUS, and so
// on. The Xbox style keeps the game's text, but for HOW TO PLAY's "Use your Xbox 360 controller", which reads
// "Use your controller" (the Xbox style is any XInput pad).
//
// Every string table text the game shows is read through sub_823A4410(table, id): a binary search of
// the loaded table for the 16-bit id (the name's hash, as the static initialisers and the scenes'
// "Table:IDS_Name" texts compute it: h = 0xFFFF; per lower-cased character h ^= c, h = rol16(h, 7)),
// returning a pointer to its UTF-16BE text. The hook runs the original and, for the ids below, replaces
// the English words in the text found (a copy in guest memory, made once per text and style): another
// language's text does not hold them and is left as it is, as is a text of another table with the same
// id. The list: every English string naming a pad button or the controller (a search of the 90 English
// tables), less those that read the same on every pad (the sticks, the D-pad), the
// Kinect-only ones and the Xbox Guide / Marketplace advice, which no button name fixes.
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "app/key_prompt_art.h"
#include "app/key_prompts.h"
#include "app/pad_style.h"
#include "game/guest_call.h"
#include "game/offline_achievements_text.h"

REX_EXTERN(__imp__sub_823A4410);
REXCVAR_DECLARE(int32_t, fm4_keyboard_layout);  // app\keyboard_input.cpp

namespace {

using fm4::guest::Guest;

constexpr uint16_t Hash(std::string_view name) {
  uint32_t h = 0xFFFF;
  for (char c : name) {
    const char lower = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    h ^= uint8_t(lower);
    h = ((h << 7) | (h >> 9)) & 0xFFFF;
  }
  return uint16_t(h);
}
static_assert(Hash("IDS_TokenCost") == 0xF915);  // carflow.str's key for it

// A replacement in a string: the English words, and what they read per style (PlayStation, Nintendo,
// Nintendo with SWAP A / B - null = as Nintendo; Xbox - null = the game's words; the keyboard - null =
// the game's words).
// The keyboard's words follow the key bindings: a template whose {a}, {rt}, {ls4} ... are the
// keys in force (app\key_prompts.h FillWords; the menus' keys, which the free cameras share, or with kRaceKeys a
// race's in the KEYBOARD LAYOUT in force). The opening race's tips (kTip) keep the fixed words per set
// instead - the menus', and in a race per layout, null = as the menus, the no-numpad layout null = as the numpad one
// (the tips stay on the default keys; no one can rebind before that race).
constexpr uint8_t kTip = 1, kRaceKeys = 2;
struct Words {
  const char* from;
  const char* playstation;
  const char* nintendo;
  const char* nintendo_swap = nullptr;
  const char* xbox = nullptr;
  const char* keyboard = nullptr;
  const char* keyboard_race = nullptr;
  const char* keyboard_race_nonumpad = nullptr;
  uint8_t kind = 0;  // kTip, kRaceKeys
};
struct Entry {
  uint16_t id;
  Words words;
};

// (table: IDS name; the English text, abridged)
const Entry kEntries[] = {
    // CarExperience: "To explore another car, press START to bring up the Autovista menu."
    {Hash("IDS_Explore_Description"), {"press START", "press OPTIONS", "press +", nullptr, nullptr, "press {start}"}},
    // CarExperience: "To interact with the car, press the A button or pull the RIGHT TRIGGER."
    {Hash("IDS_Interact_Description1"),
     {"press the A button or pull the RIGHT TRIGGER", "press the Cross button or pull R2",
      "press the B button or pull ZR", "press the A button or pull ZR", nullptr, "press {a} or {rt}"}},
    // CarExperience: "To exit the car, press the LEFT STICK (lean out) or press the B button."
    {Hash("IDS_Look_Description1"),
     {"or press the B button", "or press the Circle button", "or press the A button",
      "or press the B button", nullptr, "or press {b}"}},
    {Hash("IDS_Look_Description1"), {"press the LEFT STICK (lean out)", "press L3 (lean out)",
                                     "press the LEFT STICK (lean out)", nullptr, nullptr, "press {ls_press} (lean out)"}},
    // CarExperience (Autovista): the sticks, with the keyboard only (every pad has them).
    {Hash("IDS_Interact_Description2"),
     {"The RIGHT STICK can be used", nullptr, nullptr, nullptr, nullptr, "The mouse or {rs4} can be used"}},
    {Hash("IDS_Getin_Description"), {"Push forward on the LEFT STICK", nullptr, nullptr, nullptr, nullptr, "Press {ls_up}"}},
    {Hash("IDS_Move_Description2"), {"Use the RIGHT STICK", nullptr, nullptr, nullptr, nullptr, "Use the mouse or {rs4}"}},
    {Hash("IDS_Move_Description1"), {"Use the LEFT STICK", nullptr, nullptr, nullptr, nullptr, "Use {ls4}"}},
    {Hash("IDS_Look_Description2"),
     {"with the RIGHT STICK", nullptr, nullptr, nullptr, nullptr, "with the mouse or {rs4}"}},
    // InGame: "USE THE LEFT STICK TO STEER THE CAR." (the keyboard only; a race's tip).
    {Hash("IDS_Steering_Message"), {"THE LEFT STICK", nullptr, nullptr, nullptr, nullptr, nullptr, "A AND D", nullptr, kTip}},
    // Telemetry: "PRESS D-PAD DOWN TO EXIT" (the keyboard only; in a race).
    {Hash("IDS_Press_Dpad_Down"), {"D-PAD DOWN", nullptr, nullptr, nullptr, nullptr, "{DPAD_DOWN}", nullptr, nullptr, kRaceKeys}},
    // InGame: "HOLD DOWN THE RIGHT TRIGGER TO GO."
    {Hash("IDS_Accelerate_Message"), {"THE RIGHT TRIGGER", "R2", "ZR", nullptr, nullptr, "=", "W", nullptr, kTip}},
    // InGame: "PRESS THE BACK BUTTON TO CHANGE YOUR VIEW."
    {Hash("IDS_View_Message"), {"THE BACK BUTTON", "THE CREATE BUTTON", "THE MINUS BUTTON", nullptr, nullptr, "C",
                                  "TAB", "ENTER", kTip}},
    // InGame: "... To select camera and target car, press B and use the replay controls."
    {Hash("IDS_Create_Movie_Message"),
     {"press B and", "press Circle and", "press A and", "press B and", nullptr, "press {b} and"}},
    {Hash("IDS_Exporter_Message"),
     {"press B and", "press Circle and", "press A and", "press B and", nullptr, "press {b} and"}},
    // Main: "Press the A button to view the Rivals Leaderboards, ..."
    {Hash("IDS_Rivals_Message"),
     {"Press the A button", "Press the Cross button", "Press the B button", "Press the A button", nullptr,
      "Press {a}"}},
    // Main: "Use your Xbox 360 controller to play Forza Motorsport. ... and accelerate with the controller." (the
    // keyboard's: "Use your keyboard ... with the keys.")
    {Hash("IDS_Loading_ControllerDesc"),
     {"your Xbox 360 controller", "your PlayStation controller", "your Nintendo controller", nullptr,
      "your controller", "your keyboard"}},
    {Hash("IDS_Loading_ControllerDesc"),
     {"with the controller.", nullptr, nullptr, nullptr, nullptr, "with the keys."}},
    // Main: the tab bars' "LB" / "RB" (the whole text).
    {Hash("IDS_LB"), {"LB", "L1", "L", nullptr, nullptr, "{lb}"}},
    {Hash("IDS_RB"), {"RB", "R1", "R", nullptr, nullptr, "{rb}"}},
    // MainMenu: "Press A to start the game." / "To play with controller, press A."
    {Hash("IDS_A_Start"), {"Press A to", "Press Cross to", "Press B to", "Press A to", nullptr, "Press {a} to"}},
    {Hash("IDS_Controller_Play"), {"press A.", "press Cross.", "press B.", "press A.", nullptr, "press {a}."}},
    // Lobby: "Press A to rename this group."
    {Hash("IDS_OptionBucketNameDesc"),
     {"Press A to", "Press Cross to", "Press B to", "Press A to", nullptr, "Press {a} to"}},
    // Splitscreen: "Player 2 press the A button."
    {Hash("IDS_P2_Selection_Message"),
     {"press the A button", "press the Cross button", "press the B button", "press the A button", nullptr,
      "press {a}"}},
    // Storefront: the search fields' "PRESS X BUTTON".
    {Hash("IDS_GamertagDefault"), {"PRESS X BUTTON", "PRESS SQUARE BUTTON", "PRESS Y BUTTON", nullptr, nullptr, "PRESS {X}"}},
    {Hash("IDS_ManualKeywordDefault"),
     {"PRESS X BUTTON", "PRESS SQUARE BUTTON", "PRESS Y BUTTON", nullptr, nullptr, "PRESS {X}"}},
    // Tuning: "If you'd like to remove the setup, press the 'X' button."
    {Hash("IDS_SetupFileLocked_Remove_Msg"), {"the 'X' button", "the 'Square' button", "the 'Y' button", nullptr, nullptr, "the '{x}' key"}},
    // UpgradeAreas: "... Tip: Press the RB button to go to CONVERSION, ..."
    {Hash("IDS_Description_1"),
     {"Press the RB button", "Press the R1 button", "Press the R button", nullptr, nullptr, "Press {rb}"}},
    {Hash("IDS_Description_3"),
     {"Press the RB button", "Press the R1 button", "Press the R button", nullptr, nullptr, "Press {rb}"}},
    // MyProfile (the CONTROLLER page): "REWIND ON BACK"
    {Hash("IDS_Option_RewindOnBack"), {"REWIND ON BACK", "REWIND ON CREATE", "REWIND ON MINUS"}},
};

bool Listed(uint32_t id) {
  for (const Entry& e : kEntries) {
    if (e.id == id) return true;
  }
  return false;
}

// UTF-8 (the words; another keyboard layout's letters) to UTF-16.
std::u16string Wide(std::string_view s) {
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    char32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
    for (int k = 1; k < n && i + size_t(k) < s.size(); ++k) cp = (cp << 6) | (uint8_t(s[i + size_t(k)]) & 0x3F);
    i += size_t(n);
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out.push_back(char16_t(0xD800 + (cp >> 10)));
      out.push_back(char16_t(0xDC00 + (cp & 0x3FF)));
    } else {
      out.push_back(char16_t(cp));
    }
  }
  return out;
}

std::mutex g_mutex;
// (text, style << 16 | id, the keys' generation) -> FM4ever's text (0: as is). A change of the keys makes new copies
// at the next read (the old ones stay; a few short texts per change).
std::map<std::tuple<uint32_t, uint32_t, uint64_t>, uint32_t> g_copies;

}  // namespace

// A string table's text by id (r3 = the table, r4 = the id) -> its UTF-16BE text.
REX_HOOK_RAW(sub_823A4410) {
  const uint32_t id = ctx.r4.u32;
  __imp__sub_823A4410(ctx, base);
  const uint32_t text = ctx.r3.u32;
  // The online achievements' titles in their offline wording.
  if (const uint32_t ours = fm4::offline_achievements::ReplaceTitleText(ctx, base, id, text)) {
    ctx.r3.u64 = ours;
    return;
  }
  if (!text || !Listed(id)) return;
  // The renderer's index: the pads' 0-3, the keyboard's sets 4-7 (the menus, a race in each layout, the free
  // cameras).
  uint32_t style = fm4::pad_style::RendererIndex();
  if (style > 7) return;
  // The race's tips and telemetry's exit are read as the race loads (the menus' keys then): with the keyboard, the
  // race's keys.
  if (style >= 4 && (id == Hash("IDS_Accelerate_Message") || id == Hash("IDS_View_Message") ||
                     id == Hash("IDS_Steering_Message") || id == Hash("IDS_Press_Dpad_Down"))) {
    style = REXCVAR_GET(fm4_keyboard_layout) == 1 ? 6 : 5;
  }
  const uint64_t keys = style >= 4 ? fm4::key_prompt_art::Generation() : 0;
  const auto key = std::make_tuple(text, (style << 16) | id, keys);
  {
    std::lock_guard lock(g_mutex);
    if (const auto it = g_copies.find(key); it != g_copies.end()) {
      if (it->second) ctx.r3.u64 = it->second;
      return;
    }
  }
  std::u16string s;
  for (uint32_t at = text; s.size() < 8192; at += 2) {
    const char16_t c = char16_t((base[at] << 8) | base[at + 1]);
    if (!c) break;
    s.push_back(c);
  }
  bool changed = false;
  for (const Entry& e : kEntries) {
    if (e.id != id) continue;
    std::string filled;
    const char* to = nullptr;
    if (style <= 3) {
      to = style == 0   ? e.words.xbox
           : style == 1 ? e.words.playstation
           : style == 3 && e.words.nintendo_swap ? e.words.nintendo_swap
                         : e.words.nintendo;
    } else if (e.words.kind & kTip) {
      const char* race = e.words.keyboard_race ? e.words.keyboard_race : e.words.keyboard;
      const char* race_nn = e.words.keyboard_race_nonumpad ? e.words.keyboard_race_nonumpad : race;
      to = style == 5 ? race : style == 6 ? race_nn : e.words.keyboard;
    } else if (e.words.keyboard) {
      // The keys in force: a race's own for kRaceKeys, else the menus' (the free cameras': those they leave).
      using fm4::key_prompts::Set;
      const Set set = (e.words.kind & kRaceKeys) ? (style == 6 ? Set::kRaceNoNumpad : Set::kRace)
                      : style == 7                ? Set::kCamera
                                                  : Set::kMenus;
      bool complete = true;
      filled = fm4::key_prompt_art::Words(e.words.keyboard, set, &complete);
      if (complete) to = filled.c_str();  // a control without a key: the game's words
    }
    if (!to) continue;  // the Xbox style: the game's own words
    const std::u16string from = Wide(e.words.from), with = Wide(to);
    // The whole text for the tab labels (two letters that could be part of other words); else
    // every place the words are found.
    if (from.size() <= 2) {
      if (s == from) {
        s = with;
        changed = true;
      }
      continue;
    }
    for (size_t at = s.find(from); at != std::u16string::npos; at = s.find(from, at + with.size())) {
      s.replace(at, from.size(), with);
      changed = true;
    }
  }
  uint32_t copy = 0;
  if (changed) {
    Guest g(ctx, base);
    copy = g.Call(sub_82853370, {uint32_t(s.size() + 1) * 2});
    if (copy) {
      for (size_t i = 0; i <= s.size(); ++i) {
        const char16_t c = i < s.size() ? s[i] : 0;
        base[copy + 2 * i] = uint8_t(c >> 8);
        base[copy + 2 * i + 1] = uint8_t(c);
      }
    }
  }
  {
    std::lock_guard lock(g_mutex);
    g_copies[key] = copy;
  }
  if (copy) {
    ctx.r3.u64 = copy;
    REXLOG_INFO("[prompt strings] text {:04X} in style {}", id, style);
  }
}
