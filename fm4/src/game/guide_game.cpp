// The in-game guide's reach into the game; see guide_game.h.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_8239B338  the main loop's step drains the system notifications into FM4's events (called once a frame from
//                 sub_822F74A0, in menus and races): hooked here as the guide's per-frame point on the game's thread.
//   sub_8251BCD0  the active user's CForzaProfile, or 0; its property tree is loaded while profile+0x18 != 0.
//   sub_82385178  the profile's generic getter (out variant, profile, path); the variant's value at +8, its type at
//                 +0x10 (-1 empty); sub_8234F198 frees it.
//   0x8200F72C    the MASTER VOLUME path literal, as sub_823ED7A8 (the audio options' apply) reads it.
//   sub_82947E40  a float variant (out, f1).
//   sub_824058B0  the profile's setter (profile, path, variant): what the AUDIO page's slider (sub_825103B0, through
//                 sub_8250B8B0 and sub_8240EBA0) writes with; the page then frees the variant and runs
//                 sub_823ED7A8(profile), which reads the audio options back and gives them to the audio manager.
#include "game/guide_game.h"

#include <atomic>
#include <mutex>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/benchmark_results.h"
#include "game/guest_call.h"
#include "game/mode_select_options.h"
#include "game/guide_walk.h"
#include "game/quit_game.h"
#include "gpu/render_rate.h"

REX_EXTERN(sub_8251BCD0);  // the active user's CForzaProfile, or 0
REX_EXTERN(sub_82385178);  // the profile's getter (out, profile, path)
REX_EXTERN(sub_8234F198);  // a variant freed
REX_EXTERN(sub_82947E40);  // a float variant (out, f1)
REX_EXTERN(sub_824058B0);  // the profile's setter (profile, path, variant)
REX_EXTERN(sub_823ED7A8);  // the audio options applied (profile)
REX_EXTERN(sub_824D4778);  // the active user's profile saved (game, user -1, saving notice)
REX_EXTERN(sub_822B9418);  // the UI (CUserInterface4)
REX_EXTERN(sub_82519BE0);  // a screen holds its input back (screen): the HUD's START is not read then
REX_EXTERN(sub_822D5438);  // the game mode's own pause (mode + 0x10): its pause scene 708 instead of 925
REX_EXTERN(sub_825B7650);  // CPauseMenu: a pop-up's answer (screen, pop-up id, _, result)
REX_EXTERN(sub_82999FA8);  // the play state's object ([0x82DC3830])
REX_EXTERN(sub_82406580);  // the play state set (state, 1 playing / 0 paused)
REX_EXTERN(__imp__sub_8239B338);
REX_EXTERN(__imp__sub_8252F1A0);
REX_EXTERN(__imp__sub_82522B28);
REX_EXTERN(sub_825C5CC8);  // CReplayHud's EXIT (hud + 0x16C)
REX_EXTERN(__imp__sub_825C5B78);
REX_EXTERN(__imp__sub_825BC658);
REX_EXTERN(sub_825D9470);  // CPreRace: a menu item chosen (screen, item, _, data)
REX_EXTERN(__imp__sub_825C6410);
REX_EXTERN(__imp__sub_825DE080);

