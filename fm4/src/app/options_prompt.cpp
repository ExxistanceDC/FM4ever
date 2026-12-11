// The mode select's OPTIONS prompt: the SELECT button and OPTIONS; see options_prompt.h.
//
// Placed from the game's own A icon: its quad as the renderer laid the frame out (renderer exec\wide_art.h
// PromptAnchor, the presented frame's 0-1 units), the presented frame fitted to the window as the presenter
// fits it (letterboxed by present_letterbox, else stretched); app\options_prompt_layout.h has the maths and the
// bar's measures. SELECT's picture is drawn as the game draws its icons - the whole picture in a quad the size
// of the A's - and the label in FM4's font B at capitals 8.91 units tall (popup_look's label face) in the bar's
// grey. FM4ever's version at the bar's left end in the same face, grey and line, so it slides with the bar.
#include "app/options_prompt.h"

#include <atomic>
#include <chrono>
#include <cmath>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/dev_tools.h"
#include "app/pad_glyphs.h"
#include "app/popup_look.h"
#include "app/options_prompt_layout.h"
#include "app/version_text.h"
#include "app/guide.h"
#include "exec/wide_art.h"
#include "game/mode_select_options.h"

REXCVAR_DECLARE(bool, present_letterbox);  // the SDK presenter's
FM4_DEV_CVAR_BOOL(fm4_debug_options_prompt_sync, false, "FM4",
                  "Test aid: log, as the mode select's bar moves, which frame the OPTIONS prompt "
                  "follows (the one shown) and how many newer frames are on their way to the window");

namespace fm4::options_prompt {
namespace {

namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};

constexpr ImU32 kLabelColour = IM_COL32(184, 184, 184, 255);  // the bar's labels' grey
constexpr const char* kLabel = "OPTIONS";                      // the choice

class Prompt final : public rex::ui::ImGuiDialog {
 public:
  explicit Prompt(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer), art_(drawer) {}

 protected:
  void OnClose() override {
    art_.Release();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    const ImVec2 display = io.DisplaySize;
    const bool offered = fm4::mode_select_options::Offered();
    Layout layout;
    bool long_key = false;
    renderer::exec::PromptAnchor found;
    uint64_t newer = 0;
    if (offered && renderer::exec::LastPromptAnchor(&found, &newer)) {
      const Anchor anchor{found.x0,       found.y0,       found.x1,     found.y1,
                          found.frame_aspect, found.long_key, found.left_a, found.left_b};
      layout = LayOut(anchor, display.x, display.y, REXCVAR_GET(present_letterbox));
      long_key = found.long_key;
      // fm4_debug_options_prompt_sync: while the bar moves, which frame the prompt follows.
      if (REXCVAR_GET(fm4_debug_options_prompt_sync) && found.y0 != sync_y_) {
        sync_y_ = found.y0;
        REXLOG_INFO("[mode select] prompt sync: the A icon at y {:.1f} of {:.0f}, {} newer frame(s) not shown yet",
                    found.y0 * display.y, display.y, newer);
      }
    }
    if (!offered) {
      if (gone_since_ < 0.0) gone_since_ = now;
      if (now - gone_since_ > 0.5) {
        Close();
        return;
      }
    } else {
      gone_since_ = -1.0;
    }
    // A window of its own that takes no input (the game keeps the keyboard and the pad), for F12's copy of it.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##fm4_options_prompt", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // Under the in-game guide it fades out with the game behind.
    const float behind = fm4::guide::BehindVisibility();
    const int first_vertex = draw->VtxBuffer.Size;
    if (layout.ok && behind > 0.0f) Render(draw, display, layout, long_key);
    fm4::guide::FadeBehind(draw, first_vertex);
    if (behind > 0.0f) art_.Capture(draw, display);
    ImGui::End();
  }

 private:
  void Render(ImDrawList* draw, const ImVec2& display, const Layout& l, bool long_key) {
    art_.BeginFrame(l.s);
    // From the A icon leftwards: the gap, OPTIONS, the gap, SELECT's picture in a quad as the A's.
    const float label_left = l.label_right - art_.Width(look::Face::kLabel, kLabel);
    art_.Text(draw, look::Face::kLabel, kLabel, l.label_right, l.label_cap_top, kLabelColour, 1.0f);
    const float picture_left = PictureLeft(l, label_left, ButtonAspect());
    art_.Picture(draw, pad_glyphs::Button::kBack, picture_left, l.picture_top, l.picture_height);
    // FM4ever's version at the bar's left end, on OPTIONS' line in its grey, clear of the prompt.
    const char* full = version_text::Full();
    const char* brief = version_text::Short();
    const VersionText which =
        ChooseVersion(l, art_.Width(look::Face::kLabel, full), art_.Width(look::Face::kLabel, brief), picture_left);
    const char* version = which == VersionText::kFull ? full : which == VersionText::kShort ? brief : nullptr;
    if (version) art_.Text(draw, look::Face::kLabel, version, l.version_left, l.label_cap_top, kLabelColour, 0.0f);
    // The bar's place once it has come to rest, for the log (each time it settles somewhere new).
    if (std::abs(l.label_right - last_x_) > 0.5f || std::abs(l.picture_top - last_y_) > 0.5f) {
      last_x_ = l.label_right;
      last_y_ = l.picture_top;
      still_ = 0;
    } else if (++still_ == 30) {
      REXLOG_INFO("[mode select] OPTIONS prompt shown: OPTIONS ends at {:.1f}, SELECT's picture from y {:.1f} "
                  "({:.1f} tall{}; window {:.0f}x{:.0f}); the version from x {:.1f} ({})",
                  l.label_right, l.picture_top, l.picture_height, long_key ? ", beside the keyboard's long key" : "",
                  display.x, display.y, l.version_left,
                  which == VersionText::kFull ? "full" : which == VersionText::kShort ? "short" : "none: no room");
    }
  }

  // SELECT's picture's shape in the style in use (width / height).
  static float ButtonAspect() {
    const pad_glyphs::Picture* p = pad_glyphs::PictureOf(pad_glyphs::Button::kBack);
    return p && p->height ? float(p->width) / float(p->height) : 1.0f;
  }

  look::Art art_;
  double gone_since_ = -1.0;
  float last_x_ = -1.0f, last_y_ = -1.0f;
  float sync_y_ = -1.0f;
  int still_ = 0;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Show() {
  if (!g_context || g_showing.exchange(true)) return;
  pad_glyphs::PictureOf(pad_glyphs::Button::kBack);  // read once, before the prompt needs it
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Prompt(drawer);  // deletes itself when closed
  });
  if (!queued) g_showing = false;
}

}  // namespace fm4::options_prompt
