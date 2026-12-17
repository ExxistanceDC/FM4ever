// FM4's look for the recomp's own ImGui pages: dark panels, red accents, white headings,
// the button bar, and the pad as host UI reads it. Shared by the text entry pop-ups
// (text_entry.cpp, which rasterizes the faces: ConfigureFonts) and the benchmark results.
#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>

#include <imgui.h>
#include <imgui_internal.h>  // ImGuiContext::PlatformImeData: text input without an InputText

#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_drawer.h>

#include "app/host_input.h"
#include "app/imgui_keys.h"
#include "app/keyboard_input.h"
#include "app/pad_glyphs.h"
#include "app/path_text.h"

REXCVAR_DECLARE(bool, mnk_mode);

namespace fm4::panel {

using Pad = pad_glyphs::Button;

// Look: FM4's dark panels, red accents, white headings (see the pause menu and "how to play").

constexpr ImU32 kDim = IM_COL32(0, 0, 0, 165);
constexpr ImU32 kPanelTop = IM_COL32(40, 40, 43, 246);
constexpr ImU32 kPanelBottom = IM_COL32(17, 17, 19, 246);
constexpr ImU32 kPanelEdge = IM_COL32(88, 88, 92, 255);
constexpr ImU32 kRed = IM_COL32(206, 26, 32, 255);
constexpr ImU32 kRule = IM_COL32(120, 120, 124, 255);
constexpr ImU32 kTitle = IM_COL32(244, 244, 244, 255);
constexpr ImU32 kBody = IM_COL32(188, 188, 192, 255);
constexpr ImU32 kFieldBg = IM_COL32(6, 6, 7, 255);
constexpr ImU32 kFieldEdge = IM_COL32(112, 112, 116, 255);
constexpr ImU32 kKeyTop = IM_COL32(66, 66, 70, 255);
constexpr ImU32 kKeyBottom = IM_COL32(46, 46, 50, 255);
constexpr ImU32 kKeyText = IM_COL32(238, 238, 238, 255);
constexpr ImU32 kHighTop = IM_COL32(242, 242, 242, 255);
constexpr ImU32 kHighBottom = IM_COL32(196, 196, 200, 255);
constexpr ImU32 kHighText = IM_COL32(16, 16, 18, 255);
constexpr ImU32 kDoneTop = IM_COL32(168, 26, 32, 255);
constexpr ImU32 kDoneBottom = IM_COL32(118, 16, 20, 255);
constexpr ImU32 kEmptyKey = IM_COL32(32, 32, 35, 255);

// The dialogs' four text styles, each rasterized at its size for the window's key pitch: nothing
// is drawn scaled up, so the text stays sharp from a small window to 4K.
// kFaceBig: the benchmark results' headline figure.
enum Face { kFaceHeading, kFaceLabel, kFaceField, kFaceBody, kFaceBig, kFaceCount };
inline constexpr float kFaceSize[kFaceCount] = {0.40f, 0.25f, 0.46f, 0.28f, 0.95f};  // in pitches
inline ImFont* g_faces[kFaceCount] = {};
// The key pitch the faces are rasterized for; the atlas is rebuilt when the window's differs.
inline float g_font_pitch = 100.0f;

struct Font {
  ImFont* font;
  float size;
};

inline Font FaceAt(Face face, float p) {
  return {g_faces[face] ? g_faces[face] : ImGui::GetFont(), kFaceSize[face] * p};
}

// Asks the SDK to rasterize the faces again when the window's key pitch has settled on another
// size (at once when a dialog opens; while a window is being resized, a moment after it stops).
class FontFollower {
 public:
  void Update(float p, double now, bool first_frame) {
    if (std::abs(p - g_font_pitch) <= g_font_pitch * 0.02f) return;
    if (std::abs(p - wanted_) > wanted_ * 0.01f) {
      wanted_ = p;
      since_ = now;
    }
    if (!first_frame && now - since_ < 0.25) return;
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) return;
    g_font_pitch = p;
    drawer->RequestFontRebuild();
  }

 private:
  float wanted_ = 0.0f;
  double since_ = 0.0;
};

