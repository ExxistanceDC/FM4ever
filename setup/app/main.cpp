// FM4ever Setup: FM4ever-Setup.exe, the setup app
// next to the game. SDL3 + Dear ImGui on SDL's GPU
// API (the SDK builds SDL without its 2D renderer).
//
//   FM4ever-Setup.exe [--user-data=<folder>] [--user-config=<fm4.user.toml>]
//   FM4ever-Setup.exe --shots=<folder>
//   FM4ever-Setup.exe --install-game --root=<folder> [--root=...] [--install-dir=<folder>]
//   FM4ever-Setup.exe --install-optional --root=<folder> [...] [--install-dir=<folder>] [--only-cars=<a>,<b>]
//                     [--only-tracks=<a>,<b>]
//   FM4ever-Setup.exe --install-arcade [--install-dir=<folder>] [--user-data=<folder>]
//
// --user-data points the app at another content root, --user-config at another settings file
// (tests; never the player's). --shots renders every page and dialog in a few states, at a list of
// window sizes, both text sizes and 100 % / 150 % scaling, to BMP files in <folder>, without a
// window, and exits: for checking the layout by looking. It uses scratch folders inside
// <folder> and the project's own files as sources (read only), and writes nothing else.
// --install-game (tests): scans the roots, installs the required game files it finds and builds the
// game code, as the Install button on Required game files does, without showing the window; progress
// and the outcome to stdout, exit code 0 when all went in.
// --install-optional [--only-cars=<MediaName>,...] [--only-tracks=<key>,...] (tests): the same for
// Optional content: the found packs and the ported cars and tracks converted, as its Install button does
// (with either --only option, only what is named).
// --install-arcade (tests): the arcade step setup runs on start (the arcade folder's ROM sets
// converted and installed), without the window; the outcome to stdout. --arcade-stop-after=<s>: the step is
// told to stop after that many seconds (as when a game starts), to check that nothing reached the store.
// --install-all (tests): --install-optional with the required game files and the game code as well (Scope
// kAll: the whole first install, its steps side by side); each queue line's start and end are printed with the time.
// --refresh-strings (tests): the step an FM4ever update runs after the game code, without the window: the
// manufacturer logos and career opponents made again when the installed strings pack is missing or behind (no
// question asked); exit 1 only when it ran and failed (the install is left as it was).
// --move-packs=<with-saves|next-to-game|folder> (tests): the packs folder moved as the Install type page's card
// does, without the window; exit 0 moved, 1 failed or refused (nothing changed), 2 already there.
// --uninstall=<keep-saves|delete-saves> (tests): the uninstall as its page does, without the window (a portable
// install's saves are deleted with delete-saves, never copied out); exit 0 when it ran.
// --jobs=<n> (debugging): the install's and the arcade step's jobs at once (default: every core). --jobs=1 runs
// every step one after another, one job at a time, as setup did before (the game code, then the cars, then the tracks).
// FM4SETUP_FAKE_RELEASE (development build only): a made-up GitHub /releases/latest reply
// (JSON text, or a file holding it) that the update check uses instead of asking, when it is on.
//
// The update:
//   FM4ever-Setup.exe --update-from=<zip>      updates this folder from a zip with no window, by the same functions as
//                                              the buttons, up to starting the new setup. Offers no way to take a
//                                              version that isn't newer. The log: <user folder>\fm4_update.log.
//       Exit codes: 0 the new files are in place and the new setup is started (it finishes the update, and logs how that
//       went); 1 the zip isn't a good release; 2 wrong use; 3 not newer; 4 this setup is too old for it; 5 FM4ever is
//       running from this folder; 6 another setup is running from this folder; 7 another setup holds the lock; 8 this
//       install can't be updated (a development copy, a read-only folder); 9 not enough space; 10 failed and everything
//       went back; 11 failed and a file wouldn't go back; 12 something else stopped it, nothing changed; 13 the new
//       setup didn't start; 14 an earlier update isn't settled. Linux: on 0 the new setup runs in this
//       process's place as --finish-update --headless, so the exit code seen is its own (below).
//   FM4ever-Setup.exe --finish-update          started by the setup that put the new files in place: waits for its lock,
//                                              finishes, makes the game code. Any start does the same with a journal.
//       --headless: no window; exits when settled. Exit codes: 0 settled, 20 the game code wasn't built, 21 a file wouldn't
//       go back, 22 the journal is damaged, 23 another setup holds the lock.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>

#include "fm4setup/private_text.h"
#include "setup_app.h"
#include "theme.h"
#ifdef __linux__
#include "appimage_launcher.h"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>

#include "fm4ever_logo_png.h"  // generated at build time from the player's data\art\installer\4ever_logo.png

namespace {

// The logo as an SDL GPU texture (ImGui's sdlgpu3 backend takes SDL_GPUTexture* as ImTextureID).
SDL_GPUTexture* UploadTexture(SDL_GPUDevice* gpu, const unsigned char* rgba, int w, int h) {
  SDL_GPUTextureCreateInfo ti = {};
  ti.type = SDL_GPU_TEXTURETYPE_2D;
  ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  ti.width = Uint32(w);
  ti.height = Uint32(h);
  ti.layer_count_or_depth = 1;
  ti.num_levels = 1;
  SDL_GPUTexture* tex = SDL_CreateGPUTexture(gpu, &ti);
  if (!tex) return nullptr;
  SDL_GPUTransferBufferCreateInfo bi = {};
  bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  bi.size = Uint32(w * h * 4);
  SDL_GPUTransferBuffer* buf = SDL_CreateGPUTransferBuffer(gpu, &bi);
  void* dst = SDL_MapGPUTransferBuffer(gpu, buf, false);
  std::memcpy(dst, rgba, size_t(w) * size_t(h) * 4);
  SDL_UnmapGPUTransferBuffer(gpu, buf);
  SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(gpu);
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cb);
  SDL_GPUTextureTransferInfo src = {};
  src.transfer_buffer = buf;
  SDL_GPUTextureRegion region = {};
  region.texture = tex;
  region.w = Uint32(w);
  region.h = Uint32(h);
  region.d = 1;
  SDL_UploadToGPUTexture(copy, &src, &region, false);
  SDL_EndGPUCopyPass(copy);
  SDL_SubmitGPUCommandBuffer(cb);
  SDL_ReleaseGPUTransferBuffer(gpu, buf);
  return tex;
}