namespace fm4::guide_game {
namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;

constexpr uint32_t kMasterVolumePath = 0x8200F72C;
constexpr uint32_t kVariantBytes = 0x20, kVariantValue = 8, kVariantType = 0x10;

std::atomic<bool> g_watch{false};
std::atomic<float> g_volume{-1.0f};
std::atomic<float> g_wanted{-1.0f};  // a value to set, or negative
int g_path_ok = -1;                  // the path literal checked (game thread): 1 it is MASTER VOLUME's

bool Loaded(const uint8_t* base, uint32_t profile) { return profile && base[profile + 0x18] != 0; }

// The path literal names MASTER VOLUME (checked once, so a different image never has its profile written).
bool PathOk(const uint8_t* base) {
  if (g_path_ok < 0) {
    std::string path;
    for (uint32_t i = 0; i < 64 && base[kMasterVolumePath + i]; ++i) path.push_back(char(base[kMasterVolumePath + i]));
    g_path_ok = path.find("MasterVolume") != std::string::npos ? 1 : 0;
    REXLOG_INFO("[guide] master volume path \"{}\"{}", path, g_path_ok ? "" : ": not MASTER VOLUME's, left alone");
  }
  return g_path_ok == 1;
}

float ReadVolume(Guest& g, uint32_t profile) {
  const uint32_t out = g.Alloc(kVariantBytes);
  g.Call(sub_82385178, {out, profile, kMasterVolumePath});
  const int32_t type = int32_t(Load32(g.base(), out + kVariantType));
  const float value = type == -1 ? -1.0f : std::bit_cast<float>(Load32(g.base(), out + kVariantValue));
  g.Call(sub_8234F198, {out});
  g.Reset();
  return value;
}

// ---- The walk to the main menu --------------------------------------------------------------------------------------
// Guest pieces (FM4ever's own analysis, default.xex 0.0.4.8):
//   CUserInterface4 (sub_822B9418) vtable +0x40 goes to a scene (ui, owner's handle, scene, 0, 0xFFFF); +0x64 goes
//                   back down the stack to a scene (ui, owner's handle, scene, 1, 0) - the career home's SELECT
//                   (sub_82520400) goes to scene 0x6B so; here to the front end's 0xDD (the mode select).
//   sub_8252F1A0    the menu screens' shared input tail (screen, input): runs every frame on the screen that has
//                   the controller; its B closes the screen (+0x38). The walk's step down the stack runs here.
//   CHud's input    sub_82522B28 (hud, input): START (action 0x4C) goes to the pause menu, scene 0x91
//                   (925_PAUSE_MENU; 0x87, 708_PAUSE, where sub_822D5438(mode + 0x10) says the mode pauses itself),
//                   unless sub_82519BE0(hud) holds it back. The handle at +0x114.
//   CPauseMenu      its QUIT RACE (item 8) asks QUIT RACE? (pop-up id 0); the answer runs sub_825B7650(screen, 0,
//                   _, result) with the button at result+12, 0 = OK: the race is ended as by OK. Its RESUME (and B /
//                   START): the play state 1 (sub_82406580(sub_82999FA8([0x82DC3830]), 1)), the screen closed (+0x38).
//   sub_824D4778    the profile saved (game [0x82DC3828], -1, notice): what the AUDIO page runs on leaving.
//   CReplayHud      (vtable 0x8204416C, scene 0xD3) input sub_825C5B78 (hud, input), every frame of a replay. Its
//                   bar's EXIT is sub_825C5CC8(hud + 0x16C): goes from the screen (handle at +0x16C - 0x58 = +0x114)
//                   to scene 0xEC (the replay unloaded, back to the replay theater) when sub_8249ABE8([0x82DDB45C])
//                   says so, else 0xCF (the race's results).
//   CPopupLoadSaveReplay  the replay theater (made by sub_824B3FB0), input sub_825BC658 (screen, input); no shared
//                   tail: its B (action 0x45, read once the list has a selection) leaves it - for My Profile, out of
//                   the replay's game mode - so the walk presses B there (the benchmark leaves it the same way).
//   The paint shop's editors: CPaintMenu 0x820275DC, CLiveryColorSelect 0x820279A4, CLiveryLayerSelect 0x82027AAC,
//                   CLiveryVinylSelect 0x82027BAC, CLiveryLayerPosition 0x82028144 (the five classes whose
//                   constructors run sub_824B1FB8, CLiverySaveOnExit, vtable 0x82024A74), and the pop-ups over them,
//                   CLiverySaveOptionsPopup 0x8202834C and CPopupColorSliders 0x8202866C: their B goes through the
//                   livery's save-on-exit flow, which the walk's step down the stack would skip; no walk from them.
//   [0x82DC3828] + 0x10  the game mode: 7 split screen, 0x12 an online session (sub_8252B580 tears it down on
//                   leaving), 24 a replay from the theater.
//   CPreRace        the pre-race menu (scene 0xD0; vtable 0x82043F3C, .?AVCPreRace@ForzaUI@@): its input sub_825C6410
//                   hands everything to its list (+0x164, vtable +0x30), never through the shared tail. Its items
//                   (set up in sub_825D0868, labels by string id): 0 IDS_RaceMenu, 1 IDS_Audio, 2 IDS_Hire/
//                   FireDriverMenu, 3 IDS_HUD, 4 IDS_HeadTracking, 5 IDS_GridMenu, 6 IDS_LoadSetupMenu, 7
//                   IDS_AssistsMenu, 8 IDS_Tune_Car, 9 IDS_QuitRaceMenu (the last). A chosen item reaches vtable slot
//                   30, sub_825D9470(screen, item, _, data; data + 12 = 0 for a press). QUIT RACE (9) asks nothing:
//                   it goes from the screen to scene 0xEC (the race unloaded, as the replays' EXIT; arg 0x82024B78),
//                   or to scene 3 when the header's kind (sub_8251BA08()[0]) is 9, or 0x29 when sub_826D1D48(screen);
//                   then hides the menu and takes its input away. The player's log shows the same, D0 -> EC -> E
//                   within seconds (7 times). The walk chooses QUIT RACE so, then walks down.
using Clock = std::chrono::steady_clock;
constexpr uint32_t kGameObject = 0x82DC3828, kPlayObject = 0x82DC3830, kHandle = 0x114;
constexpr uint32_t kCloseScene = 0x38, kGoToScene = 0x40, kBackToScene = 0x64;
constexpr uint32_t kModeSelectScene = 0xDD, kPauseScene = 0x91, kOwnPauseScene = 0x87;
constexpr int64_t kRecentMs = 300, kWalkMs = 60000, kStepMs = 2500;
constexpr uint32_t kModeOffset = 0x10, kSplitScreenMode = 7, kOnlineMode = 0x12;
constexpr uint32_t kReplayExit = 0x16C;
constexpr uint16_t kPadB = 0x2000;              // X_INPUT_GAMEPAD_B
constexpr int64_t kTheaterSettleMs = 1500, kPressMs = 150;
constexpr int64_t kArriveMs = 1000;  // the mode select's input this long without a break: arrived
constexpr int kMaxSteps = 4;
constexpr uint32_t kPreRaceVtable = 0x82043F3C, kPreRaceQuitItem = 9;
constexpr uint32_t kPostRaceVtable = 0x82044444;          // ForzaUI::CPostRace, the results (scene 0xCF)
constexpr uint32_t kUnloadingScene = 0xEC, kUnloadingArg = 0x82024B78;
constexpr int64_t kNoProgressMs = 15000;  // no new screen and no step this long: the walk stops
constexpr uint32_t kPaintScreens[] = {0x820275DC, 0x820279A4, 0x82027AAC, 0x82027BAC,
                                      0x82028144, 0x8202834C, 0x8202866C};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

std::atomic<int64_t> g_tail_at{0}, g_hud_at{0}, g_pause_at{0};  // ms: the menu tail / HUD / pause menu took input
std::atomic<int64_t> g_paint_at{0};    // ms: a paint-shop editor's tail ran
std::atomic<int64_t> g_replay_at{0};   // ms: a replay's HUD took input
std::atomic<int64_t> g_theater_at{0};  // ms: the replay theater took input
std::atomic<int64_t> g_prerace_at{0};  // ms: the pre-race menu took input
std::atomic<int64_t> g_press_until{0}; // ms: the walk holds B until then
std::atomic<uint32_t> g_mode{0};       // the game mode, read each frame
int64_t g_theater_since = 0;           // game thread: the theater's input has run since
std::atomic<int> g_request{0};                                   // a Goal the guide asked for
std::atomic<bool> g_walking{false};
std::atomic<bool> g_guide_open{false};      // the guide shows
std::atomic<bool> g_pause_before{false};    // FM4's pause menu was up when the guide opened
std::atomic<bool> g_pause_ours{false};      // FM4's pause menu came up with the guide (its system-UI pause)
std::atomic<int64_t> g_resume_at{0};        // ms: the guide closed: that pause menu resumes the race then
std::atomic<bool> g_save_wanted{false};
// Game thread.
enum class Stage { kLeaveRace, kQuitAnswered, kLeaveReplay, kLeavePreRace, kDown };
Goal g_goal = Goal::kNone;
Stage g_stage = Stage::kDown;
int64_t g_started = 0, g_stage_at = 0, g_step_at = 0;
int g_steps = 0;
fm4::guide_walk::Steady g_tail_steady;  // the screen whose shared tail runs, and since when
fm4::guide_walk::Steady g_postrace_steady;  // the results screen's input, and since when
std::atomic<int64_t> g_postrace_at{0};      // ms: the results screen took input
int64_t g_postrace_step_at = 0;
int g_postrace_steps = 0;
int64_t g_progress_at = 0;     // the walk last saw a new screen take input, or acted
uint32_t g_last_screen = 0;    // the screen that took input last (any of the hooks)

// A screen took input (game thread): a new one is the walk's progress.
void Note(uint32_t screen) {
  if (screen == g_last_screen) return;
  g_last_screen = screen;
  g_progress_at = NowMs();
}
int64_t g_up_since = 0;                 // the mode select's input has run without a break since (0: not up)

bool Recent(const std::atomic<int64_t>& at) { return NowMs() - at.load(std::memory_order_relaxed) < kRecentMs; }

const char* NameOf(Goal goal) {
  switch (goal) {
    case Goal::kMainMenu: return "MAIN MENU";
    case Goal::kOptions: return "OPTIONS";
    default: return "nothing";
  }
}

void SetStage(Stage stage) {
  g_stage = stage;
  g_stage_at = NowMs();
  g_progress_at = NowMs();
  g_step_at = 0;
  g_steps = 0;
}

// The black cover over the walk (guide_walk.h Cover): any thread.
std::mutex g_cover_mutex;
fm4::guide_walk::Cover g_cover;
int64_t g_options_wait = 0;  // game thread: OPTIONS asked of the mode select at; the cover lifts once My Profile is up

void StartCover() {
  std::lock_guard lock(g_cover_mutex);
  g_cover.Start(NowMs());
}

// FM4's loading screen over the black: the benchmark's cover
// (app\benchmark_results.cpp), the one FM4 shows going back to the menus - its
// logo, its spinner and its line - shown once the screen is black, faded out
// (0.3 s) as the walk ends. My Profile's OPTIONS is a menu too: the same line.
constexpr const char* kLoadingMenusText = "LOADING MENUS. PLEASE WAIT...";
std::atomic<bool> g_loading_shown{false};

void FinishCover(const char* why) {
  std::lock_guard lock(g_cover_mutex);
  if (g_loading_shown.exchange(false)) fm4::benchmark_results::HideCover();
  if (!g_cover.Quiet(NowMs())) return;
  g_cover.Finish(NowMs());
  REXLOG_INFO("[guide] the walk's cover lifts: {}", why);
}

bool CoverBlack() {
  std::lock_guard lock(g_cover_mutex);
  return g_cover.Black(NowMs());
}

bool CoverStarted() {
  std::lock_guard lock(g_cover_mutex);
  return g_cover.Quiet(NowMs());
}

void EndWalk(const char* why, bool arrived_at_options = false) {
  REXLOG_INFO("[guide] walk to {}: {} ({} ms)", NameOf(g_goal), why, NowMs() - g_started);
  g_goal = Goal::kNone;
  g_walking = false;
  if (arrived_at_options) {
    g_options_wait = NowMs();  // the cover stays until My Profile's OPTIONS has come up
  } else {
    FinishCover(why);
  }
}

// The race's HUD opens the pause menu, as its START does.
bool OpenPauseMenu(Guest& g, uint32_t hud) {
  if (g.Call(sub_82519BE0, {hud}) & 0xFF) return false;
  const uint8_t* base = g.base();
  const uint32_t game = Load32(base, kGameObject);
  const bool own = game && (g.Call(sub_822D5438, {game + 0x10}) & 0xFF);
  const uint32_t ui = g.Call(sub_822B9418, {});
  if (!ui) return false;
  g.CallVirtual(ui, kGoToScene, {ui, Load32(base, hud + kHandle), own ? kOwnPauseScene : kPauseScene, 0, 0xFFFF});
  return true;
}

// The game's thread, once a frame: the walk started and carried on; the profile saved when asked.
void WalkFrame(PPCContext& ctx, uint8_t* base) {
  if (fm4::mode_select_options::Up()) {
    if (!g_up_since) g_up_since = NowMs();
  } else {
    g_up_since = 0;
  }
  const uint32_t game_object = Load32(base, kGameObject);
  g_mode.store(game_object ? Load32(base, game_object + kModeOffset) : 0, std::memory_order_relaxed);
  // OPTIONS asked of the mode select: the cover lifts once My Profile (OPTIONS) has the controller steadily.
  if (g_options_wait && ((!fm4::mode_select_options::Up() && g_tail_steady.For(NowMs(), 700)) ||
                         NowMs() - g_options_wait > 6000)) {
    g_options_wait = 0;
    FinishCover("at OPTIONS");
  }
  // The walk starts once the cover is black (nothing of it is seen).
  // The cover lifted by itself (its 65 s): FM4's loading screen goes with it.
  if (g_loading_shown.load() && !CoverStarted()) FinishCover("the cover's own time");
  const int request = (g_request.load() && (!CoverStarted() || CoverBlack())) ? g_request.exchange(0) : 0;
  if (request && CoverStarted() && !g_loading_shown.exchange(true)) {
    fm4::benchmark_results::ShowCover(kLoadingMenusText);
  }
  if (request && g_goal == Goal::kNone) {
    g_goal = Goal(request);
    g_started = NowMs();
    g_postrace_steps = 0;
    g_postrace_step_at = 0;
    const bool replay = Recent(g_replay_at);
    const bool prerace = !replay && Recent(g_prerace_at);
    const bool race = !replay && !prerace && (Recent(g_hud_at) || Recent(g_pause_at));
    SetStage(replay    ? Stage::kLeaveReplay
             : prerace ? Stage::kLeavePreRace
             : race    ? Stage::kLeaveRace
                       : Stage::kDown);
    REXLOG_INFO("[guide] walk to {}: {}", NameOf(g_goal),
                replay    ? "leaving the replay first"
                : prerace ? "the pre-race menu's QUIT RACE first"
                : race    ? "leaving the race first"
                          : "down to the mode select");
  }
  if (g_goal != Goal::kNone) {
    if (NowMs() - g_started > kWalkMs) {
      EndWalk("given up (60 s)");
    } else if (NowMs() - g_progress_at > kNoProgressMs) {
      EndWalk("no progress (15 s): stopped where it is");
    } else if (g_stage == Stage::kQuitAnswered && (!fm4::gpu::GameHasRaceWorld() || Recent(g_tail_at))) {
      REXLOG_INFO("[guide] walk to {}: the race left ({} ms)", NameOf(g_goal), NowMs() - g_stage_at);
      SetStage(Stage::kDown);
    } else if (g_stage == Stage::kLeaveReplay && g_step_at && !Recent(g_replay_at)) {
      REXLOG_INFO("[guide] walk to {}: the replay left ({} ms)", NameOf(g_goal), NowMs() - g_stage_at);
      SetStage(Stage::kDown);
    } else if (g_stage == Stage::kLeavePreRace && g_step_at && !Recent(g_prerace_at)) {
      REXLOG_INFO("[guide] walk to {}: the pre-race menu left ({} ms)", NameOf(g_goal), NowMs() - g_stage_at);
      SetStage(Stage::kDown);
    } else if (g_stage == Stage::kLeavePreRace && NowMs() - g_stage_at > 10000) {
      EndWalk("the pre-race menu did not take QUIT RACE (10 s)");
    } else if (g_stage == Stage::kDown && g_up_since && NowMs() - g_up_since >= kArriveMs) {
      // The mode select has kept the controller for a second: the game's own scene changes are over. Free Play's sub
      // list open (the way the player came): B goes back up to the top list, as the player's B does.
      if (fm4::mode_select_options::OpenLevels() > 1) {
        if (NowMs() - g_step_at >= kStepMs && g_steps < kMaxSteps) {
          ++g_steps;
          g_step_at = NowMs();
          g_press_until.store(NowMs() + kPressMs, std::memory_order_relaxed);
          REXLOG_INFO("[guide] walk to {}: B on the mode select's sub list (step {})", NameOf(g_goal), g_steps);
        } else if (g_steps >= kMaxSteps && NowMs() - g_step_at >= kStepMs) {
          EndWalk("the mode select's sub list stayed open");
        }
      } else {
        const bool options = g_goal == Goal::kOptions;
        if (options) fm4::mode_select_options::RequestOptions();
        EndWalk("at the mode select", options);
      }
    } else if (g_stage == Stage::kLeaveRace && NowMs() - g_stage_at > 10000) {
      EndWalk("the pause menu did not open (10 s)");
    } else if (g_stage == Stage::kLeaveReplay && NowMs() - g_stage_at > 10000) {
      EndWalk("the replay did not take EXIT (10 s)");
    }
  }
  if (g_save_wanted.load() && !fm4::quit_game::Saving()) {
    g_save_wanted = false;
    Guest g(ctx, base);
    if (const uint32_t game = Load32(base, kGameObject)) {
      g.Call(sub_824D4778, {game, 0xFFFFFFFFu, 0});
      REXLOG_INFO("[guide] profile saved (master volume)");
    }
  }
}

void OnFrame(PPCContext& ctx, uint8_t* base) {
  WalkFrame(ctx, base);
  const float wanted = g_wanted.exchange(-1.0f);
  if (!g_watch.load() && wanted < 0.0f) return;
  Guest g(ctx, base);
  const uint32_t profile = g.Call(sub_8251BCD0, {});
  if (!Loaded(base, profile) || !PathOk(base)) {
    g_volume = -1.0f;
    return;
  }
  if (wanted >= 0.0f) {
    const float volume = std::clamp(wanted, 0.0f, 1.0f);
    const uint32_t variant = g.Alloc(kVariantBytes);
    g.Call(sub_82947E40, {variant}, double(volume));
    g.Call(sub_824058B0, {profile, kMasterVolumePath, variant});
    g.Call(sub_8234F198, {variant});
    g.Reset();
    g.Call(sub_823ED7A8, {profile});
    REXLOG_INFO("[guide] master volume {:.2f}", volume);
  }
  const float value = ReadVolume(g, profile);
  g_volume = std::isfinite(value) ? value : -1.0f;
}

}  // namespace