inline ImFont* AddSystemFont(ImFontAtlas* atlas, std::initializer_list<const char*> names, float size) {
  // Latin-1 and Latin Extended-A (the accents page), dashes, quotes, the euro and trade marks.
  static const ImWchar kRanges[] = {0x0020, 0x007E, 0x00A0, 0x017F, 0x2013, 0x2026,
                                    0x20AC, 0x20AC, 0x2122, 0x2122, 0};
#if defined(_WIN32)
  const char* windir = std::getenv("WINDIR");
  const std::filesystem::path folder =
      std::filesystem::path(windir ? windir : "C:\\Windows") / "Fonts";
  auto file_of = [](const char* name) { return std::string(name); };
#else
  // Linux: the open fonts in fonts/ beside FM4ever (setup's package): Liberation Sans for Arial (the same
  // metrics), Selawik for Segoe UI. Without them ImGui's own face draws the text.
  std::error_code exe_ec;
  const std::filesystem::path folder =
      std::filesystem::read_symlink("/proc/self/exe", exe_ec).parent_path() / "fonts";
  auto file_of = [](const char* name) {
    const std::string_view n(name);
    return std::string(n == "arial.ttf"      ? "LiberationSans-Regular.ttf"
                       : n == "arialbd.ttf"  ? "LiberationSans-Bold.ttf"
                       : n == "segoeui.ttf"  ? "selawk.ttf"
                       : n == "segoeuib.ttf" ? "selawkb.ttf"
                                             : name);
  };
#endif
  for (const char* name : names) {
    const std::filesystem::path path = folder / file_of(name);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) continue;
    ImFontConfig config;
    config.OversampleH = config.OversampleV = 1;  // drawn at the rasterized size
    if (ImFont* font = atlas->AddFontFromFileTTF(fm4::PathText(path).c_str(), size, &config, kRanges)) {
      font->Flags |= ImFontFlags_LockBakedSizes;  // the atlas is baked whole (legacy backend)
      return font;
    }
  }
  REXLOG_WARN("[fm4] text entry: none of the fonts {} found; using ImGui's", *names.begin());
  return nullptr;
}

inline ImVec2 Measure(const Font& f, std::string_view text, float wrap = 0.0f) {
  return f.font->CalcTextSizeA(f.size, FLT_MAX, wrap, text.data(), text.data() + text.size());
}

inline void Text(ImDrawList* draw, const Font& f, ImVec2 pos, ImU32 colour, std::string_view text,
          float wrap = 0.0f) {
  draw->AddText(f.font, f.size, pos, colour, text.data(), text.data() + text.size(), wrap);
}

inline void CentredText(ImDrawList* draw, const Font& f, ImVec2 centre, ImU32 colour,
                 std::string_view text) {
  const ImVec2 extent = Measure(f, text);
  Text(draw, f, ImVec2(centre.x - extent.x * 0.5f, centre.y - extent.y * 0.5f), colour, text);
}

inline char16_t Upper(char16_t c) {
  if (c >= u'a' && c <= u'z') return char16_t(c - 0x20);
  if (c >= 0x00E0 && c <= 0x00FE && c != 0x00F7) return char16_t(c - 0x20);  // Latin-1
  if (c == 0x0153) return 0x0152;  // oe
  if (c == 0x00FF) return 0x0178;  // y diaeresis
  return c;
}

inline std::string UpperUtf8(std::string_view text) {
  std::u16string wide = rex::string::to_utf16(text);
  for (char16_t& c : wide) c = Upper(c);
  return rex::string::to_utf8(wide);
}

// Everything - layout, keys, text, button pictures - scales with the key pitch `p`, a fraction of
// the window: the dialogs read alike in a small window, on a TV and on an ultrawide, and follow the
// window when it is resized.
inline float Pitch(const ImVec2& display) {
  // The keyboard is 14.6 pitches wide and about 8.4 tall; on a wider screen it keeps to the
  // middle 16:9.
  const float width = std::min(display.x, display.y * 16.0f / 9.0f);
  return std::min(width * 0.94f / 14.6f, display.y * 0.80f / 8.4f);
}

inline void DrawPanel(ImDrawList* draw, ImVec2 a, ImVec2 b, float p) {
  draw->AddRectFilledMultiColor(a, b, kPanelTop, kPanelTop, kPanelBottom, kPanelBottom);
  draw->AddRect(a, b, kPanelEdge, 0.0f, 0, std::max(1.0f, p * 0.008f));
  // FM4's red accent over the panel's top-left corner.
  draw->AddRectFilled(a, ImVec2(a.x + p * 2.4f, a.y + std::max(1.0f, p * 0.045f)), kRed);
}

// The title in FM4's upper case, a rule, the description; returns the y below them.
inline float DrawHeading(ImDrawList* draw, const std::string& title, const std::string& description,
                  float x, float y, float width, float p) {
  const Font heading = FaceAt(kFaceHeading, p);
  Text(draw, heading, ImVec2(x, y), kTitle, UpperUtf8(title));
  y += heading.size * 1.12f + p * 0.08f;
  const float rule = std::max(1.0f, p * 0.016f);
  draw->AddRectFilled(ImVec2(x, y), ImVec2(x + width, y + rule), kRule);
  draw->AddRectFilled(ImVec2(x, y - rule), ImVec2(x + p * 1.2f, y + rule * 2.0f), kRed);
  y += p * 0.2f;
  if (!description.empty()) {
    const Font body = FaceAt(kFaceBody, p);
    Text(draw, body, ImVec2(x, y), kBody, description, width);
    y += Measure(body, description, width).y + p * 0.18f;
  }
  return y;
}

