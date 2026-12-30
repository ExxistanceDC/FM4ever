// fm4 - Forza Motorsport 4 static recompilation host application (FM4ever.exe).
#include "fm4_app.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

#include <fm4setup/game_code_stamp.h>
#include <fm4setup/install_layout.h>
#include <fm4setup/private_text.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/system.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/content_manager.h>
#include <rex/system/xam/user_profile.h>
#include <rex/ui/overlay/achievement_notification.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/overlay/debug_overlay.h>
#include <rex/ui/window.h>

#include "app/achievement_toast.h"
#include "app/achievements_page.h"
#include "app/dlc_achievements.h"
#include "app/benchmark_results.h"
#include "app/crash_handler.h"
#include "app/custom_music_host.h"
#include "app/file_query_debug.h"
#include "app/first_run_resolution.h"
#include "app/gameplay_credit.h"
#include "app/rerate_percent.h"
#include "app/game_code_message.h"
#include "app/gpu_check.h"
#include "app/grid_scroll_bar.h"
#include "app/guide.h"
#include "app/install_paths.h"
#include "app/log_privacy.h"
#if FM4EVER_DEV_TOOLS
#include "app/pad_check.h"
#include "gpu/debug_tint.h"
#include "gpu/thread_profiler.h"
#endif
#include "app/laps_dialog.h"
#include "app/options_prompt.h"
#include "app/quit_dialog.h"
#include "app/key_prompt_shots.h"
#include "app/keybind_dialog.h"
#include "app/room_dialog.h"



#include "app/title_version.h"
#include "app/update_notice.h"
#include "app/save_backup.h"
#include "app/scripted_input.h"
#include "app/single_instance.h"
#include "app/startup_summary.h"
#include "app/system_load.h"
#include "game/stutter_log.h"
#include "app/text_entry.h"
#include "app/user_settings.h"
#include "app/window_place.h"
#include "fm4ever_version.h"
#include "game/arcade_cars.h"
#include "game/benchmark.h"
#include "game/bigshot.h"
#include "game/gameplay_rules.h"



#include "game/offline_achievements.h"
#include "game/offline_achievements_text.h"
#include "game/pad_effects.h"
#include "game/paint_room.h"
#include "game/race_mouse_camera.h"
#include "game/rear_wheel.h"
#include "game/rerate.h"
#include "game/rim_paint.h"
#include "game/small_rim.h"
#include "game/time_of_day_labels.h"
#if FM4_HAS_STREAMLINE
#include "gpu/framegen.h"
#endif
#include "gpu/low_latency.h"
#include "gpu/shadow_capture.h"
#include "app/path_text.h"

REXCVAR_DEFINE_STRING(fm4_disc2_packages, "", "FM4",
                      "Folder holding the Disc 2 STFS packages (4d53091000000001..04); installed "
                      "into the content store on first run");

REXCVAR_DEFINE_STRING(fm4_dlc_packages, "", "FM4",
                      "Folder holding downloaded content STFS packages (car and track packs), "
                      "searched recursively; each Marketplace Content package of this title is "
                      "installed into the content store on first run");

REXCVAR_DEFINE_STRING(fm4_content_root, "", "FM4",
                      "The packs folder: where the content shared by every profile lives (the installed DLC, Disc "
                      "2's car packs, the ported cars and tracks), as <folder>/0000000000000000/. Written by "
                      "FM4ever-Setup when the player moves the packs; a relative one is against the game's folder. "
                      "Empty = the user data folder, beside the saves");

REXCVAR_DEFINE_BOOL(fm4_require_profile, false, "FM4",
                    "Set by FM4ever-Setup.exe on an install it made: the game does not start without "
                    "a profile (user_xuid and a user_gamertag other than the default \"User\"), so it never "
                    "plays as the default profile by accident; the dev tree leaves it off");

REXCVAR_DEFINE_BOOL(fm4_require_game_stamp, false, "FM4",
                    "Set in the fm4.toml of every package: the game does not start unless gamecode.stamp names "
                    "this version and the game-code DLLs' sizes; the dev tree leaves it off. Turning it off is "
                    "the way out if the check itself is ever wrong");

REXCVAR_DEFINE_BOOL(fm4_unlock_unicorns, true, "FM4",
                    "The 17 unicorn cars (once only given as rewards in Turn 10's online events, "
                    "which no longer run) can be bought in the dealership and used in every mode. "
                    "false = as on the Xbox 360");

REXCVAR_DEFINE_BOOL(fm4_ported_track_races, true, "FM4",
                    "ENHANCEMENTS > PORTED TRACK RACES: the ported tracks' packages add races to some "
                    "career Event List events. false = those races left out (results kept); read at the "
                    "start");

REXCVAR_DECLARE(std::string, game_data_root);
REXCVAR_DECLARE(std::string, update_data_root);
REXCVAR_DECLARE(std::string, user_data_root);
REXCVAR_DECLARE(std::string, cache_root);

namespace fs = std::filesystem;

// What FM4ever-Setup reads out of this file (setup\core\include\fm4setup\game_version.h): the version the stamp
// check below compares and the stamp's form, so setup writes the stamp this game accepts whatever setup's own version.
// External and read through a volatile pointer at the check, so the linker keeps it.
extern "C" const char fm4ever_game_info[] = FM4SETUP_GAME_INFO(FM4EVER_VERSION);