// A 32-bit top-down BMP of BGRA pixels.
bool WriteBmp(const std::filesystem::path& path, const uint8_t* bgra, int w, int h, uint32_t pitch) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  const uint32_t data = uint32_t(w) * uint32_t(h) * 4;
  auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
  auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
  f.write("BM", 2);
  u32(54 + data); u32(0); u32(54);
  u32(40); u32(uint32_t(w)); u32(uint32_t(-h)); u16(1); u16(32); u32(0); u32(data); u32(2835); u32(2835); u32(0); u32(0);
  for (int y = 0; y < h; ++y) f.write(reinterpret_cast<const char*>(bgra + size_t(y) * pitch), std::streamsize(w) * 4);
  return bool(f);
}

// --shots: every screen in three states (nothing found; the project's own sources found; the test
// profile installed), at the window sizes the app allows and the player's screen, Normal and Large
// text, 100 % and 150 % scaling.
int RunShots(SDL_GPUDevice* gpu, SDL_Window* window, const std::filesystem::path& out, ImTextureID logo,
             int logo_w, int logo_h) {
  namespace fs = std::filesystem;
  using fm4setup::ShotSpec;
  std::error_code ec;
  fs::create_directories(out, ec);
  const fs::path repo = fm4setup::ExecutableFolder() / ".." / "..";
  auto u8 = [](const fs::path& p) { return fm4setup::PathToUtf8(p.lexically_normal()); };
  struct Scenario {
    const char* name;
    std::vector<std::string> roots;
    bool installed;
    std::vector<ShotSpec> shots;
  };
  using P = ShotSpec::Page;
  using D = ShotSpec::Dialog;
  std::vector<Scenario> scenarios = {
      {"fresh", {}, false,
       {{P::kInstall, D::kNone, 0, "install"}, {P::kGame, D::kNone, 0, "game"}, {P::kProfile, D::kNone, 0, "profile-new"},
        {P::kProfile, D::kNone, 2, "profile-later"}, {P::kContent, D::kNone, 0, "content"}, {P::kSave, D::kNone, 0, "save"},
        {P::kInstall, D::kReadOnly, 0, "dlg-readonly"}, {P::kContent, D::kSpace, 0, "dlg-space"},
        {P::kGame, D::kUpdateHelp, 0, "dlg-update-help"},
        {P::kInstall, D::kNone, 0, "install-end", true}, {P::kGame, D::kNone, 0, "game-end", true},
        {P::kProfile, D::kNone, 0, "profile-new-end", true}, {P::kSave, D::kNone, 0, "save-end", true},
        // The game's language: the list open.
        {P::kProfile, D::kNone, 0, "profile-language-list", true, 6},
        // The uninstaller, on a made-up install (variant: 0 normal, 1 portable, 2 game running / files
        // left, 3 this scratch setup, refused).
        {P::kUninstall, D::kNone, 0, "uninstall"}, {P::kUninstall, D::kNone, 0, "uninstall-end", true},
        {P::kUninstall, D::kNone, 1, "uninstall-portable", false, 1},
        {P::kUninstall, D::kNone, 1, "uninstall-portable-end", true, 1},
        {P::kUninstall, D::kDeleteSaves, 0, "uninstall-delete-saves", true},
        {P::kUninstall, D::kNone, 0, "uninstall-running", false, 2},
        {P::kUninstall, D::kNone, 0, "uninstall-refused", false, 3},
        {P::kUninstalling, D::kNone, 0, "uninstalling"},
        {P::kUninstalled, D::kNone, 0, "uninstalled"},
        {P::kUninstalled, D::kNone, 0, "uninstalled-portable", false, 1},
        {P::kUninstalled, D::kNone, 0, "uninstalled-left", false, 2},
        // The update checker's first-run question on the first page, and the setting.
        {P::kOptions, D::kNone, 0, "options"}, {P::kOptions, D::kNone, 0, "options-end", true},
        {P::kInstall, D::kNone, 0, "update-ask-install", false, 0, 0, 1},
        {P::kInstall, D::kNone, 0, "update-ask-install-end", true, 0, 0, 1},
        // The packs folder's card on a made-up install, scrolled to it: the choices, asking (a removable drive),
        // moving, moved, not enough space, the drive not connected, asking (a network drive).
        {P::kInstall, D::kNone, 0, "packs-1-choice", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 1},
        {P::kInstall, D::kNone, 0, "packs-2-ask-removable", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 2},
        {P::kInstall, D::kNone, 0, "packs-3-moving", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 3},
        {P::kInstall, D::kNone, 0, "packs-4-done", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 4},
        {P::kInstall, D::kNone, 0, "packs-5-no-space", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 5},
        {P::kInstall, D::kNone, 0, "packs-6-missing", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 6},
        {P::kInstall, D::kNone, 0, "packs-7-ask-network", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 7},
        {P::kInstall, D::kNone, 0, "packs-8-portable", true, 0, 0, 0, -1, ShotSpec::kUNone, 0, false, 8}}},
      {"found",
       {u8(repo / "Game Files"), u8(repo / "data" / "dlc"), u8(repo / "Original FM4 save")},
       false,
       {{P::kGame, D::kNone, 0, "game"}, {P::kContent, D::kNone, 0, "content"}, {P::kProfile, D::kNone, 1, "profile-360"},
        {P::kSave, D::kNone, 0, "save"}, {P::kProgress, D::kNone, 0, "progress"}, {P::kProgress, D::kNone, 0, "progress-cars", false, 1}, {P::kProgress, D::kNone, 0, "progress-gamecode", false, 2}, {P::kProgress, D::kNone, 0, "progress-tracks", false, 3}, {P::kProgress, D::kNone, 0, "progress-tokyo", false, 8}, {P::kProgress, D::kNone, 0, "progress-side-by-side", false, 10}, {P::kContent, D::kFound, 0, "dlg-found"},
        {P::kGame, D::kWrongDisc, 0, "dlg-wrongdisc"}, {P::kGame, D::kWrongDisc, 0, "dlg-wrongdisc-details", false, 4}, {P::kProfile, D::kNone, 1, "profile-360-end", true},
        {P::kSave, D::kNone, 0, "save-end", true}, {P::kContent, D::kNone, 0, "content-end", true},
        {P::kContent, D::kNone, 0, "content-fm3", false, 7},
        {P::kContent, D::kNone, 0, "content-fm3-end", true, 7},  // the page scrolled down: the FM3 rows at large text
        {P::kContent, D::kNone, 0, "content-fm1", false, 8},     // at Forza Motorsport's group (with FM4SETUP_SHOT_ROOTS: its disc)
        // at Forza Motorsport (2023)'s group (with FM4SETUP_SHOT_ROOTS: the game's folder; the FM4 packs found, not in)
        {P::kContent, D::kNone, 0, "content-fm2023", true, 9},
        {P::kGame, D::kNone, 0, "game-end", true}}},
      {"installed", {u8(repo / "Original FM4 save")}, true,
       {{P::kInstall, D::kNone, 0, "install"}, {P::kGame, D::kNone, 0, "game"}, {P::kContent, D::kNone, 0, "content"}, {P::kProfile, D::kNone, 0, "profiles"},
        // FM4ever's own homespaces as a new install sees them: The Photo Studio ticked, waiting to install
        {P::kContent, D::kNone, 0, "content-homespace", false, 10},
        {P::kSave, D::kNone, 0, "save"}, {P::kContent, D::kInstalled, 0, "dlg-installed"},
        {P::kProfile, D::kImported, 0, "dlg-imported"}, {P::kInstall, D::kNone, 0, "install-end", true},
        {P::kProfile, D::kNone, 0, "profiles-end", true},
        // The game's language: as the files say, Japanese picked while the game runs, the list open.
        {P::kProfile, D::kNone, 0, "profiles-language", true},
        {P::kProfile, D::kNone, 0, "profiles-language-running", true, 5},
        {P::kProfile, D::kNone, 0, "profiles-language-list", true, 6},
        // Saves' SAVE BACKUPS, made-up backups: the page, the game running, the picker (one picked)
        // and the restore's outcome.
        {P::kSave, D::kNone, 0, "save-backups", true},
        {P::kSave, D::kNone, 0, "save-backups-running", true, 5},
        {P::kSave, D::kRestoreSave, 0, "dlg-restore-backup", true},
        {P::kSave, D::kRestored, 0, "dlg-restored-backup", true},
        // The NVIDIA DLSS page: not set up, added, a picked file refused, no NVIDIA card,
        // added with its certificate unchecked, added while the game runs.
        {P::kDlss, D::kNone, 0, "dlss"},
        {P::kDlss, D::kNone, 0, "dlss-added", false, 0, 1},
        {P::kDlss, D::kNone, 0, "dlss-refused", false, 0, 2},
        {P::kDlss, D::kNone, 0, "dlss-no-nvidia", false, 0, 3},
        {P::kDlss, D::kNone, 0, "dlss-unverified", false, 0, 4},
        {P::kDlss, D::kNone, 0, "dlss-running", false, 0, 5},
        {P::kDlss, D::kNone, 0, "dlss-downloading", false, 0, 6},
        {P::kDlss, D::kNone, 0, "dlss-download-failed", false, 0, 7},
        // Custom music: the Music folder, a chosen one, one without songs, one gone, the game running, counting.
        {P::kMusic, D::kNone, 0, "music", false, 0},
        {P::kMusic, D::kNone, 0, "music-chosen", false, 1},
        {P::kMusic, D::kNone, 0, "music-no-songs", false, 2},
        {P::kMusic, D::kNone, 0, "music-gone", false, 3},
        {P::kMusic, D::kNone, 0, "music-running", false, 4},
        {P::kMusic, D::kNone, 0, "music-counting", false, 5},
        // The update checker: the first-run question over a page, the notice of a newer
        // version (sidebar and Install folder's NEW VERSIONS), the notice hidden, up to date.
        {P::kContent, D::kNone, 0, "update-ask", false, 0, 0, 1},
        {P::kContent, D::kNone, 0, "update-new", false, 0, 0, 2},
        {P::kOptions, D::kNone, 0, "update-new-setting", false, 0, 0, 2},
        {P::kOptions, D::kNone, 0, "update-dismissed-setting", false, 0, 0, 3},
        {P::kOptions, D::kNone, 0, "update-uptodate-setting", false, 0, 0, 4},
        // The update, by the player's pictures: the offer (the banner at 1280x800, the sidebar's card in a
        // tall window), the box, the progress, done and failed, App options and a zip, and what the pictures didn't need.
        {P::kContent, D::kNone, 0, "update-01-offer", false, 0, 0, 2, -1, ShotSpec::kUOffer},
        {P::kContent, D::kNone, 0, "update-01-offer-busy", false, 0, 0, 2, -1, ShotSpec::kUBusy},
        {P::kContent, D::kNone, 0, "update-01-confirm", false, 0, 0, 2, -1, ShotSpec::kUConfirm},
        {P::kContent, D::kNone, 0, "update-01-confirm-no-notes", false, 0, 0, 2, -1, ShotSpec::kUConfirmNoNotes},
        {P::kContent, D::kNone, 0, "update-02a-download", false, 0, 0, 2, -1, ShotSpec::kUDownloading},
        {P::kContent, D::kNone, 0, "update-02b-replace", false, 0, 0, 2, -1, ShotSpec::kUReplacing},
        {P::kContent, D::kNone, 0, "update-02c-gamecode", false, 0, 0, 2, -1, ShotSpec::kUGameCode},
        {P::kContent, D::kNone, 0, "update-03-done", false, 0, 0, 2, -1, ShotSpec::kUDone},
        {P::kContent, D::kNone, 0, "update-03-done-no-gamecode", false, 0, 0, 2, -1, ShotSpec::kUDoneNoGameCode},
        {P::kContent, D::kNone, 0, "update-04a-failed", false, 0, 0, 2, -1, ShotSpec::kUFailed},
        {P::kContent, D::kNone, 0, "update-04b-part-way", false, 0, 0, 2, -1, ShotSpec::kUPartWay},
        {P::kOptions, D::kNone, 0, "update-07a-options", false, 0, 0, 2, -1, ShotSpec::kUOptions},
        {P::kOptions, D::kNone, 0, "update-07a-options-dev-copy", false, 0, 0, 2, -1, ShotSpec::kUDevCopy},
        {P::kOptions, D::kNone, 0, "update-07a-options-read-only", false, 0, 0, 2, -1, ShotSpec::kUReadOnly},
        {P::kOptions, D::kNone, 0, "update-07-checking", false, 0, 0, 2, -1, ShotSpec::kUFileChecking},
        {P::kOptions, D::kNone, 0, "update-07b-accepted", false, 0, 0, 2, -1, ShotSpec::kUFileAccepted},
        {P::kOptions, D::kNone, 0, "update-07c-refused", false, 0, 0, 2, -1, ShotSpec::kUFileRefused},
        {P::kContent, D::kNone, 0, "update-other-setup", false, 0, 0, 2, -1, ShotSpec::kUOtherSetup},
        {P::kContent, D::kNone, 0, "update-game-running", false, 0, 0, 2, -1, ShotSpec::kUGameRunning},
        {P::kOptions, D::kNone, 0, "update-not-newer", false, 0, 0, 2, -1, ShotSpec::kUNotNewer},
        {P::kOptions, D::kNone, 0, "update-same-version", false, 0, 0, 2, -1, ShotSpec::kUSameVersion},
        {P::kContent, D::kNone, 0, "update-too-old", false, 0, 0, 2, -1, ShotSpec::kUTooOld},
        {P::kContent, D::kNone, 0, "update-damaged", false, 0, 0, 2, -1, ShotSpec::kUDamaged},
        {P::kContent, D::kNone, 0, "update-another-updating", false, 0, 0, 2, -1, ShotSpec::kUAnother},
        {P::kContent, D::kNone, 0, "update-build-failed", false, 0, 0, 2, -1, ShotSpec::kUBuildFailed},
        {P::kContent, D::kNone, 0, "update-no-space", false, 0, 0, 2, -1, ShotSpec::kUNoSpace},
        {P::kContent, D::kNone, 0, "update-rolled-back-on-start", false, 0, 0, 2, -1, ShotSpec::kURolledBackOnStart},
        // The arcade cars' toast while setup installs them: about a third in, near the end.
        // The game code still to be built: the banner over a page, and with the update notice's banner above it.
        {P::kContent, D::kNone, 0, "gamecode-banner", false, 0, 0, 0, -1, ShotSpec::kUNone, 0, true},
        {P::kProfile, D::kNone, 0, "gamecode-banner-profiles", false, 0, 0, 0, -1, ShotSpec::kUNone, 0, true},
        {P::kContent, D::kNone, 0, "gamecode-banner-update", false, 0, 0, 2, -1, ShotSpec::kUOffer, 0, true},
        {P::kContent, D::kNone, 0, "arcade-toast-30", false, 0, 0, 0, 30},
        {P::kInstall, D::kNone, 0, "arcade-toast-90", false, 0, 0, 0, 90}}},
      // Ported cars and tracks with a newer version, on a made-up install (nothing read from a content
      // store): the player's 05A (cars to update, a source not found, the arcade set at the list's end), a track to
      // update, the update's fifth progress row (02A) and its done page with the ported rows (03).
      {"ports", {}, false,
       {{P::kContent, D::kNone, 0, "ports-05a-update", false, 0, 0, 0, -1, ShotSpec::kUNone, 1},
        {P::kContent, D::kNone, 0, "ports-05a-update-end", true, 0, 0, 0, -1, ShotSpec::kUNone, 1},
        {P::kContent, D::kNone, 0, "ports-track-update", false, 0, 0, 0, -1, ShotSpec::kUNone, 2},
        {P::kContent, D::kNone, 0, "ports-02-looking", false, 0, 0, 2, -1, ShotSpec::kUPortsCheck},
        {P::kContent, D::kNone, 0, "ports-03-done", false, 0, 0, 2, -1, ShotSpec::kUDonePorts},
        // Forza Motorsport (2023)'s car pack (newer_cars.json "packs"): ready to install, waiting for two FM4 packs
        // (all or nothing), the game's folder not added
        {P::kContent, D::kNone, 0, "ports-fm2023-ready", true, 0, 0, 0, -1, ShotSpec::kUNone, 3},
        {P::kContent, D::kNone, 0, "ports-fm2023-needs", true, 0, 0, 0, -1, ShotSpec::kUNone, 4},
        {P::kContent, D::kNone, 0, "ports-fm2023-none", true, 0, 0, 0, -1, ShotSpec::kUNone, 5}}},
  };
  struct Size {
    int w, h;
    float scale;
  };
  const Size sizes[] = {{1024, 640, 1.0f}, {1280, 800, 1.0f}, {1920, 1080, 1.0f}, {3440, 1440, 1.0f},
                        {1024, 640, 1.5f}, {1280, 800, 1.5f}};
  // FM4SETUP_SHOT_ROOTS (';'-separated): more folders for the "found" state, e.g. the donor games'
  // discs and packs, so the ported cars' rows show found and tickable.
  if (const char* more = SDL_getenv("FM4SETUP_SHOT_ROOTS")) {
    std::string s = more;
    for (size_t at = 0; at <= s.size();) {
      const size_t end = std::min(s.find(';', at), s.size());
      if (end > at) scenarios[1].roots.push_back(s.substr(at, end - at));
      at = end + 1;
    }
  }
  // FM4SETUP_SHOT_UNPACKED_ROOTS (';'-separated): an "unpacked" state with only these folders, e.g. a
  // Xenia dump (Disc 1 extracted, the packs as unpacked folders) and its Disc 1 / update.
  if (const char* only = SDL_getenv("FM4SETUP_SHOT_UNPACKED_ROOTS")) {
    Scenario sc{"unpacked", {}, false,
                {{P::kGame, D::kNone, 0, "game"}, {P::kContent, D::kNone, 0, "content"},
                 {P::kContent, D::kNone, 0, "content-end", true}, {P::kContent, D::kFound, 0, "dlg-found"},
                 {P::kGame, D::kWrongDisc, 0, "dlg-disc1-folder", false, 5}}};
    std::string s = only;
    for (size_t at = 0; at <= s.size();) {
      const size_t end = std::min(s.find(';', at), s.size());
      if (end > at) sc.roots.push_back(s.substr(at, end - at));
      at = end + 1;
    }
    scenarios.push_back(std::move(sc));
  }
  // FM4SETUP_SHOT_ONLY: only the screens whose name contains this (e.g. "content"); scenarios with
  // none of them are skipped (their scan too).
  if (const char* only = SDL_getenv("FM4SETUP_SHOT_ONLY"); only && *only) {
    for (Scenario& sc : scenarios) {
      std::erase_if(sc.shots, [only](const ShotSpec& s) { return !std::strstr(s.name, only); });
    }
    std::erase_if(scenarios, [](const Scenario& sc) { return sc.shots.empty(); });
  }
  const SDL_GPUTextureFormat fmt = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
  int written = 0;
  for (const Scenario& sc : scenarios) {
    // Scratch folders: the install folder (with the dev tree's disc paths and the test profile for
    // "installed"), a content root and a settings file.
    const fs::path base = out / "_scratch" / sc.name;
    fs::remove_all(base, ec);
    fs::create_directories(base / "install", ec);
    fs::create_directories(base / "user", ec);
    fm4setup::SetupOptions opt;
    opt.install_dir = u8(base / "install");
    opt.user_config = u8(base / "fm4.user.toml");
    opt.roots = sc.roots;
    opt.no_writes = true;
    if (sc.installed) {
      std::ofstream(base / "install" / "fm4.toml")
          << "game_data_root = \"" << u8(repo / "data" / "extracted" / "disc1") << "\"\n"
          << "update_data_root = \"" << u8(repo / "data" / "update" / "tu00000008" / "disc001") << "\"\n"
          << "user_data_root = \"" << u8(repo / "data" / "user-test") << "\"\n";
      std::ofstream(base / "fm4.user.toml") << "user_xuid = \"E000123456789ABC\"\nuser_gamertag = \"Test Driver\"\n";
      // fm4.toml's strings are TOML basic strings: backslashes would be escapes.
      std::string t;
      {
        std::ifstream in(base / "install" / "fm4.toml");
        t.assign(std::istreambuf_iterator<char>(in), {});
      }
      for (char& c : t) {
        if (c == '\\') c = '/';
      }
      std::ofstream(base / "install" / "fm4.toml", std::ios::trunc) << t;
    } else {
      opt.user_override = u8(base / "user");
    }
    fm4setup::SetupApp app(window, 1.0f, opt);
    app.SetLogo(logo, logo_w, logo_h);
    for (const Size& s : sizes) {
      for (bool large : {false, true}) {
        for (const ShotSpec& shot : sc.shots) {
          const int pw = int(s.w * s.scale), ph = int(s.h * s.scale);
          SDL_GPUTextureCreateInfo ti = {};
          ti.type = SDL_GPU_TEXTURETYPE_2D;
          ti.format = fmt;
          ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
          ti.width = Uint32(pw);
          ti.height = Uint32(ph);
          ti.layer_count_or_depth = 1;
          ti.num_levels = 1;
          SDL_GPUTexture* target = SDL_CreateGPUTexture(gpu, &ti);
          SDL_GPUTransferBufferCreateInfo bi = {};
          bi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
          bi.size = Uint32(pw * ph * 4);
          SDL_GPUTransferBuffer* buf = SDL_CreateGPUTransferBuffer(gpu, &bi);
          // Frames until the scan is in and the layout has settled (popups open, sizes fit).
          for (int frame = 0, settled = 0; frame < 2000 && settled < 5; ++frame) {
            app.ShotSetup(shot, large, s.scale);
            ImGui_ImplSDLGPU3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2(float(pw), float(ph));
            io.DisplayFramebufferScale = ImVec2(1, 1);
            io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
            ImGui::NewFrame();
            app.Frame();
            ImGui::Render();
            ImDrawData* draw = ImGui::GetDrawData();
            SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(gpu);
            ImGui_ImplSDLGPU3_PrepareDrawData(draw, cb);
            SDL_GPUColorTargetInfo t = {};
            t.texture = target;
            const ImVec4 bg = fm4setup::theme::V(fm4setup::theme::kBackground);
            t.clear_color = SDL_FColor{bg.x, bg.y, bg.z, 1.0f};
            t.load_op = SDL_GPU_LOADOP_CLEAR;
            t.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cb, &t, 1, nullptr);
            ImGui_ImplSDLGPU3_RenderDrawData(draw, cb, pass);
            SDL_EndGPURenderPass(pass);
            const bool last = app.Idle() && settled == 4;
            if (last) {
              SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cb);
              SDL_GPUTextureRegion src = {};
              src.texture = target;
              src.w = Uint32(pw);
              src.h = Uint32(ph);
              src.d = 1;
              SDL_GPUTextureTransferInfo dst = {};
              dst.transfer_buffer = buf;
              SDL_DownloadFromGPUTexture(copy, &src, &dst);
              SDL_EndGPUCopyPass(copy);
            }
            SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
            SDL_WaitForGPUFences(gpu, true, &fence, 1);
            SDL_ReleaseGPUFence(gpu, fence);
            if (last) {
              const uint8_t* px = static_cast<const uint8_t*>(SDL_MapGPUTransferBuffer(gpu, buf, false));
              char name[160];
              std::snprintf(name, sizeof(name), "%s-%s-%dx%d-%s-%d.bmp", sc.name, shot.name, s.w, s.h,
                            large ? "L" : "N", int(s.scale * 100));
              if (WriteBmp(out / name, px, pw, ph, uint32_t(pw) * 4)) ++written;
              SDL_UnmapGPUTransferBuffer(gpu, buf);
            }
            settled = app.Idle() ? settled + 1 : 0;
          }
          SDL_ReleaseGPUTransferBuffer(gpu, buf);
          SDL_ReleaseGPUTexture(gpu, target);
        }
      }
    }
    app.Shutdown();
  }
  std::printf("%d shots in %s\n", written, fm4setup::PathToUtf8(out).c_str());
  return written ? 0 : 1;
}

}  // namespace