void WatchMasterVolume(bool on) { g_watch = on; }
float MasterVolume() { return g_volume.load(); }
void SetMasterVolume(float volume) {
  g_wanted = std::clamp(volume, 0.0f, 1.0f);
  g_volume = std::clamp(volume, 0.0f, 1.0f);  // shown at once; the next read confirms it
}
void SaveProfileSoon() { g_save_wanted = true; }

bool InRace() {
  return Recent(g_hud_at) || Recent(g_pause_at) || (fm4::gpu::GameHasRaceWorld() && !fm4::gpu::GameIsReplay() &&
                                                    fm4::gpu::GameWorldMode() == 2);
}

bool SplitOrOnline() {
  const uint32_t mode = g_mode.load(std::memory_order_relaxed);
  return mode == kSplitScreenMode || mode == kOnlineMode;
}

uint16_t InjectedButtons() { return NowMs() < g_press_until.load(std::memory_order_relaxed) ? kPadB : 0; }

const char* WalkUnavailable() {
  if (g_walking.load()) return "a walk is on";
  if (fm4::quit_game::Saving()) return "the game saves";
  if (SplitOrOnline()) return "split screen or online";
  if (Recent(g_paint_at)) return "a paint shop editor";
  if (Recent(g_tail_at) || Recent(g_hud_at) || Recent(g_pause_at) || Recent(g_replay_at) || Recent(g_theater_at) ||
      Recent(g_prerace_at) || fm4::mode_select_options::Up()) {
    return nullptr;
  }
  return "no screen the walk knows takes input (a loading screen, ...)";
}