// Where an install keeps its files (setup\core\include\fm4setup\install_layout.h, shared
// with FM4ever-Setup.exe): a path set in fm4.toml / fm4.user.toml / on the command line wins, a
// relative one resolved against the exe's folder (not the working directory); otherwise portable
// (portable.txt next to the exe: everything beside it) or normal (game\ and update\ beside the exe,
// saves / content / cache in %LOCALAPPDATA%\FM4ever). The dev tree's fm4.toml sets absolute paths,
// so it is unchanged.
std::optional<rex::PathConfig> Fm4App::OnFinalizePaths(const rex::PathConfig& defaults,
                                                        std::function<void(rex::PathConfig)>) {
  const fs::path exe_dir = rex::filesystem::GetExecutableFolder();
  const fm4setup::InstallPaths layout = fm4setup::DefaultInstallPaths(exe_dir);
  rex::PathConfig paths = defaults;
  auto pick = [&exe_dir](const std::string& value, const fs::path& fallback) {
    return value.empty() ? fallback : fm4setup::ResolveSetting(exe_dir, value);
  };
  std::error_code ec;
  paths.game_data_root = pick(REXCVAR_GET(game_data_root), layout.game);
  paths.update_data_root = pick(REXCVAR_GET(update_data_root),
                                fs::is_directory(layout.update, ec) ? layout.update : fs::path());
  paths.user_data_root = fm4::install_paths::UserDataRoot(REXCVAR_GET(user_data_root));
  paths.cache_root = pick(REXCVAR_GET(cache_root), layout.cache);
  fm4::install_paths::Set(paths.game_data_root, paths.cache_root);
  REXLOG_INFO("fm4: {} install; game {}, user data {}, cache {}", layout.portable ? "portable" : "normal",
              fm4::PathText(paths.game_data_root), fm4::PathText(paths.user_data_root), fm4::PathText(paths.cache_root));

  {
    const char* volatile keep = fm4ever_game_info;  // kept in the file for setup (above)
    const char* info = keep;
    REXLOG_DEBUG("fm4: {}", info);
  }
#if FM4_GAME_DLL
  // Game code of another version with all the names still there: the delay-load failure hook can't see
  // that. The settings are only known from here on, so the guarantee is "before any guest code runs": the runtime
  // that would run it is only made after this returns (ReXApp::OnInitialize). A half-done update has no stamp either.
  if (REXCVAR_GET(fm4_require_game_stamp) &&
      !fm4setup::GameCodeStampMatches(exe_dir, FM4EVER_VERSION, fm4setup::kGameCodeStampForm)) {
    REXLOG_ERROR("fm4: {} doesn't match version {}, the kit and the game-code DLLs", fm4setup::kGameCodeStampName,
                 FM4EVER_VERSION);
    rex::FlushLogging();
    fm4::game_code_message::ShowAndExit(fm4::game_code_message::Reason::kStamp);
  }
#endif

  // An install FM4ever-Setup.exe made needs a profile first: setup's lets
  // setup finish, but not the game. user_xuid / user_gamertag are the
  // SDK's (sdk user_profile.cpp); both config files are loaded by now.
  if (REXCVAR_GET(fm4_require_profile)) {
    const std::string xuid = rex::cvar::GetFlagByName("user_xuid");
    const std::string tag = rex::cvar::GetFlagByName("user_gamertag");
    const bool named = !tag.empty() && tag.size() <= 15 && tag != "User";
    const bool xuid_set = rex::cvar::GetFlagSource("user_xuid") != rex::cvar::Source::kDefault && !xuid.empty();
    if (!named || !xuid_set) {
#if defined(_WIN32)
      constexpr const char* kSetupName = "FM4ever-Setup.exe";
#else
      constexpr const char* kSetupName = "FM4ever-Setup";  // the Linux / Deck name (game_code_message.cpp)
#endif
      const std::string msg = fmt::format(
          "FM4ever has no profile yet.\n\nOpen {} next to the game and make a profile (your "
          "Xbox profile name), or import your Xbox 360 save, then start the game again.",
          kSetupName);
      REXLOG_ERROR("fm4: no profile (user_xuid {}, user_gamertag {}): {}", xuid_set ? "set" : "not set",
                   named ? "set" : "not set or the default", msg);
      rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
      std::exit(1);
    }
  }

  // A folder FM4ever cannot write to has nowhere for saves (e.g. a portable install in Program
  // Files). Say so and stop, rather than quietly saving somewhere else.
  fs::create_directories(paths.user_data_root, ec);
  const fs::path probe = paths.user_data_root / ".fm4ever-write-test";
  bool writable = false;
  {
    std::ofstream out(probe, std::ios::binary | std::ios::trunc);
    writable = out && (out << "x");
  }
  fs::remove(probe, ec);
  if (!writable) {
#if defined(_WIN32)
    constexpr const char* kGameName = "FM4ever.exe";
#else
    constexpr const char* kGameName = "FM4ever";  // the Linux / Deck program's name
#endif
    const std::string msg = fmt::format(
        "FM4ever can't write to {}\n\nYour saves and optional content live there. Move FM4ever to a folder "
        "you own (a games folder on another drive, or a USB drive){}.",
        fm4::PathText(paths.user_data_root),
        layout.portable ? fmt::format(", or delete portable.txt next to {} for a normal install", kGameName)
                        : std::string());
    REXLOG_ERROR("fm4: {}", msg);
    rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
    std::exit(1);
  }
  // The packs folder: FM4ever-Setup can keep the installed packs on another drive than the saves. Its store
  // folder is there whenever Setup moved the packs there (an empty store too), so a missing one is a drive that isn't
  // connected (or another drive under its letter): say so and stop, rather than start with the DLC and the ported cars
  // gone, or install the built-in packages onto the wrong drive.
  {
    const std::string setting = REXCVAR_GET(fm4_content_root);
    const fs::path content = fm4::install_paths::ContentRoot(setting, paths.user_data_root);
    if (fm4::install_paths::ContentRootIgnored(setting)) {
      REXLOG_WARN("fm4: fm4_content_root ignored: a portable install keeps its optional content in its own folder");
    } else if (!setting.empty()) {
      const bool there = fs::is_directory(fm4setup::LongPath(content) / "0000000000000000", ec);
      bool content_writable = false;
      if (there) {
        const fs::path test = fm4setup::LongPath(content) / ".fm4ever-write-test";
        {
          std::ofstream out(test, std::ios::binary | std::ios::trunc);
          content_writable = out && (out << "x");
        }
        fs::remove(test, ec);
      }
      if (!there || !content_writable) {
#if defined(_WIN32)
        constexpr const char* kSetupName = "FM4ever-Setup.exe";
#else
        constexpr const char* kSetupName = "FM4ever-Setup";
#endif
        const std::string msg =
            !there ? fmt::format("FM4ever can't find its optional content folder:\n{}\n\nIt holds your DLC and the "
                                 "ported cars and tracks. If it is on a drive that isn't connected, connect it and "
                                 "start the game again. To keep the optional content somewhere else, open {}.",
                                 fm4::PathText(content), kSetupName)
                   : fmt::format("FM4ever can't write to its optional content folder:\n{}\n\nCheck that the drive "
                                 "isn't read-only, or open {} to keep the optional content somewhere else.",
                                 fm4::PathText(content), kSetupName);
        REXLOG_ERROR("fm4: optional content folder {}: {}", there ? "not writable" : "missing", msg);
        rex::FlushLogging();
        rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, msg);
        std::exit(1);
      }
      REXLOG_INFO("fm4: optional content folder {} (fm4_content_root)", fm4::PathText(content));
    }
    fm4::install_paths::SetContentRoot(fm4setup::LongPath(content));
  }
  // The installed packs hold paths up to 178 characters below this folder (a DLC track's
  // Media\DLCZips\..\PhysicsTrack\Ribbon_NN\*reverb.xml). Without Windows' LongPathsEnabled every
  // file call stops at MAX_PATH (260), so a user folder over ~80 characters (a portable install
  // unzipped deep) failed the first-run install with 00000005. The extended-length form
  // (\\?\) has no such limit; everything the SDK and the game build from it inherits it.
  paths.user_data_root = fm4setup::LongPath(paths.user_data_root);
  return paths;
}

