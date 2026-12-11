// CUSTOM MUSIC on FM4's own AUDIO page: one OFF / ON row of ours right
// under MENU MUSIC, on My Profile > OPTIONS > AUDIO and the race pause
// menu's AUDIO (the same screen class). And, in English, IN RACE MUSIC's
// and MENU MUSIC's descriptions say they set the game's own music only.
//
// The page, ForzaUI::CAudioOptionsBasic (vtable 0x82024FBC; all from FM4ever's own analysis of default.xex 0.0.4.8):
//   init     sub_8250F9F8: keeps the profile's audio values to put back (+376 MasterVolume, +380 InRaceMusic, +381
//            MenuMusic, +382 SFXFocus, +383 PlaybackSystem, +384 Subtitles; +352 "changed" = 0), makes the row model
//            CDataItemCollection at +360 (rows: its vector at +0x18, GetAt = vtable +8 by position), row 0 the MASTER
//            GAME VOLUME slider, then rows id 1..5 = SFX FOCUS, IN RACE MUSIC, MENU MUSIC, PLAYBACK SYSTEM, SUBTITLES
//            (4 rows without SUBTITLES), CDataSrcDataItem (0x1C: +4 value source, +8 selected, +0xC id, +0x10 label,
//            +0x14 description); binds the list (+356, its +0x6C part: vtable +0x28 re-reads the rows) and reads the
//            profile into the rows (sub_8250B930).
//   events   sub_825103B0 (the list's listener): event 1 from a row (sender = row + 8) writes that row's choice to the
//            profile key table 0x82D687A0[id - 1], taking the row as GetAt(id) - by position - then applies the audio
//            options (sub_823ED7A8) and sets +352; event 1 from the list (sender = list + 8) shows the focused row's
//            description; 0x40001 the slider.
//   reset    sub_8250B930 reads the profile into rows 1..N by position (RESET TO DEFAULT, after the defaults are
//            written, in sub_825100A0, and the init).
//   leaving  B with +352 set raises SAVE / DISCARD: its answer sub_8250FEF8 (choice at +0xC: 0 save, 3 discard: the
//            kept values written back). A saves the profile and closes.
//   free     sub_824FB570: deletes the slider, then every row with its value source.
// Our row (id 0x40) sits after MENU MUSIC (id 3) and is moved to the vector's end around the two readers by position
// (a game row's event 1, the reset's read), as the HUD rows are around its SAVE (game\pause_hud_row.cpp). Its own
// event 1 never reaches the game (its id would index past the key table). It previews at once like the game's rows
// (the music starts or stops), sets +352 so B asks as for a game row, goes back on DISCARD, takes OFF on RESET TO
// DEFAULT, and is saved to fm4.user.toml when the page goes.
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/custom_music_host.h"
#include "game/guest_call.h"

REX_EXTERN(sub_826773F0);  // CDynamicListDataSource ctor
REX_EXTERN(sub_82678460);  // CDynamicListDataSource::AddItem
REX_EXTERN(sub_828B5AA8);  // vector<T*>::push_back
REX_EXTERN(sub_824BEEF0);  // CDataSrcDataItem::SetValue(id)

REX_EXTERN(__imp__sub_8250F9F8);
REX_EXTERN(__imp__sub_825103B0);
REX_EXTERN(__imp__sub_825100A0);
REX_EXTERN(__imp__sub_8250B930);
REX_EXTERN(__imp__sub_8250FEF8);
REX_EXTERN(__imp__sub_824FB570);

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kRowVtable = 0x82027CA4;  // CDataSrcDataItem
constexpr uint32_t kRowId = 0x40;
constexpr uint32_t kMenuMusicId = 3, kInRaceMusicId = 2;
constexpr uint32_t kChanged = 352, kList = 356, kModel = 360;
constexpr uint32_t kListPart = 0x6C;

std::mutex g_mutex;
uint32_t g_screen = 0;  // the page with our row (0 none)
uint32_t g_row = 0;     // our row (guest)
uint32_t g_shown = 0, g_initial = 0;
bool g_discarded = false;

// The texts. FM4's own style: "Name – sentence." (its MENU MUSIC has a hyphen).
constexpr std::u16string_view kLabel = u"CUSTOM MUSIC";
constexpr std::u16string_view kDescription =
    u"Custom Music – Plays songs from your music folder in place of the game's music, in menus and races. "
    u"Choose the folder in Setup and its volume in the guide.";
constexpr std::u16string_view kInRaceMusic =
    u"In-Race Music – Set the volume of the game's own music for the race track. When Custom Music is on, "
    u"your music plays instead.";
constexpr std::u16string_view kMenuMusic =
    u"Menu Music - Set the volume of the game's own music for the game menus. When Custom Music is on, your music "
    u"plays instead.";

