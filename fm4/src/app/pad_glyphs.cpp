#include "app/pad_glyphs.h"

#include <algorithm>
#include <cfloat>
#include <filesystem>
#include <iterator>
#include <mutex>

#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_drawer.h>

#include "app/game_ui_art.h"
#include "app/pad_style.h"
#include "gpu/wide_art.h"

namespace fm4::pad_glyphs {
namespace {

// The style's index (pad_style::StyleIndex): 0 Xbox, 1 PlayStation, 2 Nintendo, 3 Nintendo with SWAP A / B; 4 the
// keyboard (the menus' keys - the port's pages are menus).
constexpr int kStyles = 5;
constexpr int kKeyboard = 4;
constexpr int kButtons = 11;
int Style() {
  if (pad_style::Current() == pad_style::Style::kKeyboard) return kKeyboard;
  const uint32_t s = pad_style::StyleIndex();
  return s < uint32_t(kStyles) ? int(s) : 0;
}

// Per style, by Button: the button's name in words, and the letters drawn on its picture.
constexpr const char* kNames[kStyles][kButtons] = {
    {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "L", "BACK"},
    {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "OPTIONS", "L3", "CREATE"},
    // Nintendo: the bottom button (the game's A) is B, the right-hand one A; with SWAP A / B the game's
    // A is the right-hand one.
    {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "+", "L", "-"},
    {"A", "B", "Y", "X", "L", "R", "ZL", "ZR", "+", "L", "-"},
    // The keyboard: FM2023's menu keys.
    {"Enter", "Esc", "F", "R", "[", "]", "-", "=", "V", "W A S D", "C"},
};

// ---- The pictures -------------------------------------------------------------------------------

struct Entry {
  game_ui_art::Image image;
  Picture picture;
  float x0 = 0.0f, x1 = 1.0f;  // the drawn columns, as fractions of the width
  bool ok = false;
};

// The Xbox LB picture: the game has none (its UI writes LB on tabs), so it is made of its RB picture
// with the R taken out and the L of its LT picture put in (both 32x32: RB's letters span rows 12-21,
// its R columns 8-16; LT's L columns 11-17, rows 11-20; read off the game's textures).
// Read off the textures again (the in-game guide's LB, drawn larger, showed a tick between the L and
// the B): LT's T starts at column 16 (its dark edge), its bar on rows 10-12 reaching left to column 17, right
// above the end of the L's foot (rows 17-20, to column 17). The L is taken from LT's columns 11-14 above its foot
// and 11-18 on it, so the T's bar stays out; before, columns 17-18 of rows 11-12 came along and showed as a light
// mark at the L's top right. And the R is filled with the pill's body (column 5) rather than the R's own light
// edge (column 7, 125 against the body's 109), which had left a lighter box round the L.
bool MakeXboxLb(game_ui_art::Image* out) {
  game_ui_art::Image rb, lt;
  if (!game_ui_art::LoadUiTexture("UI4/RBumper_F3.xds", &rb) || !game_ui_art::LoadUiTexture("UI4/LTrigger_F3.xds", &lt) ||
      rb.width != 32 || rb.height != 32 || lt.width != 32 || lt.height != 32) {
    return false;
  }
  auto at = [](game_ui_art::Image& im, int x, int y) { return &im.rgba[(size_t(y) * im.width + x) * 4]; };
  auto lum = [](const uint8_t* p) { return (int(p[0]) + p[1] + p[2]) / 3; };
  constexpr int kLtFootTop = 17, kLtStemRight = 14;  // LT's L: its foot's first row, its stem's last column
  // The R out: the pill's body as it is left of the letters' edges.
  for (int y = 11; y <= 22; ++y) {
    const uint8_t* body = at(rb, 5, y);
    for (int x = 8; x <= 16; ++x) std::copy(body, body + 4, at(rb, x, y));
  }
  // The B a column left: the L is two columns narrower than the
  // R (its ink 8-14 against the R's 8-15), which left two clear columns before the B (17-25) where RB has one. Rows
  // 10-22 (its dark rim to its foot), columns 16-25 from 17-26 (26 the pill's body): L 8-14, a clear 15, B 16-24.
  for (int y = 10; y <= 22; ++y) {
    for (int x = 16; x <= 25; ++x) std::copy(at(rb, x + 1, y), at(rb, x + 1, y) + 4, at(rb, x, y));
  }
  for (int y = 11; y <= 22; ++y) {
    // The L in, a row lower (RB's letters sit a row below LT's), by how much lighter than LT's body
    // (just left of its L) each pixel is.
    const int ly = y - 1;
    if (ly < 11 || ly > 21) continue;
    const int lt_body = lum(at(lt, 10, ly));
    for (int x = 8; x <= 15; ++x) {
      if (ly < kLtFootTop && x + 3 > kLtStemRight) continue;  // above the foot: the T's bar, not the L
      const uint8_t* src = at(lt, x + 3, ly);
      const float w = std::clamp(float(lum(src) - lt_body) / float(std::max(1, 255 - lt_body)), 0.0f, 1.0f);
      uint8_t* dst = at(rb, x, y);
      for (int c = 0; c < 3; ++c) dst[c] = uint8_t(float(dst[c]) * (1.0f - w) + float(src[c]) * w + 0.5f);
    }
  }
  *out = std::move(rb);
  return true;
}

// By style and Button. Xbox: the game's own pictures (32x32, a face button spanning 4..28), read from
// the player's Textures.zip at run time - none of them ships. The other styles: the prompt icons in the
// art folder (prompts\<style>\, 128x128, a face button spanning 16..112: the same share), the files the
// renderer draws in the game's place, so the port's pages and the game's show one set.
const Entry* EntryOf(Button button) {
  static const char* const kGame[kButtons] = {
      "UI4/A_Button_F3.xds",     "UI4/B_Button_F3.xds",     "UI4/X_Button_F3.xds", "UI4/Y_Button_F3.xds",
      nullptr /* LB: made */,    "UI4/RBumper_F3.xds",      "UI4/LTrigger_F3.xds", "UI4/RTrigger_F3.xds",
      "UI4/Start_Button_F3.xds", "UI4/L_Thumbstick_F3.xds", "UI4/Back_Button_F3.xds"};
  static const char* const kIcons[kButtons] = {"a.png",  "b.png",  "x.png",     "y.png",  "lb.png",  "rb.png",
                                               "lt.png", "rt.png", "start.png", "ls.png", "back.png"};
  static const char* const kFolders[kStyles] = {"xbox", "playstation", "nintendo", "nintendo_swap", "keyboard"};
  static Entry entries[kStyles][kButtons];
  static std::once_flag once[kStyles][kButtons];
  const int i = int(button);
  if (i < 0 || i >= kButtons) return nullptr;
  const int style = Style();
  std::call_once(once[style][i], [style, i] {
    Entry& e = entries[style][i];
    float from, size;
    if (style == 0) {
      e.ok = (kGame[i] ? game_ui_art::LoadUiTexture(kGame[i], &e.image) : MakeXboxLb(&e.image)) && e.image.width;
      from = 4.0f / 32.0f, size = 24.0f / 32.0f;
    } else {
      auto load = [&](const std::filesystem::path& folder) {
        return gpu::LoadArtImage(std::filesystem::path("prompts") / folder / kIcons[i], &e.image.width,
                                 &e.image.height, &e.image.rgba) &&
               e.image.width;
      };
      // Nintendo with SWAP A / B: what its folder lacks, as Nintendo (as the renderer does). The keyboard: a long
      // key as its wide key (the pages have the room).
      e.ok = (style == kKeyboard && load(std::filesystem::path(kFolders[style]) / "wide")) ||
             load(kFolders[style]) || (style == 3 && load(kFolders[2]));
      from = 16.0f / 128.0f, size = 96.0f / 128.0f;
    }
    if (!e.ok) return;
    e.picture = {e.image.width, e.image.height, e.image.rgba.data(), from, size};
    uint32_t x0 = e.image.width, x1 = 0;
    for (uint32_t y = 0; y < e.image.height; ++y) {
      for (uint32_t x = 0; x < e.image.width; ++x) {
        if (e.image.rgba[(size_t(y) * e.image.width + x) * 4 + 3] > 16) x0 = std::min(x0, x), x1 = std::max(x1, x + 1);
      }
    }
    if (x1 > x0) e.x0 = float(x0) / float(e.image.width), e.x1 = float(x1) / float(e.image.width);
  });
  return entries[style][i].ok ? &entries[style][i] : nullptr;
}

// The pictures as ImGui textures, made on first use on the UI thread (where the pages draw), per style
// and button, for the ImGui drawer they were made with (a new drawer gets new ones; the old ones are
// left alone, as a texture must not outlive its drawer).
struct Texture {
  rex::ui::ImGuiDrawer* drawer = nullptr;
  rex::ui::ImmediateTexture* texture = nullptr;
};
rex::ui::ImmediateTexture* TextureOf(Button button, const Picture& picture) {
  auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
  if (!drawer) return nullptr;
  static Texture textures[kStyles][kButtons];
  Texture& t = textures[Style()][int(button)];
  if (t.drawer != drawer || !t.texture) {
    t.drawer = drawer;
    t.texture = drawer->CreateTexture(picture.width, picture.height, picture.rgba).release();
  }
  return t.texture;
}

// A picture `height` (the face button's size) tall: its scale, picture pixels a screen pixel.
float PictureHeight(const Entry& e, float height) { return height / e.picture.ball_size; }

// ---- Drawn shapes, when a button has no picture (a missing file) -------------------------------

// The 360 face buttons' colours, a little darker as FM4's prompts draw them.
ImU32 FaceColour(Button button) {
  switch (button) {
    case Button::kA: return IM_COL32(92, 160, 44, 255);
    case Button::kB: return IM_COL32(196, 38, 36, 255);
    case Button::kX: return IM_COL32(36, 96, 196, 255);
    default: return IM_COL32(222, 168, 24, 255);  // Y
  }
}

constexpr ImU32 kDarkFace = IM_COL32(34, 34, 38, 255);
constexpr ImU32 kFaintEdge = IM_COL32(70, 70, 76, 255);
constexpr ImU32 kLightSymbol = IM_COL32(232, 232, 232, 255);

void CentredText(ImDrawList* draw, ImFont* font, float size, ImVec2 centre, ImU32 colour,
                 const char* text) {
  if (!font) font = ImGui::GetFont();
  const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
  draw->AddText(font, size, ImVec2(centre.x - extent.x * 0.5f, centre.y - extent.y * 0.5f),
                colour, text);
}

// A PlayStation face button's symbol in PlayStation's colour, `r` the face's radius.
void PlayStationSymbol(ImDrawList* draw, ImVec2 c, float r, Button button) {
  const float t = r * 0.15f, k = r * 0.42f;
  switch (button) {
    case Button::kA: {  // cross, blue
      const ImU32 col = IM_COL32(98, 150, 226, 255);
      draw->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), col, t);
      draw->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), col, t);
      break;
    }
    case Button::kB:  // circle, red
      draw->AddCircle(c, k * 1.05f, IM_COL32(226, 86, 92, 255), 32, t);
      break;
    case Button::kX:  // square, pink
      draw->AddRect(ImVec2(c.x - k * 0.9f, c.y - k * 0.9f), ImVec2(c.x + k * 0.9f, c.y + k * 0.9f),
                    IM_COL32(214, 128, 200, 255), 0.0f, 0, t);
      break;
    default:  // triangle, green
      draw->AddTriangle(ImVec2(c.x, c.y - k * 1.05f), ImVec2(c.x + k * 1.05f, c.y + k * 0.75f),
                        ImVec2(c.x - k * 1.05f, c.y + k * 0.75f), IM_COL32(72, 196, 156, 255), t);
      break;
  }
}