void Fm4App::OnConfigureLogging(rex::LogConfig& config) {
#if !FM4EVER_DEV_TOOLS
  // The end-user build logs nothing unless, so a missing
  // or damaged fm4.toml must not fall back to it.
  if (rex::cvar::GetFlagSource("log_level") == rex::cvar::Source::kDefault) {
    rex::cvar::SetFlagByName("log_level", "off");
    config.default_level = spdlog::level::off;
  }
#endif
  // Logs beside the saves: %LOCALAPPDATA%\FM4ever\logs for a normal install, logs\ next to
  // the exe for a portable one. A log_file setting (the dev tree's) still wins.
  config.log_dir = fm4setup::DefaultInstallPaths(rex::filesystem::GetExecutableFolder()).logs;
  // The cap: an install's per-start log (fm4_NNN.log, no log_file) stops at 32 MB x 2
  // files (log_max_size_mb / log_max_files change it), and the oldest starts' logs go once the
  // folder's fm4_NNN logs pass 128 MB. The development tree's one log_file is not capped.
  if (REXCVAR_GET(log_file).empty()) config.file_max_bytes = 32ull << 20;
  config.dir_budget_bytes = 128ull << 20;
  // The version first in every file the log starts, for bug reports (also with DIAGNOSTIC LOG on
  // ERRORS ONLY, and after DELETE LOGS AND REPORTS): FM4ever's own and the build id, not the SDK's.
  config.file_header = FM4EVER_VERSION_LINE;
  // Testers post their logs publicly: every line written to the file has the user's
  // folders shortened to %LOCALAPPDATA% / %APPDATA% / %USERPROFILE% (~ on Linux) and their account
  // name before 's taken out (fm4setup/private_text.h, as setup's logs). Only the text changes.
  // The signed-in profile's XUID and gamertag likewise (app\log_privacy.h).
  fm4::log_privacy::SetProfileFromSettings();
  rex::SetLogTextFilter(&fm4::log_privacy::Filter);
  // The F3 overlay's watermark likewise (SDK patch 81; the SDK's own stamp otherwise).
  rex::ui::SetBuildStamp(FM4EVER_VERSION_LINE);
}

// "FM4ever 0.7.0", and "(development build)" after it in that build.
std::string Fm4App::GetWindowTitle() const {
#if FM4EVER_DEV_TOOLS
  return FM4EVER_NAME " " FM4EVER_VERSION " (" FM4EVER_BUILD_KIND ")";
#else
  return FM4EVER_NAME " " FM4EVER_VERSION;
#endif
}

