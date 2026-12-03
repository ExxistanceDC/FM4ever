// COCKPIT FOV on the game's HUD page (the race's pause menu, My Profile > OPTIONS too; see
// pause_hud_row.h).
//
// The row is fm4::settings::Page::kHud (fm4_fov_cockpit; a PC GRAPHICS row earlier): a change is
// previewed at once, the page's SAVE writes it to fm4.user.toml, and leaving without saving puts it back.
//
// Guest pieces used (default.xex 0.0.4.8, all from FM4ever's own analysis; the screen and row layouts are
// in pc_settings_menu.cpp):
//   Scene ids   The scene factory (sub_824BCE70) keeps a screen's id at +0xC (u16). CHudOptions is
//               scene 0x3A from My Profile (0x8258D06C) and 0x3B from the race's menus (0x825C152C,
//               0x825C163C in CPauseMenu, 0x825D13B0), same factory, same screen. FM4ever's own PC
//               pages are CHudOptions on scene 0x3A too; pc_settings_menu.cpp sends only the others here.
//   The game's  SAVE (sub_82523DA0) walks its 16 rows by number and finds each in the list by counting
//   rows       (sub_82523978), so a row after them goes unseen. RESET TO DEFAULT (sub_8253CF10) walks
//               the list instead and indexes the 16-entry table 0x82D69E58 by each row's id (the
//               row's vtable +0x10): BeforeReset / AfterReset. Those two and the init are the table's
//               only users.
#include <cstdint>
#include <mutex>
#include <vector>

#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/user_settings.h"
#include "game/pause_hud_row.h"

REX_EXTERN(sub_826773F0);  // CDynamicListDataSource ctor
REX_EXTERN(sub_82678460);  // CDynamicListDataSource::AddItem
REX_EXTERN(sub_828B5AA8);  // vector<T*>::push_back
REX_EXTERN(sub_824BEEF0);  // CDataSrcDataItem::SetValue(id)
REX_EXTERN(sub_82626E28);  // spinner list: select row (list, index, 1)