inline float HeadingHeight(const std::string& description, float width, float p) {
  const float text =
      description.empty() ? 0.0f : Measure(FaceAt(kFaceBody, p), description, width).y + p * 0.18f;
  return kFaceSize[kFaceHeading] * p * 1.12f + p * 0.28f + text;
}

struct Prompt {
  Pad button;
  const char* label;
};

// FM4's button bar: a rule with a red end, the prompts right-aligned under it.
inline void DrawPrompts(ImDrawList* draw, float x, float y, float width, float p,
                 std::initializer_list<Prompt> prompts) {
  const float rule = std::max(1.0f, p * 0.016f);
  draw->AddRectFilled(ImVec2(x, y), ImVec2(x + width, y + rule), kRule);
  draw->AddRectFilled(ImVec2(x + width - p * 1.2f, y - rule), ImVec2(x + width, y + rule * 2.0f),
                      kRed);
  const float glyph = p * 0.36f, centre_y = y + p * 0.36f;
  const Font label = FaceAt(kFaceLabel, p);
  float total = 0.0f;
  for (const Prompt& prompt : prompts) {
    total += pad_glyphs::Width(prompt.button, glyph) + p * 0.12f + Measure(label, prompt.label).x +
             p * 0.45f;
  }
  float px = x + width - total + p * 0.45f;  // no gap after the last
  for (const Prompt& prompt : prompts) {
    pad_glyphs::Draw(draw, label.font, ImVec2(px, centre_y), glyph, prompt.button);
    px += pad_glyphs::Width(prompt.button, glyph) + p * 0.12f;
    const ImVec2 extent = Measure(label, prompt.label);
    Text(draw, label, ImVec2(px, centre_y - extent.y * 0.5f), kKeyText, prompt.label);
    px += extent.x + p * 0.45f;
  }
}

// A key or menu bar: grey, or lit white with FM4's red underline when highlighted, red as it is
// pressed; `lamp` marks a key that is switched on (Caps, the page shown).
inline void DrawKey(ImDrawList* draw, ImVec2 a, ImVec2 b, float p, bool highlighted, bool flash,
             bool accent, bool lamp, bool empty) {
  ImU32 top = kKeyTop, bottom = kKeyBottom;
  if (empty) {
    top = bottom = kEmptyKey;
  } else if (flash) {
    top = bottom = kRed;
  } else if (highlighted) {
    top = kHighTop;
    bottom = kHighBottom;
  } else if (accent) {
    top = kDoneTop;
    bottom = kDoneBottom;
  }
  draw->AddRectFilledMultiColor(a, b, top, top, bottom, bottom);
  if (highlighted && !flash) {
    draw->AddRectFilled(ImVec2(a.x, b.y - std::max(1.0f, p * 0.05f)), b, kRed);
  }
  if (lamp) draw->AddRectFilled(a, ImVec2(a.x + std::max(1.0f, p * 0.07f), b.y), kRed);
}

inline ImU32 KeyTextColour(bool highlighted, bool flash) {
  return highlighted && !flash ? kHighText : kKeyText;
}

// Text input reaches ImGui (SDL text events) only while a widget asks for it; ask each frame,
// with the caret's place for an IME.
inline void WantTextInput(ImVec2 caret, float line_height) {
  ImGuiPlatformImeData& ime = ImGui::GetCurrentContext()->PlatformImeData;
  ime.WantVisible = true;
  ime.WantTextInput = true;
  ime.InputPos = caret;
  ime.InputLineHeight = line_height;
  ime.ViewportId = ImGui::GetMainViewport()->ID;
}

// The full-screen window holding a dialog, so keys can be clicked.
inline bool BeginScreen(const char* id, const ImVec2& display, bool first_frame) {
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(display);
  if (first_frame) ImGui::SetNextWindowFocus();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool open = ImGui::Begin(id, nullptr,
                                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                     ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav);
  ImGui::PopStyleVar(2);
  return open;
}

// Auto-repeat for held buttons and keys: on the press, then after a pause at a steady rate.
struct Repeat {
  bool held = false;
  double next = 0.0;
  bool Update(bool down, double now) {
    if (!down) {
      held = false;
      return false;
    }
    if (!held) {
      held = true;
      next = now + 0.40;
      return true;
    }
    if (now >= next) {
      next = now + 0.07;
      return true;
    }
    return false;
  }
};

