// "QUIT GAME?"; see quit_dialog.h.
//
// The look is the game's own popup, as
// its BUY CAR? draws it - measured on a 2560x1440 capture of it,
// here in the game's 1280x720 frame (16:9, as large as the window holds, centred): no box, the
// whole window dimmed, and a column 670 wide at x 305 holding the title (capitals from y 248.5), the
// two-tone rule at y 293, the message (capitals from y 361.5), the light rule at y 443 and the button bar
// right-aligned to x 974 (the buttons' pictures in the controller style in use, pad_glyphs). Drawn with
// app\popup_look.h: the game's own fonts as
// fitted to BUY CAR? - the title in font D, the message and the labels in font B.
#include "app/quit_dialog.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>  // GDI: the title in Bahnschrift Bold Condensed
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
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

#include "app/benchmark_results.h"
#if !defined(_WIN32)
#include "app/cpu_text.h"
#include "app/game_font.h"
#endif
#include "app/game_panel.h"
#include "app/game_ui_art.h"
#include "app/host_input.h"
#include "app/pad_glyphs.h"
#include "app/pad_style.h"
#include "app/popup_look.h"
#include "app/guide.h"
#include "game/aspect.h"
#include "game/quit_game.h"
#include "game/ui_sound.h"
#include "gpu/wide_art.h"

namespace fm4::movies {
bool Playing();  // game\movie_skip.cpp
}

FM4_DEV_CVAR_INT32(fm4_debug_quit_saving_seconds, 0, "FM4",
                   "Test aid: after YES the quit's confirm shows its saving state this many "
                   "seconds more before the game closes, to see it (0 = off)");
FM4_DEV_CVAR_INT32(fm4_debug_quit_dialog, 0, "FM4",
                   "Test aid (development build): opens QUIT GAME? this many seconds after the start, over "
                   "whatever screen shows, e.g. for a screenshot of it (0 = off)");