bool WalkAvailable() { return WalkUnavailable() == nullptr; }

const char* OptionsUnavailable() {
  if (const char* why = WalkUnavailable()) return why;
  // OPTIONS can't bring the player back to the pre-race menu: the walk quits the race to get there, and the menu has
  // its own AUDIO, HUD and HEAD TRACKING pages.
  if (Recent(g_prerace_at) && !fm4::mode_select_options::Up()) return "the pre-race menu (its own option pages)";
  return nullptr;
}

bool Walk(Goal goal) {
  if (goal == Goal::kNone || g_walking.exchange(true)) return false;
  // Covered unless the mode select is up already (nothing of the walk to hide there).
  const bool cover = !fm4::mode_select_options::Up();
  if (cover) StartCover();
  g_request = int(goal);
  return cover;
}

float CoverAlpha() {
  std::lock_guard lock(g_cover_mutex);
  return g_cover.Alpha(NowMs());
}

bool CoverDone() {
  std::lock_guard lock(g_cover_mutex);
  return g_cover.Done(NowMs());
}

bool WalkQuiet() {
  std::lock_guard lock(g_cover_mutex);
  return g_cover.Quiet(NowMs());
}

void GuideOpened() {
  g_pause_before = Recent(g_pause_at);
  g_pause_ours = false;
  g_resume_at = 0;
  g_guide_open = true;
}