// A new CUserString holding UTF-16 `text`, one reference owned by the caller (Guest::String for any character).
uint32_t WideString(Guest& g, std::u16string_view text) {
  uint8_t* base = g.base();
  const uint32_t buffer = g.Alloc(uint32_t(text.size() + 1) * 2);
  for (size_t i = 0; i <= text.size(); ++i) {
    const uint16_t c = i < text.size() ? uint16_t(text[i]) : 0;
    base[buffer + 2 * i] = uint8_t(c >> 8);
    base[buffer + 2 * i + 1] = uint8_t(c);
  }
  const uint32_t string = g.Call(sub_82853370, {0x10});
  g.Call(sub_822CC078, {string, buffer, 0xFFFFFFFFu});
  g.Call(sub_828DE280, {string});
  g.Reset();
  return string;
}

// The game shows its English tables (EN / GB): the console language English in a country the game's resolver doesn't
// give a language of its own (Czech Republic, Slovakia, Hungary, the Netherlands; game\offline_achievements_text.cpp).
// Other languages keep FM4's own descriptions.
bool EnglishTables() {
  const std::string language = rex::cvar::GetFlagByName("user_language");
  const std::string country = rex::cvar::GetFlagByName("user_country");
  if (language != "1") return false;
  return country != "23" && country != "93" && country != "42" && country != "74";
}

// The model's row vector rewritten in place: the game's rows in their order, ours right under MENU MUSIC when
// `placed` (else last). False when our row isn't in it.
bool Arrange(uint8_t* base, uint32_t screen, bool placed) {
  uint32_t row;
  {
    std::lock_guard lock(g_mutex);
    if (screen != g_screen || !g_row) return false;
    row = g_row;
  }
  const uint32_t model = Load32(base, screen + kModel);
  if (!model) return false;
  const uint32_t first = Load32(base, model + 0x18), last = Load32(base, model + 0x1C);
  uint32_t order[16];
  uint32_t n = 0;
  bool found = false, put = false;
  for (uint32_t at = first; at < last && n < 15; at += 4) {
    const uint32_t object = Load32(base, at);
    if (object == row) {
      found = true;
      continue;
    }
    order[n++] = object;
    if (placed && object && Load32(base, object + 0xC) == kMenuMusicId) {
      order[n++] = row;
      put = true;
    }
  }
  if (!found || (last - first) / 4 != n + (put ? 0 : 1)) return false;
  if (!put) order[n++] = row;
  for (uint32_t k = 0; k < n; ++k) Store32(base, first + 4 * k, order[k]);
  return true;
}

void Refresh(Guest& g, uint32_t screen) {
  const uint32_t list = Load32(g.base(), screen + kList);
  if (list) g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
}

// Our row's spinner moved: the music follows at once (not saved yet).
void Poll(uint8_t* base, uint32_t screen) {
  uint32_t row;
  {
    std::lock_guard lock(g_mutex);
    if (screen != g_screen || !g_row) return;
    row = g_row;
  }
  const uint32_t selected = Load32(base, row + 0x8);
  {
    std::lock_guard lock(g_mutex);
    if (selected == g_shown) return;
    g_shown = selected;
  }
  base[screen + kChanged] = 1;  // B asks SAVE / DISCARD, as for a game row
  fm4::custom_music::PreviewOn(selected == 1);
  REXLOG_INFO("[audio page] CUSTOM MUSIC -> {}", selected == 1 ? "ON" : "OFF");
}

}  // namespace