namespace fm4::quit_dialog {
namespace {

using namespace fm4::panel;
using Clock = std::chrono::steady_clock;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};
std::atomic<int64_t> g_closed_at{0};  // Clock ticks

// After it closes the confirm counts as up this long: the press that answered it is not a new one.
constexpr auto kAfterClose = std::chrono::milliseconds(600);

constexpr const char* kTitleLog = "QUIT GAME?";
constexpr const char* kBody = "Do you want to quit Forza Motorsport 4ever?";
constexpr const char* kWaitText = "Saving... Forza Motorsport 4ever closes as soon as the save is done.";

// The layout in the game's 720-tall frame (see the header comment; the rest is app\popup_look.h's).
constexpr float kColumnLeft = 305.0f, kColumnRight = 975.0f;
constexpr float kTitleX = 306.3f, kTitleCapTop = 248.5f;  // the title's ink from x, its capitals from y
constexpr float kRuleTop = 293.0f;
constexpr float kBodyX = 306.5f, kBodyCapTop = 361.5f;
constexpr float kThinRuleTop = 443.0f;
constexpr float kPromptsRight = 974.0f;


// The title in the game's face. FM4's titles are Swiss 721 Bold Condensed, in a vector format of
// the game's own that ImGui cannot read; the nearest a PC has is Windows' Bahnschrift Bold
// Condensed (the GDI family "Bahnschrift Condensed", bold - a named instance of the variable font,
// which ImGui's font loader cannot pick), drawn here with GDI into a picture: white, its capitals
// `cap` pixels tall. Without Bahnschrift (Windows before 10 1709), Arial Bold. (TitleArt: quit_dialog.h.)
}  // namespace
#if defined(_WIN32)
bool RenderTitle(const wchar_t* text, float cap, TitleArt* out) {
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) return false;
  const wchar_t* face = L"Bahnschrift Condensed";
  auto make = [&face](int em) {
    return CreateFontW(-em, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                       face);
  };
  // The capitals' share of the em: the H's ink height at a 1000-pixel em. (Not the outline metrics'
  // otmsCapEmHeight over otmEMSquare: GDI gives the first in the selected size's pixels - and for
  // Bahnschrift not even its 0.71 - so that ratio drew the title about three times too large.)
  constexpr int kProbeEm = 1000;
  float cap_ratio = 0.71f;
  for (int attempt = 0; attempt < 2; ++attempt) {
    HFONT probe = make(kProbeEm);
    HGDIOBJ old = SelectObject(dc, probe);
    wchar_t got[LF_FACESIZE] = {};
    GetTextFaceW(dc, LF_FACESIZE, got);
    GLYPHMETRICS gm{};
    const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    const bool metrics = GetGlyphOutlineW(dc, L'H', GGO_METRICS, &gm, 0, nullptr, &identity) != GDI_ERROR;
    SelectObject(dc, old);
    DeleteObject(probe);
    if (_wcsicmp(got, face) != 0 && attempt == 0) {
      REXLOG_WARN("[quit] no Bahnschrift Condensed on this PC: the title in Arial Bold");
      face = L"Arial";
      continue;
    }
    if (metrics && gm.gmBlackBoxY > 0) cap_ratio = float(gm.gmBlackBoxY) / float(kProbeEm);
    break;
  }
  const int em = std::max(4, int(std::lround(cap / cap_ratio)));
  HFONT font = make(em);
  HGDIOBJ old_font = SelectObject(dc, font);
  {
    GLYPHMETRICS gm{};
    const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    GetGlyphOutlineW(dc, L'H', GGO_METRICS, &gm, 0, nullptr, &identity);
    out->cap = int(gm.gmBlackBoxY);
    out->em = em;
  }
  TEXTMETRICW tm{};
  GetTextMetricsW(dc, &tm);
  SIZE extent{};
  const int length = int(std::wcslen(text));
  GetTextExtentPoint32W(dc, text, length, &extent);
  const int pad = 4;
  const int width = extent.cx + tm.tmOverhang + pad * 2, height = tm.tmAscent + tm.tmDescent + pad * 2;
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height;  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bitmap = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  bool ok = false;
  if (bitmap && bits) {
    HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
    std::memset(bits, 0, size_t(width) * height * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    SetTextAlign(dc, TA_BASELINE | TA_LEFT);
    TextOutW(dc, pad, pad + tm.tmAscent, text, length);
    GdiFlush();
    out->image.width = uint32_t(width);
    out->image.height = uint32_t(height);
    out->image.rgba.assign(size_t(width) * height * 4, 255);
    const uint8_t* src = static_cast<const uint8_t*>(bits);
    for (size_t i = 0; i < size_t(width) * height; ++i) {
      // Grey-scale antialiasing: the coverage is any channel.
      out->image.rgba[i * 4 + 3] = std::max({src[i * 4], src[i * 4 + 1], src[i * 4 + 2]});
    }
    out->baseline = pad + tm.tmAscent;
    out->left = pad;
    SelectObject(dc, old_bitmap);
    ok = true;
  }
  if (bitmap) DeleteObject(bitmap);
  SelectObject(dc, old_font);
  DeleteObject(font);
  DeleteDC(dc);
  return ok;
}
#else
// The Linux build (no GDI): the title in FM4's own bold condensed face (game_font A, read from the player's game
// files), else in Liberation Sans Bold from the fonts beside FM4ever (cpu_text): white, its capitals `cap` pixels
// tall.
bool RenderTitle(const wchar_t* text, float cap, TitleArt* out) {
  std::u16string title;
  for (const wchar_t* c = text; *c; ++c) title.push_back(char16_t(*c));  // ASCII
  const game_font::Font* game = game_font::Get(game_font::Face::kA);
  const cpu_text::Font* open = game ? nullptr : cpu_text::Get(cpu_text::Face::kBold);
  if (!game && !open) return false;
  const float cap_em = game ? game_font::CapHeight(game) : cpu_text::CapHeight(open);
  const float em = cap / cap_em;
  const float advance = (game ? game_font::Advance(game, title) : cpu_text::Advance(open, title)) * em;
  const float ascent = (game ? game_font::Ascent(game) : cpu_text::Ascent(open)) * em;
  const float descent = (game ? game_font::Descent(game) : cpu_text::Descent(open)) * em;
  const int pad = 4;
  const int width = int(std::ceil(advance)) + pad * 2 + 2;
  const int baseline = pad + int(std::ceil(ascent)) + 1;
  const int height = baseline + int(std::ceil(descent)) + 1 + pad;
  out->image.width = uint32_t(width);
  out->image.height = uint32_t(height);
  out->image.rgba.assign(size_t(width) * size_t(height) * 4, 255);
  for (size_t i = 0; i < size_t(width) * size_t(height); ++i) out->image.rgba[i * 4 + 3] = 0;
  if (game) {
    game_font::Draw(game, title, em, float(pad), float(baseline), &out->image);
  } else {
    cpu_text::Draw(open, title, em, float(pad), float(baseline), &out->image);
  }
  out->baseline = baseline;
  out->left = pad;
  out->cap = int(std::lround(cap));
  out->em = int(std::lround(em));
  return true;
}
#endif

