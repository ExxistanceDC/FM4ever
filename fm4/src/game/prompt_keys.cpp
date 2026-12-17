// The keyboard's long keys as wide keys in the game's
// help bars (with words, the game's layout making room).
//
// The bars are laid out by code from measured text, so the room for a wider icon is the button's own numbers:
//   ForzaUI::CHelpButton (vtable 0x8205145C): its bind, slot 1 sub_8263DC20, finds GROUP_LEFT_MARKER (+164),
//     TEXT_BUTTON_TEXT (+176) and MATERIAL_BUTTON_LOGO (+188) - each an element handle {+4 element, +8 scene}
//     - and keeps the marker's and the text's x (their position.x attribute) at +244 / +248. Its update, slot 25
//     sub_82648840, sets the icon's texture (sub_8299B8E0(+188, path); the path a std::string at +216, the kind's
//     from the table at 0x82D6EEA8, e.g. GAME:\Media\UI\Textures\UI4\A_Button_F3.tga) and the text, and measures
//     the text into +252.
//   ForzaUI::CHelpButtonBar (vtable 0x82051504), slot 10 sub_8263F7C8: for each button, its update, then
//     x += (+248 - +244) + +252 + 30 (the gap at 0x82D6EEA4); the row is then centred, right-aligned or left
//     (+212), so the buttons beside a wider one move as the bar's alignment wants.
//   Attributes: an element's 8-byte records (hash << 5 | type, value; sub_8233C638), set through
//     sub_822FECC0(scene, element, hash, f1), which changes only one the element has. The hash of a name is
//     h = h * 0x1003F + c over its bytes and the 0 after them, the low 27 bits (sub_82D43FC8): position.x
//     027C230D. The text has position.x; the icon has no attribute at all: it is a 100-unit quad (-50..50) under
//     the node BUTTON_LOGO (the material's +0xC, that object's +4), whose static scale (0.32 in the bars, 32 of the
//     menus' 1280 x 720 units; baseline capture 4771, draw 2855) is read at +0x24 - writing it changes nothing
//     drawn (seen).
// So after the update, for a button whose key is long in the keys on the screen (the set's wide A picture,
// gpu\wide_art.h PromptWideAspect: ENTER 2:1 in the menus, NUM 0 2:1 and SPACE 3:1 in a race), the text and +248
// move right by the extra width (the step follows), and the icon gets the texture UI4\Common\E3_Arrow, which no
// scene and no code of the game names: the renderer draws it as the long key, its quad stretched from its left
// edge to the key's shape (renderer\exec\executor.cpp, gpu\wide_art.cpp). The text's x is set from the value the
// bind read, so it is the game's own again with any other style; icons the game places elsewhere stay square and
// get the square keys.
// A bar laid out for one set of keys is laid out again when the prompts change to another (Relayout below).
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/key_prompt_art.h"
#include "app/pad_style.h"
#include "game/guest_call.h"
#include "gpu/wide_art.h"

REX_EXTERN(__imp__sub_8263DC20);
REX_EXTERN(__imp__sub_82648840);
REX_EXTERN(__imp__sub_8263DE28);
REX_EXTERN(sub_822FECC0);  // an element's float attribute: set (scene, element, hash, f1)
REX_EXTERN(sub_8299B8E0);  // a material's texture: set (handle, path)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kTextHandle = 176, kLogoHandle = 188, kTextX = 248, kIconPath = 216;
constexpr uint32_t kPositionXHash = 0x027C230D;
constexpr float kQuadUnits = 100.0f;  // the logo's mesh, -50..50
// The logo's node (BUTTON_LOGO, the material's parent): the material's +0xC, that object's +4; its scale x, y
// at +0x24 / +0x28 (0.32 in the bars).
constexpr uint32_t kMaterialLink = 0xC, kLinkNode = 4, kNodeScaleX = 0x24;

float AsFloat(uint32_t bits) {
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}
uint32_t Bits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

struct Element {
  uint32_t element = 0, scene = 0;
};
Element HandleOf(const uint8_t* base, uint32_t handle) { return {Load32(base, handle + 4), Load32(base, handle + 8)}; }

bool Plausible(uint32_t a) { return a >= 0x00010000u && a < 0xE0000000u; }

void Set(Guest& g, const Element& e, uint32_t hash, float v) { g.Call(sub_822FECC0, {e.scene, e.element, hash}, v); }

uint32_t LogoNode(const uint8_t* base, uint32_t material) {
  const uint32_t link = Load32(base, material + kMaterialLink);
  if (!Plausible(link)) return 0;
  const uint32_t node = Load32(base, link + kLinkNode);
  if (!Plausible(node)) return 0;
  // Its scale: square, positive, as a bar's icon is.
  const float sx = AsFloat(Load32(base, node + kNodeScaleX)), sy = AsFloat(Load32(base, node + kNodeScaleX + 4));
  return sx > 0.01f && sx < 10.0f && sx == sy ? node : 0;
}

