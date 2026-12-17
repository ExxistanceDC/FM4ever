// The KEYBOARD + MOUSE page's keyboard picture (option B:
// every race key of the layout, in HOW TO PLAY's look).
//
// The page is the HUD options' scene, 300_i_opt_assists_difficulty (Media\UI.zip, scenes\ui4; game\
// pc_settings_menu.cpp), which has no picture of its own. Its button bar holds a lobby talk icon (Microphone > VO_Mic >
// M_LOB_Mic_Full, texture M_Map\M_LOB_Mic_Full 32x32, a speaker; and an "ANNOUNCER" text) that this page never
// shows: the group's opacity is 0 and the icon and the text blink 0 -> 100 -> 0 on their component's slides. None of
// its models has an attribute the game's API can change (as HOW TO PLAY's, game\howto_keyboard.cpp), so the scene is
// changed as its files are read, while KEYBOARD + MOUSE is the page opening (each file read whole or as a head and a
// tail, each part told by hashes):
//   - the elements (the .bgf): the group's and the icon's opacity and every keyframe of the icon's blink made 100,
//     the blink of its "ANNOUNCER" text made 0 (the text stays hidden); and, with the KEY BINDINGS row shown,
//     every value that shows the first spinner's arrows made 0 (the row opens a screen, it has nothing to step);
//   - the meshes (the .fbf): the icon's 100-unit rectangle made the picture's, under the page's rows (x' = x sx + dx,
//     y' = y sy + dy in its own units), and its material's colour white (the game draws the icon at 0.4 grey).
// The renderer draws the KEYBOARD LAYOUT's picture (prompts\keyboard\kbm_keyboard_<layout>.png, its labels drawn in
// at start-up, gpu\wide_art.cpp) on a quad of that shape and size, and only while the page is up (RendererLayout); the
// icon itself (its texture known by its hash) is never drawn while the page is up. After a rebind the quad shows the
// live list of the race keys instead (app\binding_pictures.h). The picture follows the row as it
// moves, and goes back with CANCEL. The other pages of the scene
// (the HUD options, PC DISPLAY and the rest) read it unchanged; without the pictures nothing is changed.
// A development tool writes the pictures and the table (offsets and the values found there: nothing is
// written unless every one is as expected).
#include "game/kbm_keyboard.h"

#include <atomic>
#include <cstring>
#include <iterator>
#include <initializer_list>
#include <span>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/binding_pictures.h"
#include "app/key_prompt_art.h"
#include "gpu/wide_art.h"

REXCVAR_DECLARE(int32_t, fm4_keyboard_layout);  // app\keyboard_input.cpp: 0 numpad, 1 no numpad