#if FM4_GAME_DLL
// generated fm4_game_hooks.cpp (scripts\build\hook_slots.py): the hooks stored in fm4_game.dll's slots.
void fm4_game_hook_report(int* functions, int* midasm, int* slots, int* expected,
                          const char** first_unmatched);
#endif

void Fm4App::OnPostInitLogging() {
  // The versions are the log file's first line (OnConfigureLogging's file_header).
  fm4::bin_folder::LogWhere();
#if FM4_GAME_DLL
  {
    int functions = 0, midasm = 0, slots = 0, expected = 0;
    const char* unmatched = nullptr;
    fm4_game_hook_report(&functions, &midasm, &slots, &expected, &unmatched);
    if (unmatched || functions + midasm != slots) {
      REXLOG_ERROR("fm4: fm4_game.dll hook slots: {} of {} connected (exe has {}); first unmatched {}",
                   functions + midasm, slots, expected, unmatched ? unmatched : "-");
    } else {
      REXLOG_INFO("fm4: fm4_game.dll hook slots: {} function hooks + {} mid-asm hooks, all connected",
                  functions, midasm);
    }
  }
#endif
  fm4::settings::LoadUserConfig();
  fm4::log_privacy::SetProfileFromSettings();  // (fm4.user.toml may set the profile)
  // One copy per user data folder: every config file is loaded, so the folder is the one
  // OnFinalizePaths will use; nothing has written to it yet, and no window is open. A second start ends here.
  fm4::single_instance::Claim(fm4::install_paths::UserDataRoot(REXCVAR_GET(user_data_root)));
}

void Fm4App::OnPreSetup(rex::RuntimeConfig& config) {
  fm4::crash_handler::Install();
  config.input_factory = fm4::CreateInputSystem;
#if FM4_RENDERER_HAS_VULKAN
  // The native renderer on the SDK's Vulkan backend (gpu_backend "vulkan") draws on its
  // device: every feature the device has is enabled when it is made.
  if (rex::cvar::GetFlagByName("fm4_renderer_present") == "true") {
    rex::cvar::SetFlagByName("vulkan_enable_all_features", "true");
    // NGX's extensions for DLSS on that device, where the player has a DLSS file.
    fm4::gpu::PrepareVulkanDlss();
  }
#endif
#if FM4_HAS_STREAMLINE
  // NVIDIA Streamline (LOW LATENCY): started before the graphics
  // device, its hook on the presenter's swap chain set before the presenter makes one.
  fm4::framegen::Install();
#endif
  // LOW LATENCY on Vulkan: the presenter's hook, before the device is made (it asks for
  // NVIDIA's VK_NV_low_latency2 there).
  fm4::low_latency::Install();
  // The GPU plugin from bin\ (else beside the exe), last, where the SDK would load it (its loader looks beside the
  // exe only). The start-up graphics check runs as it loads (app\gpu_check.h); the Linux build has Vulkan alone and
  // the SDK loads its plugin, so the check runs here first.
#if defined(_WIN32)
  if (!config.graphics && !config.gpu_plugin.empty()) config.graphics = fm4::bin_folder::LoadGpuPlugin(config.gpu_plugin);
#endif
  if (!config.graphics && !config.gpu_plugin.empty()) fm4::gpu_check::Run();
}

