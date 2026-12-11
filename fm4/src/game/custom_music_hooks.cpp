// The custom-music player's hooks in the game. Two ways step
// FM4's own music aside where the player's music owns the context (app\custom_music_host.h Owns):
//
// - The Xbox 360's: sub_822A5C30 is XMPTitleHasPlaybackControl (out = 1 when the title has the music). FMOD's Xbox
//   360 output plugin asks it once a second (sub_822A5C98) and mutes its music category while the answer is 0.
//   The SDK's XMP always answers "the title".
// - The music levels: CAudioEngine (vtable 0x82007D7C, the object at 0x82DC3868) keeps MENU MUSIC's level at +1364
//   and IN RACE MUSIC's at +1372; its slots 0x124 (sub_828C1048) and 0x120 (sub_828C1040) set them from the
//   options (sub_823ED7A8's tail: OFF 0, LOW 0.7 / 0.5, HIGH 1.0), sub_828C1010 sets five levels at once. Their
//   readers (slots 0x13C sub_828C1100 and 0x144 sub_822ABD40, and direct loads) see 0 where the player's music owns
//   the context; the value FM4 asked for is kept and put back when it no longer does.
//
// The music context is FM4's own: its music engine reads the level of the music it plays
// every game frame, the menu one (sub_828C1100) in menus, the race one (sub_822ABD40) in
// races and replays (about 60 reads a second of one, none of the other).
//
// XMPOverrideBackgroundMusic (sub_8275B1A8) and XMPRestoreBackgroundMusic (sub_8275B280) are only watched for the
// probe's log. They gate nothing: the title calls Override when the player leaves it for the mode select and Restore
// only when it shows again (measured), so as a gate they kept the player's music off in every menu after
// the title. On the Xbox 360 Override paused the soundtrack once; the player could start it again from the Guide.
//
// With the player off (CUSTOM MUSIC OFF) every hook passes straight to the game's own function, unchanged.
#include "game/custom_music_hooks.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "app/custom_music_host.h"
#include "app/dev_tools.h"
#include "game/guest_call.h"
#include "gpu/render_rate.h"

FM4_DEV_CVAR_BOOL(fm4_debug_custom_music_probe, false, "FM4",
                  "Development: log once a second what the custom-music hooks saw: the world mode, the "
                  "XMP polls and answers, the music level setters and getters called, FM4's levels");
FM4_DEV_CVAR_DOUBLE(fm4_debug_custom_music_race_level, -1.0, "FM4",
                    "Development: IN RACE MUSIC's level as if the profile set it (1 = HIGH, 0.5 = LOW), to "
                    "measure race and replay music with a test profile whose race music is OFF; -1 = the profile's");

REX_EXTERN(__imp__sub_822A5C30);
REX_EXTERN(__imp__sub_8275B1A8);
REX_EXTERN(__imp__sub_8275B280);
REX_EXTERN(__imp__sub_828C1010);
REX_EXTERN(__imp__sub_828C1040);
REX_EXTERN(__imp__sub_828C1048);
REX_EXTERN(__imp__sub_828C1100);
REX_EXTERN(__imp__sub_822ABD40);