float ShapeWidth(Button button, float height) {
  switch (button) {
    case Button::kLB:
    case Button::kRB: return height * 1.5f;
    case Button::kLT:
    case Button::kRT: return height * 1.3f;
    default: return height;
  }
}

void DrawShape(ImDrawList* draw, ImFont* font, ImVec2 left_centre, float height, Button button) {
  const int style = Style();
  const char* const* names = kNames[style];
  const float r = height * 0.5f;
  const float w = ShapeWidth(button, height);
  const ImVec2 centre(left_centre.x + w * 0.5f, left_centre.y);
  const ImU32 white = IM_COL32(245, 245, 245, 255);
  const ImU32 body = IM_COL32(74, 74, 78, 255);
  const ImU32 rim = IM_COL32(170, 170, 174, 255);
  switch (button) {
    case Button::kA:
    case Button::kB:
    case Button::kX:
    case Button::kY: {
      if (style == 0) {
        draw->AddCircleFilled(centre, r, FaceColour(button), 32);
        CentredText(draw, font, height * 0.66f, ImVec2(centre.x, centre.y + height * 0.02f), white,
                    names[int(button)]);
        break;
      }
      draw->AddCircleFilled(centre, r, kDarkFace, 32);
      draw->AddCircle(centre, r - height * 0.02f, kFaintEdge, 32, height * 0.04f);
      if (style == 1) {
        PlayStationSymbol(draw, centre, r, button);
      } else {
        CentredText(draw, font, height * 0.6f, ImVec2(centre.x, centre.y + height * 0.02f),
                    kLightSymbol, names[int(button)]);
      }
      break;
    }
    case Button::kLB:
    case Button::kRB: {
      const ImVec2 a(left_centre.x, centre.y - r * 0.78f), b(left_centre.x + w, centre.y + r * 0.78f);
      draw->AddRectFilled(a, b, body, height * 0.3f);
      draw->AddRect(a, b, rim, height * 0.3f, 0, height * 0.05f);
      CentredText(draw, font, height * 0.5f, centre, white, names[int(button)]);
      break;
    }
    case Button::kLT:
    case Button::kRT: {
      const ImVec2 a(left_centre.x, centre.y - r), b(left_centre.x + w, centre.y + r * 0.8f);
      draw->AddRectFilled(a, b, body, height * 0.45f, ImDrawFlags_RoundCornersTop);
      draw->AddRect(a, b, rim, height * 0.45f, ImDrawFlags_RoundCornersTop, height * 0.05f);
      CentredText(draw, font, height * 0.48f, ImVec2(centre.x, centre.y + height * 0.02f), white,
                  names[int(button)]);
      break;
    }
    case Button::kStart:
    case Button::kBack:
    case Button::kLeftStick: {
      draw->AddCircleFilled(centre, r * 0.9f, body, 32);
      draw->AddCircle(centre, r * 0.9f, rim, 32, height * 0.05f);
      CentredText(draw, font, height * 0.42f, centre, white, names[int(button)]);
      break;
    }
  }
}

}  // namespace

