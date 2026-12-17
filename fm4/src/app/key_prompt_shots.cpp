// Test aid: the keyboard's prompts for rebound keys, screenshot by screenshot (see
// key_prompt_shots.h).
#include "app/key_prompt_shots.h"

#include "app/dev_tools.h"

#if FM4EVER_DEV_TOOLS
#include <chrono>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/drive_layout.h"
#include "app/game_panel.h"
#include "app/key_bindings.h"
#include "app/key_caps.h"
#include "app/key_prompt_art.h"
#include "app/key_prompts.h"
#include "app/popup_look.h"
#include "gpu/screenshot.h"
#endif

FM4_DEV_CVAR_INT32(fm4_debug_prompt_shots, 0, "FM4",
                   "Test aid (development build): this many seconds after the start, compose the "
                   "keyboard's prompts for a list of rebound keys and controller layouts in turn (nothing saved) and "
                   "take a screenshot of each, with a sheet of every prompt picture; 0 = off");

namespace fm4::key_prompt_shots {

#if FM4EVER_DEV_TOOLS
namespace {

namespace kp = fm4::keyboard_pad;
namespace pr = fm4::key_prompts;
namespace look = fm4::popup_look;

struct Case {
  const char* name;
  const char* menu;
  const char* race;
  int layout;  // CONTROLLER layout (1-13 as the page numbers them), 0: the profile's
};
constexpr Case kCases[] = {
    {"the default keys", "", "", 0},
    {"A on Space, B on Shift", "a=Space;b=Shift", "", 0},
    {"the left stick on I J K L", "ls_up=I;ls_left=J;ls_down=K;ls_right=L", "", 0},
    {"the left stick on the arrows (the D-pad on T F G H)",
     "ls_up=Up;ls_left=Left;ls_down=Down;ls_right=Right;dpad_up=T;dpad_left=F;dpad_down=G;dpad_right=H", "", 0},
    {"the middle mouse button on X", "x=MMB", "", 0},
    {"a long key on a trigger: RT on Space (the menus), GAS on Space (a race)", "rt=Space", "accelerate=Space", 0},
    {"CONTROLLER layout 2 (A shift down, B handbrake, X shift up)", "", "", 2},
    {"CONTROLLER layout 13 (LT gas, RT brake)", "", "", 13},
    // The mouse's side buttons and wheel (A in the menus a wide WHEEL DOWN).
    {"side buttons, wheel: A on WheelDown, X on X2; a race's handbrake on X1, view on WheelUp",
     "a=WheelDown,Return;x=X2", "handbrake=X1;camera=WheelUp", 0},
};

// The driving binds of a CONTROLLER layout (table; 2 and 13 only).
kp::RaceLayout LayoutOf(int layout) {
  namespace d = kp::drive;
  namespace c = kp::control;
  const bool two = layout == 2;
  const std::vector<kp::DriveBind> binds = {
      {two ? d::kShiftDown : d::kHandbrake, c::kA}, {two ? d::kHandbrake : d::kShiftUp, c::kB},
      {two ? d::kShiftUp : d::kShiftDown, c::kX},   {d::kRewind, c::kY},
      {two ? d::kClutch : d::kLookStraightBack, c::kLb}, {two ? d::kLookStraightBack : d::kClutch, c::kRb},
      {two ? d::kBrake : d::kGas, c::kLt},          {two ? d::kGas : d::kBrake, c::kRt},
      {d::kLookForward, c::kRightUp},               {d::kLookBack, c::kRightDown},
      {d::kLookLeft, c::kRightLeft},                {d::kLookRight, c::kRightRight},
      {d::kTelemetry, c::kDpadUp},                  {d::kTelemetry, c::kDpadDown},
      {d::kCamera, c::kBack},                       {d::kHeatDamage, c::kRightThumb},
      {d::kSteer, c::kLeftX}};
  return kp::BuildRaceLayout(binds);
}

class Sheet final : public rex::ui::ImGuiDialog {
 public:
  explicit Sheet(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer), art_(drawer), drawer_(drawer) {}

 protected:
  void OnClose() override {
    key_prompt_art::SetTestSources(nullptr, nullptr);
    art_.Release();
    pictures_.clear();
    REXLOG_INFO("[prompt shots] done");
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    if (!Step(now)) {
      Close();
      return;
    }
    Render(io.DisplaySize);
  }

 private:
  bool Step(double now) {
    constexpr double kSettle = 2.0, kAfterShot = 1.0;
    if (step_ >= 0 && !shot_ && now - at_ >= kSettle) {
      gpu::RequestScreenshot();
      shot_ = true;
      REXLOG_INFO("[prompt shots] screenshot {}: {}", step_ + 1, kCases[step_].name);
    }
    if (step_ >= 0 && (!shot_ || now - at_ < kSettle + kAfterShot)) return true;
    ++step_;
    shot_ = false;
    at_ = now;
    if (step_ >= int(std::size(kCases))) return false;
    const Case& c = kCases[step_];
    kp::Overrides o;
    kp::ParseOverrides(kp::Group::kMenus, c.menu, &o);
    kp::ParseOverrides(kp::Group::kRace, c.race, &o);
    bindings_ = std::make_unique<kp::BindingSet>(std::move(o));
    race_ = c.layout ? std::make_unique<kp::RaceLayout>(LayoutOf(c.layout)) : nullptr;
    key_prompt_art::SetTestSources(bindings_.get(), race_.get());
    MakePictures();
    REXLOG_INFO("[prompt shots] {}: {}", step_ + 1, c.name);
    return true;
  }