void GuideClosed(bool resume) {
  g_guide_open = false;
  // A moment after the close: the game has had the system UI's "down" (sent 100 ms after it) by then.
  g_resume_at = resume && g_pause_ours.load() ? NowMs() + 250 : 0;
  if (!resume) g_pause_ours = false;
}

void OnPauseMenuInput(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  g_pause_at.store(NowMs(), std::memory_order_relaxed);
  Note(screen);
  // The game paused the race itself as the guide opened (its system-UI pause): this pause menu is the guide's.
  if (g_guide_open.load() && !g_pause_before.load()) g_pause_ours = true;
  // The guide closed with nothing to do: the race goes on, as the
  // pause menu's RESUME does it - the play state back to 1, the screen closed.
  if (const int64_t at = g_resume_at.load(); at && NowMs() >= at && g_goal == Goal::kNone) {
    g_resume_at = 0;
    if (g_pause_ours.exchange(false) && NowMs() - at < 3000 && !g_guide_open.load()) {
      Guest g(ctx, base);
      const uint32_t state = g.Call(sub_82999FA8, {Load32(base, kPlayObject)});
      if (state) g.Call(sub_82406580, {state, 1});
      if (const uint32_t ui = g.Call(sub_822B9418, {})) g.CallVirtual(ui, kCloseScene, {ui, Load32(base, screen + kHandle)});
      REXLOG_INFO("[guide] the race goes on: the pause menu the guide brought closed");
      return;
    }
  }
  if (g_goal == Goal::kNone || g_stage != Stage::kLeaveRace || fm4::quit_game::Saving()) return;
  // QUIT RACE? answered OK, as the pop-up's first button does.
  Guest g(ctx, base);
  const uint32_t result = g.Alloc(16);
  for (uint32_t i = 0; i < 16; i += 4) fm4::guest::Store32(base, result + i, 0);
  REXLOG_INFO("[guide] walk to {}: QUIT RACE (pause menu {:08X})", NameOf(g_goal), screen);
  g.Call(sub_825B7650, {screen, 0, 0, result});
  SetStage(Stage::kQuitAnswered);
}