void Fm4App::OnPostSetup() {
  fm4::gpu_check::ReleaseProbeDevice();  // the SDK's graphics device is made by now
  fm4::crash_handler::InstallAfterRuntime();
  fm4::settings::Initialize(&app_context(), window());
  fm4::benchmark_results::Initialize(&app_context());
  fm4::quit_dialog::Initialize(&app_context());
  fm4::guide::Initialize(&app_context());  // the in-game guide: F1, BACK + START
  fm4::room_dialog::Initialize(&app_context());



  fm4::keybind_dialog::Initialize(&app_context());  // KEY BINDINGS
  fm4::laps_dialog::Initialize(&app_context());
  fm4::gameplay_credit::Initialize(&app_context());  // GAMEPLAY's credit line
  fm4::rerate_percent::Initialize(&app_context());   // the one-off re-rate's percentage
  fm4::options_prompt::Initialize(&app_context());  // the mode select's OPTIONS prompt
  fm4::grid_scroll_bar::Initialize(&app_context());  // the STARTING GRID's scroll marker
  fm4::title_version::Initialize(&app_context());   // FM4ever's version on the title
  fm4::achievements_page::Initialize(&app_context());
  fm4::update_notice::Initialize(&app_context(), user_data_root());  // a new version's notice: its check, in the background
  fm4::custom_music::Initialize();  // the player's own music: nothing runs with CUSTOM MUSIC OFF
  // The packs folder (SDK patch 0193): the content every profile shares, wherever Setup keeps it. Before
  // anything below lists or installs a package.
  runtime()->kernel_state()->content_manager()->SetSharedContentRoot(fm4::install_paths::ContentRootPath());
  // Before the module launches, so before the game reads (or writes) the profile.
  fm4::save_backup::Run(user_data_root(), runtime()->kernel_state()->user_profile()->xuid(),
                        runtime()->kernel_state()->title_id());
  {
    char xuid[17], title[9];
    std::snprintf(xuid, sizeof(xuid), "%016llX",
                  static_cast<unsigned long long>(runtime()->kernel_state()->user_profile()->xuid()));
    std::snprintf(title, sizeof(title), "%08X", runtime()->kernel_state()->title_id());
    fm4::benchmark::SetProfileFolder(user_data_root().lexically_normal() / xuid / title);
    fm4::arcade_cars::SetProfileFolder(user_data_root().lexically_normal() / xuid / title);
    fm4::offline_achievements::SetProfileFolder(user_data_root().lexically_normal() / xuid / title);
    fm4::first_run::SetProfileFolder(user_data_root().lexically_normal() / xuid / title);
    fm4::rerate::SetProfileFolder(user_data_root().lexically_normal() / xuid / title);
    // The benchmark's replay is a package of its own (SDK patch 70).
    runtime()->kernel_state()->content_manager()->SetPackagePathOverride(
        [](uint64_t, const rex::system::xam::XCONTENT_AGGREGATE_DATA& data) -> fs::path {
          return fm4::benchmark::ReplayPackagePath(static_cast<uint32_t>(data.content_type.get()),
                                                   data.file_name());
        });
  }
  fm4::file_query_debug::Install(runtime()->kernel_state()->file_system());
  fm4::stutter::Install(runtime()->kernel_state()->file_system());  // [slow open]
  MountCacheDevices();
  InstallDisc2Content();
  InstallDlcContent();
  InstallBuiltinContent();
  {
    // The track packs' sidecars (read from their loose folders): the loading screen's time-of-day
    // labels.
    char title[9];
    std::snprintf(title, sizeof(title), "%08X", runtime()->kernel_state()->title_id());
    const fs::path content = fm4::install_paths::ContentRootPath() / "0000000000000000" / title / "00000002";
    fm4::time_of_day_labels::Initialize(content, game_data_root());
    fm4::rim_paint::Initialize(content);  // the car packs' wheels that take the body paint
    fm4::rear_wheel::Initialize(content);  // the car packs' wheels with a rear model of their own
    fm4::small_rim::Initialize(content);  // the car packs whose shop rims are drawn at their own small size
    fm4::paint_room::Initialize(content);  // the paint room's Photo Studio: offered when its package is installed



  }
  fm4::gpu::InstallShadowCapture(runtime()->graphics_system(), runtime()->memory(), window());
  fm4::text_entry::Install();
  fm4::pad_effects::Start();
  // The log's plain summary for bug reports, now that the renderer and content are in.
  {
    char title[9];
    std::snprintf(title, sizeof(title), "%08X", runtime()->kernel_state()->title_id());
    fm4::startup_summary::Context summary;
    summary.app_context = &app_context();
    summary.window = window();
    summary.graphics = runtime()->graphics_system();
    summary.game_data_root = game_data_root();
    summary.update_data_root = update_data_root();
    summary.content_packages = fm4::install_paths::ContentRootPath() / "0000000000000000" / title / "00000002";
    fm4::startup_summary::Start(summary);
  }
  // The [load] line every 10 s: the whole PC's CPU / GPU use beside FM4ever's, on a thread of its own.
  fm4::system_load::Start();
}

void Fm4App::OnConfigureFonts(ImFontAtlas* atlas) { fm4::text_entry::ConfigureFonts(atlas); }

void Fm4App::OnCreateDialogs(rex::ui::ImGuiDrawer*) {
  // The mouse cursor stays hidden over the game until the mouse moves, and hides again
  // when it rests. Set in the first hook after the window opens: the keyboard / mouse
  // capture (mnk_input_driver.cpp), attached later, saves and restores this state. Over
  // other windows and on other monitors the cursor is theirs: SDL only hides it while it
  // is in this window. Fully hidden until the message loop starts: opening the window
  // queued a mouse motion event (SDL's on gaining focus), which auto-hide would take as
  // the mouse moving once loading ends. The deferred call runs after that event.
  using CursorVisibility = rex::ui::Window::CursorVisibility;
  window()->SetCursorVisibility(CursorVisibility::kHidden);
  app_context().CallInUIThreadDeferred([this] {
    if (window()) window()->SetCursorVisibility(CursorVisibility::kAutoHidden);
  });
#if !FM4EVER_DEV_TOOLS
  // The SDK's overlays (rex_app.cpp SetupOverlays, binds registered just before this) are developer
  // aids: F3 debug, F4 settings (every cvar with its developer description, and a save
  // that rewrites fm4.toml without its comments), backtick console, F7 achievements (My Profile >
  // ACHIEVEMENTS is the player's). Their binds lose their callbacks, so a key set in
  // fm4.toml does nothing either; the development build keeps them.
  for (const char* bind : {"bind_debug_overlay", "bind_settings", "bind_console", "bind_achievements"}) {
    rex::ui::UnregisterBind(bind);
  }
  REXLOG_INFO("fm4: end-user build, the SDK's developer overlays (F3, F4, console, F7) are off");
#endif
}

void Fm4App::OnPostLaunchModule(rex::system::XThread*) {
  fm4::text_entry::StartTest();
  // The Porsche Expansion Pack's 10 achievements, before the game can unlock any.
  fm4::dlc_achievements::Apply();
  // The online achievements made earnable offline, in their offline wording.
  fm4::offline_achievements::ApplyAchievementTexts();
  fm4::achievement_toast::StartDebugTrigger();
  fm4::achievements_page::StartDebugTrigger();
  fm4::keybind_dialog::StartDebugTrigger();  // fm4_debug_keybind_shots
  fm4::key_prompt_shots::Start(&app_context());  // fm4_debug_prompt_shots
  fm4::race_mouse_camera::StartDebugTrigger();     // fm4_debug_mouse_camera
#if FM4EVER_DEV_TOOLS
  fm4::debug_tint::Start();  // fm4_debug_tint_shaders
#endif
}