namespace {

ImTextureRef Ref(const std::unique_ptr<rex::ui::ImmediateTexture>& texture) {
  return ImTextureRef(reinterpret_cast<ImTextureID>(texture.get()));
}

class Confirm final : public rex::ui::ImGuiDialog {
 public:
  Confirm(rex::ui::ImGuiDrawer* drawer, bool answer_yes)
      : ImGuiDialog(drawer), answer_yes_(answer_yes), art_(drawer) {
    host_input::BlockGuest();
  }

 protected:
  void OnClose() override {
    art_.Release();
    host_input::UnblockGuest();
    g_closed_at = Clock::now().time_since_epoch().count();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    using namespace rex::input;
    const double now = ImGui::GetTime();
    pad_.Update(now);
    // Enter and Esc as such only without the keyboard's pad (with it, A's and B's keys reach the pad).
    const bool keys = !first_frame_ && FixedKeys();
    const bool yes = answer_yes_ || pad_.Pressed(X_INPUT_GAMEPAD_A) ||
                     (keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                               ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)));
    const bool no = pad_.Pressed(X_INPUT_GAMEPAD_B) ||
                    (keys && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (!quitting_) {
      // FM4's menu sounds for NO / CANCEL and YES; not for a YES the dialog opened with.
      if (no) {
        REXLOG_INFO("[quit] {}", waiting_ ? "cancelled while the game was saving" : "no");
        fm4::ui_sound::Back();
        Close();
        return;
      }
      if (yes && !waiting_) {
        waiting_ = true;
        yes_at_ = now;
        if (!answer_yes_) fm4::ui_sound::Accept();
        REXLOG_INFO("[quit] yes");
      }
      // Never mid-save: the window closes once the game has finished writing its saves.
      if (waiting_) {
        const bool held = now - yes_at_ < double(REXCVAR_GET(fm4_debug_quit_saving_seconds));
        const bool saving = fm4::quit_game::Saving() || held;
        if (saving && !said_waiting_) {
          said_waiting_ = true;
          REXLOG_INFO("[quit] the game is saving: waiting for it");
        }
        if (!saving) {
          quitting_ = true;
          REXLOG_INFO("[quit] quitting");
          fm4::benchmark_results::RequestQuit();
        }
      }
    }
    Render(io.DisplaySize);
    first_frame_ = false;
  }