// The race's HUD takes input (game thread): the walk opens the pause menu.
void OnHudInput(PPCContext& ctx, uint8_t* base, uint32_t hud) {
  g_hud_at.store(NowMs(), std::memory_order_relaxed);
  Note(hud);
  if (g_goal == Goal::kNone || g_stage != Stage::kLeaveRace || NowMs() - g_step_at < kStepMs) return;
  Guest g(ctx, base);
  if (OpenPauseMenu(g, hud)) {
    g_step_at = NowMs();
    REXLOG_INFO("[guide] walk to {}: the pause menu opened", NameOf(g_goal));
  }
}

// A menu screen's input tail (game thread): the walk's step back down the stack to the mode select.
void OnMenuTail(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  g_tail_at.store(NowMs(), std::memory_order_relaxed);
  g_tail_steady.Seen(screen, NowMs());
  Note(screen);
  if (screen) {
    const uint32_t vtable = Load32(base, screen);
    for (const uint32_t paint : kPaintScreens) {
      if (vtable == paint) {
        g_paint_at.store(NowMs(), std::memory_order_relaxed);
        return;
      }
    }
  }
  if (g_goal == Goal::kNone || g_stage != Stage::kDown || fm4::mode_select_options::Up()) return;
  if (fm4::quit_game::Saving() || NowMs() - g_step_at < kStepMs) return;
  // Only from a screen that has had the controller steadily (the game's own scene changes after a quit are over), and
  // never while a race's world is loaded (its screens leave through the race's own QUIT, not down the stack).
  if (!g_tail_steady.For(NowMs()) || fm4::gpu::GameHasRaceWorld()) return;
  if (g_steps >= kMaxSteps) {
    EndWalk("the mode select did not come (4 steps)");
    return;
  }
  Guest g(ctx, base);
  const uint32_t ui = g.Call(sub_822B9418, {});
  if (!ui) return;
  ++g_steps;
  g_step_at = NowMs();
  REXLOG_INFO("[guide] walk to {}: back to the mode select from screen {:08X} (vtable {:08X}, step {})",
              NameOf(g_goal), screen, screen ? Load32(base, screen) : 0, g_steps);
  g.CallVirtual(ui, kBackToScene, {ui, Load32(base, screen + kHandle), kModeSelectScene, 1, 0});
}

