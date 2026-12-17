// HOW TO PLAY with the keyboard (a whole keyboard, each label's line to
// its key, the dot at the centre of the key edge the line arrives at).
//
// The opening race's HOW TO PLAY page is scene 16_dynamic_loading_controller (Media\UI.zip, scenes\ui4): a 512x512
// pad picture (model "graphic"), six line pictures (button_callouts: brake, change_view, gas, rewind, hand_brake,
// steering), six ticks (text_accents: accent_1-6, 1x14-unit rectangles) and six live labels (TEXT_LT, TEXT_LTS,
// TEXT_RT, TEXT_Y, TEXT_A, TEXT_BACK, the profile table's words). None of the models has an attribute the game's
// API can change, so the page is changed as its files are read, while the keyboard is the style in use:
//   - the meshes (the .fbf, which the game reads whole after the .bgf and the .bsg - seen in a run's reads):
//     the picture's 100-unit rectangle widened to the layout's keyboard, its height kept (x' = x sx + dx); the six
//     line pictures and the six ticks made empty (every vertex at the origin) - the keyboard picture holds the
//     lines and the ticks;
//   - the elements' master properties (the .bgf): each label's position.x / .y moved beside its tick in the
//     picture, and its horzalign set so the text grows away from the tick in any language (0 left, 2 right).
// The renderer draws the layout's picture (prompts\keyboard\howto_keyboard_<layout>.png) on a quad of that shape
// only (gpu\wide_art.cpp: the shape tells the layouts apart), so a page read with a pad style keeps the pad; without
// that picture in the art folder the page is left as it is.
// After a rebind (the keys off the KEYBOARD LAYOUT's own) the page shows the six-key card instead
// (app\binding_pictures.h, drawn from the bindings by app\key_prompt_art.cpp): the quad made the card's shape and the
// labels moved beside its rows' ticks, the same way.
// A development tool writes the picture and the table (offsets and the values found there: nothing is
// written unless every one is as expected).
#include "game/howto_keyboard.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/binding_pictures.h"
#include "app/key_prompt_art.h"
#include "app/pad_style.h"
#include "gpu/wide_art.h"

REXCVAR_DECLARE(int32_t, fm4_keyboard_layout);  // app\keyboard_input.cpp: 0 numpad, 1 no numpad