namespace {

using fm4::custom_music::Context;
namespace music = fm4::custom_music;

constexpr uint32_t kMenuLevel = 1364;  // CAudioEngine: MENU MUSIC's level
constexpr uint32_t kRaceLevel = 1372;  // IN RACE MUSIC's level

std::atomic<uint32_t> g_engine{0};     // the CAudioEngine the setters were last called on
std::atomic<bool> g_zeroed_menus{false};  // its menu level is held at 0 by the player's music
std::atomic<bool> g_zeroed_races{false};

// The music context: FM4's music engine reads the level of the music it plays every game frame (the menu one in
// menus, the race one in races and replays; measured), so the getter read last names the context.
std::atomic<int64_t> g_menu_get_ns{0}, g_race_get_ns{0};
constexpr int64_t kContextHoldNs = 500'000'000;  // a context still counts this long after its last read

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The probe's counters (fm4_debug_custom_music_probe).
std::atomic<uint32_t> g_xmp_polls{0}, g_xmp_no{0}, g_menu_gets{0}, g_race_gets{0}, g_level_sets{0};

float LoadFloat(const uint8_t* base, uint32_t address) {
  return std::bit_cast<float>(fm4::guest::Load32(base, address));
}

void StoreFloat(uint8_t* base, uint32_t address, float value) {
  fm4::guest::Store32(base, address, std::bit_cast<uint32_t>(value));
}

// A level set by the game: noted as FM4's, and 0 when the player's music owns its context.
double LevelSet(PPCContext& ctx, Context context, double value) {
  g_engine.store(ctx.r3.u32, std::memory_order_relaxed);
  if (context == Context::kRaces && REXCVAR_GET(fm4_debug_custom_music_race_level) >= 0.0) {
    value = REXCVAR_GET(fm4_debug_custom_music_race_level);
  }
  g_level_sets.fetch_add(1, std::memory_order_relaxed);
  // FM4's own option (MENU MUSIC / IN RACE MUSIC), the level put back when the player's music lets go of the context,
  // only from the options' apply, sub_823ED7A8 (its tail calls slots 0x120 / 0x124 at 0x823ED918..0x823ED990): it
  // computes the levels from the profile's options. Another caller (sub_828C1010's five levels at once) might pass
  // values read back from the levels this file holds at zero.
  const uint32_t caller = uint32_t(ctx.lr);
  const bool option = caller >= 0x823ED7A8 && caller < 0x823ED9A8;
  if (option) music::NoteGameMusicLevel(context, float(value));
  if (music::Active()) {
    REXLOG_INFO("[music] FM4 sets its {} music level {:.2f} (caller {:08X}{})",
                context == Context::kMenus ? "menu" : "race", value, caller, option ? ", the AUDIO options" : "");
  }
  if (music::Active() && music::StepAsideByLevel() && music::Owns(context)) {
    (context == Context::kMenus ? g_zeroed_menus : g_zeroed_races).store(true, std::memory_order_relaxed);
    return 0.0;
  }
  return value;
}

}  // namespace

// XMPTitleHasPlaybackControl(&out): "no" while the player's music owns the context (FMOD then mutes its music).
REX_HOOK_RAW(sub_822A5C30) {
  g_xmp_polls.fetch_add(1, std::memory_order_relaxed);
  if (music::Active() && music::StepAsideByXmp() && music::OwnsNow()) {
    g_xmp_no.fetch_add(1, std::memory_order_relaxed);
    if (ctx.r3.u32) fm4::guest::Store32(base, ctx.r3.u32, 0);
    ctx.r3.u64 = 0;  // ERROR_SUCCESS
    return;
  }
  __imp__sub_822A5C30(ctx, base);
}

REX_HOOK_RAW(sub_8275B1A8) {  // XMPOverrideBackgroundMusic
  music::SetHeld(true);
  if (music::Active()) REXLOG_INFO("[music] the game calls XMPOverrideBackgroundMusic");
  __imp__sub_8275B1A8(ctx, base);
}

REX_HOOK_RAW(sub_8275B280) {  // XMPRestoreBackgroundMusic
  music::SetHeld(false);
  if (music::Active()) REXLOG_INFO("[music] the game calls XMPRestoreBackgroundMusic");
  __imp__sub_8275B280(ctx, base);
}

REX_HOOK_RAW(sub_828C1048) {  // CAudioEngine: MENU MUSIC's level (f1)
  ctx.f1.f64 = LevelSet(ctx, Context::kMenus, ctx.f1.f64);
  __imp__sub_828C1048(ctx, base);
}

REX_HOOK_RAW(sub_828C1040) {  // CAudioEngine: IN RACE MUSIC's level (f1)
  ctx.f1.f64 = LevelSet(ctx, Context::kRaces, ctx.f1.f64);
  __imp__sub_828C1040(ctx, base);
}