// The pad's direction (D-pad, or the left stick pushed past half way); y is down the screen.
inline void PadDirection(const host_input::PadState& pad, int* dx, int* dy) {
  using namespace rex::input;
  *dx = (pad.buttons & X_INPUT_GAMEPAD_DPAD_RIGHT ? 1 : 0) -
        (pad.buttons & X_INPUT_GAMEPAD_DPAD_LEFT ? 1 : 0);
  *dy = (pad.buttons & X_INPUT_GAMEPAD_DPAD_DOWN ? 1 : 0) -
        (pad.buttons & X_INPUT_GAMEPAD_DPAD_UP ? 1 : 0);
  if (*dx || *dy) return;
  constexpr int kHalf = 16384;
  const int x = pad.left_x, y = pad.left_y;
  if (std::abs(x) >= std::abs(y)) {
    *dx = x > kHalf ? 1 : (x < -kHalf ? -1 : 0);
  } else {
    *dy = y > kHalf ? -1 : (y < -kHalf ? 1 : 0);
  }
}

// The keys on FM4ever's pages. While the keyboard is the pad (mnk_mode, the default) a page reads
// its keys only as the pad (PadReader), by the player's bindings: a rebound menu key acts on the page as in the game's
// menus, and the old key no longer. A page's fixed keys (Enter, Esc, the arrows ...) are read only without it.
inline bool FixedKeys() { return !keyboard_input::KeyboardIsPad(); }

// A page's own key, with no pad control behind it (the benchmark results' X and Y letters, the achievements' Home and
// End): it acts unless the menus' bindings give the key to something, which then has it.
inline bool OwnKeyPressed(uint8_t key, bool repeat) {
  return (FixedKeys() || keyboard_input::MenuKeyFree(key)) && imgui_keys::Pressed(key, repeat);
}

// A MENUS action a page reads as keys rather than as the pad (the achievements' LIST UP / DOWN, which the keyboard's
// pad gives as the right stick, a page jump there): its keys in force; without the keyboard's pad, `fixed`.
inline bool MenuActionPressed(std::string_view action, uint8_t fixed, bool repeat) {
  if (FixedKeys()) return imgui_keys::Pressed(fixed, repeat);
  const keyboard_pad::KeyList keys = keyboard_input::MenuKeys(action);
  for (uint8_t key : keys.view()) {
    if (imgui_keys::Pressed(key, repeat)) return true;
  }
  return false;
}

// The pad for host UI. With mnk_mode the keyboard also drives a pad (Enter = A, Esc = B, the arrows
// the D-pad by default), so on a page the player types into (`mute_while_typing`: the
// on-screen keyboard) the pad is ignored while keys are down; elsewhere the keys work as the pad.
class PadReader {
 public:
  explicit PadReader(bool mute_while_typing = false) : mute_while_typing_(mute_while_typing) {}

  // Reads this frame's pad; the first frame only notes what is already held, so the press that
  // opened the dialog does not act in it.
  void Update(double now) {
    previous_ = pad_.buttons;
    previous_lt_ = lt_;
    previous_rt_ = rt_;
    host_input::ReadPadsForUI(&pad_);
    bool typing = false;
    if (mute_while_typing_ && REXCVAR_GET(mnk_mode)) {
      for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END && !typing; ++key) {
        typing = ImGui::IsKeyDown(ImGuiKey(key));
      }
      if (typing || ImGui::GetIO().InputQueueCharacters.Size) last_typed_ = now;
      if (now - last_typed_ < 0.35) pad_ = {};
    }
    lt_ = pad_.left_trigger > 100;
    rt_ = pad_.right_trigger > 100;
    if (first_) {
      first_ = false;
      previous_ = pad_.buttons;
      previous_lt_ = lt_;
      previous_rt_ = rt_;
      armed_ = false;
    } else {
      armed_ = true;
    }
  }
  bool Pressed(uint16_t mask) const { return armed_ && (pad_.buttons & mask) && !(previous_ & mask); }
  bool Held(uint16_t mask) const { return (pad_.buttons & mask) != 0; }
  bool LeftTriggerPressed() const { return armed_ && lt_ && !previous_lt_; }
  bool RightTriggerPressed() const { return armed_ && rt_ && !previous_rt_; }
  bool armed() const { return armed_; }
  const host_input::PadState& state() const { return pad_; }

 private:
  host_input::PadState pad_;
  uint16_t previous_ = 0;
  bool lt_ = false, rt_ = false, previous_lt_ = false, previous_rt_ = false;
  bool first_ = true, armed_ = false;
  bool mute_while_typing_ = false;
  double last_typed_ = -1.0;
};

}  // namespace fm4::panel