 private:
  void Render(const ImVec2& display) {
    namespace look = fm4::popup_look;
    const look::Frame f = look::Frame::Of(display);
    art_.BeginFrame(f.s);
    BeginScreen("##fm4_quit", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    look::Dim(draw, display);
    art_.Text(draw, look::Face::kTitle, kTitleLog, f.X(kTitleX), f.Y(kTitleCapTop), look::kWhite);
    look::TitleRule(draw, f, kColumnLeft, kColumnRight, kRuleTop);
    const bool wait_text = waiting_ && said_waiting_;
    art_.Text(draw, look::Face::kMessage, wait_text ? kWaitText : kBody, f.X(kBodyX), f.Y(kBodyCapTop),
              look::kWhite);
    look::ThinRule(draw, f, kColumnLeft, kColumnRight, kThinRuleTop);
    if (quitting_) {
      art_.Capture(draw, display);
      ImGui::End();
      return;
    }
    static constexpr look::Art::Prompt kYesNo[] = {{Pad::kA, "YES"}, {Pad::kB, "NO"}};
    static constexpr look::Art::Prompt kCancel[] = {{Pad::kB, "CANCEL"}};
    art_.Prompts(draw, waiting_ ? kCancel : kYesNo, waiting_ ? 1 : 2, f.X(kPromptsRight),
                 f.Y(kThinRuleTop + look::kThinToBall), f.Y(kThinRuleTop + look::kThinToLabel));
    art_.Capture(draw, display);
    ImGui::End();
  }

  PadReader pad_;
  const bool answer_yes_;
  bool first_frame_ = true;
  bool waiting_ = false;       // YES chosen: quits once the game is not saving
  bool said_waiting_ = false;  // it was saving then (the wait shows)
  bool quitting_ = false;      // the window is closing
  double yes_at_ = 0.0;
  fm4::popup_look::Art art_;
};

// ---------------------------------------------------------------------------------------------
// The title's B prompt. Measured on the title as the game draws it (9, 1920x1080,
// and 21:9, 3440x1440), in the game's 16:9 frame of 1280x720: the A picture's ball 21.5 across
// from x 104.7, y 587.5; the text "Press A to start the game." from x 138.7, its capitals 10.5
// tall from y 592.5, 191 wide, grey (142, 142, 142). The B row is the same, 47.3 lower (2.2
// balls). On a wide screen the title's left third moves as the renderer lays it out
// (renderer\exec\executor.cpp, TitleLeftShift: the logo and the A line keep their 16:9 place
// between the left edge and the 4, whose wide images end at the right edge), reproduced here.
// The game's line fades in over about 0.55 s, about 0.25 s after the title's input first runs
// (present images every 3 frames); the B row comes after it (kPromptFadeFrom, kPromptFade). The
// game's line has no fade-out: A takes it off in one frame, and the B row goes in the same
// frame (quit_game's TitleUp ends with the A).
constexpr float kPromptBallX = 104.7f, kPromptBallTop = 587.5f, kPromptBall = 21.5f;
constexpr float kPromptTextX = 138.7f, kPromptCapTop = 592.5f, kPromptCap = 10.5f;
constexpr float kPromptAWidth = 191.0f, kPromptRow = 47.3f;
constexpr ImU32 kPromptGrey = IM_COL32(142, 142, 142, 255);
// From 1.5 s, over 0.8 s.
constexpr double kPromptFadeFrom = 1.5, kPromptFade = 0.8;
// The title layout's constants (executor.cpp: kTitlePanelLeft, kTitleLogoCentre).
constexpr float kTitlePanelLeft = 631.0f, kTitleLogoCentre = 392.0f;

// executor.cpp's TitleLeftShift for a frame k times as wide as 16:9: how far the left third moves
// (16:9 units).
float TitleLeftShift(float k, float reach) {
  const float span = std::max((1280.0f - kTitlePanelLeft) * reach, 1280.0f - kTitlePanelLeft);
  const float edge = std::max(640.0f * k - span, -640.0f * k + kTitlePanelLeft);
  const float panel_shift = edge - (kTitlePanelLeft - 640.0f);
  const float left_edge = -640.0f * k;
  const float panel = kTitlePanelLeft - 640.0f + panel_shift;
  const float logo = left_edge + (panel - left_edge) * (kTitleLogoCentre / kTitlePanelLeft);
  return logo - (kTitleLogoCentre - 640.0f);
}

std::atomic<bool> g_prompt_showing{false};

class TitlePrompt final : public rex::ui::ImGuiDialog {
 public:
  explicit TitlePrompt(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnClose() override {
    b_texture_.reset();
    g_prompt_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    double up = 0.0;
    if (!fm4::quit_game::TitleUp(&up)) {
      // The title is gone (A started the game, or another screen): the prompt goes with it.
      if (gone_since_ < 0.0) gone_since_ = now;
      if (now - gone_since_ > 0.5) {
        REXLOG_INFO("[quit] title prompt gone");
        Close();
      }
      return;
    }
    gone_since_ = -1.0;
    // Hidden while the confirm shows (it is over the title) and while a movie plays (the attract
    // movie over the title).
    if (g_showing || fm4::movies::Playing()) return;
    // Under the in-game guide it fades out with the game behind.
    const float alpha =
        float(std::clamp((up - kPromptFadeFrom) / kPromptFade, 0.0, 1.0)) * fm4::guide::BehindVisibility();
    if (alpha <= 0.0f) return;
    const ImVec2 display = io.DisplaySize;
    // The presented frame: 16:9 times the title's factor, as large as the window holds, centred.
    const float reach = fm4::gpu::TitlePanelReach();
    const float k = reach > 0.0f ? std::max(1.0f, fm4::aspect::TitleFactor()) : 1.0f;
    const float frame_h = std::min(display.y, display.x / (16.0f / 9.0f * k));
    const float s = frame_h / 720.0f;
    const float shift = k > 1.0f ? TitleLeftShift(k, reach) : 0.0f;
    auto X = [&](float x) { return display.x * 0.5f + (x - 640.0f + shift) * s; };
    auto Y = [&](float y) { return display.y * 0.5f + (y - 360.0f) * s; };
    // The text's face (Arial, kFaceBody), sized so the A line's words would be its width.
    Font text = FaceAt(kFaceBody, kPromptCap * s / 0.641f / kFaceSize[kFaceBody]);
    fonts_.Update(text.size / kFaceSize[kFaceBody], now, first_frame_);
    const float a_width = Measure(text, "Press A to start the game.").x;
    if (a_width > 0.0f) text.size *= kPromptAWidth * s / a_width;
    const uint32_t generation = pad_style::Generation();
    if (first_frame_ || generation != generation_) {
      // B's picture in the controller style in use, again when it changes.
      generation_ = generation;
      b_texture_.reset();
      if (const pad_glyphs::Picture* b = pad_glyphs::PictureOf(pad_glyphs::Button::kB)) {
        b_texture_ = imgui_drawer()->CreateTexture(b->width, b->height, b->rgba);
        b_picture_ = *b;
      }
      if (first_frame_) {
        REXLOG_INFO("[quit] title prompt shown (factor {:.3f}, shift {:.1f}, scale {:.3f})", k, shift, s);
      }
    }
    first_frame_ = false;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const ImU32 white = IM_COL32(255, 255, 255, int(255.0f * alpha + 0.5f));
    const float ball = kPromptBall * s;
    const float ball_x = X(kPromptBallX), ball_top = Y(kPromptBallTop + kPromptRow);
    if (b_texture_) {
      const float size = ball / b_picture_.ball_size;
      const ImVec2 a(ball_x - b_picture_.ball_from * size, ball_top - b_picture_.ball_from * size);
      draw->AddImage(Ref(b_texture_), a,
                     ImVec2(a.x + size, a.y + size * float(b_picture_.height) / float(b_picture_.width)),
                     ImVec2(0, 0), ImVec2(1, 1), white);
    } else {
      pad_glyphs::Draw(draw, text.font, ImVec2(ball_x, ball_top + ball * 0.5f), ball, pad_glyphs::Button::kB);
    }
    const std::string words =
        std::string("Press ") + pad_glyphs::NameOf(pad_glyphs::Button::kB) + " to quit.";
    const ImU32 grey = (kPromptGrey & 0x00FFFFFFu) | (ImU32(255.0f * alpha + 0.5f) << IM_COL32_A_SHIFT);
    float top = (1.0f - 0.641f) * 0.75f;  // the capitals' top in the line, by Arial's metrics
    if (ImFontBaked* baked = text.font->GetFontBaked(text.size)) {
      if (const ImFontGlyph* h = baked->FindGlyph('H'); h && baked->Size > 0) top = h->Y0 / baked->Size;
    }
    Text(draw, text, ImVec2(X(kPromptTextX), Y(kPromptCapTop + kPromptRow) - top * text.size), grey,
         words);
  }

 private:
  FontFollower fonts_;
  std::unique_ptr<rex::ui::ImmediateTexture> b_texture_;
  pad_glyphs::Picture b_picture_;
  uint32_t generation_ = 0;  // pad_style::Generation() b_texture_ was made for
  bool first_frame_ = true;
  double gone_since_ = -1.0;
};

}  // namespace

void ShowTitlePrompt() {
  if (!g_context || g_prompt_showing.exchange(true)) return;
  pad_glyphs::PictureOf(pad_glyphs::Button::kB);  // read once, before the prompt needs it
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_prompt_showing = false;
      return;
    }
    new TitlePrompt(drawer);  // deletes itself when closed
  });
  if (!queued) g_prompt_showing = false;
}

void Initialize(rex::ui::WindowedAppContext* context) {
  g_context = context;
  if (const int seconds = REXCVAR_GET(fm4_debug_quit_dialog); seconds > 0) {
    std::thread([seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      REXLOG_INFO("[quit] test: opening the confirm");
      Open();
    }).detach();
  }
}

void Open(bool answer_yes) {
  if (!g_context || g_showing.exchange(true)) return;
  // The buttons' pictures, read once (on the caller's thread, before the dialog needs them).
  pad_glyphs::PictureOf(pad_glyphs::Button::kA);
  pad_glyphs::PictureOf(pad_glyphs::Button::kB);
  const bool queued = g_context->CallInUIThread([answer_yes] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Confirm(drawer, answer_yes);  // the dialog deletes itself when closed
    REXLOG_INFO("[quit] confirm open");
  });
  if (!queued) g_showing = false;
}

bool Active() {
  if (g_showing) return true;
  const auto since = Clock::now().time_since_epoch().count() - g_closed_at.load();
  return since < std::chrono::duration_cast<Clock::duration>(kAfterClose).count();
}

}  // namespace fm4::quit_dialog