REX_HOOK_RAW(sub_828C1010) {  // CAudioEngine: five levels at once, f1 the menu music's, f3 the race music's
  ctx.f1.f64 = LevelSet(ctx, Context::kMenus, ctx.f1.f64);
  ctx.f3.f64 = LevelSet(ctx, Context::kRaces, ctx.f3.f64);
  __imp__sub_828C1010(ctx, base);
}

REX_HOOK_RAW(sub_828C1100) {  // CAudioEngine: MENU MUSIC's level, read
  g_menu_get_ns.store(NowNs(), std::memory_order_relaxed);
  g_menu_gets.fetch_add(1, std::memory_order_relaxed);
  __imp__sub_828C1100(ctx, base);
}

REX_HOOK_RAW(sub_822ABD40) {  // CAudioEngine: IN RACE MUSIC's level, read
  g_race_get_ns.store(NowNs(), std::memory_order_relaxed);
  g_race_gets.fetch_add(1, std::memory_order_relaxed);
  __imp__sub_822ABD40(ctx, base);
}

namespace fm4::movies {
bool Playing();  // game\movie_skip.cpp: a movie updated while playing within the last 200 ms
}  // namespace fm4::movies

namespace fm4::custom_music_game {

void Frame(uint8_t* base) {
  const bool active = music::Active();
  // Movies keep their own sound: the player's music waits under them (what XMPOverrideBackgroundMusic was for).
  if (active) music::SetMoviePlaying(fm4::movies::Playing());
  const uint32_t engine = g_engine.load(std::memory_order_relaxed);
  if (active) {
    // The context FM4's own music is in: the level its engine read last (none yet: the start, before any music).
    const int64_t now = NowNs();
    const int64_t menus = g_menu_get_ns.load(std::memory_order_relaxed);
    const int64_t races = g_race_get_ns.load(std::memory_order_relaxed);
    const int64_t last = std::max(menus, races);
    if (last && now - last < kContextHoldNs) music::SetContext(races > menus ? Context::kRaces : Context::kMenus);
  }
  // The levels held at zero where the player's music owns the context; FM4's own put back where it no longer does.
  if (engine) {
    for (const Context context : {Context::kMenus, Context::kRaces}) {
      std::atomic<bool>& zeroed = context == Context::kMenus ? g_zeroed_menus : g_zeroed_races;
      const uint32_t address = engine + (context == Context::kMenus ? kMenuLevel : kRaceLevel);
      const bool own = active && music::StepAsideByLevel() && music::Owns(context);
      if (own) {
        if (const float level = LoadFloat(base, address); level != 0.0f) {
          if (music::GameMusicLevel(context) < 0.0f) music::NoteGameMusicLevel(context, level);
          StoreFloat(base, address, 0.0f);
        }
        zeroed.store(true, std::memory_order_relaxed);
      } else if (zeroed.exchange(false, std::memory_order_relaxed)) {
        if (const float level = music::GameMusicLevel(context); level >= 0.0f) StoreFloat(base, address, level);
      }
    }
  }

  if (REXCVAR_GET(fm4_debug_custom_music_probe)) {
    static auto since = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - since >= std::chrono::seconds(1)) {
      since = now;
      REXLOG_INFO(
          "[music] probe: context {}, world mode {}, held {}, xmp polls {} (no {}), level sets {}, menu level gets {} (field "
          "{:.2f}), race level gets {} (field {:.2f}), FM4 levels menu {:.2f} race {:.2f}, owns now {}",
          int(music::CurrentContext()), fm4::gpu::GameWorldMode(), music::Held(), g_xmp_polls.exchange(0), g_xmp_no.exchange(0),
          g_level_sets.exchange(0), g_menu_gets.exchange(0), engine ? LoadFloat(base, engine + kMenuLevel) : -1.0f,
          g_race_gets.exchange(0), engine ? LoadFloat(base, engine + kRaceLevel) : -1.0f,
          music::GameMusicLevel(Context::kMenus), music::GameMusicLevel(Context::kRaces), music::OwnsNow());
    }
  }
}

}  // namespace fm4::custom_music_game
