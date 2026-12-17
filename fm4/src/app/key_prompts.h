// The keyboard's prompts follow the key bindings:
// which key each of the game's prompt pictures shows, and the words its sentences use, composed from the bindings in
// force, the CONTROLLER page's layout and the keyboard's own layout. Pure logic, no SDK or game state: app\key_caps.h
// draws the pictures, app\key_prompt_art.h feeds this from the game, key_prompts_test.cpp checks it.
//
// The game's prompt pictures (gpu\wide_art.cpp kPromptOriginals: the button icons, the two HUD D-pads, the four tab
// labels and the help bars' long key) are replaced per set of keys: the menus, a race in each KEYBOARD LAYOUT, the
// free cameras (pad_style::RendererIndex 4-7). A picture stands for a pad control; it shows the first key that
// presses that control where the set is in use:
//   - the menus: MENUS' action of that control;
//   - a free camera: CAMERAS' action of that control, then MENUS' keys CAMERAS left free (the free camera's table);
//   - a race: the RACE action the CONTROLLER page's layout puts on that control (stage
//     3b: under layout 2 the A picture shows SHIFT DOWN's key); a control the default
//     layout gives a RACE action but this layout leaves free shows no key; one no RACE
//     action ever has (the D-pad's left / right) shows the menus' key, as the sets did.
// The sticks and the D-pad are clusters of their directions' keys ("W / A S D"); which directions each set
// shows is sets' choice (a race's left stick its steering pair, the numpad race's right stick its look left /
// back / right, the free camera's D-pad its zoom pair ...), so the templates give exactly the pictures drew.
// The tab labels always show the menus' LB / RB keys; the HUD's D-pads the menus' (a race: its own up / down).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "app/drive_layout.h"
#include "app/key_bindings.h"