namespace fm4::howto_keyboard {
namespace {

struct Mesh {
  uint32_t id;      // the model's id in the scene
  uint32_t offset;  // its vertex data in the .fbf
  uint32_t x0, y0;  // its first vertex's x and y (float bits)
};
struct Values {
  float x, y;
  uint32_t align;
};
struct Label {
  const char* name;
  uint32_t id;
  uint32_t offsets[3];  // position.x, position.y, horzalign: the values in the .bgf
  struct {
    uint32_t x, y, align;
  } found;
  Values layouts[2];  // numpad, no numpad
};
struct Quad {
  float sx, dx;
};

#include "game/howto_keyboard_table.inc"

constexpr uint32_t kVertices = 18;  // FM4's standard rectangle: a 3 x 3 grid front and back, -50..50
constexpr uint32_t kStride = 32;    // x, y, z, normal, u, v
constexpr char kBgfMagic[] = "\x01\x04\x00\x00\x00\x1a" "AnarkBGF";

uint32_t Load(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
void Store(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}
float LoadF(const uint8_t* p) {
  const uint32_t v = Load(p);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreF(uint8_t* p, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  Store(p, v);
}

// The rectangle at `p` as the file has it: the first vertex's x, y, every vertex flat (z 0, normal 0, 0, 1) on the
// -50 / 0 / 50 grid.
bool Rectangle(const uint8_t* p, const Mesh& m) {
  if (Load(p) != m.x0 || Load(p + 4) != m.y0) return false;
  for (uint32_t i = 0; i < kVertices; ++i) {
    const uint8_t* v = p + i * kStride;
    const float x = LoadF(v), y = LoadF(v + 4);
    if (LoadF(v + 8) != 0.0f || LoadF(v + 20) != (i < kVertices / 2 ? 1.0f : -1.0f)) return false;
    if ((x != -50.0f && x != 0.0f && x != 50.0f) || (y != -50.0f && y != 0.0f && y != 50.0f)) return false;
  }
  return true;
}

int Layout() { return REXCVAR_GET(fm4_keyboard_layout) == 1 ? 1 : 0; }
const char* LayoutName(int layout) { return layout ? "no numpad" : "numpad"; }

// The labels moved for this read of the scene (the game reads its .bgf, .bsg and .fbf in that order, each whole):
// its meshes are changed only then, so the page is never half laid out. And whether for the card.
std::atomic<bool> g_labels_moved{false};
std::atomic<bool> g_card{false};

// The six-key card after a rebind (app\binding_pictures.h): the picture's quad made the card's
// shape and each label put beside its row's tick, from the card's geometry in the 1280x720 frame. The scene's
// coordinates: origin at the frame's centre, y up; the pad picture's node centred on
// (-196, -7) at scale 5.12 (its 100-unit rectangle 512 units across); the labels' positions from Controller_Text's
// origin (-86, 186).
constexpr float kGraphicCentreX = -196.0f, kGraphicScale = 5.12f;
constexpr float kTextOriginX = -86.0f, kTextOriginY = 186.0f;
Quad CardQuad() {
  const float width = binding_pictures::kCardRight - binding_pictures::kCardLeft;
  const float centre = (binding_pictures::kCardLeft + binding_pictures::kCardRight) * 0.5f - 640.0f;
  return {width / 512.0f, (centre - kGraphicCentreX) / kGraphicScale};
}
// A label's row on the card: GAS, BRAKE, STEERING, HANDBRAKE, CHANGE VIEW, REWIND (binding_pictures::Card's order).
int CardRow(const char* label) {
  static constexpr const char* kOrder[] = {"gas", "brake", "steering", "hand_brake", "change_view", "rewind"};
  for (int i = 0; i < int(std::size(kOrder)); ++i) {
    if (std::strcmp(kOrder[i], label) == 0) return i;
  }
  return -1;
}
Values CardLabel(const char* label) {
  const int row = std::max(0, CardRow(label));
  return {binding_pictures::kCardLabelX - 640.0f - kTextOriginX,
          360.0f - binding_pictures::CardRowY(size_t(row)) - kTextOriginY, 0};
}

// The .fbf's meshes: its tail read into one buffer, so a model's vertices lie (file length - offset) before the
// buffer's end (the whole file, as the game reads it).
bool Meshes(uint8_t* base, uint32_t dest, uint32_t bytes) {
  const uint32_t tail = kFbfBytes - kGraphic.offset;
  if (bytes < tail) return false;
  const uint32_t end = dest + bytes;
  auto at = [&](const Mesh& m) -> uint8_t* {
    const uint32_t from_end = kFbfBytes - m.offset;
    if (from_end > bytes) return nullptr;
    return base + (end - from_end);
  };
  uint8_t* graphic = at(kGraphic);
  if (!graphic || !Rectangle(graphic, kGraphic)) return false;
  for (const Mesh& m : kEmptied) {
    const uint8_t* p = at(m);
    if (!p || !Rectangle(p, m)) {
      REXLOG_WARN("[how to play] the scene's meshes read at {:08X}: model {} not as expected; the page left as it is",
                  dest, m.id);
      return false;
    }
  }
  if (!g_labels_moved.exchange(false)) return false;
  const int layout = Layout();
  const bool card = g_card.load();
  const Quad q = card ? CardQuad() : kQuads[layout];
  for (uint32_t i = 0; i < kVertices; ++i) {
    uint8_t* v = graphic + i * kStride;
    StoreF(v, LoadF(v) * q.sx + q.dx);
  }
  for (const Mesh& m : kEmptied) {
    uint8_t* p = at(m);
    for (uint32_t i = 0; i < kVertices; ++i) {
      StoreF(p + i * kStride, 0.0f);
      StoreF(p + i * kStride + 4, 0.0f);
    }
  }
  REXLOG_INFO("[how to play] the keyboard's page ({}): the {} {:.0f} units wide, the pad's lines and ticks "
              "emptied", LayoutName(layout), card ? "key card" : "picture", 512.0f * q.sx);
  return true;
}

// The .bgf, read whole: the labels' positions and alignment.
bool Elements(uint8_t* base, uint32_t dest, uint32_t bytes) {
  if (bytes != kBgfBytes || std::memcmp(base + dest, kBgfMagic, sizeof(kBgfMagic) - 1) != 0) return false;
  const uint8_t* file = base + dest;
  for (const Label& l : kLabels) {
    if (Load(file + l.offsets[0]) != l.found.x || Load(file + l.offsets[1]) != l.found.y ||
        Load(file + l.offsets[2]) != l.found.align) {
      // Another scene file of this length: not FM4ever's.
      return false;
    }
  }
  const int layout = Layout();
  if (pad_style::Current() != pad_style::Style::kKeyboard) return false;
  // After a rebind the card, drawn for the keys in force (Generation draws it on a change).
  key_prompt_art::Generation();
  const bool card = gpu::HowToPlayCard() && key_prompt_art::CardShown(layout);
  if (!card && !gpu::HowToPlayKeyboard(layout)) return false;
  for (const Label& l : kLabels) {
    uint8_t* p = base + dest;
    const Values v = card ? CardLabel(l.name) : l.layouts[layout];
    StoreF(p + l.offsets[0], v.x);
    StoreF(p + l.offsets[1], v.y);
    Store(p + l.offsets[2], v.align);
  }
  g_card = card;
  g_labels_moved = true;
  REXLOG_INFO("[how to play] the keyboard's page ({}): the labels moved beside their {}", LayoutName(layout),
              card ? "rows of the key card (keys rebound)" : "keys");
  return true;
}

}  // namespace

void OnRead(uint8_t* base, uint32_t dest, uint32_t bytes) {
  if (int32_t(bytes) <= 0) return;
  if (bytes == kBgfBytes) {
    if (!Elements(base, dest, bytes)) g_labels_moved = false;
    return;
  }
  Meshes(base, dest, bytes);
}

}  // namespace fm4::howto_keyboard