// A replay's HUD takes input (game thread): the walk takes its EXIT.
void OnReplayInput(PPCContext& ctx, uint8_t* base, uint32_t hud) {
  g_replay_at.store(NowMs(), std::memory_order_relaxed);
  Note(hud);
  if (!hud || g_goal == Goal::kNone || g_stage != Stage::kLeaveReplay) return;
  if (fm4::quit_game::Saving() || (g_step_at && NowMs() - g_step_at < kStepMs)) return;
  g_step_at = NowMs();
  ++g_steps;
  REXLOG_INFO("[guide] walk to {}: the replay's EXIT (HUD {:08X}, step {})", NameOf(g_goal), hud, g_steps);
  Guest g(ctx, base);
  g.Call(sub_825C5CC8, {hud + kReplayExit});
}

// The pre-race menu takes input (game thread): the walk chooses its QUIT RACE, as the player would.
void OnPreRaceInput(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  g_prerace_at.store(NowMs(), std::memory_order_relaxed);
  Note(screen);
  if (!screen || g_goal == Goal::kNone || g_stage != Stage::kLeavePreRace) return;
  if (fm4::quit_game::Saving() || (g_step_at && NowMs() - g_step_at < kStepMs)) return;
  if (Load32(base, screen) != kPreRaceVtable) return;
  g_step_at = NowMs();
  ++g_steps;
  REXLOG_INFO("[guide] walk to {}: the pre-race menu's QUIT RACE ({:08X}, step {})", NameOf(g_goal), screen, g_steps);
  Guest g(ctx, base);
  const uint32_t data = g.Alloc(16);
  for (uint32_t i = 0; i < 16; i += 4) fm4::guest::Store32(base, data + i, 0);  // +12 = 0: a press
  g.Call(sub_825D9470, {screen, kPreRaceQuitItem, 0, data});
}