namespace fm4::key_prompts {

namespace kp = fm4::keyboard_pad;

// The sets, by the renderer's keyboard style index less 4 (pad_style::RendererIndex).
enum class Set : uint8_t { kMenus = 0, kRace = 1, kRaceNoNumpad = 2, kCamera = 3 };
constexpr size_t kSetCount = 4;
const char* SetName(Set set);  // "keyboard", "keyboard_race", ... (folders' names)

// The prompt pictures of a set, in gpu\wide_art.cpp kPromptOriginals' order (its icons; the pad pictures are not
// keys), and the help bars' long key.
// kLb: no game picture (the game has no LB icon), FM4ever's own pages' LB (app\pad_glyphs.h).
enum class Picture : uint8_t {
  kA, kB, kX, kY, kStart, kBack, kLt, kRt, kRb, kLs, kRs, kDpad, kDpadLr, kHudDpadLeft, kHudDpadUpDown,
  kTabLb, kTabLbLit, kTabRb, kTabRbLit, kLongA, kLb, kCount
};
constexpr size_t kPictureCount = size_t(Picture::kCount);
const char* PictureFile(Picture picture);  // "a.png", ..., "wide/a.png" (sets' files)

// The canvas a picture is drawn on.
enum class Canvas : uint8_t {
  kSquare,  // 128x128, the cap over 16-112
  kHud76,   // the HUD's D-pad left: 76x76, the cap's face over all of it
  kHud96,   // the HUD's D-pad up / down: 96x96, the face over (0, 4)-(92, 96)
  kTab,     // a tab label, 192x72 (chevrons and a small outlined key)
  kWide,    // the long key: a wide key with its word, 128 tall (a short key: its square cap)
};

// What a picture shows: one key, a cluster of keys, or nothing (an empty cap).
struct Recipe {
  enum class Kind : uint8_t { kEmpty, kKey, kCluster };
  Kind kind = Kind::kEmpty;
  Canvas canvas = Canvas::kSquare;
  std::vector<uint8_t> keys;  // kKey: one; kCluster: 2 (left / right or up / down), 3 or 4 (up, left, down, right)
  bool lit = false;           // a tab label: the lit one
  int tab = 0;                // a tab label: 0 LB, 1 RB
  bool operator==(const Recipe& other) const = default;
};

// Everything a set's pictures and words come from.
struct Sources {
  const kp::BindingSet* bindings = nullptr;  // null: the templates
  kp::Layout layout = kp::Layout::kNumpad;   // the KEYBOARD LAYOUT in force (the menus' and cameras' keys; a race set
                                             // has its own)
  // The CONTROLLER page's layout in a race (null: the default layout, as the bindings name the controls).
  const kp::RaceLayout* race_layout = nullptr;
};

// The keys that press a pad control where the set is in use, in order (the first is the one shown).
std::vector<uint8_t> KeysOf(Set set, kp::Slot slot, const Sources& sources);
// A set's pictures.
Recipe RecipeOf(Set set, Picture picture, const Sources& sources);
std::array<Recipe, kPictureCount> RecipesOf(Set set, const Sources& sources);

// ---- Keys as the player's keyboard prints them -----------------------------------------------------

// The character a character key prints in the keyboard's layout (unshifted, as a capital), 0 for a key that prints
// none or is no character key: the letters, the digits and the punctuation keys (app\key_prompt_art.cpp asks SDL;
// the tests pass a layout of their own). Null: the US layout's.
using CharLabels = std::function<char32_t(uint8_t key)>;
// A character key: the letters, the digits, ; = , - . / ` [ \ ] ' (by position: VK 0x30-0x39, 0x41-0x5A,
// 0xBA-0xC0, 0xDB-0xDE).
bool IsCharacterKey(uint8_t key);
// The US layout's character of a character key (the minus key '-').
char32_t UsCharacter(uint8_t key);

// A key's cap: the cap library's name for it ("c57", "enter", "num4", "lmb"; app\key_caps.h), its words on a cap
// ("W", "ENTER", "PG UP"), and whether it is a long key (a wide key with its word on the help bars' A; its short word
// in a rectangle on a square cap): Enter, Space, Backspace, Shift, Tab, Ctrl, Num 0.
struct Face {
  enum class Kind : uint8_t { kChar, kWord, kNumpad, kArrow, kMouse };
  Kind kind = Kind::kWord;
  std::string id;
  std::u32string text;       // kChar the character; kWord the cap's word (a long key's short one); kNumpad the digit
                             // or sign under NUM; kArrow an arrow character; kMouse "LMB" ...
  std::u32string wide_text;  // a long key's word on a wide key ("BACKSPACE")
  bool long_key = false;
};
Face FaceOf(uint8_t key, const CharLabels& labels = nullptr);
// The library's name of a cluster ("cl4:c57.c41.c53.c44" W / A S D, "cl2:up.down").
std::string ClusterId(const std::vector<uint8_t>& keys, const CharLabels& labels = nullptr);

// A key in a sentence: "Enter", "Esc", "W", "Num 0", "Page Up", "Right Mouse"; capitals for a text in capitals.
std::string WordOf(uint8_t key, bool capitals, const CharLabels& labels = nullptr);

// The words of a pad control in a set's sentences: its first key's word. For the menus' and the free cameras'
// texts the menus' keys (a free camera: those CAMERAS left free), for a race the race's (as the pictures).
std::string ControlWord(Set set, kp::Slot slot, bool capitals, const Sources& sources,
                        const CharLabels& labels = nullptr);

// Fills a sentence template: {a} {b} {x} {y} {lb} {rb} {lt} {rt} {back} {start} {ls_press} {rs_press} {ls_up}
// {dpad_down} ... the control's word, {ls4} / {rs4} a stick's four ways ("W A S D", up left down right); a name in
// capitals ({X}, {DPAD_DOWN}) gives the word in capitals. `complete` (optional): false when a control had no key.
std::string FillWords(std::string_view text, Set set, const Sources& sources, const CharLabels& labels = nullptr,
                      bool* complete = nullptr);

// ---- When to compose again ----------------------------------------------------------------------------

// What the pictures were last made from. Any change of the bindings, the CONTROLLER page's layout or the keyboard's
// layout makes them stale; nothing else does.
struct Stamp {
  uint64_t bindings = 0;      // the bindings' serial (each ReloadBindings a new one)
  uint64_t race_layout = 0;   // controller_layout's change counter
  uint64_t labels = 0;        // the keyboard layout's change counter
  bool operator==(const Stamp& other) const = default;
};

class Generation {
 public:
  // True (and the generation moved on) when `now` differs from the stamp last made with.
  bool Update(const Stamp& now);
  uint64_t value() const { return value_; }

 private:
  bool made_ = false;
  Stamp last_;
  uint64_t value_ = 0;
};

}  // namespace fm4::key_prompts