// What the bind read, per button (the guest's UI thread only).
struct Base {
  float text_x = 0, logo_scale = 0;
  uint32_t node = 0;
  float applied = 1.0f;  // the shape last set (1: the game's)
};
std::mutex g_mutex;
std::unordered_map<uint32_t, Base> g_bases;
// The prompt picture's file for an icon path ("...\A_Button_F3.tga" -> "a.png"); null for the others (a
// disabled kind's grey icon has no keyboard picture).
const char* FileOf(const std::string& path) {
  struct Kind {
    const char* name;
    const char* file;
  };
  static constexpr Kind kKinds[] = {
      {"\\A_Button_F3.", "a.png"},      {"\\B_Button_F3.", "b.png"},   {"\\X_Button_F3.", "x.png"},
      {"\\Y_Button_F3.", "y.png"},      {"\\Start_Button_F3.", "start.png"}, {"\\L_Thumbstick_F3.", "ls.png"},
      {"\\LTrigger_F3.", "lt.png"},     {"\\RBumper_F3.", "rb.png"},   {"\\D_Pad_Button_F3.", "dpad.png"},
      {"\\RTrigger_F3.", "rt.png"},
  };
  for (const Kind& k : kKinds) {
    if (path.find(k.name) != std::string::npos) return k.file;
  }
  return nullptr;
}

std::string IconPath(const uint8_t* base, uint32_t button) {
  const uint32_t size = Load32(base, button + kIconPath + 16);
  const uint32_t capacity = Load32(base, button + kIconPath + 20);
  if (size > 260) return {};
  const uint32_t chars = capacity >= 16 ? Load32(base, button + kIconPath) : button + kIconPath;
  if (!Plausible(chars)) return {};
  return std::string(reinterpret_cast<const char*>(base + chars), size);
}

void Bind(uint8_t* base, uint32_t button) {
  const Element text = HandleOf(base, button + kTextHandle), logo = HandleOf(base, button + kLogoHandle);
  if (!Plausible(logo.element) || !Plausible(text.scene)) return;
  Base b;
  b.text_x = AsFloat(Load32(base, button + kTextX));
  b.node = LogoNode(base, logo.element);
  if (!b.node) return;
  b.logo_scale = AsFloat(Load32(base, b.node + kNodeScaleX));
  std::lock_guard lock(g_mutex);
  if (g_bases.size() > 4096) g_bases.clear();
  // Bound again with FM4ever's still set (the same scene): the game's text x is the one read the first time.
  if (const auto it = g_bases.find(button); it != g_bases.end() && it->second.applied != 1.0f) {
    const Base& old = it->second;
    if (b.node == old.node && b.text_x == old.text_x + kQuadUnits * old.logo_scale * (old.applied - 1.0f)) return;
  }
  g_bases[button] = b;
}

// The signal texture's path, in guest memory (made once).
uint32_t SignalPath(Guest& g) {
  static uint32_t path = 0;
  if (!path) {
    static constexpr char kPath[] = "GAME:\\Media\\UI\\Textures\\UI4\\Common\\E3_Arrow.tga";
    const uint32_t at = g.Call(sub_82853370, {uint32_t(sizeof(kPath))});
    if (!at) return 0;
    std::memcpy(g.base() + at, kPath, sizeof(kPath));
    path = at;
  }
  return path;
}

void Update(PPCContext& ctx, uint8_t* base, uint32_t button) {
  Base b;
  {
    std::lock_guard lock(g_mutex);
    const auto it = g_bases.find(button);
    if (it == g_bases.end()) return;  // not one the bind could read: left as the game has it
    b = it->second;
  }
  float aspect = 1.0f;
  const char* file = nullptr;
  if (fm4::pad_style::Current() == fm4::pad_style::Style::kKeyboard) {
    file = FileOf(IconPath(base, button));
    const float wide = file ? fm4::gpu::PromptWideAspect(fm4::pad_style::RendererIndex(), file) : 0.0f;
    if (wide > 1.0f) aspect = wide;
  }
  if (aspect == 1.0f && b.applied == 1.0f) return;
  const Element text = HandleOf(base, button + kTextHandle), logo = HandleOf(base, button + kLogoHandle);
  if (!Plausible(text.scene) || LogoNode(base, logo.element) != b.node) return;
  Guest g(ctx, base);
  // The icon: the signal texture, which the renderer draws as the long key, stretched (the game's update set
  // its own path just now, so this is every update's).
  if (aspect > 1.0f) {
    if (const uint32_t path = SignalPath(g)) g.Call(sub_8299B8E0, {button + kLogoHandle, path});
  }
  if (aspect == b.applied) return;
  // The text moved along by the extra width; the bar's step follows from +248.
  const float extra = kQuadUnits * b.logo_scale * (aspect - 1.0f);
  Set(g, text, kPositionXHash, b.text_x + extra);
  Store32(base, button + kTextX, Bits(b.text_x + extra));
  {
    std::lock_guard lock(g_mutex);
    if (const auto it = g_bases.find(button); it != g_bases.end()) it->second.applied = aspect;
  }
  REXLOG_INFO("[prompt keys] help button {:08X} ({}): {} ({:.1f} units wider)", button, file ? file : "?",
              aspect > 1.0f ? "a long key" : "back to the game's", extra);
}
// A bar laid out with one set of keys keeps it until it lays itself out again (a screen's bars, once): its A stayed
// the keyboard's long key after a switch to a pad (the arrow, then a gap before SELECT), and
// a pad's square A after a switch to the keyboard. So each bar's layout notes the keys it was made for, and the
// bar's own attribute check (every frame while it is up) lays it out again, as the game does, once they differ.
// Bars by their layout part (this + 0x6C, vtable 0x82051504); with the item vector's start, so a bar made later at
// the same address is not taken for this one.
constexpr uint32_t kBarLayoutPart = 0x6C, kBarLayoutVtable = 0x82051504, kBarItems = 0xC0;
struct BarKeys {
  int64_t keys = -1;   // KeysInUse() at its last layout
  uint32_t items = 0;  // its item vector's start then
};
std::mutex g_bar_mutex;
std::unordered_map<uint32_t, BarKeys> g_bars;

