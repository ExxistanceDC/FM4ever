// COCKPIT FOV on the game's HUD page (the race's pause menu, My Profile > OPTIONS too; see
// pause_hud_row.h), and POWER UNITS right under the game's UNITS.
//
// The row is fm4::settings::Page::kHud (fm4_fov_cockpit; a PC GRAPHICS row earlier): a change is
// previewed at once, the page's SAVE writes it to fm4.user.toml, and leaving without saving puts it back.
// Every row of Page::kHud is added, in Snapshot's order, with the ids 0x40, 0x41, ...: at the list's end, but for
// a row of kPlaces, which goes right under its game row when that row is shown (else at the end too).
//
// Rows between the game's: the list's order
// is the model's vector of row pointers (+0x18 / +0x1C), read by the list when it refreshes (vtable +0x28 of its
// +0x6C part), so D-pad order and focus follow it and the description follows the focused row. The game's own
// rows keep their row numbers as ids at +0xC (sub_82532558, the init: row r gets id r; Options/Units is row 11,
// the name table 0x82D69E58). Only SAVE reads the list by position (sub_82523978 counts the rows shown before a
// row number: its one caller is SAVE); RESET TO DEFAULT and the free (sub_82523CF0) walk it whole. So our rows are
// moved to the vector's end, without a list refresh, just before the game's SAVE (OnSave) and before RESET's
// shortening (BeforeReset), and put back after RESET (AfterReset) and after a SAVE that left the page up
// (AfterSave). The input (sub_8253D878) uses no row positions.
//
// Guest pieces used (default.xex 0.0.4.8, all from FM4ever's own analysis; the screen and row layouts are
// in pc_settings_menu.cpp):
//   Scene ids   The scene factory (sub_824BCE70) keeps a screen's id at +0xC (u16). CHudOptions is
//               scene 0x3A from My Profile (0x8258D06C) and 0x3B from the race's menus (0x825C152C,
//               0x825C163C in CPauseMenu, 0x825D13B0), same factory, same screen. FM4ever's own PC
//               pages are CHudOptions on scene 0x3A too; pc_settings_menu.cpp sends only the others here.
//   The game's  SAVE (sub_82523DA0) walks its 16 rows by number and finds each in the list by counting
//   rows       (sub_82523978), so rows after them go unseen. RESET TO DEFAULT (sub_8253CF10) walks
//               the list instead and indexes the 16-entry table 0x82D69E58 by each row's id (the
//               row's vtable +0x10): BeforeReset / AfterReset. Those two and the init are the table's
//               only users.
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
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
constexpr uint32_t kFirstRowId = 0x40;       // after the game's ids 0-15
constexpr uint32_t kProfileScene = 0x3A, kPauseScene = 0x3B;
constexpr uint32_t kSceneId = 0xC, kList = 0x190, kModel = 0x194;
constexpr uint32_t kListPart = 0x6C, kListFocus = 0x6C + 0xEC;

struct Row {
  uint32_t object = 0;
  uint32_t selected = 0, initial = 0, default_choice = 0;
  std::string label;
};

// Rows placed under a game row (by its id = row number) rather than at the end.
struct Place {
  const char* label;
  uint32_t after;
};
constexpr Place kPlaces[] = {{"POWER UNITS", 11}};  // under UNITS (Options/Units)

std::mutex g_mutex;
uint32_t g_screen = 0;  // the page with the rows (0 = none)
std::vector<Row> g_rows;  // Page::kHud's rows, in its order
bool g_saved = false;
int32_t g_reset_focus = -1;  // the list's focus when RESET TO DEFAULT began

