// FM4's own menu sounds for FM4ever's pop-ups; see ui_sound.h.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis; the
// event names and cues from the game's Media\audio\UI\ui4audio.xml):
//   Event hashes  The static initialisers from 0x82D3C5A0 to 0x82D400E0 each hash one UI event name with sub_822EAC80(name,
//                 0x20, 0) and keep it in a global: "Hscroll" [0x82E022F0] (0x82D3D57C), "GridScroll_end" [0x82E02758]
//                 (0x82D3D4D4), "Spinner" [0x82E02740] (0x82D3E424), "SpinnerEnd" [0x82E02674] (0x82D3E45C), "Accept"
//                 [0x82E02620] (0x82D3CE44), "Cancel" [0x82E02528] (0x82D3CF24), "PopupError" [0x82E02678]
//                 (0x82D3DC44), "ToggleView" [0x82E02604] (0x82D3E574), "TabLeft" [0x82E02734] (0x82D3E4CC),
//                 "TabRight" [0x82E02534] (0x82D3E504), "Search" [0x82E025B8] (0x82D3E224). ui4audio.xml's <defaults>
//                 give their cues (group UIInGame/UI/Nav): Move, MoveStop, Toggle, Error, Accept, Back, Error, Toggle,
//                 TabLeft, TabRight, Search.
//                 ("Vscroll" is hashed too, [0x82E0251C], but no code reads it.)
//   Fast scroll   The list's page step sub_82627468 (LB / RB on the screens that page): a move plays "TabRight"
//                 on (0x826275B4) or "TabLeft" back (0x826275C0), one row or many; none at an end: "GridScroll_end"
//                 (0x82627604).
//   List step     ForzaUI::CAnimatedScrollingListCtrl's single step back / on (sub_82624588 / sub_82624770; what
//                 CHudOptions, every OPTIONS page, steps its rows with on up / down, and CMenuCtrl's columns): a move
//                 plays "Hscroll" through the control's vtable +0x40 (0x82624948; "TabRight" / "TabLeft" for a
//                 LB / RB list, none for list style 4); no move at the first / last row plays "GridScroll_end"
//                 (0x82624840) unless the scene took the edge event (sub_8299B788) - the list does not wrap (+0x14B,
//                 0 from its ctor), so each press at an end sounds it.
//   Spinner       ForzaUI::CSpinner (vtable 0x8205355C at +0, 0x8205347C at +0xA4), the OPTIONS rows' value: its
//                 input sub_8264F4D8 (+0x30) steps on the menus' left / right actions (0x56 / 0x59, the +0xA4 part's
//                 +0x1C / +0x20) or, with the stick, once per accumulated step; the step back sub_8264D5B8 / on
//                 sub_8264F3E8 plays "Spinner" (0x8264D624 / 0x8264F49C) when the value moved and "SpinnerEnd"
//                 (0x8264D630 / 0x8264F4A8) at its end stop (no wrap): one sound per step, held or not.
//   Accept / back CHudOptions' input sub_8253D878: B plays "Cancel" (0x8253DA70), A "Accept" (0x8253DA9C), both
//                 through the screen's vtable +0x7C before acting; the game's screens and pop-ups read those
//                 two globals in about sixty places each. Its action 0x81 (Y, RESET TO DEFAULT) calls sub_8253CF10,
//                 then plays "Search" (0x8253D914) the same way - every press, whether or not a row changed.
//   Play          A scene's vtable +0x7C (sub_8298A398) and a control's +0x40 (sub_82998A88) both call
//                 CUserInterface4 (sub_822B9418: [0x82DC380C]) vtable +0xF0 (sub_82986BF0: ui, key, hash), which
//                 hands the UI audio at +0x54 to sub_8299BF28(audio, key, hash, no position). Its lookup sub_8299B680
//                 tries the key's scene override (ui4audio.xml <scene_overrides>: post race, trophies, showroom), then
//                 the active override stack (+0x30), then the defaults; key 0, no scene, gives the defaults - the
//                 pop-ups are not a scene of the game's. The UI audio is the game's own mix: its audio options act
//                 on these sounds as on the menus' own (FM4 has MASTER VOLUME, the two music levels, SFX FOCUS and
//                 PLAYBACK SYSTEM; no separate menu-sound level).
//   Thread        sub_822B31F0 ([0x82DC385C]; its only call is in the main loop's step sub_822F74A0 at 0x822F7880,
//                 unconditional, right after sub_8239B338, the guide's per-frame point) is hooked as the per-frame
//                 point on the game's thread, in menus and races.
#include "game/ui_sound.h"
#include "app/dev_tools.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <mutex>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/garage.h"
#include "game/guest_call.h"
#include "game/offline_achievements.h"

FM4_DEV_CVAR_BOOL(fm4_debug_ui_sound_log, false, "FM4",
                  "Test aid: log every FM4 menu sound an FM4ever pop-up asks for and when the game's "
                  "thread starts it");
FM4_DEV_CVAR_INT32(fm4_debug_ui_sound_test, 0, "FM4",
                   "Test aid: this many seconds after the game's first frame, play each of the pop-ups' menu "
                   "sounds in turn, 1.5 s apart (for an audio dump; 0 = off)");

REX_EXTERN(sub_822B9418);  // CUserInterface4
REX_EXTERN(sub_8299B680);  // the UI audio's event lookup (audio, scene key, hash) -> event or 0 (the dev log only)
REX_EXTERN(__imp__sub_822B31F0);