// The keys a bar is laid out for: the keyboard's set and the generation of its keys (its long
// A's shape differs per set, and with the key bindings, app\key_prompt_art.h), or -1 for any
// pad style (a pad's icons are square; the renderer swaps them by style without a layout).
int64_t KeysInUse() {
  if (fm4::pad_style::Current() != fm4::pad_style::Style::kKeyboard) return -1;
  return int64_t(fm4::pad_style::RendererIndex()) + 8 * int64_t(fm4::key_prompt_art::Generation());
}

void NoteLayout(const uint8_t* base, uint32_t layout) {
  if (!Plausible(layout) || Load32(base, layout) != kBarLayoutVtable) return;
  std::lock_guard lock(g_bar_mutex);
  if (g_bars.size() > 1024) g_bars.clear();
  g_bars[layout] = {KeysInUse(), Load32(base, layout + kBarItems)};
}

void Relayout(PPCContext& ctx, uint8_t* base, uint32_t layout) {
  static std::atomic<bool> seen{false};
  if (!seen.exchange(true)) {
    REXLOG_INFO("[prompt keys] help bar {:08X}: its attribute check runs ({})", layout,
                Plausible(layout) && Load32(base, layout) == kBarLayoutVtable ? "a bar's" : "not a bar's");
  }
  const int64_t keys = KeysInUse();
  {
    std::lock_guard lock(g_bar_mutex);
    const auto it = g_bars.find(layout);
    if (it == g_bars.end() || it->second.keys == keys) return;
    if (!Plausible(layout) || Load32(base, layout) != kBarLayoutVtable ||
        Load32(base, layout + kBarItems) != it->second.items) {
      g_bars.erase(it);
      return;
    }
  }
  Guest g(ctx, base);
  g.CallVirtual(layout, 0x28, {layout});
  // Noted here, not only by its buttons' updates (NoteLayout): a bar with no button up lays out none of them, and was
  // laid out again every frame while the keyboard's keys were on the screen (the career home's bar).
  {
    std::lock_guard lock(g_bar_mutex);
    if (const auto it = g_bars.find(layout); it != g_bars.end()) it->second = {keys, Load32(base, layout + kBarItems)};
  }
  REXLOG_INFO("[prompt keys] help bar {:08X} laid out again for the {} prompts", layout,
              keys < 0 ? "controller's" : "keyboard's");
}
}  // namespace

// CHelpButton's bind: its elements found, the marker's and the text's x read.
REX_HOOK_RAW(sub_8263DC20) {
  const uint32_t button = ctx.r3.u32;
  __imp__sub_8263DC20(ctx, base);
  Bind(base, button);
}

// CHelpButton's update (from the bar's layout, before it reads the button's width; the layout keeps its this in r31).
REX_HOOK_RAW(sub_82648840) {
  const uint32_t button = ctx.r3.u32;
  const uint32_t layout = ctx.r31.u32;
  __imp__sub_82648840(ctx, base);
  Update(ctx, base, button);
  NoteLayout(base, layout);
}

// CHelpButtonBar's check of its alignment attribute (vtable 0x820515DC slot 4; this + 0x6C is the part whose slot 10
// is the layout, sub_8263F7C8), which lays the bar out again when the attribute changed: also when the prompts' keys
// changed since its last layout.
REX_HOOK_RAW(sub_8263DE28) {
  const uint32_t bar = ctx.r3.u32;
  __imp__sub_8263DE28(ctx, base);
  Relayout(ctx, base, bar + kBarLayoutPart);
}
