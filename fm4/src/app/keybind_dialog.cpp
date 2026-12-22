// The KEY BINDINGS screen; see keybind_dialog.h. Its rules are app\keybind_model.h's; this is the
// drawing and the input.
//
// The look is FM4's own pop-up (app\popup_look.h): the page beneath
// blurred, a scrim near solid behind the panel fading toward the edges, a column 980 wide (x 150-1130 of the
// game's 1280x720 frame), the title KEY BINDINGS with the tabs MENUS / RACE / CAMERAS at its right (LB / RB switch
// them), its rule, eleven rows 35 apart that scroll - an action's name (MENUS' with the pad's own picture of its
// control) and up to three key slots, the focused row the game's red-edged bar and the focused slot a white frame;
// a changed row has a red mark, an action without a key reads UNBOUND in red, a key the template gives two actions
// reads SHARED - then the line beside the list, the light rule, a note at the left and the button bar: A CHANGE, X
// CLEAR, Y RESET, START SAVE, B BACK. The keys are the prompts' own caps (app\key_prompt_art.h: style A, the long
// keys wide, the keyboard layout's letters); plain caps (a frame and the key's words) without the cap library.
//
// A (or a click on a slot) waits for a key: PRESS A KEY in the row, the keyboard's pad idle meanwhile
// (keyboard_input BeginCapture), Esc cancels, Esc held a second binds Esc (KEEP HOLDING TO USE and a filling ring),
// a pad's B cancels too. A key another action of the tab has opens KEY IN USE (REPLACE / CANCEL). Leaving with
// changes asks UNSAVED CHANGES; saving with GAS, BRAKE, the steering or PAUSE unbound asks first (GAS HAS NO KEY).
// SAVE writes fm4_keys_menu / _race / _camera to fm4.user.toml and the keyboard follows them at once (keyboard_input
// ReloadBindings); BACK keeps what was there.
//
// Input: the pad (D-pad or left stick, A, B, X, Y, START, LB, RB) - the keyboard's too, by the MENUS bindings in force;
// the arrows, Enter and Esc as such as well while the MENUS bindings leave them free (so a rebound menu key never
// locks the screen); the mouse (a click on a slot, a tab, a pop-up's row or a button of the bar; the wheel scrolls
// while the MENUS bindings leave its direction free). "Press a key" also takes the mouse's buttons, its side buttons
// and a notch of the wheel.
// The game's pad is blocked while it shows; what is held when it closes stays hidden from the game until let go. The
// block starts when the screen is asked for (OpenOnUiThread, on the asking thread: the game's, from the KEYBOARD +
// MOUSE page's input), not when the UI thread makes it, so no press reaches the page underneath in between.
#include "app/keybind_dialog.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/dev_tools.h"
#include "app/game_panel.h"
#include "app/game_ui_art.h"
#include "app/host_input.h"
#include "app/imgui_keys.h"
#include "app/key_caps.h"
#include "app/key_prompt_art.h"
#include "app/key_prompts.h"
#include "app/keybind_model.h"
#include "app/keyboard_input.h"
#include "app/pad_glyphs.h"
#include "app/popup_look.h"
#include "app/user_settings.h"
#include "game/ui_sound.h"
#include "gpu/hdr_display.h"
#include "gpu/screenshot.h"
#include "exec/hdr.h"

FM4_DEV_CVAR_INT32(fm4_debug_keybind_shots, 0, "FM4",
                   "Test aid (development build): this many seconds after the start, open the KEY "
                   "BINDINGS screen over whatever shows, step through its states with a screenshot of each, and close "
                   "it (it saves nothing and reads no input); 0 = off");
REXCVAR_DECLARE(int32_t, fm4_keyboard_layout);

namespace fm4::keybind_dialog {
namespace {

using namespace fm4::panel;
namespace look = fm4::popup_look;
namespace kp = fm4::keyboard_pad;
namespace ki = fm4::keyboard_input;
using kp::Group;
using kp::TabRow;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};
std::atomic<float> g_backdrop_shown{0.0f};    // the strength the last game frame was blurred with
std::atomic<int64_t> g_backdrop_shown_at{0};  // steady_clock ticks: when that was told

// The backdrop (GitHub issue 167, and E for how dark, A's 94 / 55 % being too dark
// in game): the page beneath blurred by the native renderer (Executor::BlurBackdrop:
// a quarter-size Gaussian of sigma 6 units of the 720-tall frame), and over it a
// black scrim, 80 % behind the panel and 16 units round it, falling over the next
// 120 units (a smoothstep of the distance from that rounded box) to 30 % toward the
// screen's edges, so the blur shows there and no edge is seen where it stops.
constexpr float kBlurReach = 2.0f * 6.0f / 720.0f;  // BlurBackdrop's radius (twice the sigma), a share of the height
constexpr float kScrimCentre = 0.80f, kScrimEdge = 0.30f, kScrimPad = 16.0f, kScrimFade = 120.0f;
constexpr int kScrimSteps = 12;  // the grid's lines across the fade (ImGui's colours interpolate between them)

// How much of the frame under the screen was blurred lately (the frame shown lags one).
float BackdropBlurred() {
  const auto age = std::chrono::steady_clock::now().time_since_epoch().count() - g_backdrop_shown_at.load();
  if (age > std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(250)).count()) {
    return 0.0f;  // no blurred frame lately
  }
  return std::clamp(g_backdrop_shown.load(), 0.0f, 1.0f);
}