// The model's row vector rewritten in place (same rows, same count): the game's rows in their order, each of ours
// under its kPlaces game row when `placed` and that row is there, the others (all of ours when not `placed`) after
// the game's, in g_rows' order. Returns the list index of each of our rows, in g_rows' order.
std::vector<uint32_t> Arrange(uint8_t* base, uint32_t model, const std::vector<Row>& rows, bool placed) {
  const uint32_t first = Load32(base, model + 0x18), last = Load32(base, model + 0x1C);
  auto ours = [&rows](uint32_t object) {
    for (size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].object == object) return int(i);
    }
    return -1;
  };
  std::vector<uint32_t> game;
  for (uint32_t at = first; at < last; at += 4) {
    const uint32_t object = Load32(base, at);
    if (ours(object) < 0) game.push_back(object);
  }
  std::vector<uint32_t> order;
  std::vector<bool> done(rows.size(), false);
  for (uint32_t object : game) {
    order.push_back(object);
    if (!placed) continue;
    const uint32_t id = Load32(base, object + 0xC);
    for (size_t i = 0; i < rows.size(); ++i) {
      for (const Place& place : kPlaces) {
        if (!done[i] && place.after == id && rows[i].label == place.label) {
          order.push_back(rows[i].object);
          done[i] = true;
        }
      }
    }
  }
  for (size_t i = 0; i < rows.size(); ++i) {
    if (!done[i]) order.push_back(rows[i].object);
  }
  std::vector<uint32_t> index(rows.size(), ~0u);
  if (order.size() != (last - first) / 4) return index;  // not one vector of these rows: left as it is
  for (size_t k = 0; k < order.size(); ++k) {
    Store32(base, first + 4 * uint32_t(k), order[k]);
    if (const int i = ours(order[k]); i >= 0) index[size_t(i)] = uint32_t(k);
  }
  return index;
}

// Our rows as they are now (a copy).
std::vector<Row> RowsNow() {
  std::lock_guard lock(g_mutex);
  return g_rows;
}

bool HasRows(uint32_t screen) {
  std::lock_guard lock(g_mutex);
  return screen && screen == g_screen;
}

// The spinners moved rows: previews them. True when one changed.
bool Poll(const uint8_t* base) {
  std::vector<std::pair<size_t, int>> changed;
  std::vector<std::string> labels;
  {
    std::lock_guard lock(g_mutex);
    for (size_t i = 0; i < g_rows.size(); ++i) {
      Row& row = g_rows[i];
      const uint32_t selected = Load32(base, row.object + 0x8);
      if (selected == row.selected) continue;
      row.selected = selected;
      changed.push_back({i, int(selected)});
      labels.push_back(row.label);
    }
  }
  for (size_t k = 0; k < changed.size(); ++k) {
    REXLOG_INFO("[pause hud] {} -> choice {}", labels[k], changed[k].second);
    fm4::settings::Preview(Page::kHud, changed[k].first, changed[k].second);
  }
  return !changed.empty();
}

}  // namespace

void OnShown(fm4::guest::Guest& g, uint32_t screen) {
  uint8_t* base = g.base();
  if (HasRows(screen)) return;  // shown again, back from a dialog
  const uint32_t scene = uint32_t(base[screen + kSceneId]) << 8 | base[screen + kSceneId + 1];
  if (scene != kProfileScene && scene != kPauseScene) return;
  const uint32_t model = Load32(base, screen + kModel), list = Load32(base, screen + kList);
  if (!model || !list) return;
  const std::vector<fm4::settings::Setting> settings = fm4::settings::Snapshot(Page::kHud);
  if (settings.empty()) return;
  std::vector<Row> rows;
  for (size_t i = 0; i < settings.size(); ++i) {
    const fm4::settings::Setting& s = settings[i];
    const uint32_t row = g.Call(sub_82853370, {0x1C});
    for (uint32_t offset = 0; offset < 0x1C; offset += 4) Store32(base, row + offset, 0);
    Store32(base, row + 0x0, kRowVtable);
    Store32(base, row + 0xC, kFirstRowId + uint32_t(i));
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
    rows.push_back({row, 0, 0, uint32_t(s.default_choice), s.label});
  }
  const std::vector<uint32_t> index = Arrange(base, model, rows, true);
  g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
  std::string text;
  for (size_t i = 0; i < rows.size(); ++i) {
    Row& row = rows[i];
    row.selected = row.initial = Load32(base, row.object + 0x8);
    text += (text.empty() ? "" : ", ") + row.label + " " + std::to_string(row.selected) + " (row " +
            std::to_string(int32_t(index[i]) + 1) + ")";
  }
  {
    std::lock_guard lock(g_mutex);
    g_screen = screen;
    g_rows = std::move(rows);
    g_saved = false;
  }
  REXLOG_INFO("[pause hud] {:08X}: rows added (scene {:02X}): {}", screen, scene, text);
}