  void MakePictures() {
    for (auto& [key, p] : pictures_) art_.Forget(p.texture.get());
    old_.push_back(std::move(pictures_));
    pictures_.clear();
    for (size_t set = 0; set < pr::kSetCount; ++set) {
      for (size_t p = 0; p < pr::kPictureCount; ++p) {
        key_caps::Image image;
        if (!key_prompt_art::Picture(pr::Set(set), pr::Picture(p), &image)) continue;
        auto shared = std::make_shared<game_ui_art::Image>(std::move(image));
        Pic pic;
        pic.texture = drawer_->CreateTexture(shared->width, shared->height, shared->rgba.data());
        pic.image = shared;
        if (pic.texture) art_.Keep(pic.texture.get(), shared);
        pictures_[int(set * 64 + p)] = std::move(pic);
      }
    }
  }

  void Render(const ImVec2& display) {
    const look::Frame f = look::Frame::Of(display);
    art_.BeginFrame(f.s);
    panel::BeginScreen("##fm4_prompt_shots", display, false);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // The sheet over the frame's top 470 units; the game's own bar (the bottom) left free.
    draw->AddRectFilled(ImVec2(std::round(f.X(20.0f)), std::round(f.Y(20.0f))),
                        ImVec2(std::round(f.X(1260.0f)), std::round(f.Y(495.0f))), IM_COL32(8, 8, 8, 235));
    if (step_ >= 0 && step_ < int(std::size(kCases))) {
      art_.Text(draw, look::Face::kRow, std::to_string(step_ + 1) + ". " + kCases[step_].name, f.X(36.0f), f.Y(34.0f),
                look::kWhite);
    }
    static constexpr const char* kSets[] = {"MENUS", "RACE (NUMPAD)", "RACE (NO NUMPAD)", "FREE CAMERA"};
    constexpr float kScale = 0.30f;  // units per picture pixel (a square 38.4, about the bars' size at 720p)
    for (size_t set = 0; set < pr::kSetCount; ++set) {
      const float top = 70.0f + float(set) * 104.0f;
      art_.Text(draw, look::Face::kLabel, kSets[set], f.X(36.0f), f.Y(top + 2.0f), look::kLabelGrey);
      float x = 36.0f, row = top + 20.0f;
      for (size_t p = 0; p < pr::kPictureCount; ++p) {
        const auto it = pictures_.find(int(set * 64 + p));
        if (it == pictures_.end() || !it->second.texture) continue;
        const game_ui_art::Image& im = *it->second.image;
        const float w = float(im.width) * kScale, h = float(im.height) * kScale;
        if (x + w > 1244.0f) {
          x = 36.0f;
          row += 42.0f;
        }
        const float y = row + (38.4f - h) * 0.5f;
        draw->AddRectFilled(ImVec2(f.X(x), f.Y(y)), ImVec2(f.X(x + w), f.Y(y + h)), IM_COL32(40, 40, 40, 255));
        draw->AddImage(ImTextureRef(reinterpret_cast<ImTextureID>(it->second.texture.get())), ImVec2(f.X(x), f.Y(y)),
                       ImVec2(f.X(x + w), f.Y(y + h)));
        x += w + 4.0f;
      }
    }
    art_.Capture(draw, display);
    ImGui::End();
  }

  struct Pic {
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    std::shared_ptr<const game_ui_art::Image> image;
  };
  look::Art art_;
  rex::ui::ImGuiDrawer* drawer_;
  std::map<int, Pic> pictures_;
  std::list<std::map<int, Pic>> old_;  // the cases before (a frame in flight may still draw them)
  std::unique_ptr<kp::BindingSet> bindings_;
  std::unique_ptr<kp::RaceLayout> race_;
  int step_ = -1;
  bool shot_ = false;
  double at_ = 0.0;
};

}  // namespace
#endif

void Start(rex::ui::WindowedAppContext* context) {
#if FM4EVER_DEV_TOOLS
  const int seconds = REXCVAR_GET(fm4_debug_prompt_shots);
  if (seconds <= 0 || !context) return;
  std::thread([context, seconds] {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    REXLOG_INFO("[prompt shots] opening the sheet");
    context->CallInUIThread([] {
      if (auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer()) new Sheet(drawer);  // deletes itself
    });
  }).detach();
#else
  (void)context;
#endif
}

}  // namespace fm4::key_prompt_shots