std::unique_ptr<rex::ui::AchievementNotificationDialog> Fm4App::CreateAchievementNotificationDialog() {
  // FM4ever's toast on every platform (its text through GDI on Windows, stb_truetype on Linux).
  return fm4::achievement_toast::Create(imgui_drawer());
}

void Fm4App::OnWindowPlacementChanged() { fm4::window_place::Changed(); }

bool Fm4App::OnWindowCloseRequested() {
  fm4::window_place::SaveNow();
  fm4::gpu::SavePipelineCaches();
  fm4::offline_achievements::FlushFiles();
  // A normal close leaves through the SDK's quick exit, which never reaches OnShutdown: the
  // DualSense gets its free triggers and player colour back here.
  fm4::pad_effects::Stop();
#if FM4EVER_DEV_TOOLS
  // An F9 profile still sampling, and the wait counters' last window: written before the game quits.
  fm4::gpu::FinishReportsAtClose();
#endif
  return true;
}

void Fm4App::OnShutdown() {
  fm4::window_place::SaveNow();
  fm4::gpu::SavePipelineCaches();
  fm4::offline_achievements::FlushFiles();
  fm4::pad_effects::Stop();  // the DualSense back to free triggers and its player colour
#if FM4EVER_DEV_TOOLS
  fm4::pad_check::Stop();
#endif
}

void Fm4App::MountCacheDevices() {
  auto* vfs = runtime()->kernel_state()->file_system();
  const fs::path root = user_data_root() / "guest_cache";

  struct Mount {
    const char* device;
    const char* link;
    const char* folder;
  };
  for (const Mount& m : {Mount{"\\CACHE", "cache:", "cache"}, Mount{"\\CACHE0", "cache0:", "cache0"},
                         Mount{"\\CACHE1", "cache1:", "cache1"}}) {
    const fs::path host = root / m.folder;
    std::error_code ec;
    fs::create_directories(host, ec);
    auto device = std::make_unique<rex::filesystem::HostPathDevice>(m.device, host, false);
    if (!device->Initialize() || !vfs->RegisterDevice(std::move(device))) {
      REXLOG_ERROR("fm4: failed to mount {} at {}", m.link, fm4::PathText(host));
      continue;
    }
    vfs->RegisterSymbolicLink(m.link, m.device);
    REXLOG_INFO("fm4: mounted {} -> {}", m.link, fm4::PathText(host));
    if (std::string_view(m.link) == "cache:") fm4::bigshot::SetCacheFolder(vfs, host);  // its BMP
  }
}

void Fm4App::InstallDisc2Content() {
  const std::string packages = REXCVAR_GET(fm4_disc2_packages);
  if (packages.empty()) {
    REXLOG_WARN("fm4: fm4_disc2_packages not set; Disc 2 car packs will be missing");
    return;
  }
  const fs::path folder = fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), packages);
  for (const char* name : {"4d53091000000001", "4d53091000000002", "4d53091000000003",
                           "4d53091000000004"}) {
    const fs::path package = folder / name;
    std::error_code ec;
    if (!fs::exists(package, ec)) {
      REXLOG_ERROR("fm4: Disc 2 package missing: {}", fm4::PathText(package));
      continue;
    }
    InstallPackageOnce(package, "Disc 2 package");
  }
}

bool Fm4App::InstallPackageOnce(const fs::path& package, const char* what) {
  const fs::path markers = user_data_root() / "fm4_installed";
  std::error_code ec;
  fs::create_directories(markers, ec);
  const fs::path marker = markers / package.filename();
  if (fs::exists(marker, ec)) return true;
  REXLOG_INFO("fm4: installing {} {} (first run only)", what, fm4::PathText(package.filename()));
  const auto result = runtime()->kernel_state()->content_manager()->InstallContent(package);
  if (result != 0) {
    REXLOG_ERROR("fm4: InstallContent({}) failed: {:08X}", fm4::PathText(package),
                 static_cast<uint32_t>(result));
    // The SDK lists every folder in 00000002\ as a pack, so a half-written one goes; the next start
    // installs it again (no marker).
    char title[9];
    std::snprintf(title, sizeof(title), "%08X", runtime()->kernel_state()->title_id());
    const fs::path content = fm4::install_paths::ContentRootPath() / "0000000000000000" / title;
    fs::remove_all(content / "00000002" / package.filename(), ec);
    fs::remove(content / "Headers" / "00000002" / (fm4::PathText(package.filename()) + ".header"), ec);
    return false;
  }
  std::ofstream out(marker, std::ios::trunc);
  out << "installed\n";
  out.close();
  if (!out) {
    // Without its marker the package is installed again at the next start.
    REXLOG_ERROR("fm4: could not write the install marker {}", fm4::PathText(marker));
  }
  return true;
}