// What FM4ever reads out of this file on Linux before it offers this setup (fm4\src\app\game_code_message.cpp):
// the gamecode.stamp form it writes for the game it finds (kGameCodeStampForm). Windows has it in the version
// resource (FM4everGameStamp, setup\CMakeLists.txt). Read through a volatile pointer in main, so the linker keeps it.
extern "C" const char fm4ever_setup_info[] = "FM4EVER-SETUP-INFO:stamp=2;";
// Setup's version where a file has no version
// resource (Linux): the release scripts read it.
#ifndef FM4EVER_VERSION_STRING
#define FM4EVER_VERSION_STRING ""
#endif
extern "C" const char fm4ever_setup_version[] = "FM4EVER-SETUP-VERSION:" FM4EVER_VERSION_STRING ";";

int main(int argc, char** argv) {
  {
    const char* volatile keep = fm4ever_setup_info;
    const char* volatile keep_version = fm4ever_setup_version;
    (void)keep;
    (void)keep_version;
  }
#ifdef __linux__
  // The AppImage: its program folder is read-only, so the copy into the install comes first, then the
  // installed setup runs in this process's place.
  if (fm4setup::RunningFromAppImage()) return fm4setup::AppImageMain(argc, argv);
#endif
  fm4setup::SetupOptions options;
  std::string shots, update_from;
  bool install_game = false, install_optional = false, install_arcade = false, refresh_strings = false;
  bool finish_headless = false, update_latest = false;
  std::string move_packs, uninstall;  // --move-packs=<where>, --uninstall=<saves> (tests)
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--move-packs=", 13) == 0) move_packs = argv[i] + 13;
    if (std::strncmp(argv[i], "--uninstall=", 12) == 0) uninstall = argv[i] + 12;
    if (std::strncmp(argv[i], "--update-from=", 14) == 0) update_from = argv[i] + 14;
    if (std::strcmp(argv[i], "--finish-update") == 0) options.finish_update = true;
    if (std::strncmp(argv[i], "--update-downloaded=", 20) == 0) options.update_downloaded = std::strtoull(argv[i] + 20, nullptr, 10);
    if (std::strcmp(argv[i], "--headless") == 0) finish_headless = true;
#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
    if (std::strcmp(argv[i], "--update-latest") == 0) update_latest = true;
#endif
    if (std::strncmp(argv[i], "--user-data=", 12) == 0) options.user_override = argv[i] + 12;
    if (std::strncmp(argv[i], "--user-config=", 14) == 0) options.user_config = argv[i] + 14;
    if (std::strncmp(argv[i], "--shots=", 8) == 0) shots = argv[i] + 8;
    if (std::strcmp(argv[i], "--install-game") == 0) install_game = true;
    if (std::strcmp(argv[i], "--install-optional") == 0) install_optional = true;
    if (std::strcmp(argv[i], "--install-all") == 0) install_optional = options.install_all = true;
    if (std::strcmp(argv[i], "--install-arcade") == 0) install_arcade = true;
    if (std::strcmp(argv[i], "--refresh-strings") == 0) refresh_strings = true;
    if (std::strncmp(argv[i], "--arcade-stop-after=", 20) == 0) options.arcade_stop_after_s = std::atoi(argv[i] + 20);
    if (std::strncmp(argv[i], "--jobs=", 7) == 0) options.jobs = std::max(0, std::atoi(argv[i] + 7));
    if (std::strncmp(argv[i], "--only-cars=", 12) == 0) {
      std::string list = argv[i] + 12;
      for (size_t at = 0; at <= list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        if (end > at) options.only_cars.push_back(list.substr(at, end - at));
        at = end + 1;
      }
    }
    if (std::strncmp(argv[i], "--only-tracks=", 14) == 0) {
      std::string list = argv[i] + 14;
      for (size_t at = 0; at <= list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        if (end > at) options.only_tracks.push_back(list.substr(at, end - at));
        at = end + 1;
      }
    }
    if (std::strncmp(argv[i], "--root=", 7) == 0) options.roots.push_back(argv[i] + 7);
    if (std::strncmp(argv[i], "--install-dir=", 14) == 0) options.install_dir = argv[i] + 14;
    // FM4ever's "Open setup" (fm4\src\app\game_code_message.cpp): the version its game-code check wants.
    if (std::strncmp(argv[i], "--game-code-for=", 16) == 0) {
      const std::string v = argv[i] + 16;
      if (fm4setup::ParseVersion(v, nullptr)) options.game_code_for = v;
    }
    if (std::strcmp(argv[i], "--game-code-load") == 0) options.game_code_load = true;
  }

  // Setup's messages also go to a file the player can send, beside the game's logs (the install's logs folder), as
  // well as to the terminal: Linux, Windows too (what setup does
  // while it starts; the steps' times are in it). A new file each start; the one before is kept as .old. When the
  // rename fails (Windows: a setup that is closing still has it open), this one's lines follow its.
  static FILE* setup_log = nullptr;
  {
    // A --shots run's log goes into its own output folder (the pictures' folder), never the install's logs folder.
    const std::filesystem::path logs =
        fm4setup::SetupLogFolder(fm4setup::ExecutableFolder(), shots.empty() ? std::filesystem::path()
                                                                             : fm4setup::PathFromUtf8(shots));
    std::error_code ec;
    std::filesystem::create_directories(logs, ec);
    const std::filesystem::path file = logs / "fm4ever-setup.log";
    std::error_code rename_ec;
    std::filesystem::rename(file, logs / "fm4ever-setup.log.old", rename_ec);
    const bool append = rename_ec && std::filesystem::exists(file, ec);
#ifdef _WIN32
    setup_log = _wfopen(file.c_str(), append ? L"a" : L"w");
#else
    setup_log = std::fopen(file.c_str(), append ? "a" : "w");
#endif
  }
  if (setup_log) {
    SDL_SetLogOutputFunction(
        [](void*, int, SDL_LogPriority priority, const char* message) {
          const char* level = priority >= SDL_LOG_PRIORITY_ERROR ? "ERROR: " : priority == SDL_LOG_PRIORITY_WARN ? "WARN: " : "";
          std::fprintf(stderr, "%s%s\n", level, message);
          // The file without the user's folders and name (testers post it).
          std::fprintf(setup_log, "%s%s\n", level, fm4setup::PrivateText(message).c_str());
          std::fflush(setup_log);
        },
        nullptr);
  }