namespace fm4::ui_sound {
namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using Clock = std::chrono::steady_clock;

struct Event {
  const char* name;
  uint32_t hash;  // the global holding the name's hash
};
constexpr Event kEvents[] = {
    {"Hscroll", 0x82E022F0}, {"GridScroll_end", 0x82E02758}, {"Spinner", 0x82E02740},
    {"SpinnerEnd", 0x82E02674}, {"Accept", 0x82E02620},        {"Cancel", 0x82E02528},
    {"PopupError", 0x82E02678}, {"ToggleView", 0x82E02604}, {"TabLeft", 0x82E02734},
    {"TabRight", 0x82E02534}, {"Search", 0x82E025B8},
};
static_assert(std::size(kEvents) == size_t(Sound::kCount));

constexpr uint32_t kUiAudio = 0x54;      // CUserInterface4: the UI audio
constexpr uint32_t kUiPlaySound = 0xF0;  // CUserInterface4's vtable: play (ui, scene key, hash)
constexpr uint32_t kNoScene = 0;         // no scene's override: ui4audio.xml's defaults
constexpr auto kStale = std::chrono::milliseconds(300);
constexpr double kTestGap = 1.5;  // s between the test aid's sounds

struct Queued {
  Sound sound;
  Clock::time_point at;
};
std::mutex g_mutex;
std::array<Queued, 16> g_queue;
size_t g_count = 0;  // under g_mutex
std::atomic<bool> g_pending{false};

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// Starts `sound` through the game's UI audio; false when the game has none yet. With the log on, `found` tells
// whether the UI audio's own lookup (sub_8299B680, read only) has the event.
bool Start(Guest& g, uint8_t* base, Sound sound, bool* found = nullptr) {
  const uint32_t ui = g.Call(sub_822B9418, {});
  const uint32_t audio = Plausible(ui) ? Load32(base, ui + kUiAudio) : 0;
  if (!Plausible(audio)) return false;
  const uint32_t hash = Load32(base, kEvents[size_t(sound)].hash);
  if (!hash) return false;
  if (found) *found = g.Call(sub_8299B680, {audio, kNoScene, hash}) != 0;
  g.CallVirtual(ui, kUiPlaySound, {ui, kNoScene, hash});
  return true;
}

const char* Outcome(bool started, bool found) {
  return !started ? "not started (no UI audio)" : found ? "started" : "asked, but the UI audio has no such event";
}

void Test(Guest& g, uint8_t* base) {
  static Clock::time_point first{};
  static size_t next = 0;
  if (next >= size_t(Sound::kCount)) return;
  const Clock::time_point now = Clock::now();
  if (first == Clock::time_point{}) first = now;
  const double due = REXCVAR_GET(fm4_debug_ui_sound_test) + kTestGap * double(next);
  if (std::chrono::duration<double>(now - first).count() < due) return;
  const Sound sound = Sound(next++);
  bool found = false;
  const bool started = Start(g, base, sound, &found);
  REXLOG_INFO("[ui sound] test: \"{}\" {}", kEvents[size_t(sound)].name, Outcome(started, found));
}

void OnFrame(PPCContext& ctx, uint8_t* base) {
  if (REXCVAR_GET(fm4_debug_ui_sound_test) > 0) {
    Guest g(ctx, base);
    Test(g, base);
  }
  if (!g_pending.load(std::memory_order_acquire)) return;
  std::array<Queued, 16> taken;
  size_t count = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    count = g_count;
    for (size_t i = 0; i < count; ++i) taken[i] = g_queue[i];
    g_count = 0;
    g_pending = false;
  }
  const Clock::time_point now = Clock::now();
  Guest g(ctx, base);
  for (size_t i = 0; i < count; ++i) {
    const Queued& q = taken[i];
    const char* name = kEvents[size_t(q.sound)].name;
    if (now - q.at > kStale) {
      if (REXCVAR_GET(fm4_debug_ui_sound_log)) {
        REXLOG_INFO("[ui sound] \"{}\" dropped: {:.0f} ms old", name, Ms(now - q.at));
      }
      continue;
    }
    const bool log = REXCVAR_GET(fm4_debug_ui_sound_log);
    bool found = false;
    const bool started = Start(g, base, q.sound, log ? &found : nullptr);
    if (log) REXLOG_INFO("[ui sound] \"{}\" {} ({:.1f} ms after the ask)", name, Outcome(started, found), Ms(now - q.at));
  }
}

}  // namespace

void Play(Sound sound) {
  if (int(sound) < 0 || sound >= Sound::kCount) return;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_count < g_queue.size()) g_queue[g_count++] = {sound, Clock::now()};
    g_pending = true;
  }
  if (REXCVAR_GET(fm4_debug_ui_sound_log)) REXLOG_INFO("[ui sound] asked: \"{}\"", kEvents[size_t(sound)].name);
}

}  // namespace fm4::ui_sound

// The game's thread, once a frame (the main loop's step): the pop-ups' sounds first; the offline
// achievements' per-frame work after the step (its guest calls before it crashed the step's
// clearing of its string list at the start).
REX_HOOK_RAW(sub_822B31F0) {
  fm4::ui_sound::OnFrame(ctx, base);
  __imp__sub_822B31F0(ctx, base);
  fm4::offline_achievements::OnFrame(ctx, base);
  fm4::garage::RaceSaveTest(ctx, base);  // development test aid; nothing in the end-user build
}
