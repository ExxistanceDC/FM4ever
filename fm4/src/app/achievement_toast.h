// The achievement pop-up in the look of the Xbox 360 dashboard's toast, at the bottom
// centre of the screen, replacing the SDK's (ReXApp::CreateAchievementNotificationDialog). Its
// pictures and animation: achievement_toast_art.h.
#pragma once

#include <memory>

namespace rex::ui {
class AchievementNotificationDialog;
class ImGuiDrawer;
}  // namespace rex::ui

namespace fm4::achievement_toast {

// The dialog the SDK hands each achievement's notification to (any thread). Like the SDK's, it is in
// the ImGui drawer only while a toast shows, so the presenter's pacing is untouched otherwise.
std::unique_ptr<rex::ui::AchievementNotificationDialog> Create(rex::ui::ImGuiDrawer* drawer);

// Whether a toast is on screen or queued (any thread): another notice waits for it (app\update_notice.h).
bool Showing();

// Development builds: fm4_debug_achievement_toast's test toasts (once the module runs).
void StartDebugTrigger();

}  // namespace fm4::achievement_toast
