// The pictures that show the keyboard's race keys,
// drawn from the key bindings:
//   - the KEYBOARD + MOUSE page: while the bindings are the KEYBOARD LAYOUT's own (BindingSet::IsDefault), the page
//     keeps the keyboard picture of that layout; once any key is rebound, the picture's place shows the live
//     list of the RACE actions and their keys (three columns of seven rows, a changed row marked red,
//     a row without a key reading UNBOUND). The list is drawn at the picture's size, so it takes exactly its place
//     (under the page's six rows, above the help line, left of the description's divider);
//   - HOW TO PLAY with the keyboard: on the layout's own keys the whole-keyboard picture; after a rebind the
//     six-key card: GAS, BRAKE, STEERING, HANDBRAKE, CHANGE VIEW, REWIND, each a row of key caps with the
//     page's own tick and label beside it (the labels are the scene's texts, moved by game\howto_keyboard.cpp).
// The keys are actions (stage 3b): a RACE action's keys drive it under any CONTROLLER layout, so the rows need no
// layout of their own. The caps are app\key_caps.h's (the prompts' caps, long keys as wide keys with their whole
// word); the list's words in FM4's font A (app\game_font.h). Pure CPU code, both platforms; no SDK or game state:
// app\key_prompt_art.cpp draws them on a change of the keys and hands them to the renderer, key_prompts_test.cpp
// checks them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "app/game_ui_art.h"
#include "app/key_bindings.h"

namespace fm4::game_font {
class Font;
}

namespace fm4::binding_pictures {

namespace kp = fm4::keyboard_pad;
using Image = game_ui_art::Image;  // 8-bit R, G, B, A rows, natural colours

// ---- What shows ----

// The page's picture (and HOW TO PLAY's) on these bindings: the layout's own keyboard picture while every action is on
// its template's keys, else the list (the card).
bool ShowsList(const kp::BindingSet& bindings, kp::Layout layout);

// The renderer's layout picture for the KEYBOARD + MOUSE page (exec\wide_art.h KeyboardPicture): -1 while the page is
// down; else the KEYBOARD LAYOUT's picture (0 numpad, 1 no numpad), or its list (kListPicture + the layout) when
// `list` and the list was drawn.
constexpr int kListPicture = 2;
int PagePicture(bool page_shown, int layout, bool list);

// ---- The KEYBOARD + MOUSE page's list ----

struct Row {
  const char* label = "";  // the RACE action's words (key_bindings: GAS, BRAKE ...)
  kp::KeyList keys;        // in force, in order
  bool changed = false;    // off its template's keys
};
constexpr size_t kListColumns = 3, kListRowsPerColumn = 7;
// The 19 RACE actions in the table's order, filled down the columns (GAS ... SHIFT DOWN, CLUTCH ... LOOK STRAIGHT
// BACK, REWIND ... HEAT DAMAGE).
std::vector<Row> RaceList(const kp::BindingSet& bindings, kp::Layout layout);

// A key's cap, 128 pixels tall (a square cap 128 wide, a long key's wide key wider; the cap's rim 16 pixels in from
// every side), or an empty image when there is none.
using CapSource = std::function<Image(uint8_t key)>;

// The list's size and look: the KEYBOARD + MOUSE picture's (gpu\kbm_keyboard_labels.inc).
struct ListLook {
  uint32_t width = 0, height = 0;  // pixels
  float pixels_per_unit = 3.0f;    // of the game's 1280x720 frame, as the page shows it
  float label_em = 44.0f;          // pixels
  uint8_t label_colour[3] = {207, 208, 207};
};
// False when the font is missing (nothing drawn).
bool DrawList(const std::vector<Row>& rows, const game_font::Font* font, const CapSource& cap, const ListLook& look,
              Image* out);

// ---- HOW TO PLAY's card ----

struct CardRow {
  const char* label = "";      // the page's label for the row (its scene text says it; for logs and tests)
  std::vector<uint8_t> keys;   // the caps, left to right
  bool changed = false;
};
constexpr size_t kCardRows = 6;
// GAS, BRAKE, STEERING (steer left's and right's keys in pairs: left 1, right 1, left 2, right 2 ...), HANDBRAKE,
// CHANGE VIEW, REWIND.
std::array<CardRow, kCardRows> Card(const kp::BindingSet& bindings, kp::Layout layout);

// The card on the page, in the game's 1280x720 frame: the picture's quad
// (HOW TO PLAY's pad picture made this shape; 512 units tall as the pad's, its left edge the keyboard pictures'),
// the caps right-aligned to a column, each row's tick beside them and its label right of the tick.
constexpr float kCardLeft = 160.0f, kCardRight = 480.0f, kCardTop = 111.0f, kCardBottom = 623.0f;
constexpr float kCardCapsRight = 455.0f;  // the caps' right edge (their rim)
constexpr float kCardTickX = 473.0f;      // a row's tick (1 x 13 units)
constexpr float kCardLabelX = 482.0f;     // a row's label, left-aligned (the tick + the game's 9-unit gap)
constexpr float kCardFace = 40.0f;        // a cap's height (rim to rim)
constexpr float kCardCapGap = 8.0f;
constexpr float kCardPitch = 64.0f;
constexpr float kCardPixelsPerUnit = 2.0f;  // the picture's pixels a unit (1:1 at 1440 lines)
// A row's middle (the tick's and the label's), frame units.
constexpr float CardRowY(size_t row) {
  return (kCardTop + kCardBottom) * 0.5f - kCardPitch * float(kCardRows) * 0.5f + kCardPitch * (float(row) + 0.5f);
}
// False when a cap cannot be drawn. `font` (optional) writes UNBOUND on a row without a key.
bool DrawCard(const std::array<CardRow, kCardRows>& rows, const game_font::Font* font, const CapSource& cap,
              Image* out);

}  // namespace fm4::binding_pictures