#ifdef _WIN32
  SDL_Log("FM4ever Setup %s (Windows)", FM4EVER_VERSION_STRING);
#else
  SDL_Log("FM4ever Setup %s (Linux)", FM4EVER_VERSION_STRING);
  // A Steam Deck: Steam's on-screen keyboard opens when a text box takes the cursor (SDL's
  // X11 driver asks Steam for it). Steam sets the hint for what it starts itself; setup
  // started from a terminal needs it set here (the name box took the cursor but no
  // keyboard came up). Valve's boards identify the Deck: Jupiter (LCD) and Galileo (OLED).
  {
    auto read_line = [](const char* path) {
      std::string s;
      if (FILE* f = std::fopen(path, "r")) {
        char buf[64] = {};
        if (std::fgets(buf, sizeof(buf), f)) s = buf;
        std::fclose(f);
      }
      while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
      return s;
    };
    const std::string vendor = read_line("/sys/devices/virtual/dmi/id/board_vendor");
    const std::string product = read_line("/sys/devices/virtual/dmi/id/product_name");
    if (vendor == "Valve" && (product == "Jupiter" || product == "Galileo")) {
      SDL_SetHint(SDL_HINT_ENABLE_STEAM_SCREEN_KEYBOARD, "1");
      SDL_Log("Steam Deck (%s): Steam's on-screen keyboard for text boxes", product.c_str());
    }
  }