// The results screen takes input (game thread): a quit race or a replay's EXIT can land there with the race's world
// still loaded (Hot Lap, QUIT RACE -> scene 0xCF, its replay running behind). Once it
// has settled, the walk leaves it as its own handler's unloading branch does (sub_825DC560 at 0x825DC804, and the
// pre-race menu's QUIT RACE, and the replays' EXIT): from the screen to scene 0xEC, which unloads the race and goes
// back to the menus; then down to the mode select. Not during the unload itself: it only acts on the results' input.
void OnPostRaceInput(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  const int64_t now = NowMs();
  g_postrace_at.store(now, std::memory_order_relaxed);
  g_postrace_steady.Seen(screen, now);
  Note(screen);
  if (!screen || g_goal == Goal::kNone) return;
  if (g_stage != Stage::kQuitAnswered && g_stage != Stage::kDown && g_stage != Stage::kLeaveReplay) return;
  if (fm4::quit_game::Saving() || Load32(base, screen) != kPostRaceVtable) return;
  if (!g_postrace_steady.For(now, 1000)) return;
  if (g_postrace_step_at && now - g_postrace_step_at < kStepMs) return;
  if (g_postrace_steps >= 3) {
    EndWalk("the results screen was not left (3 tries)");
    return;
  }
  ++g_postrace_steps;
  REXLOG_INFO("[guide] walk to {}: the results screen {:08X} left for the menus (try {})", NameOf(g_goal), screen,
              g_postrace_steps);
  Guest g(ctx, base);
  const uint32_t ui = g.Call(sub_822B9418, {});
  if (!ui) return;
  g.CallVirtual(ui, kGoToScene, {ui, Load32(base, screen + kHandle), kUnloadingScene, kUnloadingArg, 0xFFFFFFFFu});
  if (g_stage != Stage::kDown) SetStage(Stage::kDown);
  g_postrace_step_at = now;
  g_progress_at = now;
}

// The replay theater takes input (game thread): the walk presses B there once it has settled, again while it stays.
void OnTheaterInput(uint32_t screen) {
  const int64_t now = NowMs();
  if (now - g_theater_at.load(std::memory_order_relaxed) >= kRecentMs) g_theater_since = now;
  g_theater_at.store(now, std::memory_order_relaxed);
  Note(screen);
  if (!screen || g_goal == Goal::kNone || g_stage != Stage::kDown || fm4::quit_game::Saving()) return;
  if (now - g_theater_since < kTheaterSettleMs || now - g_step_at < kStepMs) return;
  g_step_at = now;
  g_press_until.store(now + kPressMs, std::memory_order_relaxed);
  REXLOG_INFO("[guide] walk to {}: B on the replay theater {:08X}", NameOf(g_goal), screen);
}

}  // namespace fm4::guide_game

// CReplayHud's input (r3 the HUD, r4 its input).
REX_HOOK_RAW(sub_825C5B78) {
  fm4::guide_game::OnReplayInput(ctx, base, ctx.r3.u32);
  __imp__sub_825C5B78(ctx, base);
}

// CPreRace's input, the pre-race menu (r3 the screen, r4 its input).
REX_HOOK_RAW(sub_825C6410) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_825C6410(ctx, base);
  fm4::guide_game::OnPreRaceInput(ctx, base, screen);
}

// CPostRace's input, the results (r3 the screen, r4 its input).
REX_HOOK_RAW(sub_825DE080) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_825DE080(ctx, base);
  fm4::guide_game::OnPostRaceInput(ctx, base, screen);
}

// CPopupLoadSaveReplay's input, the replay theater (r3 the screen, r4 its input).
REX_HOOK_RAW(sub_825BC658) {
  fm4::guide_game::OnTheaterInput(ctx.r3.u32);
  __imp__sub_825BC658(ctx, base);
}

// The menu screens' shared input tail (r3 the screen, r4 its input).
REX_HOOK_RAW(sub_8252F1A0) {
  fm4::guide_game::OnMenuTail(ctx, base, ctx.r3.u32);
  __imp__sub_8252F1A0(ctx, base);
}

// CHud's input (r3 the HUD, r4 its input).
REX_HOOK_RAW(sub_82522B28) {
  fm4::guide_game::OnHudInput(ctx, base, ctx.r3.u32);
  __imp__sub_82522B28(ctx, base);
}

// The main loop's notification drain: the guide's per-frame work on the game's thread first.
REX_HOOK_RAW(sub_8239B338) {
  fm4::guide_game::OnFrame(ctx, base);
  __imp__sub_8239B338(ctx, base);
}