// `nits` as the HDR10 signal (SMPTE ST 2084, 0-1).
float PqSignal(float nits) {
  const float y = std::pow(std::max(nits, 0.0f) / 10000.0f, 0.1593017578125f);
  return std::pow((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
}

// The opacity that darkens as `alpha` does in SDR. The presenters blend the UI on the HDR10 signal, whose steps are
// far steeper than SDR's 2.2 curve: black at 55 % looked 63-80 % dark there. The match is exact for a page of
// kHdrScrimPage's brightness (menu pages are dark) and near it around that.
constexpr float kHdrScrimPage = 0.3f;
float DimAlpha(float alpha, const renderer::exec::HdrOutput& hdr) {
  if (!hdr.enabled || alpha <= 0.0f || alpha >= 1.0f) return alpha;
  const auto nits = [&](float v) { return hdr.paper_white_nits * std::pow(v, 2.2f); };
  return std::clamp(1.0f - PqSignal(nits(kHdrScrimPage * (1.0f - alpha))) / PqSignal(nits(kHdrScrimPage)), 0.0f, 1.0f);
}

// The scrim's opacity at (ux, uy) in the 720-tall frame's units, for the panel's box (x0, y0)-(x1, y1).
float ScrimAlpha(float ux, float uy, float x0, float y0, float x1, float y1) {
  const float qx = std::abs(ux - (x0 + x1) * 0.5f) - ((x1 - x0) * 0.5f + kScrimPad);
  const float qy = std::abs(uy - (y0 + y1) * 0.5f) - ((y1 - y0) * 0.5f + kScrimPad);
  const float d = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f);
  float t = std::clamp(d / kScrimFade, 0.0f, 1.0f);
  t = t * t * (3.0f - 2.0f * t);
  return kScrimCentre + (kScrimEdge - kScrimCentre) * t;
}

// The scrim over the whole window: a grid of vertices whose lines run through the fade band, each with the scrim's
// opacity at its place (shapes on ImGui's white texel, so a screenshot draws it again too).
void Scrim(ImDrawList* draw, const look::Frame& f, const ImVec2& display, const renderer::exec::HdrOutput& hdr, float x0,
           float y0, float x1, float y1) {
  auto lines = [&](float lo, float hi, float size, auto to_px) {
    std::vector<float> v = {0.0f, size};
    for (int k = 0; k <= kScrimSteps; ++k) {
      const float out = kScrimPad + kScrimFade * float(k) / float(kScrimSteps);
      v.push_back(to_px(lo - out));
      v.push_back(to_px(hi + out));
    }
    for (float& p : v) p = std::clamp(p, 0.0f, size);
    std::sort(v.begin(), v.end());
    std::vector<float> kept;
    for (float p : v) {
      if (kept.empty() || p - kept.back() >= 0.5f) kept.push_back(p);
    }
    if (kept.back() < size) kept.back() = size;
    return kept;
  };
  const std::vector<float> xs = lines(x0, x1, display.x, [&](float u) { return f.X(u); });
  const std::vector<float> ys = lines(y0, y1, display.y, [&](float u) { return f.Y(u); });
  if (xs.size() < 2 || ys.size() < 2) return;
  const int nx = int(xs.size()), ny = int(ys.size());
  const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
  draw->PrimReserve((nx - 1) * (ny - 1) * 6, nx * ny);
  const auto base = ImDrawIdx(draw->_VtxCurrentIdx);
  for (int j = 0; j < ny; ++j) {
    for (int i = 0; i < nx; ++i) {
      const float a = DimAlpha(
          ScrimAlpha((xs[size_t(i)] - f.origin.x) / f.s, (ys[size_t(j)] - f.origin.y) / f.s, x0, y0, x1, y1), hdr);
      draw->PrimWriteVtx(ImVec2(xs[size_t(i)], ys[size_t(j)]), white, IM_COL32(0, 0, 0, int(a * 255.0f + 0.5f)));
    }
  }
  for (int j = 0; j + 1 < ny; ++j) {
    for (int i = 0; i + 1 < nx; ++i) {
      const auto v00 = ImDrawIdx(base + j * nx + i), v10 = ImDrawIdx(v00 + 1);
      const auto v01 = ImDrawIdx(v00 + nx), v11 = ImDrawIdx(v01 + 1);
      draw->PrimWriteIdx(v00);
      draw->PrimWriteIdx(v10);
      draw->PrimWriteIdx(v11);
      draw->PrimWriteIdx(v00);
      draw->PrimWriteIdx(v11);
      draw->PrimWriteIdx(v01);
    }
  }
}

// The layout in the game's 720-tall frame.
constexpr float kLeft = 150.0f, kRight = 1130.0f;
constexpr float kBarRight = kRight - look::kRowBarInset;
constexpr float kSlotX[kp::kMaxKeys] = {500.0f, 590.0f, 680.0f};
constexpr int kVisible = 11;
constexpr float kFace = 22.0f;  // a key cap's height
constexpr float kNoteRight = kBarRight - 16.0f;
constexpr float kTabCap = 13.5f;
constexpr float kPadIcon = 26.0f;
// The small pop-ups' column (QUIT GAME?'s and the ROOM list's width).
constexpr float kPopLeft = 360.0f, kPopRight = 920.0f;

constexpr ImU32 kRed = IM_COL32(212, 44, 17, 255);
constexpr ImU32 kRedLit = IM_COL32(255, 110, 90, 255);
constexpr ImU32 kFaint = IM_COL32(92, 84, 84, 255);
constexpr ImU32 kFaintDim = IM_COL32(60, 56, 56, 255);
constexpr ImU32 kGreyed = IM_COL32(88, 88, 88, 255);
constexpr ImU32 kHeading = IM_COL32(150, 142, 113, 255);
constexpr ImU32 kHeadingLine = IM_COL32(60, 57, 50, 255);
constexpr ImU32 kTabGrey = IM_COL32(110, 110, 110, 255);
constexpr ImU32 kNoteText = IM_COL32(120, 120, 120, 255);
constexpr ImU32 kThumb = IM_COL32(200, 192, 176, 255);
constexpr ImU32 kPopDim = IM_COL32(0, 0, 0, 150);
constexpr ImU32 kPopBand = IM_COL32(0, 0, 0, 235);
constexpr ImU32 kRingBack = IM_COL32(70, 70, 70, 255);

constexpr Group kTabs[] = {Group::kMenus, Group::kRace, Group::kCameras};
const char* TabName(Group g) { return g == Group::kRace ? "RACE" : g == Group::kCameras ? "CAMERAS" : "MENUS"; }
const char* LayoutName(kp::Layout l) { return l == kp::Layout::kNoNumpad ? "WASD, NO NUMPAD" : "WASD + NUMPAD"; }

std::string Label(Group group, size_t action) { return kp::Actions(group)[action].label; }

// What an essential RACE action does, for the leave warning.
const char* VerbOf(size_t race_action) {
  const std::string_view id = kp::Actions(Group::kRace)[race_action].id;
  if (id == "accelerate") return "drive";
  if (id == "brake") return "brake";
  if (id == "pause") return "pause the game";
  return "steer";
}

std::string Join(const std::vector<std::string>& names) {
  std::string out;
  for (size_t i = 0; i < names.size(); ++i) out += (i ? (i + 1 == names.size() ? " and " : ", ") : "") + names[i];
  return out;
}

// The pad's control a MENUS action is (its picture in the row): a pad_glyphs button, or one of the game's pictures
// pad_glyphs has no button for.
struct PadIcon {
  std::optional<pad_glyphs::Button> button;
  const char* texture = nullptr;  // UI4\... in the player's Textures.zip
};
PadIcon IconOf(size_t menu_action) {
  using B = pad_glyphs::Button;
  const std::string_view id = kp::Actions(Group::kMenus)[menu_action].id;
  if (id == "a") return {B::kA};
  if (id == "b") return {B::kB};
  if (id == "x") return {B::kX};
  if (id == "y") return {B::kY};
  if (id == "lb") return {B::kLB};
  if (id == "rb") return {B::kRB};
  if (id == "lt") return {B::kLT};
  if (id == "rt") return {B::kRT};
  if (id == "back") return {B::kBack};
  if (id == "start") return {B::kStart};
  if (id == "ls_press" || id.substr(0, 3) == "ls_") return {B::kLeftStick};
  if (id.substr(0, 5) == "dpad_") return {std::nullopt, "UI4/D_Pad_Button_F3.xds"};
  return {std::nullopt, "UI4/RThumbstick_F3.xds"};  // the right stick's: its press, its four ways, LIST UP / DOWN
}

enum class Modal { kNone, kClash, kLastKey, kLeave, kUnsaved, kReset };
enum class Command { kNone, kChange, kClear, kReset, kSave, kBack, kCancel };

// A pop-up's or the bar's clickable places (display pixels), from the last frame drawn.
struct Hit {
  ImVec2 a, b;
  int what;
  bool Contains(const ImVec2& p) const { return p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < b.y; }
};

class KeyBindings final : public rex::ui::ImGuiDialog {
 public:
  KeyBindings(rex::ui::ImGuiDrawer* drawer, bool test)
      : ImGuiDialog(drawer),
        editor_(*ki::CurrentBindings(),
                REXCVAR_GET(fm4_keyboard_layout) == 1 ? kp::Layout::kNoNumpad : kp::Layout::kNumpad),
        art_(drawer),
        drawer_(drawer),
        test_(test) {
    // The game's pad is blocked already (OpenOnUiThread); OnClose lets it go.
    SetTab(Group::kRace);
  }

 protected:
  void OnClose() override {
    if (capturing_) ki::EndCapture();
    art_.Release();
    icons_.clear();
    caps_.clear();
    retired_caps_.clear();
    host_input::UnblockGuest();
    g_showing = false;
    REXLOG_INFO("[key bindings] closed");
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    if (test_) {
      if (!StepTest(now)) {
        Close();
        return;
      }
    } else {
      HandleInput(io, now);
      if (closing_) {
        Close();
        return;
      }
    }
    Render(io.DisplaySize, now);
    first_frame_ = false;
  }

 private:
  // ---- State ------------------------------------------------------------------------------------

  void SetTab(Group tab) {
    tab_ = tab;
    rows_ = kp::TabRows(tab);
    cursor_ = 0;
    slot_ = 0;
    first_ = 0;
  }

  bool Editable(int row) const { return row >= 0 && row < int(rows_.size()) && rows_[size_t(row)].kind == TabRow::Kind::kAction; }
  const TabRow& Row() const { return rows_[size_t(cursor_)]; }
  const kp::KeyList& RowKeys() const { return editor_.Keys(Row().group, Row().action); }
  size_t MaxSlot() const { return std::min<size_t>(RowKeys().count, kp::kMaxKeys - 1); }

  void KeepInView() {
    if (cursor_ < first_) first_ = cursor_;
    if (cursor_ >= first_ + kVisible) first_ = cursor_ - kVisible + 1;
    first_ = std::clamp(first_, 0, std::max(0, int(rows_.size()) - kVisible));
  }

  void Note(std::string text, double now) {
    note_ = std::move(text);
    note_until_ = now + 3.0;
  }

  void BeginCapture(double now) {
    capturing_ = true;
    capture_started_ = now;
    note_.clear();
    ki::BeginCapture();
    REXLOG_INFO("[key bindings] {}: {} slot {}: press a key", TabName(tab_), Label(Row().group, Row().action),
                slot_ + 1);
  }

  void StopCapture() {
    capturing_ = false;
    ki::EndCapture();
  }

  // The key pressed for the focused slot.
  void Captured(uint8_t key, double now) {
    const Group g = Row().group;
    const size_t a = Row().action;
    const kp::BindingsEditor::Check check = editor_.Try(g, a, slot_, key);
    switch (check.verdict) {
      case kp::BindingsEditor::Verdict::kTake:
        editor_.Take(g, a, slot_, key);
        ui_sound::Accept();
        REXLOG_INFO("[key bindings] {}: {} -> {}", TabName(tab_), Label(g, a), kp::KeyName(key));
        break;
      case kp::BindingsEditor::Verdict::kSame:
        ui_sound::Focus(false);
        break;
      case kp::BindingsEditor::Verdict::kClash:
        pending_key_ = key;
        holders_ = check.holders;
        OpenModal(Modal::kClash);
        break;
      case kp::BindingsEditor::Verdict::kLastKey:
        pending_key_ = key;
        holders_ = check.holders;
        OpenModal(Modal::kLastKey);
        break;
      case kp::BindingsEditor::Verdict::kReserved:
      case kp::BindingsEditor::Verdict::kNotAKey:
        ui_sound::Error();
        Note(kp::CapLabel(key) + " can't be used. Press another key.", now);
        break;
    }
    slot_ = std::min(slot_, MaxSlot());
  }

  void OpenModal(Modal modal) {
    modal_ = modal;
    modal_cursor_ = 0;
  }

  void Clear(double now) {
    const Group g = Row().group;
    const size_t a = Row().action;
    switch (editor_.Clear(g, a, slot_)) {
      case kp::BindingsEditor::ClearResult::kCleared:
        ui_sound::Accept();
        REXLOG_INFO("[key bindings] {}: {} slot {} cleared", TabName(tab_), Label(g, a), slot_ + 1);
        break;
      case kp::BindingsEditor::ClearResult::kNeedsKey:
        ui_sound::Error();
        Note(Label(g, a) + " always needs a key.", now);
        break;
      case kp::BindingsEditor::ClearResult::kEmpty:
        ui_sound::Error();
        break;
    }
    slot_ = std::min(slot_, MaxSlot());
  }

  // SAVE: the leave warning first when an essential action has no key.
  void Save(bool anyway) {
    if (!anyway) {
      if (const std::optional<size_t> unbound = editor_.FirstEssentialUnbound()) {
        unbound_ = *unbound;
        OpenModal(Modal::kLeave);
        return;
      }
    }
    const kp::Overrides overrides = editor_.ToOverrides();
    if (!test_) {
      for (Group g : kTabs) rex::cvar::SetFlagByName(kp::CvarName(g), kp::FormatOverrides(g, overrides));
      ki::ReloadBindings();
      static constexpr const char* kKeys[] = {"fm4_keys_menu", "fm4_keys_race", "fm4_keys_camera"};
      fm4::settings::SaveKeys(kKeys);
    }
    REXLOG_INFO("[key bindings] saved: {} action(s) off the layout's keys", editor_.ChangedCount());
    ui_sound::Accept();
    closing_ = true;
  }

  void Leave() {
    if (editor_.Dirty()) {
      OpenModal(Modal::kUnsaved);
      return;
    }
    ui_sound::Back();
    REXLOG_INFO("[key bindings] back, nothing changed");
    closing_ = true;
  }

  int ModalItems() const {
    switch (modal_) {
      case Modal::kLeave: return 3;
      case Modal::kUnsaved: return 2;
      case Modal::kReset: return 3;
      default: return 0;
    }
  }

  // A pop-up's row chosen (A or a click).
  void ModalSelect(int item, double now) {
    const Modal modal = modal_;
    modal_ = Modal::kNone;
    if (modal == Modal::kLeave) {
      if (item == 0) {
        // SET A KEY FOR GAS: its row, waiting for a key.
        SetTab(Group::kRace);
        for (int r = 0; r < int(rows_.size()); ++r) {
          if (rows_[size_t(r)].action == unbound_) cursor_ = r;
        }
        slot_ = 0;
        KeepInView();
        ui_sound::Accept();
        BeginCapture(now);
      } else if (item == 1) {
        Save(true);
      } else {
        ui_sound::Back();
        REXLOG_INFO("[key bindings] changes discarded");
        closing_ = true;
      }
    } else if (modal == Modal::kUnsaved) {
      if (item == 0) {
        Save(false);
      } else {
        ui_sound::Back();
        REXLOG_INFO("[key bindings] changes discarded");
        closing_ = true;
      }
    } else if (modal == Modal::kReset) {
      ui_sound::Reset();
      if (item == 0) {
        editor_.Reset(Row().group, Row().action);
        REXLOG_INFO("[key bindings] {} reset", Label(Row().group, Row().action));
      } else if (item == 1) {
        editor_.Reset(tab_);
        REXLOG_INFO("[key bindings] the {} tab reset", TabName(tab_));
      } else {
        editor_.ResetAll();
        REXLOG_INFO("[key bindings] every tab reset");
      }
      slot_ = std::min(slot_, MaxSlot());
    }
  }

  // ---- Input ------------------------------------------------------------------------------------

  // A key as such, while the MENUS bindings in force leave it free (or without the keyboard's pad).
  bool FreeKeyDown(uint8_t vk) const {
    return !first_frame_ && (FixedKeys() || ki::MenuKeyFree(vk)) && ImGui::IsKeyDown(imgui_keys::KeyOf(vk));
  }
  bool FreeKeyPressed(uint8_t vk) const { return !first_frame_ && OwnKeyPressed(vk, false); }

  void HandleInput(ImGuiIO& io, double now) {
    using namespace rex::input;
    pad_.Update(now);
    if (!note_.empty() && now > note_until_) note_.clear();
    if (capturing_) {
      HandleCapture(now);
      // The wheel notch that was the key, and the rest of its spin, do not scroll the list after.
      wheel_quiet_until_ = now + 0.25;
      return;
    }
    const bool a = pad_.Pressed(X_INPUT_GAMEPAD_A) || FreeKeyPressed(0x0D);
    const bool b = pad_.Pressed(X_INPUT_GAMEPAD_B) || FreeKeyPressed(0x1B);
    int dx = 0, dy = 0;
    PadDirection(pad_.state(), &dx, &dy);
    if (FreeKeyDown(0x26)) dy = -1;
    if (FreeKeyDown(0x28)) dy = 1;
    if (FreeKeyDown(0x25)) dx = -1;
    if (FreeKeyDown(0x27)) dx = 1;
    const bool up = repeat_up_.Update(pad_.armed() && dy < 0, now);
    const bool down = repeat_down_.Update(pad_.armed() && dy > 0, now);
    const bool left = repeat_left_.Update(pad_.armed() && dx < 0, now);
    const bool right = repeat_right_.Update(pad_.armed() && dx > 0, now);
    // The mouse: a click on what the last frame drew.
    int clicked = -1;
    if (!first_frame_ && ImGui::IsMouseClicked(0)) {
      for (const Hit& hit : hits_) {
        if (hit.Contains(io.MousePos)) clicked = hit.what;
      }
    }

    if (modal_ != Modal::kNone) {
      const int items = ModalItems();
      if (items && up) {
        ui_sound::Focus(modal_cursor_ > 0);
        modal_cursor_ = std::max(0, modal_cursor_ - 1);
      }
      if (items && down) {
        ui_sound::Focus(modal_cursor_ < items - 1);
        modal_cursor_ = std::min(items - 1, modal_cursor_ + 1);
      }
      Command command = Command::kNone;
      if (clicked >= kHitItem && clicked < kHitItem + items) {
        modal_cursor_ = clicked - kHitItem;
        command = Command::kChange;
      } else if (clicked >= kHitCommand) {
        command = Command(clicked - kHitCommand);
      }
      if (a) command = Command::kChange;
      if (b) command = Command::kBack;
      if (command == Command::kChange) {
        if (modal_ == Modal::kClash) {
          modal_ = Modal::kNone;
          editor_.Take(Row().group, Row().action, slot_, pending_key_);
          ui_sound::Accept();
          REXLOG_INFO("[key bindings] {}: {} -> {} (replaced)", TabName(tab_), Label(Row().group, Row().action),
                      kp::KeyName(pending_key_));
          slot_ = std::min(slot_, MaxSlot());
        } else if (modal_ == Modal::kLastKey) {
          modal_ = Modal::kNone;
          ui_sound::Back();
        } else {
          ModalSelect(modal_cursor_, now);
        }
      } else if (command == Command::kBack || command == Command::kCancel) {
        modal_ = Modal::kNone;
        ui_sound::Back();
      }
      return;
    }

    // The tabs: LB / RB, or a click.
    int tab = -1;
    if (pad_.Pressed(X_INPUT_GAMEPAD_LEFT_SHOULDER)) tab = (TabIndex() + 2) % 3;
    if (pad_.Pressed(X_INPUT_GAMEPAD_RIGHT_SHOULDER)) tab = (TabIndex() + 1) % 3;
    if (clicked >= kHitTab && clicked < kHitTab + 3) tab = clicked - kHitTab;
    if (tab >= 0 && tab != TabIndex()) {
      ui_sound::Page(tab == (TabIndex() + 1) % 3 ? 1 : -1, true);
      SetTab(kTabs[tab]);
      return;
    }
    // The rows.
    if (up) {
      int to = cursor_ - 1;
      while (to >= 0 && !Editable(to)) --to;
      ui_sound::Focus(to >= 0);
      if (to >= 0) cursor_ = to;
      slot_ = std::min(slot_, MaxSlot());
      KeepInView();
    }
    if (down) {
      int to = cursor_ + 1;
      while (to < int(rows_.size()) && !Editable(to)) ++to;
      if (to < int(rows_.size())) {
        cursor_ = to;
        slot_ = std::min(slot_, MaxSlot());
        KeepInView();
        ui_sound::Focus(true);
      } else if (first_ + kVisible < int(rows_.size())) {
        ++first_;  // the greyed rows under the last one that can be changed
        ui_sound::Focus(true);
      } else {
        ui_sound::Focus(false);
      }
    }
    if (left) {
      ui_sound::Focus(slot_ > 0);
      if (slot_ > 0) --slot_;
    }
    if (right) {
      ui_sound::Focus(slot_ < MaxSlot());
      if (slot_ < MaxSlot()) ++slot_;
    }
    // The wheel scrolls, unless the menus' key bindings use its direction (then the binding has it).
    const float wheel = now < wheel_quiet_until_ ? 0.0f : ki::FreeWheel(io.MouseWheel);
    if (wheel != 0.0f && !first_frame_) {
      first_ = std::clamp(first_ - int(std::round(wheel)), 0, std::max(0, int(rows_.size()) - kVisible));
      if (cursor_ < first_ || cursor_ >= first_ + kVisible) {
        int to = std::clamp(cursor_, first_, first_ + kVisible - 1);
        while (to < int(rows_.size()) && !Editable(to)) ++to;
        while (to >= 0 && !Editable(to)) --to;
        if (to >= 0) cursor_ = to;
        slot_ = std::min(slot_, MaxSlot());
      }
    }
    Command command = Command::kNone;
    if (clicked >= kHitSlot) {
      const int row = (clicked - kHitSlot) / int(kp::kMaxKeys), slot = (clicked - kHitSlot) % int(kp::kMaxKeys);
      if (Editable(row)) {
        cursor_ = row;
        slot_ = std::min<size_t>(size_t(slot), MaxSlot());
        command = Command::kChange;
      }
    } else if (clicked >= kHitRow && clicked < kHitSlot) {
      if (Editable(clicked - kHitRow)) {
        cursor_ = clicked - kHitRow;
        slot_ = std::min(slot_, MaxSlot());
        ui_sound::Focus(true);
      }
    } else if (clicked >= kHitCommand && clicked < kHitTab) {
      command = Command(clicked - kHitCommand);
    }
    if (a) command = Command::kChange;
    if (pad_.Pressed(X_INPUT_GAMEPAD_X)) command = Command::kClear;
    if (pad_.Pressed(X_INPUT_GAMEPAD_Y)) command = Command::kReset;
    if (pad_.Pressed(X_INPUT_GAMEPAD_START)) command = Command::kSave;
    if (b) command = Command::kBack;
    switch (command) {
      case Command::kChange:
        ui_sound::Accept();
        BeginCapture(now);
        break;
      case Command::kClear:
        Clear(now);
        break;
      case Command::kReset:
        ui_sound::Accept();
        OpenModal(Modal::kReset);
        break;
      case Command::kSave:
        Save(false);
        break;
      case Command::kBack:
        Leave();
        break;
      default:
        break;
    }
  }

  void HandleCapture(double now) {
    using namespace rex::input;
    // Without the keyboard's pad, the keys as the page sees them feed the capture (with it, the pad's reads do).
    if (!ki::KeyboardIsPad()) {
      std::array<bool, 256> keys{};
      for (int vk = 1; vk < 256; ++vk) {
        if (const int button = imgui_keys::MouseOf(uint8_t(vk)); button >= 0) {
          keys[size_t(vk)] = ImGui::IsMouseDown(button);
        } else if (vk == 0x04) {
          keys[size_t(vk)] = ImGui::IsMouseDown(2);
        } else if (const int way = imgui_keys::WheelOf(uint8_t(vk))) {
          keys[size_t(vk)] = ImGui::GetIO().MouseWheel * float(way) > 0.0f;  // a notch this frame: a press
        } else if (const ImGuiKey key = imgui_keys::KeyOf(uint8_t(vk)); key != ImGuiKey_None) {
          keys[size_t(vk)] = ImGui::IsKeyDown(key);
        }
      }
      ki::FeedCapture(keys.data());
    }
    const kp::KeyCapture::Event event = ki::TakeCaptureEvent();
    switch (event.kind) {
      case kp::KeyCapture::Kind::kKey:
        capturing_ = false;
        Captured(event.key, now);
        return;
      case kp::KeyCapture::Kind::kCancel:
        capturing_ = false;
        ui_sound::Back();
        REXLOG_INFO("[key bindings] press a key: cancelled");
        return;
      case kp::KeyCapture::Kind::kRefused:
        ui_sound::Error();
        Note(kp::CapLabel(event.key) + " can't be used. Press another key.", now);
        break;
      default:
        break;
    }
    // A pad's B cancels too (a pad press is no key; the keyboard's pad is idle meanwhile).
    if (pad_.Pressed(X_INPUT_GAMEPAD_B)) {
      StopCapture();
      ui_sound::Back();
      REXLOG_INFO("[key bindings] press a key: cancelled (pad)");
    }
  }

  int TabIndex() const { return tab_ == Group::kMenus ? 0 : tab_ == Group::kRace ? 1 : 2; }

  // ---- Drawing ----------------------------------------------------------------------------------

  // Hit ids: the bar's commands, the tabs, a pop-up's rows, a row, a row's slots.
  static constexpr int kHitCommand = 0, kHitTab = 100, kHitItem = 200, kHitRow = 1000, kHitSlot = 10000;

  // A plain key cap (a frame and the key's words) `kFace` tall from (x, top) in frame units; its width in units.
  float Cap(ImDrawList* draw, const look::Frame& f, float x, float top, std::string_view text, float alpha) {
    const float text_w = art_.Width(look::Face::kRow, text) / f.s;
    const float w = std::max(kFace, text_w + 13.0f);
    const ImU32 edge = IM_COL32(255, 255, 255, int(235 * alpha));
    const ImVec2 a(std::round(f.X(x)), std::round(f.Y(top))), b(std::round(f.X(x + w)), std::round(f.Y(top + kFace)));
    draw->AddRectFilled(a, b, IM_COL32(12, 12, 12, int(200 * alpha)), 3.0f * f.s);
    draw->AddRect(a, b, edge, 3.0f * f.s, 0, std::max(1.0f, 1.5f * f.s));
    art_.Text(draw, look::Face::kRow, text, f.X(x + w * 0.5f), f.Y(top + (kFace - look::CapOf(look::Face::kRow)) * 0.5f),
              IM_COL32(255, 255, 255, int(255 * alpha)), 0.5f);
    return w;
  }

  // A key's real cap (the prompts' caps, app\key_prompt_art.h), its face `kFace` tall from (x, top)
  // in frame units; a long key as its wide key. Its width in units; the plain cap without the cap library.
  struct CapPicture {
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    std::shared_ptr<const game_ui_art::Image> image;
    uint64_t generation = 0;
  };
  const CapPicture* CapPictureOf(uint8_t key) {
    const bool wide = key_prompts::FaceOf(key).long_key;
    const uint64_t generation = key_prompt_art::Generation();
    CapPicture& c = caps_[int(key) | (wide ? 0x100 : 0)];
    if (!c.texture || c.generation != generation) {
      key_caps::Image picture;
      if (!key_prompt_art::KeyCap(key, wide, &picture)) return nullptr;
      // A texture made before (the keyboard's layout changed): kept until the screen closes (a frame may draw it).
      if (c.texture) retired_caps_.push_back(std::move(c.texture));
      auto image = std::make_shared<game_ui_art::Image>(std::move(picture));
      c.texture = drawer_->CreateTexture(image->width, image->height, image->rgba.data());
      c.image = image;
      c.generation = generation;
      if (c.texture) art_.Keep(c.texture.get(), image);
    }
    return c.texture ? &c : nullptr;
  }
  // The picture's scale: its cap face (rows 16-112 of every cap picture) kFace units tall.
  static float CapScale(const look::Frame& f) { return kFace * f.s / 96.0f; }
  float KeyCapWidth(const look::Frame& f, uint8_t key) {
    if (const CapPicture* c = CapPictureOf(key)) return (float(c->image->width) - 32.0f) * CapScale(f) / f.s;
    const float text_w = art_.Width(look::Face::kRow, kp::CapLabel(key)) / f.s;
    return std::max(kFace, text_w + 13.0f);
  }
  float KeyCap(ImDrawList* draw, const look::Frame& f, float x, float top, uint8_t key, float alpha) {
    const CapPicture* c = CapPictureOf(key);
    if (!c) return Cap(draw, f, x, top, kp::CapLabel(key), alpha);
    const float s = CapScale(f);
    const ImVec2 a(std::round(f.X(x) - 16.0f * s), std::round(f.Y(top) - 16.0f * s));
    const ImVec2 b(a.x + float(c->image->width) * s, a.y + float(c->image->height) * s);
    draw->AddImage(ImTextureRef(reinterpret_cast<ImTextureID>(c->texture.get())), a, b, ImVec2(0, 0), ImVec2(1, 1),
                   IM_COL32(255, 255, 255, int(255 * alpha)));
    return (float(c->image->width) - 32.0f) * s / f.s;
  }

  void EmptySlot(ImDrawList* draw, const look::Frame& f, float x, float top, bool lit) {
    draw->AddRect(ImVec2(std::round(f.X(x)), std::round(f.Y(top))),
                  ImVec2(std::round(f.X(x + kFace)), std::round(f.Y(top + kFace))), lit ? kFaint : kFaintDim, 3.0f * f.s,
                  0, std::max(1.0f, f.s));
  }

  void SlotFrame(ImDrawList* draw, const look::Frame& f, float x, float top, float w) {
    constexpr float p = 3.5f;
    draw->AddRect(ImVec2(std::round(f.X(x - p)), std::round(f.Y(top - p))),
                  ImVec2(std::round(f.X(x + w + p)), std::round(f.Y(top + kFace + p))), look::kWhite, 5.0f * f.s, 0,
                  std::max(2.0f, 1.5f * f.s));
  }

  // The game's own picture of a MENUS action's control, `kPadIcon` tall, from (x, centre y) in units.
  void Icon(ImDrawList* draw, const look::Frame& f, size_t menu_action, float x, float cy, float alpha) {
    const PadIcon icon = IconOf(menu_action);
    const int key = icon.button ? int(*icon.button) : (icon.texture[4] == 'D' ? 100 : 101);
    auto it = icons_.find(key);
    if (it == icons_.end()) {
      IconArt art;
      auto image = std::make_shared<game_ui_art::Image>();
      if (icon.button) {
        if (const pad_glyphs::Picture* p = pad_glyphs::XboxPictureOf(*icon.button)) {
          image->width = p->width;
          image->height = p->height;
          image->rgba.assign(p->rgba, p->rgba + size_t(p->width) * p->height * 4);
        }
      } else if (!game_ui_art::LoadUiTexture(icon.texture, image.get())) {
        image->width = 0;
      }
      if (image->width && image->height) {
        art.texture = drawer_->CreateTexture(image->width, image->height, image->rgba.data());
        art.image = image;
        art_.Keep(art.texture.get(), image);
      }
      it = icons_.emplace(key, std::move(art)).first;
    }
    const IconArt& art = it->second;
    if (!art.texture) return;
    // The whole picture, its height kPadIcon (a face button's ball then 26 x 24 / 32).
    const float h = kPadIcon * f.s;
    const float w = h * float(art.image->width) / float(art.image->height);
    const ImVec2 a(std::round(f.X(x)), std::round(f.Y(cy) - h * 0.5f));
    draw->AddImage(ImTextureRef(reinterpret_cast<ImTextureID>(art.texture.get())), a, ImVec2(a.x + w, a.y + h),
                   ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, int(255 * alpha)));
  }

  void Ring(ImDrawList* draw, const look::Frame& f, float cx, float cy, float r, float fraction) {
    const ImVec2 c(f.X(cx), f.Y(cy));
    const float thick = std::max(2.0f, 3.0f * f.s);
    draw->AddCircle(c, r * f.s, kRingBack, 48, thick);
    if (fraction <= 0.0f) return;
    constexpr float kTop = -1.5707964f;
    draw->PathArcTo(c, r * f.s, kTop, kTop + 6.2831855f * std::min(fraction, 1.0f), 48);
    draw->PathStroke(kRed, 0, thick);
  }

  struct BarItem {
    std::optional<pad_glyphs::Button> button;  // a pad button's picture, or
    std::string key;                           // a key's plain cap (without the cap library), or
    std::string label;
    int hit = -1;
    uint8_t cap = 0;                           // a key's real cap
  };

  // The button bar right-aligned to x1 (units), under the light rule at `thin`.
  void Bar(ImDrawList* draw, const look::Frame& f, const std::vector<BarItem>& items, float x1, float thin) {
    float x = f.X(x1 - 1.0f);
    const float ball = look::kBall * f.s;
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
      const float label_w = art_.Width(look::Face::kLabel, it->label);
      const float right = x;
      art_.Text(draw, look::Face::kLabel, it->label, x, f.Y(thin + look::kThinToLabel), look::kLabelGrey, 1.0f);
      x -= label_w + look::kBallToLabel * f.s;
      float w;
      if (it->button) {
        w = art_.BallWidth(*it->button, ball);
        art_.Ball(draw, *it->button, x - w, f.Y(thin + look::kThinToBall), ball);
      } else if (it->cap) {
        w = KeyCapWidth(f, it->cap) * f.s;
        KeyCap(draw, f, (x - w - f.origin.x) / f.s, thin + look::kThinToBall, it->cap, 1.0f);
      } else {
        const float text_w = art_.Width(look::Face::kRow, it->key) / f.s;
        w = std::max(kFace, text_w + 13.0f) * f.s;
        Cap(draw, f, (x - w - f.origin.x) / f.s, thin + look::kThinToBall, it->key, 1.0f);
      }
      x -= w;
      if (it->hit >= 0) hits_.push_back({ImVec2(x, f.Y(thin + 4.0f)), ImVec2(right, f.Y(thin + 36.0f)), it->hit});
      x -= look::kLabelToBall * f.s;
    }
  }

  std::vector<std::string> Wrap(const look::Frame& f, std::string_view text, float width_units) {
    std::vector<std::string> lines;
    std::string line;
    size_t at = 0;
    while (at < text.size()) {
      size_t end = text.find(' ', at);
      if (end == std::string_view::npos) end = text.size();
      const std::string word(text.substr(at, end - at));
      const std::string tried = line.empty() ? word : line + " " + word;
      if (!line.empty() && art_.Width(look::Face::kMessage, tried) / f.s > width_units) {
        lines.push_back(line);
        line = word;
      } else {
        line = tried;
      }
      at = end + 1;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
  }

  void Render(const ImVec2& display, double now) {
    const look::Frame f = look::Frame::Of(display);
    art_.BeginFrame(f.s);
    hits_.clear();
    BeginScreen("##fm4_key_bindings", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // Outlines (the slots, the focused slot's frame, the Esc ring) as shapes, not ImGui's baked line texture, so a
    // screenshot (F12, drawn again on the CPU) shows them too.
    draw->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;

    const float title = std::round(360.0f - look::ListHeight(kVisible) * 0.5f);
    // The page beneath: blurred by the renderer, the scrim over it; where it is not blurred, darkened flat as
    // before as well, as much less as the blur is in.
    const renderer::exec::HdrOutput hdr = fm4::gpu::HdrOutputNow();
    if (const float blurred = BackdropBlurred(); blurred < 1.0f) {
      const float dim = float((look::kDim >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f * (1.0f - blurred);
      draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, IM_COL32(0, 0, 0, int(DimAlpha(dim, hdr) * 255.0f + 0.5f)));
    }
    Scrim(draw, f, display, hdr, kLeft, title, kRight, title + look::ListHeight(kVisible));

    art_.Text(draw, look::Face::kTitle, "KEY BINDINGS", f.X(kLeft + look::kTitleIn), f.Y(title), look::kWhite);
    DrawTabs(draw, f, title);
    const float rule = title + look::kTitleToRule;
    look::TitleRule(draw, f, kLeft, kRight, rule);
    const float top = rule + look::kRuleToRows;

    const bool esc_view = test_ ? test_esc_ > 0.0f : capturing_ && ki::CaptureEscHeld() > 0.0f;
    const float esc_fraction = test_ ? test_esc_ : ki::CaptureEscHeld();
    const bool capture_view = test_ ? test_capture_ : capturing_;
    for (int i = first_; i < std::min(int(rows_.size()), first_ + kVisible); ++i) {
      const float y = top + look::kRowPitch * float(i - first_);
      const TabRow& r = rows_[size_t(i)];
      if (r.kind == TabRow::Kind::kHeading) {
        const float w = art_.Text(draw, look::Face::kLabel, r.label, f.X(kLeft + look::kRowTextIn), f.Y(y + 19.0f),
                                  kHeading);
        draw->AddRectFilled(ImVec2(std::round(f.X(kLeft + look::kRowTextIn) + w + 10.0f * f.s), std::round(f.Y(y + 23.0f))),
                            ImVec2(std::round(f.X(kBarRight)), std::round(f.Y(y + 23.0f)) + std::max(1.0f, f.s)),
                            kHeadingLine);
        continue;
      }
      const bool greyed = r.kind == TabRow::Kind::kInherited;
      const bool lit = i == cursor_ && !greyed;
      const kp::KeyList keys = greyed ? editor_.Inherited(r.action) : editor_.Keys(r.group, r.action);
      const bool unbound = !greyed && keys.count == 0;
      if (lit) look::RowBar(draw, f, kLeft, kBarRight, y);
      hits_.push_back({ImVec2(f.X(kLeft), f.Y(y)), ImVec2(f.X(kSlotX[0] - 8.0f), f.Y(y + look::kRowPitch)), kHitRow + i});
      const ImU32 colour = unbound ? (lit ? kRedLit : kRed) : greyed ? kGreyed : lit ? look::kWhite : look::kRowGrey;
      float x = kLeft + look::kRowTextIn;
      if (r.group == Group::kMenus && !greyed) {
        Icon(draw, f, r.action, x - 3.0f, y + 17.5f, 1.0f);
        x += 30.0f;
      }
      art_.Text(draw, look::Face::kRow, r.label ? std::string(r.label) : Label(r.group, r.action), f.X(x),
                f.Y(y + look::kRowCapDown), colour);
      if (!greyed && editor_.Changed(r.group, r.action)) {
        draw->AddRectFilled(ImVec2(std::round(f.X(kLeft + 5.0f)), std::round(f.Y(y + 10.0f))),
                            ImVec2(std::round(f.X(kLeft + 7.0f)), std::round(f.Y(y + 25.0f))), kRed);
      }
      const float cap_top = y + 17.5f - kFace * 0.5f;
      if (lit && capture_view) {
        if (esc_view) {
          const float w = art_.Text(draw, look::Face::kRow, "KEEP HOLDING TO USE", f.X(kSlotX[0]),
                                    f.Y(y + look::kRowCapDown), look::kWhite) / f.s;
          const float cx = kSlotX[0] + w + 12.0f + 15.0f;
          const float cw = KeyCap(draw, f, cx - 15.0f, cap_top, kp::key::kEscape, 1.0f);
          Ring(draw, f, cx - 15.0f + cw * 0.5f, y + 17.5f, 17.5f, esc_fraction);
        } else {
          const float w = art_.Text(draw, look::Face::kRow, "PRESS A KEY", f.X(kSlotX[0]), f.Y(y + look::kRowCapDown),
                                    look::kWhite) / f.s;
          // A cap waiting, blinking.
          if (std::fmod(now, 1.0) < 0.6 || test_) {
            draw->AddRect(ImVec2(std::round(f.X(kSlotX[0] + w + 12.0f)), std::round(f.Y(cap_top))),
                          ImVec2(std::round(f.X(kSlotX[0] + w + 12.0f + kFace)), std::round(f.Y(cap_top + kFace))),
                          look::kWhite, 3.0f * f.s, 0, std::max(2.0f, 1.5f * f.s));
          }
        }
        continue;
      }
      if (unbound) {
        const float w = art_.Text(draw, look::Face::kRow, "UNBOUND", f.X(kSlotX[0]), f.Y(y + look::kRowCapDown), colour) / f.s;
        if (lit && slot_ == 0) SlotFrame(draw, f, kSlotX[0] - 2.0f, cap_top, w + 4.0f);
        hits_.push_back({ImVec2(f.X(kSlotX[0] - 4.0f), f.Y(y)), ImVec2(f.X(kSlotX[0] + w + 4.0f), f.Y(y + look::kRowPitch)),
                         kHitSlot + i * int(kp::kMaxKeys)});
      } else {
        for (size_t s = 0; s < kp::kMaxKeys; ++s) {
          const float sx = kSlotX[s];
          float w = kFace;
          if (s < keys.count) {
            w = KeyCap(draw, f, sx, cap_top, keys.keys[s], greyed ? 0.45f : 1.0f);
          } else if (!greyed) {
            EmptySlot(draw, f, sx, cap_top, lit);
          }
          if (lit && s == slot_) SlotFrame(draw, f, sx, cap_top, w);
          if (!greyed && s <= std::min<size_t>(keys.count, kp::kMaxKeys - 1)) {
            hits_.push_back({ImVec2(f.X(sx - 4.0f), f.Y(y)), ImVec2(f.X(sx + std::max(w, 80.0f)), f.Y(y + look::kRowPitch)),
                             kHitSlot + i * int(kp::kMaxKeys) + int(s)});
          }
        }
      }
      const char* note = greyed ? "MENUS" : editor_.Shared(r.group, r.action) ? "SHARED" : nullptr;
      if (note) {
        art_.Text(draw, look::Face::kNote, note, f.X(kNoteRight), f.Y(y + look::kNoteCapDown),
                  lit ? look::kNoteLit : look::kNoteGrey, 1.0f);
      }
    }
    const float bottom = top + look::kRowPitch * float(kVisible);
    look::ListLine(draw, f, kRight, top, bottom);
    if (int(rows_.size()) > kVisible) {
      const float span = bottom - top;
      const float t0 = top + span * float(first_) / float(rows_.size());
      const float t1 = t0 + span * float(kVisible) / float(rows_.size());
      draw->AddRectFilled(ImVec2(std::round(f.X(kRight) - 3.0f * f.s), std::round(f.Y(t0))),
                          ImVec2(std::round(f.X(kRight)), std::round(f.Y(t1))), kThumb);
    }
    const float thin = bottom + look::kRowsToThin;
    look::ThinRule(draw, f, kLeft, kRight, thin);
    // The note at the left: a message for a moment, else the tab's.
    std::string note = note_;
    ImU32 note_colour = look::kWhite;
    if (note.empty()) {
      note_colour = kNoteText;
      if (tab_ == Group::kCameras) note = "The grey keys come from the MENUS tab.";
    }
    if (!note.empty()) art_.Text(draw, look::Face::kLabel, note, f.X(kLeft + 1.0f), f.Y(thin + look::kThinToLabel), note_colour);
    using B = pad_glyphs::Button;
    if (capture_view) {
      Bar(draw, f,
          {{std::nullopt, "ESC", "CANCEL", -1, kp::key::kEscape},
           {std::nullopt, "ESC", "HOLD TO USE ESC", -1, kp::key::kEscape}},
          kRight, thin);
    } else if (modal_ == Modal::kNone) {
      Bar(draw, f,
          {{B::kA, "", "CHANGE", kHitCommand + int(Command::kChange)},
           {B::kX, "", "CLEAR", kHitCommand + int(Command::kClear)},
           {B::kY, "", "RESET", kHitCommand + int(Command::kReset)},
           {B::kStart, "", "SAVE", kHitCommand + int(Command::kSave)},
           {B::kB, "", "BACK", kHitCommand + int(Command::kBack)}},
          kRight, thin);
    } else {
      Bar(draw, f,
          {{B::kA, "", "CHANGE"}, {B::kX, "", "CLEAR"}, {B::kY, "", "RESET"}, {B::kStart, "", "SAVE"},
           {B::kB, "", "BACK"}},
          kRight, thin);
    }
    if (modal_ != Modal::kNone) {
      hits_.clear();  // only the pop-up's places
      DrawModal(draw, f, display);
    }
    art_.Capture(draw, display);
    ImGui::End();
  }

  void DrawTabs(ImDrawList* draw, const look::Frame& f, float title) {
    using B = pad_glyphs::Button;
    const float base = title + look::CapOf(look::Face::kTitle);
    const float ball = 18.0f * f.s;
    float x = f.X(kRight - 2.0f);
    const float ball_top = f.Y(base - kTabCap * 0.5f) - ball * 0.5f;
    const float rb = art_.BallWidth(B::kRB, ball);
    art_.Ball(draw, B::kRB, x - rb, ball_top, ball);
    x -= rb + 14.0f * f.s;
    for (int t = 2; t >= 0; --t) {
      const bool lit = t == TabIndex();
      const char* name = TabName(kTabs[t]);
      const float w = art_.WidthAt(game_font::Face::kD, kTabCap, name);
      art_.TextAt(draw, game_font::Face::kD, kTabCap, name, x, f.Y(base - kTabCap), lit ? look::kWhite : kTabGrey, 1.0f);
      if (lit) {
        draw->AddRectFilled(ImVec2(std::round(x - w), std::round(f.Y(base + 6.0f))),
                            ImVec2(std::round(x), std::round(f.Y(base + 8.0f))), kRed);
      }
      hits_.push_back({ImVec2(x - w - 6.0f * f.s, f.Y(base - kTabCap - 6.0f)), ImVec2(x + 6.0f * f.s, f.Y(base + 10.0f)),
                       kHitTab + t});
      x -= w + 22.0f * f.s;
    }
    x += 22.0f * f.s - 14.0f * f.s;
    const float lb = art_.BallWidth(B::kLB, ball);
    art_.Ball(draw, B::kLB, x - lb, ball_top, ball);
  }

  // The small pop-ups over the screen (QUIT GAME?'s look): title, rule, message, rows, light rule, bar.
  void DrawModal(ImDrawList* draw, const look::Frame& f, const ImVec2& display) {
    using B = pad_glyphs::Button;
    std::string title, message;
    std::vector<std::string> items;
    std::vector<BarItem> bar = {{B::kA, "", "SELECT", kHitCommand + int(Command::kChange)},
                                {B::kB, "", "BACK", kHitCommand + int(Command::kBack)}};
    const std::string action = Label(Row().group, Row().action);
    const std::string key = kp::CapLabel(pending_key_);
    switch (modal_) {
      case Modal::kClash: {
        title = "KEY IN USE";
        std::vector<std::string> names, lose;
        for (size_t h : holders_) {
          names.push_back(Label(Row().group, h));
          if (editor_.Keys(Row().group, h).count == 1) lose.push_back(Label(Row().group, h));
        }
        message = key + " is " + Join(names) + ". Use " + key + " for " + action + " instead?";
        if (!lose.empty()) message += " " + Join(lose) + " will have no key.";
        bar = {{B::kA, "", "REPLACE", kHitCommand + int(Command::kChange)},
               {B::kB, "", "CANCEL", kHitCommand + int(Command::kCancel)}};
        break;
      }
      case Modal::kLastKey: {
        title = "KEY IN USE";
        const std::string holder = Label(Row().group, holders_.empty() ? 0 : holders_.front());
        message = key + " is " + holder + "'s only key, and " + holder + " always needs one. Give " + holder +
                  " another key first.";
        bar = {{B::kB, "", "BACK", kHitCommand + int(Command::kBack)}};
        break;
      }
      case Modal::kLeave: {
        const std::string name = Label(Group::kRace, unbound_);
        title = name + " HAS NO KEY";
        message = "Without a key for " + name + " you can't " + VerbOf(unbound_) + " with the keyboard.";
        items = {"SET A KEY FOR " + name, "SAVE AND LEAVE ANYWAY", "DISCARD CHANGES"};
        break;
      }
      case Modal::kUnsaved:
        title = "UNSAVED CHANGES";
        message = "Save the new keys before leaving?";
        items = {"SAVE AND LEAVE", "DISCARD CHANGES"};
        break;
      case Modal::kReset:
        title = "RESET";
        message = std::string("Back to the keys of the ") + LayoutName(editor_.layout()) + " layout.";
        items = {"RESET " + action, std::string("RESET THE ") + TabName(tab_) + " TAB", "RESET ALL TABS"};
        break;
      default:
        return;
    }
    const std::vector<std::string> lines = Wrap(f, message, kPopRight - kPopLeft - 4.0f);
    const int n = int(items.size());
    const float height = look::kTitleToRule + 30.0f + float(lines.size()) * 22.0f +
                         (n ? 14.0f + look::kRowPitch * float(n) : 0.0f) + 26.0f + 9.5f + look::kBall;
    const float top = std::round(360.0f - height * 0.5f);
    draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, kPopDim);
    draw->AddRectFilled(ImVec2(std::round(f.X(kPopLeft - 30.0f)), std::round(f.Y(top - 30.0f))),
                        ImVec2(std::round(f.X(kPopRight + 30.0f)), std::round(f.Y(top + height + 26.0f))), kPopBand);
    art_.Text(draw, look::Face::kTitle, title, f.X(kPopLeft + look::kTitleIn), f.Y(top), look::kWhite);
    const float rule = top + look::kTitleToRule;
    look::TitleRule(draw, f, kPopLeft, kPopRight, rule);
    float y = rule + 30.0f;
    for (const std::string& line : lines) {
      art_.Text(draw, look::Face::kMessage, line, f.X(kPopLeft + 1.0f), f.Y(y), IM_COL32(226, 226, 226, 255));
      y += 22.0f;
    }
    if (n) {
      y += 14.0f - 11.0f;
      for (int i = 0; i < n; ++i) {
        const bool lit = i == modal_cursor_;
        if (lit) look::RowBar(draw, f, kPopLeft, kPopRight - look::kRowBarInset, y);
        art_.Text(draw, look::Face::kRow, items[size_t(i)], f.X(kPopLeft + look::kRowTextIn), f.Y(y + look::kRowCapDown),
                  lit ? look::kWhite : look::kRowGrey);
        hits_.push_back({ImVec2(f.X(kPopLeft), f.Y(y)), ImVec2(f.X(kPopRight - look::kRowBarInset), f.Y(y + look::kRowPitch)),
                         kHitItem + i});
        y += look::kRowPitch;
      }
      look::ListLine(draw, f, kPopRight, y - look::kRowPitch * float(n), y);
    }
    const float thin = y + 26.0f - (n ? 0.0f : 11.0f);
    look::ThinRule(draw, f, kPopLeft, kPopRight, thin);
    Bar(draw, f, bar, kPopRight, thin);
  }

  // ---- The test aid (fm4_debug_keybind_shots) ---------------------------------------------------

  // Sets the next state and takes its screenshot once it has been drawn; false when done.
  bool StepTest(double now) {
    constexpr double kSettle = 0.8, kAfterShot = 1.4;
    if (test_step_ >= 0 && !test_shot_ && now - test_at_ >= kSettle) {
      fm4::gpu::RequestScreenshot();
      test_shot_ = true;
      REXLOG_INFO("[key bindings] test: screenshot of state {} ({})", test_step_ + 1, test_name_);
    }
    if (test_step_ >= 0 && (!test_shot_ || now - test_at_ < kSettle + kAfterShot)) return true;
    ++test_step_;
    test_shot_ = false;
    test_at_ = now;
    test_capture_ = false;
    test_esc_ = 0.0f;
    modal_ = Modal::kNone;
    note_.clear();
    const size_t gas = size_t(kp::FindAction(Group::kRace, "accelerate"));
    const size_t brake = size_t(kp::FindAction(Group::kRace, "brake"));
    const size_t handbrake = size_t(kp::FindAction(Group::kRace, "handbrake"));
    auto focus = [&](Group tab, size_t action, size_t slot) {
      SetTab(tab);
      for (int r = 0; r < int(rows_.size()); ++r) {
        if (rows_[size_t(r)].kind == TabRow::Kind::kAction && rows_[size_t(r)].action == action) cursor_ = r;
      }
      slot_ = std::min(slot, MaxSlot());
      KeepInView();
    };
    auto fresh = [&] { editor_ = kp::BindingsEditor(kp::BindingSet::Defaults(), editor_.layout()); };
    switch (test_step_) {
      case 0:
        test_name_ = "MENUS tab";
        fresh();
        focus(Group::kMenus, size_t(kp::FindAction(Group::kMenus, "b")), 2);
        break;
      case 1:
        test_name_ = "RACE tab, GAS and BRAKE with a second key";
        editor_.Take(Group::kRace, gas, 1, 0x26);
        editor_.Take(Group::kRace, brake, 1, 0x28);
        focus(Group::kRace, handbrake, 1);
        break;
      case 2:
        test_name_ = "CAMERAS tab";
        fresh();
        focus(Group::kCameras, size_t(kp::FindAction(Group::kCameras, "zoom_in")), 0);
        break;
      case 3:
        test_name_ = "PRESS A KEY";
        focus(Group::kRace, handbrake, 0);
        test_capture_ = true;
        break;
      case 4:
        test_name_ = "KEY IN USE";
        focus(Group::kRace, handbrake, 0);
        pending_key_ = 'W';
        holders_ = {gas};
        modal_ = Modal::kClash;
        break;
      case 5:
        test_name_ = "UNBOUND";
        focus(Group::kRace, handbrake, 0);
        editor_.Take(Group::kRace, handbrake, 0, 'W');
        break;
      case 6:
        test_name_ = "the leave warning";
        unbound_ = gas;
        modal_ = Modal::kLeave;
        modal_cursor_ = 0;
        break;
      case 7:
        test_name_ = "Esc held";
        fresh();
        focus(Group::kRace, size_t(kp::FindAction(Group::kRace, "pause")), 0);
        test_capture_ = true;
        test_esc_ = 0.62f;
        break;
      case 8:
        test_name_ = "RESET";
        focus(Group::kRace, handbrake, 0);
        modal_ = Modal::kReset;
        modal_cursor_ = 0;
        break;
      case 9:
        test_name_ = "UNSAVED CHANGES";
        editor_.Take(Group::kRace, gas, 1, 0x26);
        modal_ = Modal::kUnsaved;
        modal_cursor_ = 0;
        break;
      case 10:
        test_name_ = "a reserved key refused";
        fresh();
        focus(Group::kRace, handbrake, 0);
        test_capture_ = true;
        Note("F5 can't be used. Press another key.", now + 1000.0);
        break;
      case 11:
        test_name_ = "the clear refused";
        focus(Group::kMenus, size_t(kp::FindAction(Group::kMenus, "dpad_up")), 0);
        Note("D-PAD UP always needs a key.", now + 1000.0);
        break;
      case 12: {
        // The mouse's side buttons and wheel on the RACE tab, three wide keys on one row.
        test_name_ = "the side buttons and the wheel";
        fresh();
        editor_.Take(Group::kRace, handbrake, 0, kp::key::kMouseBack);
        editor_.Take(Group::kRace, size_t(kp::FindAction(Group::kRace, "shift_up")), 0, kp::key::kWheelDown);
        const size_t camera = size_t(kp::FindAction(Group::kRace, "camera"));
        editor_.Take(Group::kRace, camera, 0, kp::key::kWheelUp);
        editor_.Take(Group::kRace, camera, 1, kp::key::kMouseForward);
        editor_.Take(Group::kRace, camera, 2, kp::key::kTab);
        focus(Group::kRace, camera, 2);
        break;
      }
      case 13:
        // GitHub issue 81: the race's mouse camera, the RACE tab's last row (the right mouse button).
        test_name_ = "MOUSE CAMERA (HOLD)";
        fresh();
        focus(Group::kRace, kp::kRaceMouseCamera, 0);
        break;
      default:
        REXLOG_INFO("[key bindings] test: done");
        return false;
    }
    REXLOG_INFO("[key bindings] test: state {}: {}", test_step_ + 1, test_name_);
    return true;
  }

  struct IconArt {
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    std::shared_ptr<const game_ui_art::Image> image;
  };

  kp::BindingsEditor editor_;
  look::Art art_;
  rex::ui::ImGuiDrawer* drawer_;
  std::map<int, IconArt> icons_;
  std::map<int, CapPicture> caps_;  // by key, | 0x100 for a wide key
  std::vector<std::unique_ptr<rex::ui::ImmediateTexture>> retired_caps_;
  bool test_ = false;
  Group tab_ = Group::kRace;
  std::vector<TabRow> rows_;
  int cursor_ = 0, first_ = 0;
  size_t slot_ = 0;
  bool capturing_ = false;
  double capture_started_ = 0.0;
  double wheel_quiet_until_ = 0.0;  // the wheel scrolls the list again from then (after a "press a key")
  Modal modal_ = Modal::kNone;
  int modal_cursor_ = 0;
  uint8_t pending_key_ = 0;
  std::vector<size_t> holders_;
  size_t unbound_ = 0;
  std::string note_;
  double note_until_ = 0.0;
  std::vector<Hit> hits_;
  PadReader pad_;
  Repeat repeat_up_, repeat_down_, repeat_left_, repeat_right_;
  bool first_frame_ = true;
  bool closing_ = false;
  // The test aid's state.
  int test_step_ = -1;
  bool test_shot_ = false;
  double test_at_ = 0.0;
  bool test_capture_ = false;
  float test_esc_ = 0.0f;
  std::string test_name_;
};

// The game's pad blocked from here, before the UI thread makes the screen; the screen's OnClose unblocks it (or this,
// when the screen is never made).
void OpenOnUiThread(bool test) {
  host_input::BlockGuest();
  const bool queued = g_context->CallInUIThread([test] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      host_input::UnblockGuest();
      g_showing = false;
      return;
    }
    new KeyBindings(drawer, test);  // deletes itself when closed
    REXLOG_INFO("[key bindings] open{}", test ? " (test aid)" : "");
  });
  if (!queued) {
    host_input::UnblockGuest();
    g_showing = false;
  }
}

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Open() {
  if (!g_context || g_showing.exchange(true)) return;
  // The pictures read before the UI thread draws them (the pad's controls, the bar's buttons).
  for (pad_glyphs::Button b : {pad_glyphs::Button::kA, pad_glyphs::Button::kB, pad_glyphs::Button::kX,
                               pad_glyphs::Button::kY, pad_glyphs::Button::kStart, pad_glyphs::Button::kLB,
                               pad_glyphs::Button::kRB}) {
    pad_glyphs::PictureOf(b);
    pad_glyphs::XboxPictureOf(b);
  }
  OpenOnUiThread(false);
}

Backdrop BackdropNow() {
  Backdrop b;
  b.radius = kBlurReach;
  b.strength = g_showing.load() ? 1.0f : 0.0f;
  return b;
}

void BackdropShown(float strength) {
  g_backdrop_shown = strength;
  g_backdrop_shown_at = std::chrono::steady_clock::now().time_since_epoch().count();
}

void StartDebugTrigger() {
#if FM4EVER_DEV_TOOLS
  const int seconds = REXCVAR_GET(fm4_debug_keybind_shots);
  if (seconds <= 0) return;
  std::thread([seconds] {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    if (!g_context || g_showing.exchange(true)) return;
    REXLOG_INFO("[key bindings] test: opening the screen");
    OpenOnUiThread(true);
  }).detach();
#endif
}

}  // namespace fm4::keybind_dialog
