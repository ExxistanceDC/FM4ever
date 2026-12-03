// The log's start-up summary: one block of plain lines, each starting "[fm4ever]", so a
// tester's log answers the usual questions at a glance - the build, the system, CPU and memory, the
// renderer running and its graphics card and driver, the display the window is on, the PC DISPLAY / PC
// GRAPHICS settings by their menu names, the install and its content, and overlays hooked into the
// game. Nothing in it names the player or their folders: no user or PC name, no path, no serial
// number (testers post logs publicly).
//
// Written as the log's other lines are: in the end-user build only with Options > DIAGNOSTIC LOG on
// FULL (logged again when the player turns it up to FULL during play). The Display line is logged
// again whenever it changes (another monitor, its mode, HDR, the window mode), checked every 2 seconds
// while the log takes it.
#pragma once

#include <filesystem>

namespace rex::system {
class IGraphicsSystem;
}
namespace rex::ui {
class Window;
class WindowedAppContext;
}  // namespace rex::ui

namespace fm4::startup_summary {

struct Context {
  rex::ui::WindowedAppContext* app_context = nullptr;
  rex::ui::Window* window = nullptr;
  rex::system::IGraphicsSystem* graphics = nullptr;
  std::filesystem::path game_data_root, update_data_root;
  // The profile-wide content store's packages (<user data>\0000000000000000\<title>\00000002).
  std::filesystem::path content_packages;
};

// UI thread, ReXApp::OnPostSetup once the renderer and the content are in place: logs the summary and
// starts the follow-ups described above.
void Start(const Context& context);

}  // namespace fm4::startup_summary