void OnInput(const uint8_t* base, uint32_t screen) {
  if (HasRows(screen)) Poll(base);
}

void OnSave(uint8_t* base, uint32_t screen) {
  if (!HasRows(screen)) return;
  Poll(base);
  bool changed = false;
  {
    std::lock_guard lock(g_mutex);
    g_saved = true;
    for (const Row& row : g_rows) changed |= row.selected != row.initial;
  }
  if (changed) fm4::settings::Save();
  // The game's SAVE finds its rows by position (sub_82523978): ours go to the end first, unseen by it.
  Arrange(base, Load32(base, screen + kModel), RowsNow(), false);
  REXLOG_INFO("[pause hud] {:08X}: saved{}", screen, changed ? "" : " (our rows unchanged)");
}

void AfterSave(uint8_t* base, uint32_t screen) {
  if (!HasRows(screen)) return;  // the page went with the SAVE (the usual case)
  Arrange(base, Load32(base, screen + kModel), RowsNow(), true);
}

void BeforeReset(uint8_t* base, uint32_t screen) {
  if (!HasRows(screen)) return;
  const uint32_t model = Load32(base, screen + kModel), list = Load32(base, screen + kList);
  const int32_t focus = int32_t(Load32(base, list + kListFocus));
  {
    std::lock_guard lock(g_mutex);
    g_reset_focus = focus;
  }
  const std::vector<Row> rows = RowsNow();
  // Ours to the end, then out of the list while the game's reset runs.
  Arrange(base, model, rows, false);
  Store32(base, model + 0x1C, Load32(base, model + 0x1C) - 4 * uint32_t(rows.size()));
}

void AfterReset(fm4::guest::Guest& g, uint32_t screen) {
  if (!HasRows(screen)) return;
  uint8_t* base = g.base();
  const uint32_t model = Load32(base, screen + kModel), list = Load32(base, screen + kList);
  std::vector<std::pair<uint32_t, uint32_t>> defaults;  // {row, choice}
  int32_t focus;
  {
    std::lock_guard lock(g_mutex);
    for (const Row& row : g_rows) defaults.push_back({row.object, row.default_choice});
    focus = g_reset_focus;
  }
  Store32(base, model + 0x1C, Load32(base, model + 0x1C) + 4 * uint32_t(defaults.size()));
  Arrange(base, model, RowsNow(), true);  // back in their places
  for (const auto& [row, choice] : defaults) g.Call(sub_824BEEF0, {row, choice, 0});
  // The list re-read its rows without these: again with them, and the focus back where it was (the
  // game's refresh moved it off a focused row of ours).
  g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
  if (focus >= 0) {
    g.Call(sub_82626E28, {list, uint32_t(focus), 1});
    g.CallVirtual(list + kListPart, 0x28, {list + kListPart});
  }
  Poll(base);
}

void OnGone(uint32_t screen) {
  std::vector<std::pair<size_t, int>> put_back;
  std::string text;
  {
    std::lock_guard lock(g_mutex);
    if (!screen || screen != g_screen) return;
    for (size_t i = 0; i < g_rows.size(); ++i) {
      const Row& row = g_rows[i];
      if (g_saved || row.selected == row.initial) continue;
      put_back.push_back({i, int(row.initial)});
      text += (text.empty() ? ": " : ", ") + row.label;
    }
    g_screen = 0;
    g_rows.clear();
  }
  for (const auto& [index, choice] : put_back) fm4::settings::Preview(Page::kHud, index, choice);
  REXLOG_INFO("[pause hud] {:08X} gone{}{}", screen, text, text.empty() ? "" : " put back");
}

}  // namespace fm4::pause_hud
