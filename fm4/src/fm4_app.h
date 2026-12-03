// fm4 - Forza Motorsport 4 static recompilation host application (FM4ever.exe; the app's name stays
// "fm4", which names fm4.toml, the logs and the default user folder).
#pragma once

#include <filesystem>

#include <rex/rex_app.h>

#include "app/bin_folder.h"

#if FM4_GAME_DLL
#include "app/game_code_cpu.h"
// The game code is fm4_game.dll (FM4_GAME_DLL): its image info comes from there
// (scripts\build\hook_slots.py).
#if defined(_WIN32)
extern "C" __declspec(dllimport) const rex::PPCImageInfo* fm4_game_GetImageInfo();
#else
extern "C" const rex::PPCImageInfo* fm4_game_GetImageInfo();  // fm4_game.so (the Linux build)
#endif
#else
// Defined in the generated generated/default/fm4_init.cpp.
extern const rex::PPCImageInfo PPCImageConfig;
#endif

class Fm4App : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& ctx) {
    // The DLL search to bin\ (done already when the game code's delay-load came first).
    fm4::bin_folder::Use();
#if FM4_GAME_DLL
    // An x86-64-v3 build of the game code on a CPU without it stops here, with a message.
    fm4::game_code_cpu::CheckBeforeGameCode();
    return std::unique_ptr<Fm4App>(new Fm4App(ctx, "fm4", *fm4_game_GetImageInfo()));
#else
    return std::unique_ptr<Fm4App>(new Fm4App(ctx, "fm4", PPCImageConfig));
#endif
  }

 protected:
  // "FM4ever <version>" (the SDK's default adds its build stamp, which goes to the log instead).
  std::string GetWindowTitle() const override;
  // ReXApp reads the path cvars before it loads fm4.toml, so paths set in the config file are
  // missed; by the time OnFinalizePaths runs the config is loaded, so the paths are decided here:
  // the settings (relative ones against the exe's folder), else the normal / portable install
  // layout. A user data folder that can't be written stops the game with a message.
  std::optional<rex::PathConfig> OnFinalizePaths(const rex::PathConfig& defaults,
                                                 std::function<void(rex::PathConfig)> resume) override;
  // Logs next to the saves for an install without a log_file setting.
  void OnConfigureLogging(rex::LogConfig& config) override;
  // Loads the player's settings (fm4.user.toml) over fm4.toml, before anything reads them.
  void OnPostInitLogging() override;
  // Swaps in an input system that can replay a scripted controller (fm4_input_script).
  void OnPreSetup(rex::RuntimeConfig& config) override;
  void OnPostSetup() override;
  // The text entry and message boxes in FM4's style (app\text_entry.h): their fonts,
  // and fm4_text_entry_test once the title runs.
  void OnConfigureFonts(ImFontAtlas* atlas) override;
  // The end-user build switches off the SDK's developer overlays.
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override;
  void OnPostLaunchModule(rex::system::XThread* thread) override;
  // The achievement pop-up in the 360 dashboard's
  // look, bottom centre (app\achievement_toast.h).
  std::unique_ptr<rex::ui::AchievementNotificationDialog> CreateAchievementNotificationDialog() override;
  // The window's place (app\window_place.h): saved to fm4.user.toml when a move, resize
  // or maximize ends, and when the window closes or the game quits.
  void OnWindowPlacementChanged() override;
  bool OnWindowCloseRequested() override;
  void OnShutdown() override;

 private:
  // FM4 crashes when starting a race unless the title-private `cache:` partition exists
  // (Xenia needs mount_cache for it); the SDK leaves cache: unmounted.
  void MountCacheDevices();
  // Installs the Disc 2 car-pack STFS packages (4d53091000000001..04) into the content store once.
  void InstallDisc2Content();
  // Installs every Marketplace Content package of this title under fm4_dlc_packages (car and
  // track packs downloaded from the marketplace) into the content store once.
  void InstallDlcContent();
  // Extracts one STFS package into the content store unless its marker file says it is installed.
  bool InstallPackageOnce(const std::filesystem::path& package, const char* what);
  // Content the port itself adds: the unicorn cars unlock (fm4_unlock_unicorns), a small package
  // written into the content store at every start (removed when the option is off).
  void InstallBuiltinContent();
};
