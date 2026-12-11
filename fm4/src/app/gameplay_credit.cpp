// GAMEPLAY's credit line; see gameplay_credit.h. Drawn as the mode select's OPTIONS prompt draws its label
// (app\options_prompt.cpp): FM4's label face (popup_look, the button bar's labels' size) in the bar's labels' grey,
// in a window of its own that takes no input.
#include "app/gameplay_credit.h"

#include <atomic>
#include <cmath>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/popup_look.h"
#include "app/guide.h"
#include "exec/wide_art.h"
#include "game/loop_rate.h"

REXCVAR_DECLARE(bool, present_letterbox);  // the SDK presenter's

namespace fm4::gameplay_credit {
namespace {

namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};          // the dialog exists
std::atomic<uint64_t> g_shown_iteration{0};  // the game loop's iteration count at the last Show (0 none)
std::atomic<bool> g_hidden{false};           // Hide since the last Show

constexpr ImU32 kGrey = IM_COL32(184, 184, 184, 255);  // the bar's labels' grey (options_prompt.cpp)

// Whether the page is up now: asked within kFramesKept game frames and not hidden since.
bool Wanted(uint64_t* frames_since) {
  const uint64_t shown = g_shown_iteration.load(std::memory_order_relaxed);
  const uint64_t since = fm4::game::GameLoopIterations() - shown;
  if (frames_since) *frames_since = since;
  return shown && !g_hidden.load(std::memory_order_relaxed) && since <= kFramesKept;
}

class Credit final : public rex::ui::ImGuiDialog {
 public:
  explicit Credit(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer), art_(drawer) {}

 protected:
  void OnClose() override {
    art_.Release();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    // Drawn only while the page is up; the dialog itself stays a moment longer (a page opened again soon reuses it).
    uint64_t since = 0;
    const bool wanted = Wanted(&since);
    if (!wanted) {
      if (gone_since_ < 0.0) {
        gone_since_ = now;
        REXLOG_INFO("[gameplay] credit line gone with the page ({}, {} game frame(s) after its last input)",
                    g_hidden.load(std::memory_order_relaxed) ? "its screen freed" : "no input since", since);
      }
      if (now - gone_since_ > 0.5) {
        Close();
        return;
      }
    } else {
      gone_since_ = -1.0;
    }
    const ImVec2 display = io.DisplaySize;
    Place place;
    renderer::exec::PromptAnchor found;
    if (wanted && renderer::exec::LastPromptAnchor(&found)) {
      const options_prompt::Anchor anchor{found.x0,           found.y0,       found.x1,     found.y1,
                                          found.frame_aspect, found.long_key, found.left_a, found.left_b};
      place = PlaceOf(anchor, found.table_left, found.table_right, display.x, display.y, REXCVAR_GET(present_letterbox));
      if (found.table_left > 0.0f && found.table_right > found.table_left &&
          (std::abs(found.table_left - logged_left_) > 0.001f || std::abs(found.table_right - logged_right_) > 0.001f)) {
        logged_left_ = found.table_left;
        logged_right_ = found.table_right;
        REXLOG_INFO("[gameplay] credit line centred between the table's edges at {:.4f} and {:.4f} of the frame "
                    "(window x {:.1f})", found.table_left, found.table_right, place.centre_x);
      }
    }
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##fm4_gameplay_credit", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // Under the in-game guide it fades out with the game behind.
    const float behind = fm4::guide::BehindVisibility();
    if (place.ok && behind > 0.0f) {
      art_.BeginFrame(place.s);
      const ImU32 grey = (kGrey & 0x00FFFFFFu) | (ImU32(float(kGrey >> IM_COL32_A_SHIFT) * behind + 0.5f)
                                                  << IM_COL32_A_SHIFT);
      art_.Text(draw, look::Face::kLabel, kText, place.centre_x, place.cap_top, grey, 0.5f);
      if (!logged_) {
        logged_ = true;
        REXLOG_INFO("[gameplay] credit line centred at x {:.1f}, capitals from y {:.1f} (window {:.0f}x{:.0f})",
                    place.centre_x, place.cap_top, display.x, display.y);
      }
    }
    if (behind > 0.0f) art_.Capture(draw, display);
    ImGui::End();
  }

 private:
  look::Art art_;
  double gone_since_ = -1.0;  // when the page went (-1 while it is up)
  bool logged_ = false;
  float logged_left_ = 0.0f, logged_right_ = 0.0f;  // the table's edges last logged
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Show() {
  // At least 1, so a Show before the loop's first count still counts as one.
  const uint64_t iteration = fm4::game::GameLoopIterations();
  g_shown_iteration.store(iteration ? iteration : 1, std::memory_order_relaxed);
  g_hidden.store(false, std::memory_order_relaxed);
  if (!g_context || g_showing.exchange(true)) return;
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Credit(drawer);  // deletes itself when closed
  });
  if (!queued) g_showing = false;
}

void Hide() { g_hidden.store(true, std::memory_order_relaxed); }

}  // namespace fm4::gameplay_credit