#endif
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
#ifndef _WIN32
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL_Init: %s", SDL_GetError());
#endif
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FM4ever Setup", SDL_GetError(), nullptr);
    return 1;
  }
#ifndef _WIN32
  SDL_Log("video driver: %s", SDL_GetCurrentVideoDriver());  // the Steam keyboard needs x11
#endif
  // 1280 x 800 logical (the Steam Deck's whole screen).
  const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()) > 0
                          ? SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay())
                          : 1.0f;
  // "FM4ever Setup 0.4.10": FM4ever's one version (setup\CMakeLists.txt).
#ifndef FM4EVER_VERSION_STRING
#define FM4EVER_VERSION_STRING ""
#endif
#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
  const std::string title = std::string("FM4ever Setup ") + FM4EVER_VERSION_STRING + " " + fm4setup::UpdateTestMarker();
#else
  const std::string title = std::string("FM4ever Setup ") + FM4EVER_VERSION_STRING;
#endif
  SDL_Window* window = SDL_CreateWindow(title.c_str(), int(1280 * scale), int(800 * scale),
                                        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!window) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FM4ever Setup", SDL_GetError(), nullptr);
    return 1;
  }
  SDL_SetWindowMinimumSize(window, int(1024 * scale), int(640 * scale));
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

  SDL_GPUDevice* gpu = SDL_CreateGPUDevice(
      SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_DXBC | SDL_GPU_SHADERFORMAT_METALLIB,
      false, nullptr);
  const bool update_headless = !update_from.empty() || update_latest || (options.finish_update && finish_headless);
  const bool headless = !shots.empty() || install_game || update_headless;
  if (!gpu || (!headless && !SDL_ClaimWindowForGPUDevice(gpu, window))) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FM4ever Setup",
                             (std::string("No usable graphics device: ") + SDL_GetError()).c_str(), window);
    return 1;
  }
  if (!headless) {
    SDL_SetGPUSwapchainParameters(gpu, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_VSYNC);
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;
  ImGui_ImplSDL3_InitForSDLGPU(window);
  ImGui_ImplSDLGPU3_InitInfo init = {};
  init.Device = gpu;
  init.ColorTargetFormat = !headless ? SDL_GetGPUSwapchainTextureFormat(gpu, window)
                                         : SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
  init.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
  ImGui_ImplSDLGPU3_Init(&init);

  // The logo: the sidebar's picture. On Windows the window and the taskbar keep the exe's own icon (SDL3 gives
  // the window class the exe's first one): setup's black-on-white, told apart from the game's. Elsewhere the
  // window gets the same black-on-white picture from art/linux/fm4ever-setup.png (Build-LinuxSetup.ps1; the
  // player's Deck, the window showed the sidebar's logo), the logo when that file isn't there.
  SDL_GPUTexture* logo = nullptr;
  int logo_w = 0, logo_h = 0;
#ifndef _WIN32
  auto set_icon = [window](unsigned char* rgba, int w, int h) {
    if (SDL_Surface* icon = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, rgba, w * 4)) {
      SDL_SetWindowIcon(window, icon);
      SDL_DestroySurface(icon);
    }
  };
  bool own_icon = false;
  {
    int w = 0, h = 0, n = 0;
    const std::string file = fm4setup::PathToUtf8(fm4setup::ExecutableFolder() / "art" / "linux" / "fm4ever-setup.png");
    if (unsigned char* rgba = stbi_load(file.c_str(), &w, &h, &n, 4)) {
      set_icon(rgba, w, h);
      own_icon = true;
      stbi_image_free(rgba);
    }
  }