// The unicorn cars unlock (a development script builds the same package for a stand-alone
// install): `Data_Car.IsUnicorn` keeps 17 cars out of the dealership and the car lists; a content
// package whose loose Media\DLCZips\<tag>_pri_65\ holds media\db\patch\<n>_execute.sql makes the
// game run one UPDATE after its own database patches; <n> is above every number the disc,
// update and packs use. Installed form
// as ContentManager::InstallContent writes it: the folder plus Headers\00000002\<name>.header
// (XCONTENT_AGGREGATE_DATA + the license mask).
// The arcade cars (game\arcade_cars.h) are unicorns too, hidden until their code: the
// unicorn unlock leaves them out, and a second package keeps the installed ones hidden (also those
// built before their packages were).
namespace {
// ENHANCEMENTS > PORTED TRACK RACES OFF (below). One statement per line, as the game's
// SQLite runs them; a development check reads this literal.
constexpr char kPortedTrackRacesOffSql[] =
    "UPDATE Events SET NumberOfRaces = NumberOfRaces - (SELECT COUNT(*) FROM Races WHERE EventId = Events.Id "
    "AND Id BETWEEN 4100101 AND 4999199 AND Id % 1000 BETWEEN 101 AND 199) WHERE Id IN (SELECT EventId FROM "
    "Races WHERE Id BETWEEN 4100101 AND 4999199 AND Id % 1000 BETWEEN 101 AND 199);\r\n"
    "DELETE FROM Races WHERE Id BETWEEN 4100101 AND 4999199 AND Id % 1000 BETWEEN 101 AND 199;\r\n";

// Three race / track-only cars filed as Production (a base-port bug fix: built in, no setting). FM4's
// own rule for Data_Car.CarTypeID (List_CarType 1 Production, 2 Custom Tuned, 3 Race Class): type 3 is
// exactly the 83 team race cars with a race number and HasRaceLivery 1; type 2 holds the race-spec and
// track cars without a race livery (360 / 355 Challenge, F430 Scuderia, FXX, 599XX, Zonda R, F50 GT,
// F40 Competizione ...). The Lamborghini Diablo GTR '99 (Data_Car 324), the Dodge Viper Competition
// Coupe '03 (482) and the SEAT Leon Supercup '07 (657) are such cars but filed as 1; here they get 2.
// Only their career eligibility moves (EventRestrictions' car-type filter): out of Production events 94
// (region 2: the Diablo GTR and the Leon) and 120 (Dodge: the Viper); no Custom Tuned event takes them
// (20, 23, 57, 78 and 454 ask for other makes or region 1). The save holds no car type (Career_Garage
// has none, the garage view reads Data_Car; results are by event and race id), so an existing career
// keeps its cars and results. Reads this literal and checks it on the database the game builds.
constexpr char kCarFilingFixSql[] =
    "UPDATE Data_Car SET CarTypeID = 2 WHERE CarTypeID = 1 AND MediaName IN ('LAM_DiabloGTR_99', 'DOD_ViperCC_03', "
    "'SEA_LeonSupercup_07');\r\n";
}  // namespace