// The page's init: the game's rows, then ours under MENU MUSIC and the two music descriptions.
REX_HOOK_RAW(sub_8250F9F8) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_8250F9F8(ctx, base);
  const uint32_t model = Load32(base, screen + kModel);
  if (!model) return;
  Guest g(ctx, base);
  const bool english = EnglishTables();
  // FM4's own rows' descriptions (+0x14), English only.
  for (uint32_t at = Load32(base, model + 0x18); english && at < Load32(base, model + 0x1C); at += 4) {
    const uint32_t row = Load32(base, at);
    if (!row || Load32(base, row) != kRowVtable) continue;
    const uint32_t id = Load32(base, row + 0xC);
    if (id != kInRaceMusicId && id != kMenuMusicId) continue;
    const uint32_t old = Load32(base, row + 0x14);
    Store32(base, row + 0x14, WideString(g, id == kInRaceMusicId ? kInRaceMusic : kMenuMusic));
    if (old) g.Release(old);
  }
  // Our row.
  const uint32_t row = g.Call(sub_82853370, {0x1C});
  for (uint32_t offset = 0; offset < 0x1C; offset += 4) Store32(base, row + offset, 0);
  Store32(base, row + 0x0, kRowVtable);
  Store32(base, row + 0xC, kRowId);
  Store32(base, row + 0x10, WideString(g, kLabel));
  Store32(base, row + 0x14, WideString(g, kDescription));
  const uint32_t source = g.Call(sub_82853370, {0x28});
  g.Call(sub_826773F0, {source, 2});
  const char* const kChoices[] = {"OFF", "ON"};
  for (uint32_t j = 0; j < 2; ++j) {
    const uint32_t label = g.String(kChoices[j]);
    g.Call(sub_82678460, {source, j, g.Slot(label), 0, j, 0, 1}, -1.0);
    g.Reset();
    g.Release(label);
  }
  Store32(base, row + 0x4, source);
  const uint32_t slot = g.Alloc(4);
  Store32(base, slot, row);
  g.Call(sub_828B5AA8, {model + 0x18, slot});
  g.Reset();
  const uint32_t choice = fm4::custom_music::On() ? 1 : 0;
  g.Call(sub_824BEEF0, {row, choice, 0});
  {
    std::lock_guard lock(g_mutex);
    g_screen = screen;
    g_row = row;
    g_shown = g_initial = Load32(base, row + 0x8);
    g_discarded = false;
  }
  Arrange(base, screen, true);
  Refresh(g, screen);
  REXLOG_INFO("[audio page] {:08X}: CUSTOM MUSIC {} under MENU MUSIC{}", screen, choice ? "ON" : "OFF",
              english ? ", the music descriptions in English" : "");
}

// The list's listener: our row's change stays ours; a game row's is read with our row out of its way.
REX_HOOK_RAW(sub_825103B0) {
  const uint32_t screen = ctx.r3.u32;
  const uint32_t event = ctx.r4.u32, sender = ctx.r5.u32;
  uint32_t row = 0;
  {
    std::lock_guard lock(g_mutex);
    if (screen == g_screen) row = g_row;
  }
  const uint32_t list = row ? Load32(base, screen + kList) : 0;
  if (!row || event != 1 || !sender || (list && sender == list + 8)) {
    __imp__sub_825103B0(ctx, base);
    return;
  }
  if (sender - 8 == row) {
    Poll(base, screen);
    return;
  }
  // Only the game's own rows (ids 1..5) index its key table.
  const uint32_t id = Load32(base, sender - 8 + 0xC);
  if (id < 1 || id > 5) {
    Poll(base, screen);
    return;
  }
  Arrange(base, screen, false);
  __imp__sub_825103B0(ctx, base);
  Arrange(base, screen, true);
}

// The page's input (every frame): our row's spinner, previewed.
REX_HOOK_RAW(sub_825100A0) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_825100A0(ctx, base);
  Poll(base, screen);
}

// The profile read into the rows by position (RESET TO DEFAULT): our row out of the way, then OFF, its default.
REX_HOOK_RAW(sub_8250B930) {
  const uint32_t screen = ctx.r3.u32;
  const bool ours = Arrange(base, screen, false);
  __imp__sub_8250B930(ctx, base);
  if (!ours) return;
  uint32_t row;
  {
    std::lock_guard lock(g_mutex);
    row = g_row;
  }
  Guest g(ctx, base);
  g.Call(sub_824BEEF0, {row, 0, 0});
  Arrange(base, screen, true);
  Refresh(g, screen);
  Poll(base, screen);
}

// SAVE / DISCARD's answer: DISCARD puts our row back too.
REX_HOOK_RAW(sub_8250FEF8) {
  const uint32_t screen = ctx.r3.u32;
  const uint32_t choice = ctx.r6.u32 ? Load32(base, ctx.r6.u32 + 0xC) : ~0u;
  if (choice == 3) {
    bool put_back = false, on = false;
    {
      std::lock_guard lock(g_mutex);
      if (screen == g_screen && g_row) {
        g_discarded = true;
        put_back = g_shown != g_initial;
        on = g_initial == 1;
      }
    }
    if (put_back) {
      fm4::custom_music::PreviewOn(on);
      REXLOG_INFO("[audio page] DISCARD: CUSTOM MUSIC back to {}", on ? "ON" : "OFF");
    }
  }
  __imp__sub_8250FEF8(ctx, base);
}

// The page goes (its rows are freed, ours with them): a kept change is saved.
REX_HOOK_RAW(sub_824FB570) {
  const uint32_t screen = ctx.r3.u32;
  bool save = false;
  {
    std::lock_guard lock(g_mutex);
    if (screen == g_screen) {
      save = !g_discarded && g_shown != g_initial;
      g_screen = 0;
      g_row = 0;
    }
  }
  if (save) {
    fm4::custom_music::SaveOn();
    REXLOG_INFO("[audio page] CUSTOM MUSIC saved");
  }
  __imp__sub_824FB570(ctx, base);
}