#endif
  if (kLogoPngSize > 0) {
    int n = 0;
    unsigned char* rgba = stbi_load_from_memory(kLogoPng, int(kLogoPngSize), &logo_w, &logo_h, &n, 4);
    if (rgba) {
      logo = UploadTexture(gpu, rgba, logo_w, logo_h);
#ifndef _WIN32
      if (!own_icon) set_icon(rgba, logo_w, logo_h);
#endif
      stbi_image_free(rgba);
    }
  }

  if (!shots.empty()) {
    const int rc = RunShots(gpu, window, fm4setup::PathFromUtf8(shots),
                            logo ? ImTextureID(reinterpret_cast<intptr_t>(logo)) : ImTextureID{}, logo_w, logo_h);
    SDL_WaitForGPUIdle(gpu);
    if (logo) SDL_ReleaseGPUTexture(gpu, logo);
    ImGui_ImplSDL3_Shutdown();
    ImGui_ImplSDLGPU3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyGPUDevice(gpu);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return rc;
  }

  if (install_game || install_optional || install_arcade || refresh_strings || update_headless || !move_packs.empty() ||
      !uninstall.empty()) {
    options.no_update_check = true;
    options.headless_update = update_headless;
    int rc = 1;
    std::vector<std::string> restart;  // Linux: the new setup after an update's swap
    {
      fm4setup::SetupApp headless_app(window, 1.0f, options);
      std::string report;
      if (update_headless) {
#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
        if (update_latest) rc = headless_app.AutoUpdateLatest(&report);
        else
#endif
        rc = !update_from.empty() ? headless_app.AutoUpdateFrom(fm4setup::PathFromUtf8(update_from), &report)
                                  : headless_app.AutoFinishUpdate(&report);
      } else if (!move_packs.empty()) {
        rc = headless_app.AutoMovePacks(move_packs, &report);
      } else if (!uninstall.empty()) {
        rc = headless_app.AutoUninstall(uninstall, &report);
      } else {
        rc = (install_game       ? headless_app.AutoInstallGame(&report)
              : install_optional ? headless_app.AutoInstallOptional(&report)
              : refresh_strings  ? headless_app.AutoRefreshStrings(&report)
                                 : headless_app.AutoInstallArcade(&report))
                 ? 0
                 : 1;
      }
      std::printf("%s\n", report.c_str());
      restart = headless_app.TakeRestartArgs();
    }
    SDL_WaitForGPUIdle(gpu);
    if (logo) SDL_ReleaseGPUTexture(gpu, logo);
    ImGui_ImplSDL3_Shutdown();
    ImGui_ImplSDLGPU3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyGPUDevice(gpu);
    SDL_DestroyWindow(window);
    SDL_Quit();
    // Linux: --update-from goes on as --finish-update --headless in this process (its exit code is the finish's).
    if (!restart.empty()) {
      const int r = fm4setup::SetupApp::RestartWith(restart);
      return r ? r : rc;
    }
    return rc;
  }
  fm4setup::SetupApp app(window, scale, options);
  app.SetLogo(logo ? ImTextureID(reinterpret_cast<intptr_t>(logo)) : ImTextureID{}, logo_w, logo_h);
  SDL_ShowWindow(window);

  bool done = false;
  while (!done) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      ImGui_ImplSDL3_ProcessEvent(&event);
      if (event.type == SDL_EVENT_QUIT) done = true;
      if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)) {
        done = app.CanClose();
      }
      if (event.type == SDL_EVENT_DROP_FILE && event.drop.data) app.OnDrop(event.drop.data);
      if (event.type == SDL_EVENT_DROP_COMPLETE) app.OnDropComplete();
      if (event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) app.SetDpiScale(SDL_GetWindowDisplayScale(window));
    }
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
      SDL_Delay(20);
      continue;
    }
    ImGui_ImplSDLGPU3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    app.Frame();
    if (app.WantsQuit()) done = true;
    ImGui::Render();
    ImDrawData* draw = ImGui::GetDrawData();
    SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(gpu);
    SDL_GPUTexture* swapchain = nullptr;
    SDL_WaitAndAcquireGPUSwapchainTexture(cb, window, &swapchain, nullptr, nullptr);
    if (swapchain && draw->DisplaySize.x > 0 && draw->DisplaySize.y > 0) {
      ImGui_ImplSDLGPU3_PrepareDrawData(draw, cb);
      SDL_GPUColorTargetInfo target = {};
      target.texture = swapchain;
      const ImVec4 bg = fm4setup::theme::V(fm4setup::theme::kBackground);
      target.clear_color = SDL_FColor{bg.x, bg.y, bg.z, 1.0f};
      target.load_op = SDL_GPU_LOADOP_CLEAR;
      target.store_op = SDL_GPU_STOREOP_STORE;
      SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cb, &target, 1, nullptr);
      ImGui_ImplSDLGPU3_RenderDrawData(draw, cb, pass);
      SDL_EndGPURenderPass(pass);
    }
    SDL_SubmitGPUCommandBuffer(cb);
  }

  app.Shutdown();
  const std::vector<std::string> restart = app.TakeRestartArgs();
  SDL_WaitForGPUIdle(gpu);
  if (logo) SDL_ReleaseGPUTexture(gpu, logo);
  ImGui_ImplSDL3_Shutdown();
  ImGui_ImplSDLGPU3_Shutdown();
  ImGui::DestroyContext();
  SDL_ReleaseWindowFromGPUDevice(gpu, window);
  SDL_DestroyGPUDevice(gpu);
  SDL_DestroyWindow(window);
  SDL_Quit();  // before the restart: nothing of this window goes into the new setup
  // After an uninstall: this exe and its DLLs go once the process has exited.
  app.HandOff();
  // Linux, after an update's swap: the new setup in this process's place.
  return fm4setup::SetupApp::RestartWith(restart);
}