namespace fm4::pause_hud {
namespace {

using fm4::guest::Load32;
using fm4::guest::Store32;
using fm4::settings::Page;

constexpr uint32_t kRowVtable = 0x82027CA4;  // CDataSrcDataItem
constexpr uint32_t kRowId = 0x40;            // after the game's ids 0-15
constexpr uint32_t kProfileScene = 0x3A, kPauseScene = 0x3B;
constexpr uint32_t kSceneId = 0xC, kList = 0x190, kModel = 0x194;
constexpr uint32_t kListPart = 0x6C, kListFocus = 0x6C + 0xEC;

std::mutex g_mutex;
uint32_t g_screen = 0;  // the page with the row (0 = none)
uint32_t g_row = 0;
uint32_t g_selected = 0, g_initial = 0, g_default = 0;
bool g_saved = false;
int32_t g_reset_focus = -1;  // the list's focus when RESET TO DEFAULT began

bool HasRow(uint32_t screen) {
  std::lock_guard lock(g_mutex);
  return screen && screen == g_screen;
}

// The spinner moved the row: previews it. True when it changed.
bool Poll(const uint8_t* base) {
  int choice;
  {
    std::lock_guard lock(g_mutex);
    const uint32_t selected = Load32(base, g_row + 0x8);
    if (selected == g_selected) return false;
    g_selected = selected;
    choice = int(selected);
  }
  REXLOG_INFO("[pause hud] COCKPIT FOV -> choice {}", choice);
  fm4::settings::Preview(Page::kHud, 0, choice);
  return true;
}

}  // namespace

void OnShown(fm4::guest::Guest& g, uint32_t screen) {
  uint8_t* base = g.base();
  if (HasRow(screen)) return;  // shown again, back from a dialog
  const uint32_t scene = uint32_t(base[screen + kSceneId]) << 8 | base[screen + kSceneId + 1];
  if (scene != kProfileScene && scene != kPauseScene) return;
  const uint32_t model = Load32(base, screen + kModel), list = Load32(base, screen + kList);
  if (!model || !list) return;
  const std::vector<fm4::settings::Setting> settings = fm4::settings::Snapshot(Page::kHud);
  if (settings.empty()) return;
  const fm4::settings::Setting& s = settings[0];
  const uint32_t row = g.Call(sub_82853370, {0x1C});
  for (uint32_t offset = 0; offset < 0x1C; offset += 4) Store32(base, row + offset, 0);
  Store32(base, row + 0x0, kRowVtable);
  Store32(base, row + 0xC, kRowId);
  // The row keeps the references String() returned.
  Store32(base, row + 0x10, g.String(s.label));
  Store32(base, row + 0x14, g.String(s.description));
  const uint32_t source = g.Call(sub_82853370, {0x28});
  g.Call(sub_826773F0, {source, 2});
  for (size_t j = 0; j < s.choices.size(); ++j) {
    const uint32_t label = g.String(s.choices[j]);
    // AddItem(this, id, &label, key, user data, f1 = -1, enabled): copies the reference.
    g.Call(sub_82678460, {source, uint32_t(j), g.Slot(label), 0, uint32_t(j), 0, 1}, -1.0);
    g.Reset();
    g.Release(label);
  }
  Store32(base, row + 0x4, source);
  const uint32_t slot = g.Alloc(4);
  Store32(base, slot, row);
  g.Call(sub_828B5AA8, {model + 0x18, slot});
  g.Reset();
  g.Call(sub_824BEEF0, {row, uint32_t(s.current), 0});
  g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
  const uint32_t selected = Load32(base, row + 0x8);
  std::lock_guard lock(g_mutex);
  g_screen = screen;
  g_row = row;
  g_selected = g_initial = selected;
  g_default = uint32_t(s.default_choice);
  g_saved = false;
  REXLOG_INFO("[pause hud] {:08X}: COCKPIT FOV added (scene {:02X}), choice {}", screen, scene, selected);
}

void OnInput(const uint8_t* base, uint32_t screen) {
  if (HasRow(screen)) Poll(base);
}

void OnSave(const uint8_t* base, uint32_t screen) {
  if (!HasRow(screen)) return;
  Poll(base);
  bool changed;
  {
    std::lock_guard lock(g_mutex);
    g_saved = true;
    changed = g_selected != g_initial;
  }
  if (changed) fm4::settings::Save();
  REXLOG_INFO("[pause hud] {:08X}: saved{}", screen, changed ? "" : " (COCKPIT FOV unchanged)");
}

void BeforeReset(uint8_t* base, uint32_t screen) {
  if (!HasRow(screen)) return;
  const uint32_t model = Load32(base, screen + kModel), list = Load32(base, screen + kList);
  const int32_t focus = int32_t(Load32(base, list + kListFocus));
  {
    std::lock_guard lock(g_mutex);
    g_reset_focus = focus;
  }
  // The row is the list's last.
  Store32(base, model + 0x1C, Load32(base, model + 0x1C) - 4);
}

void AfterReset(fm4::guest::Guest& g, uint32_t screen) {
  if (!HasRow(screen)) return;
  uint8_t* base = g.base();
  const uint32_t model = Load32(base, screen + kModel), list = Load32(base, screen + kList);
  Store32(base, model + 0x1C, Load32(base, model + 0x1C) + 4);
  uint32_t row, choice;
  int32_t focus;
  {
    std::lock_guard lock(g_mutex);
    row = g_row;
    choice = g_default;
    focus = g_reset_focus;
  }
  g.Call(sub_824BEEF0, {row, choice, 0});
  // The list re-read its rows without this one: again with it, and the focus back where it was (the
  // game's refresh moved it off a focused last row).
  g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
  if (focus >= 0) {
    g.Call(sub_82626E28, {list, uint32_t(focus), 1});
    g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
  }
  Poll(base);
}

void OnGone(uint32_t screen) {
  int choice = -1;
  {
    std::lock_guard lock(g_mutex);
    if (!screen || screen != g_screen) return;
    if (!g_saved && g_selected != g_initial) choice = int(g_initial);
    g_screen = 0;
    g_row = 0;
  }
  if (choice >= 0) fm4::settings::Preview(Page::kHud, 0, choice);
  REXLOG_INFO("[pause hud] {:08X} gone{}", screen, choice >= 0 ? ": COCKPIT FOV put back" : "");
}

}  // namespace fm4::pause_hud
