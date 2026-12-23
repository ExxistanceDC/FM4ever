// FM4ever's version in the title screen's bottom-right corner; see title_version.h.
#include "app/title_version.h"

#include <algorithm>
#include <atomic>

#include <imgui.h>

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/popup_look.h"
#include "app/quit_dialog.h"
#include "app/title_version_layout.h"
#include "app/version_text.h"
#include "app/guide.h"
#include "game/aspect.h"
#include "game/quit_game.h"
#include "gpu/wide_art.h"

namespace fm4::movies {
bool Playing();  // game\movie_skip.cpp
}

namespace fm4::title_version {
namespace {

namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};

constexpr ImU32 kGrey = IM_COL32(144, 144, 144, 255);  // the title's "Press A to start the game." (measured)
// quit_dialog's B row's fade (after the game's own A line): from 1.5 s on the title, over 0.8 s.
constexpr double kFadeFrom = 1.5, kFade = 0.8;

class Tag final : public rex::ui::ImGuiDialog {
 public:
  explicit Tag(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer), art_(drawer) {}

 protected:
  void OnClose() override {
    art_.Release();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    double up = 0.0;
    if (!fm4::quit_game::TitleUp(&up)) {
      if (gone_since_ < 0.0) gone_since_ = now;
      if (now - gone_since_ > 0.5) Close();
      return;
    }
    gone_since_ = -1.0;
    // Under the in-game guide it fades out with the game behind.
    const float alpha = float(std::clamp((up - kFadeFrom) / kFade, 0.0, 1.0)) * fm4::guide::BehindVisibility();
    if (alpha <= 0.0f || fm4::quit_dialog::Active() || fm4::movies::Playing()) return;
    const ImVec2 display = io.DisplaySize;
    // The title's factor once its car panels have wide art (quit_dialog's B row's rule).
    const float k = fm4::gpu::TitlePanelReach() > 0.0f ? fm4::aspect::TitleFactor() : 1.0f;
    Corner c = CornerOf(display.x, display.y, k, look::CapOf(look::Face::kLabel));
    if (!c.ok) {
      if (!logged_) {
        logged_ = true;
        REXLOG_INFO("[title] version not shown: the title below 16:9 (factor {:.3f}) has no dark corner", k);
      }
      return;
    }
    // A window of its own that takes no input, for F12's copy of it (as the mode select's OPTIONS prompt).
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##fm4_title_version", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    art_.BeginFrame(c.s);
    const ImU32 colour = (kGrey & 0x00FFFFFFu) | (ImU32(255.0f * alpha + 0.5f) << IM_COL32_A_SHIFT);
    // A longer version than the corner takes (a hotfix's fourth part) is drawn a little smaller, on the same baseline.
    constexpr game_font::Face kFace = game_font::Face::kB;  // look::Face::kLabel's
    const char* text = version_text::Short();
    const float full = look::CapOf(look::Face::kLabel);
    const float cap = FittedCap(full, art_.WidthAt(kFace, full, text) / c.s);
    if (cap < full) c = CornerOf(display.x, display.y, k, cap);
    art_.TextAt(draw, kFace, cap, text, c.right, c.cap_top, colour, 1.0f);
    art_.Capture(draw, display);
    ImGui::End();
    if (!logged_ && alpha >= 1.0f) {
      logged_ = true;
      REXLOG_INFO("[title] version shown: ends at x {:.1f}, capitals from y {:.1f} (factor {:.3f}, window {:.0f}x{:.0f})",
                  c.right, c.cap_top, k, display.x, display.y);
    }
  }

 private:
  look::Art art_;
  double gone_since_ = -1.0;
  bool logged_ = false;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Show() {
  if (!g_context || g_showing.exchange(true)) return;
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Tag(drawer);  // deletes itself when closed
  });
  if (!queued) g_showing = false;
}

}  // namespace fm4::title_version