namespace fm4::kbm_keyboard {
namespace {

struct Mesh {
  uint32_t id;      // the model's id in the scene
  uint32_t offset;  // its vertex data in the .fbf
  uint32_t x0, y0;  // its first vertex's x and y (float bits)
};
struct Quad {
  float sx, dx, sy, dy;
};
struct Value {
  uint32_t offset;  // in its file
  uint32_t found;   // the bits there
};

#include "game/kbm_keyboard_table.inc"

constexpr uint32_t kVertices = 18;  // FM4's standard rectangle: a 3 x 3 grid front and back, -50..50
constexpr uint32_t kStride = 32;    // x, y, z, normal, u, v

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

// The rectangle at `p` as the file has it: the first vertex's x, y, every vertex flat (z 0, normal 0, 0, +-1) on the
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

bool Wanted() { return gpu::KbmKeyboard() && pc_settings_menu::KeyboardPageOpening(); }
// The list's first row is KEY BINDINGS, which opens a screen and has no values to step through: its
// spinner's arrows stay hidden. The page's six rows never scroll, so the row is always the scene's first spinner.
bool ArrowsWanted() { return pc_settings_menu::KeyboardPageOpening(); }

// The scene's .bgf was changed: the next read ending in the .fbf's tail is this scene's (the game reads the .bgf,
// the .bsg, then the .fbf; other scenes' files end in the same rectangles, so the tail alone does not tell).
std::atomic<bool> g_tail_expected{false};

uint64_t Fnv1a64(const uint8_t* p, size_t n) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}

// The .bgf: the icon shown, its text kept hidden. Read whole or as a head and a tail (as an .fbf, below): a read
// starting with its header or ending in its last 4096 bytes (each as hashed); the values within the read are changed
// once all of them are as found.
void Elements(uint8_t* base, uint32_t dest, uint32_t bytes) {
  if (bytes > kBgfBytes) return;
  uint8_t* buffer = base + dest;
  uint32_t start;  // the read's offset in the file
  if (bytes >= 0x8C && Fnv1a64(buffer, 0x8C) == kBgfHeadHash) {
    start = 0;
  } else if (bytes >= 4096 && Fnv1a64(buffer + bytes - 4096, 4096) == kBgfTailHash) {
    start = kBgfBytes - bytes;
  } else {
    return;
  }
  auto inside = [&](const Value& v) { return v.offset >= start && v.offset + 4 <= start + bytes; };
  // How many of the lists' values the read holds, all as found (0 when one is not).
  auto within = [&](std::initializer_list<std::span<const Value>> lists) {
    size_t n = 0;
    for (const std::span<const Value> list : lists) {
      for (const Value& v : list) {
        if (!inside(v)) continue;
        if (Load(buffer + (v.offset - start)) != v.found) return size_t(0);
        ++n;
      }
    }
    return n;
  };
  if (const size_t arrows = within({std::span<const Value>(kArrowZeros)})) {
    if (ArrowsWanted()) {
      for (const Value& v : kArrowZeros) {
        if (inside(v)) StoreF(buffer + (v.offset - start), 0.0f);
      }
      REXLOG_INFO("[kbm keyboard] KEYBOARD + MOUSE's scene: the KEY BINDINGS row's spinner arrows hidden ({} of {} "
                  "values; {} bytes read from {})", arrows, std::size(kArrowZeros), bytes, start);
    }
  }
  const size_t mic = within({std::span<const Value>(kHundreds), std::span<const Value>(kZeros)});
  if (!mic) return;
  if (!Wanted()) {
    REXLOG_INFO("[kbm keyboard] the options scene's elements read (another page): left as they are");
    return;
  }
  for (const Value& v : kHundreds) {
    if (inside(v)) StoreF(buffer + (v.offset - start), 100.0f);
  }
  for (const Value& v : kZeros) {
    if (inside(v)) StoreF(buffer + (v.offset - start), 0.0f);
  }
  g_tail_expected = true;
  REXLOG_INFO("[kbm keyboard] KEYBOARD + MOUSE's scene: the button bar's microphone icon shown, its text hidden ({} "
              "of {} values; {} bytes read from {})", mic, std::size(kHundreds) + std::size(kZeros), bytes, start);
}
// The .fbf: the icon's material in its head (the objects) and its mesh in its tail. The game reads a scene's .fbf
// whole or as a head and a tail (CONTROLLER's: its last 0x76A84 bytes in one read): a read
// starting with the file's head is told by its revision, object count and the material's colour; a read ending in
// its tail (FM4's standard rectangle there, the rest of the file after it as hashed - as other scenes' files end) is
// this file's when it also holds the head, or when it is the first such read after this scene's .bgf was changed.
void Meshes(uint8_t* base, uint32_t dest, uint32_t bytes) {
  uint8_t* file = base + dest;
  const uint32_t colour_end = kColour[std::size(kColour) - 1].offset + 4;
  bool head = bytes >= colour_end && bytes <= kFbfBytes && Load(file) == kFbfHead[0] && Load(file + 4) == kFbfHead[1];
  for (const Value& v : kColour) head = head && Load(file + v.offset) == v.found;
  const uint32_t from_end = kFbfBytes - kIcon.offset;
  uint8_t* icon = file + bytes - from_end;
  bool tail = bytes >= from_end && bytes <= kFbfBytes && Rectangle(icon, kIcon) &&
              Fnv1a64(icon, from_end) == kFbfTailHash;
  if (tail && !head) tail = g_tail_expected.exchange(false);
  if (!head && !tail) return;
  if (!Wanted()) {
    REXLOG_INFO("[kbm keyboard] the options scene's meshes read (another page): left as they are");
    return;
  }
  if (head && tail) g_tail_expected = false;
  if (head) {
    for (const Value& v : kColour) StoreF(file + v.offset, 1.0f);
    REXLOG_INFO("[kbm keyboard] KEYBOARD + MOUSE's scene: the microphone icon's material white ({} bytes read)",
                bytes);
  }
  if (tail) {
    for (uint32_t i = 0; i < kVertices; ++i) {
      uint8_t* v = icon + i * kStride;
      StoreF(v, LoadF(v) * kQuad.sx + kQuad.dx);
      StoreF(v + 4, LoadF(v + 4) * kQuad.sy + kQuad.dy);
    }
    REXLOG_INFO("[kbm keyboard] KEYBOARD + MOUSE's scene: the microphone icon's quad made the keyboard picture's "
                "({:.0f} x {:.0f} units; {} bytes read)", 100.0f * 0.32f * kQuad.sx, 100.0f * 0.32f * kQuad.sy,
                bytes);
  }
}
}  // namespace

void OnRead(uint8_t* base, uint32_t dest, uint32_t bytes) {
  if (int32_t(bytes) <= 0) return;
  Elements(base, dest, bytes);
  Meshes(base, dest, bytes);
}

int RendererLayout() {
  if (!pc_settings_menu::KeyboardPageShown()) return -1;
  const int layout = REXCVAR_GET(fm4_keyboard_layout) == 1 ? 1 : 0;
  // After a rebind the race list in the picture's place (app\binding_pictures.h).
  return binding_pictures::PagePicture(true, layout, key_prompt_art::ListShown(layout));
}

}  // namespace fm4::kbm_keyboard