void Fm4App::InstallBuiltinContent() {
  char title[9];
  std::snprintf(title, sizeof(title), "%08X", runtime()->kernel_state()->title_id());
  const fs::path content = fm4::install_paths::ContentRootPath() / "0000000000000000" / title;
  const uint32_t title_id = runtime()->kernel_state()->title_id();
  fm4::arcade_cars::Scan(content / "00000002");

  // One package: present with `sql` as its media\db\patch\<patch>, or removed when `sql` is empty.
  auto builtin = [&](const char* package, int offer, const char* display, const char* patch_name,
                     const std::string& sql) {
    const fs::path folder = content / "00000002" / package;
    const fs::path header = content / "Headers" / "00000002" / (std::string(package) + ".header");
    std::error_code ec;
    if (sql.empty()) {
      const bool there = fs::exists(folder, ec);
      if (there) {
        fs::remove_all(folder, ec);
        fs::remove(header, ec);
      }
      return there;
    }
    const std::string offer_name = std::to_string(offer);
    const fs::path patch = folder / "Media" / "DLCZips" / (offer_name + "_pri_65") / "media" / "db" / "patch";
    // A package whose statement changed (another set of arcade cars) loses its old patch files.
    fs::remove_all(patch, ec);
    fs::create_directories(patch, ec);
    fs::create_directories(header.parent_path(), ec);
    auto write = [](const fs::path& path, const void* data, size_t size) {
      std::ofstream(path, std::ios::binary | std::ios::trunc).write(static_cast<const char*>(data),
                                                                     std::streamsize(size));
    };
    write(folder / "Media" / (offer_name + ".puboffer"), "\x20\x0d\x0a", 3);  // as the official packs' files
    write(patch / patch_name, sql.data(), sql.size());
    // XCONTENT_AGGREGATE_DATA (0x148 bytes, big-endian): device 1, content type 2, UTF-16BE display
    // name at 8, file name at 0x108, xuid 0 at 0x138, title id at 0x140; then the license mask (1).
    uint8_t data[0x14C] = {};
    data[3] = 1;
    data[7] = 2;
    for (size_t i = 0; display[i]; ++i) data[8 + i * 2 + 1] = uint8_t(display[i]);
    std::memcpy(data + 0x108, package, std::strlen(package));
    for (int i = 0; i < 4; ++i) data[0x140 + i] = uint8_t(title_id >> (24 - 8 * i));
    data[0x148] = 1;  // license mask, little-endian
    write(header, data, sizeof(data));
    return true;
  };

  if (REXCVAR_GET(fm4_unlock_unicorns)) {
    // The former unicorns are kept first, for Unicorn Hunter's count (game\offline_achievements.cpp).
    const std::string sql = fm4::offline_achievements::FormerUnicornsSql(fm4::arcade_cars::NotArcadeCars()) +
                            "UPDATE Data_Car SET IsUnicorn=0 WHERE IsUnicorn<>0 AND MediaName<>'NUL_Car_00'" +
                            fm4::arcade_cars::NotArcadeCars() + ";";
    builtin("4d530910480f0001", 4001, "FM4ever: unicorn cars", "900000000_execute.sql", sql);
    REXLOG_INFO("fm4: unicorn cars unlock in place");
  } else if (builtin("4d530910480f0001", 4001, "", "", "")) {
    REXLOG_INFO("fm4: unicorn cars unlock removed (fm4_unlock_unicorns = false)");
  }
  // After the unicorn unlock's number, so the arcade cars stay hidden whichever runs first.
  builtin("4d530910480f0003", 4003, "FM4ever: arcade cars", "900000001_execute.sql",
          fm4::arcade_cars::HideSql());
  // The three race cars filed as Production, filed as Custom Tuned (kCarFilingFixSql above): after every
  // disc, title update and pack patch, so whichever of them defines or changes the cars, the fix comes last.
  builtin("4d530910480f0006", 4006, "FM4ever: car type fixes", "900000003_execute.sql", kCarFilingFixSql);
  REXLOG_INFO("fm4: car type fixes in place (Diablo GTR, Viper Competition Coupe, Leon Supercup: Custom Tuned)");

  // ENHANCEMENTS > PORTED TRACK RACES. Each ported track's package adds races to existing
  // career Event List events with a patch of its own (scripts\data\fm3track.py EVENT_RACES:
  // Media\DLCZips\<offer>_pri_65\Media\db\patch\<offer x 1000 + 101>_execute.sql; race ids offer x
  // 1,000 + 101-199, offers 4100-4999). OFF: this package's patch runs after all of those and takes
  // the races out again, their events' race counts lowered by as many - the database the game
  // builds is then the one without those patches (a development check proves it on
  // the merged database and reads this statement from here). Only the game database changes, never
  // the profile: a result on such a race stays in the save (by race id) and shows again with ON.
  if (REXCVAR_GET(fm4_ported_track_races)) {
    if (builtin("4d530910480f0004", 4004, "", "", "")) {
      REXLOG_INFO("fm4: ported track races back on (fm4_ported_track_races = true)");
    }
  } else {
    builtin("4d530910480f0004", 4004, "FM4ever: ported track races off", "900000002_execute.sql",
            kPortedTrackRacesOffSql);
    REXLOG_INFO("fm4: ported track races left out (fm4_ported_track_races = false)");
  }

  // My Profile > OPTIONS > GAMEPLAY (game\gameplay_rules.h): the rows away from ORIGINAL as one package
  // whose patch runs after every other; none at all with every row ORIGINAL (the game's data as without the page), nor
  // when only rows without statements are on (TIRE GRIP; WORLD TOUR LENGTH).
  {
    namespace rules = fm4::gameplay_rules;
    const rules::Rules active = rules::FromSettings();
    rules::SetActive(active);
    const std::string sql = rules::PackageSql(active);
    if (!sql.empty()) {
      builtin(rules::kPackage, rules::kOffer, rules::kDisplayName, rules::kPatch, sql);
      REXLOG_INFO("fm4: gameplay rules in place ({} statements)", std::count(sql.begin(), sql.end(), '\n'));
    } else if (builtin(rules::kPackage, rules::kOffer, "", "", "")) {
      REXLOG_INFO("fm4: gameplay rules removed (no GAMEPLAY row needs a database statement)");
    }
  }
}

void Fm4App::InstallDlcContent() {
  const std::string setting = REXCVAR_GET(fm4_dlc_packages);
  if (setting.empty()) return;
  const fs::path folder = fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), setting);
  std::error_code ec;
  if (!fs::is_directory(folder, ec)) {
    REXLOG_WARN("fm4: fm4_dlc_packages is not a folder: {}", fm4::PathText(folder));
    return;
  }
  // STFS packages (CON / LIVE / PIRS) holding Marketplace Content of this title; anything else
  // in the folder is left alone.
  const uint32_t title_id = runtime()->kernel_state()->title_id();
  uint32_t found = 0, installed = 0;
  // A sub-folder that can't be read is skipped, never thrown out of (the iterator's own ++ throws).
  for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    const fs::directory_entry& entry = *it;
    if (!entry.is_regular_file(ec)) {
      ec.clear();
      continue;
    }
    uint8_t header[0x364] = {};
    std::ifstream file(entry.path(), std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(header), sizeof(header))) continue;
    const std::string magic(reinterpret_cast<const char*>(header), 4);
    if (magic != "LIVE" && magic != "PIRS" && magic != "CON ") continue;
    auto be32 = [&header](size_t offset) {
      return uint32_t(header[offset]) << 24 | uint32_t(header[offset + 1]) << 16 |
             uint32_t(header[offset + 2]) << 8 | uint32_t(header[offset + 3]);
    };
    if (be32(0x344) != 0x00000002 || be32(0x360) != title_id) continue;
    ++found;
    if (InstallPackageOnce(entry.path(), "content package")) ++installed;
  }
  REXLOG_INFO("fm4: {} content packages in {}, {} installed", found, fm4::PathText(folder), installed);
}