float Width(Button button, float height) {
  if (const Entry* e = EntryOf(button)) {
    const float h = PictureHeight(*e, height);
    return (e->x1 - e->x0) * h * float(e->picture.width) / float(e->picture.height);
  }
  return ShapeWidth(button, height);
}

void Draw(ImDrawList* draw, ImFont* font, ImVec2 left_centre, float height, Button button) {
  const Entry* e = EntryOf(button);
  rex::ui::ImmediateTexture* texture = e ? TextureOf(button, e->picture) : nullptr;
  if (!texture) {
    DrawShape(draw, font, left_centre, height, button);
    return;
  }
  // The picture centred on left_centre.y, its drawn part starting at left_centre.x.
  const float h = PictureHeight(*e, height);
  const float w = h * float(e->picture.width) / float(e->picture.height);
  const ImVec2 a(left_centre.x - e->x0 * w, left_centre.y - h * 0.5f);
  draw->AddImage(ImTextureRef(reinterpret_cast<ImTextureID>(texture)), a, ImVec2(a.x + w, a.y + h));
}

const char* NameOf(Button button) { return kNames[Style()][int(button)]; }

const Picture* PictureOf(Button button) {
  const Entry* e = EntryOf(button);
  return e ? &e->picture : nullptr;
}

}  // namespace fm4::pad_glyphs
