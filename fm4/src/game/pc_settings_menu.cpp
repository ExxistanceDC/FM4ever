// PC DISPLAY, PC GRAPHICS, ENHANCEMENTS, GAMEPLAY, KEYBOARD +
// MOUSE and DIAGNOSTICS: the recomp's settings as native pages
// of the game's own options menu (PC DISPLAY and PC GRAPHICS
// were one page, PC SETTINGS; DIAGNOSTICS; KEYBOARD + MOUSE,
// named CONTROLS and placed after ENHANCEMENTS earlier).
//
// The game's MULTISCREEN row is left out (game\multiscreen.h).
// My Profile > OPTIONS gets five entries after HEAD TRACKING, and KEYBOARD + MOUSE right after
// CONTROLLER, shown only while the keyboard is the device the button prompts follow (KeyboardRowWanted
// below). Each opens the screen the HUD
// options use (ForzaUI::CHudOptions on the generic options scene 300_i_opt_assists_difficulty: a
// title, a list of "NAME < value >" spinner rows, a description box, the button bar), filled with
// its page of fm4::settings instead of the HUD's rows. Its buttons keep their meaning: a changed value
// is previewed at once (the rows of fm4::settings::AppliesOnSave - display mode, resolutions, aspect,
// upscaling - only at SAVE); A (SAVE) writes fm4.user.toml (never the profile), B (CANCEL) or any other
// way out puts the values back as they were, Y (RESET TO DEFAULT) selects fm4.toml's values. No
// art or string-table changes: the labels are CUserString objects (free text, as the game uses for
// gamertags).
//
// Guest pieces used (default.xex 0.0.4.8, all from FM4ever's own analysis):
//   CMyProfile  menu build sub_82572478: this+0x368 = CMenuCtrl; column 5 = OPTIONS, items
//               0x11..0x16; sub_82665840(menu, column) -> column, sub_82675768(column, TRef* label
//               (consumed), item, enabled, 0) adds an item. A list (the menu itself, a column):
//               +0x18 an id map, +0x28 the vector {first, last, end} of its nodes in screen order,
//               which its destructor (sub_8266DB48 -> sub_8266BBB8) frees; a node (0x34 bytes,
//               sub_82675580): +4 kind (0 a column, 1 an item), +8 id, +0x10 a column's own list.
//               The init (sub_8258F170) runs the build, then sub_826490E0(this+0x364, menu) and,
//               through sub_8255B100, sub_82649160(this+0x364, column, item) puts the focus back:
//               indices (not ids) in the menu's and the column's vectors, kept in the game mode's
//               +0x888 / +0x88C ([0x82DC3828] + 0x10) by sub_8258F868 (from sub_826401D8) before an
//               item's page opens.
//   Menu list   this+0x364 + 0x6C (vtable 0x82051DFC): +0xC0 a stack {first, last} of 0x14-byte
//               entries, +0x10 of each the list shown at that depth (the first: the menu). Its
//               activate (A, sub_82648E98) on a column pushes an entry, re-reads the column's
//               vector (vtable +0x28) and then sends the column-entered event (0x30001).
//               sub_8258CFF0 maps items to actions: sub_82588FE8(this+0x354, item, &{1, scene}, 0)
//               (HUD = item 0x12 -> scene 0x3A). sub_8258F868(this, item) runs an activated item.
//   CHudOptions ctor sub_824B3C48; init sub_82532558 builds 16 rows, asking sub_82523888(this, i)
//               whether row i is skipped, into the list model this+0x194 (row pointers at +0x18)
//               bound to the spinner list with display member "DisplayName"; sub_82523A00 sets
//               the titles on showing; sub_8253D878 runs every frame with the input state (SAVE
//               -> sub_82523DA0 writes the HUD options to the profile, then closes the screen:
//               sub_822B9418()->vt[0x38](this[0x114]); RESET TO DEFAULT -> sub_8253CF10 sets
//               every row to the profile default); sub_82523CF0 (vtable +0x10) frees the rows
//               when the screen goes.
//   Rows        CDataSrcDataItem (vtable 0x82027CA4, 0x1C bytes: +4 value source, +8 selected
//               index, +0xC row, +0x10 label, +0x14 description; SetValue sub_824BEEF0(row, id)).
//   Values      CDynamicListDataSource (ctor sub_826773F0(this, 2), 0x28 bytes; AddItem
//               sub_82678460(this, id, TRef* label, key, user, f1 = -1, enabled)).
//   Strings     IDisplayString refcounted at +0xC: AddRef sub_828DE280, Release sub_824B0F20;
//               CUserString ctor sub_822CC078(this, const wchar_t* big-endian, -1), 0x10 bytes.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/gameplay_credit.h"
#include "app/keybind_dialog.h"
#include "app/keyboard_input.h"
#include "app/pad_style.h"
#include "app/user_settings.h"
#include "game/achievements_menu.h"
#include "game/benchmark.h"
#include "game/enhancements.h"
#include "game/guest_call.h"
#include "game/mode_select_options.h"
#include "game/multiscreen.h"
#include "game/pause_hud_row.h"

REX_EXTERN(sub_82665840);  // CMenuCtrl column by id
REX_EXTERN(sub_82675768);  // CMenuCtrl column: add item
REX_EXTERN(sub_82588FE8);  // item -> action map: insert
REX_EXTERN(sub_826773F0);  // CDynamicListDataSource ctor
REX_EXTERN(sub_82678460);  // CDynamicListDataSource::AddItem
REX_EXTERN(sub_828B5AA8);  // vector<T*>::push_back
REX_EXTERN(sub_824BEEF0);  // CDataSrcDataItem::SetValue(id)
REX_EXTERN(sub_826D3250);  // TRef<IDisplayString> assign (this, const TRef*): AddRef the new, Release the old
REX_EXTERN(sub_82626E28);  // spinner list: select row (list, index, 1)
REX_EXTERN(sub_82360908);  // text element: set text (TRef*)
REX_EXTERN(sub_824B2350);  // header present?
REX_EXTERN(sub_82642F68);  // header: set title (TRef*)
REX_EXTERN(sub_82641A80);  // header: refresh
REX_EXTERN(sub_822B9418);  // the scene manager

REX_EXTERN(__imp__sub_822B1A18);
REX_EXTERN(__imp__sub_82572478);
REX_EXTERN(__imp__sub_8258CFF0);
REX_EXTERN(__imp__sub_8258F868);
REX_EXTERN(__imp__sub_824B3C48);
REX_EXTERN(__imp__sub_82523888);
REX_EXTERN(__imp__sub_82523A00);
REX_EXTERN(__imp__sub_8253D878);
REX_EXTERN(__imp__sub_82523DA0);
REX_EXTERN(__imp__sub_8253CF10);
REX_EXTERN(__imp__sub_82523CF0);

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
using fm4::settings::Page;

constexpr uint32_t kOptionsColumn = 5;
constexpr uint32_t kHudOptionsScene = 0x3A;  // CHudOptions on 300_I_OPT_ASSISTS_DIFFICULTY

// The pages: menu item (after the game's 0x00..0x16; 0x40 was PC SETTINGS; 0x45 GAMEPLAY) and title. All but
// KEYBOARD + MOUSE go after HEAD TRACKING in this order; KEYBOARD + MOUSE goes under CONTROLLER.
struct PageInfo {
  Page page;
  uint32_t item;
  const char* title;
};
constexpr PageInfo kPages[] = {{Page::kDisplay, 0x40, "PC DISPLAY"},
                               {Page::kGraphics, 0x42, "PC GRAPHICS"},
                               // GAMEPLAY above ENHANCEMENTS.
                               {Page::kGameplay, 0x45, "GAMEPLAY"},
                               {Page::kEnhancements, 0x41, "ENHANCEMENTS"},
                               {Page::kControls, 0x44, "KEYBOARD + MOUSE"},
                               {Page::kDiagnostics, 0x43, "DIAGNOSTICS"}};
constexpr uint32_t kKeyboardItem = 0x44;
constexpr uint32_t kControllerItem = 0x11;  // the game's CONTROLLER, OPTIONS' first row
constexpr uint32_t kFirstGameOption = 0x11, kLastGameOption = 0x16;
constexpr uint32_t kMultiscreenItem = 0x15;  // the game's MULTISCREEN, between VIDEO and HEAD TRACKING

const PageInfo* PageOfItem(uint32_t item) {
  for (const PageInfo& p : kPages) {
    if (p.item == item) return &p;
  }
  return nullptr;
}
constexpr uint32_t kRowVtable = 0x82027CA4;  // CDataSrcDataItem
constexpr uint32_t kHeaderCheckGlobal = 0x82DC3828;

using Clock = std::chrono::steady_clock;

std::mutex g_mutex;
// One of FM4ever's items was activated: the next CHudOptions created is FM4ever's, showing that page.
const PageInfo* g_pending = nullptr;
Clock::time_point g_pending_since;
uint32_t g_screen = 0;  // FM4ever's CHudOptions (0 = none)
const PageInfo* g_page = &kPages[0];  // the page it shows
struct Row {
  uint32_t object = 0;
  uint32_t selected = 0;        // as last previewed
  uint32_t initial = 0;         // when the screen opened (CANCEL goes back to it)
  uint32_t default_choice = 0;  // RESET TO DEFAULT
  std::string label;            // for the log: the row's name and its choices' texts
  std::vector<std::string> choices;
};
std::vector<Row> g_rows;

// "DISPLAY RESOLUTION: 2560 X 1440", a row's choice for the log (under g_mutex).
std::string ChoiceText(size_t row, uint32_t choice) {
  if (row >= g_rows.size()) return "?";
  const Row& r = g_rows[row];
  return fmt::format("{}: {}", r.label, choice < r.choices.size() ? r.choices[choice] : std::string("?"));
}
int g_preset_shown = -1;            // PC GRAPHICS's PRESET row as last shown
std::vector<int> g_custom_choices;  // the rows when CUSTOM was last left, for coming back to it
bool g_saved = false;
uint32_t g_profile_screen = 0;  // the CMyProfile that opened FM4ever's page
// KEYBOARD + MOUSE is FM4ever's screen's page, from its creation until it goes (the
// renderer's keyboard picture, game\kbm_keyboard.cpp; read on the render thread).
std::atomic<bool> g_keyboard_page{false};
// While FM4ever's screen's input runs (sub_8253D878): its page title. The dialogs that screen raises
// (leaving with changes: "You have unsaved changes...") take their title from the "ScreenTitles"
// string table - the HUD options' name - and get the page's instead (sub_822B1A18 below).
thread_local const char* t_dialog_title = nullptr;

bool IsOurs(uint32_t screen) {
  std::lock_guard lock(g_mutex);
  return screen && screen == g_screen;
}

const PageInfo& CurrentPage() {
  std::lock_guard lock(g_mutex);
  return *g_page;
}

void BuildRows(Guest& g, uint32_t screen) {
  const uint8_t* base = g.base();
  const uint32_t model = Load32(base, screen + 0x194);
  if (!model) return;
  const PageInfo& page = CurrentPage();
  const std::vector<fm4::settings::Setting> settings = fm4::settings::Snapshot(page.page);
  std::vector<Row> rows;
  for (size_t k = 0; k < settings.size(); ++k) {
    const fm4::settings::Setting& s = settings[k];
    const uint32_t row = g.Call(sub_82853370, {0x1C});
    for (uint32_t offset = 0; offset < 0x1C; offset += 4) Store32(g.base(), row + offset, 0);
    Store32(g.base(), row + 0x0, kRowVtable);
    Store32(g.base(), row + 0xC, uint32_t(k));
    // The row keeps the references String() returned.
    Store32(g.base(), row + 0x10, g.String(s.label));
    Store32(g.base(), row + 0x14, g.String(s.description));
    const uint32_t source = g.Call(sub_82853370, {0x28});
    g.Call(sub_826773F0, {source, 2});
    for (size_t j = 0; j < s.choices.size(); ++j) {
      const uint32_t label = g.String(s.choices[j]);
      // AddItem(this, id, &label, key, user data, f1 = -1, enabled): copies the reference.
      g.Call(sub_82678460, {source, uint32_t(j), g.Slot(label), 0, uint32_t(j), 0, 1}, -1.0);
      g.Reset();
      g.Release(label);
    }
    Store32(g.base(), row + 0x4, source);
    const uint32_t slot = g.Alloc(4);
    Store32(g.base(), slot, row);
    g.Call(sub_828B5AA8, {model + 0x18, slot});
    g.Reset();
    g.Call(sub_824BEEF0, {row, uint32_t(s.current), 0});
    const uint32_t selected = Load32(base, row + 0x8);
    rows.push_back({row, selected, selected, uint32_t(s.default_choice), s.label, s.choices});
  }
  REXLOG_INFO("[pc-settings] screen {:08X} ({}): {} rows", screen, page.title, rows.size());
  std::lock_guard lock(g_mutex);
  if (page.page == Page::kGraphics && fm4::settings::PresetRow() < rows.size()) {
    g_preset_shown = int(rows[fm4::settings::PresetRow()].selected);
  }
  g_custom_choices.clear();
  g_rows = std::move(rows);
  g_saved = false;
}

// The player moved a spinner (the list keeps the row's selected index at +8): preview the choice,
// except on rows applied at SAVE (fm4::settings::AppliesOnSave). True when a row changed.
bool PollRows(const uint8_t* base) {
  std::vector<std::pair<size_t, int>> changes;
  std::vector<std::string> texts;
  Page page;
  {
    std::lock_guard lock(g_mutex);
    page = g_page->page;
    for (size_t k = 0; k < g_rows.size(); ++k) {
      const uint32_t selected = Load32(base, g_rows[k].object + 0x8);
      if (selected != g_rows[k].selected) {
        g_rows[k].selected = selected;
        changes.push_back({k, int(selected)});
        texts.push_back(ChoiceText(k, selected));
      }
    }
  }
  for (size_t i = 0; i < changes.size(); ++i) {
    const auto& [row, choice] = changes[i];
    if (fm4::settings::AppliesOnSave(page, row)) {
      REXLOG_INFO("[pc-settings] row {} -> choice {} (applied at SAVE) - {}", row, choice, texts[i]);
      continue;
    }
    REXLOG_INFO("[pc-settings] row {} -> choice {} - {}", row, choice, texts[i]);
    fm4::settings::Preview(page, row, choice);
  }
  return !changes.empty();
}

// Rows that do not apply with the others' choices are hidden (fm4::settings::HiddenRows), live: the
// list model (the screen's +0x194; rows a vector {first, last, end} at +0x18, which the list reads
// through the model's count and item methods) holds the shown ones in page order - built with
// every row, so its capacity takes them all back. The list (+0x190) then re-reads it through its
// refresh (vtable +0x28 of its part at +0x6C, as RESET TO DEFAULT does: re-reads the count and the
// visible rows, clamps the focus), and the focus goes back to the row it was on (selected index at
// +0x6C +0xEC; sub_82626E28 sets it as the list itself does).
void ShowRows(Guest& g, uint32_t screen, bool refresh) {
  uint8_t* base = g.base();
  const uint32_t model = Load32(base, screen + 0x194);
  if (!model) return;
  std::vector<uint32_t> objects;
  std::vector<int> choices;
  Page page;
  {
    std::lock_guard lock(g_mutex);
    page = g_page->page;
    for (const Row& row : g_rows) {
      objects.push_back(row.object);
      choices.push_back(int(Load32(base, row.object + 0x8)));
    }
  }
  const std::vector<bool> hidden = fm4::settings::HiddenRows(page, choices);
  std::vector<uint32_t> shown;
  for (size_t k = 0; k < objects.size(); ++k) {
    if (k >= hidden.size() || !hidden[k]) shown.push_back(objects[k]);
  }
  const uint32_t first = Load32(base, model + 0x18), last = Load32(base, model + 0x1C);
  const uint32_t end = Load32(base, model + 0x20);
  const uint32_t count = (last - first) / 4;
  bool same = count == shown.size();
  for (uint32_t i = 0; same && i < count; ++i) same = Load32(base, first + 4 * i) == shown[i];
  if (same || first + 4 * uint32_t(shown.size()) > end) return;
  const uint32_t list = Load32(base, screen + 0x190);
  uint32_t focused = 0;
  if (refresh && list) {
    const int32_t index = int32_t(Load32(base, list + 0x6C + 0xEC));
    if (index >= 0 && uint32_t(index) < count) focused = Load32(base, first + 4 * uint32_t(index));
  }
  for (size_t i = 0; i < shown.size(); ++i) Store32(base, first + 4 * uint32_t(i), shown[i]);
  Store32(base, model + 0x1C, first + 4 * uint32_t(shown.size()));
  REXLOG_INFO("[pc-settings] screen {:08X}: {} of {} rows shown", screen, shown.size(),
              objects.size());
  if (!refresh || !list) return;
  g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  const auto at = std::find(shown.begin(), shown.end(), focused);
  if (focused && at != shown.end()) {
    g.Call(sub_82626E28, {list, uint32_t(at - shown.begin()), 1});
    g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  }
}

// PC GRAPHICS's PRESET row, after the spinners moved. `moved_by_player`: a move of the
// row itself sets the rows of that preset, and a move onto CUSTOM brings back the rows as they were
// when CUSTOM was last left. Then the row shows what the rows add up to, so a row changed by hand
// reads CUSTOM, and CUSTOM with nothing to bring back returns to the preset in force.
void FollowPreset(Guest& g, uint32_t screen, bool moved_by_player) {
  uint8_t* base = g.base();
  const size_t preset_row = fm4::settings::PresetRow();
  const int custom = fm4::settings::PresetCustomChoice();
  std::vector<uint32_t> objects;
  std::vector<int> choices;
  {
    std::lock_guard lock(g_mutex);
    if (g_page->page != Page::kGraphics || preset_row >= g_rows.size()) return;
    for (const Row& row : g_rows) {
      objects.push_back(row.object);
      choices.push_back(int(Load32(base, row.object + 0x8)));
    }
  }
  const int was = g_preset_shown;
  const int now = choices[preset_row];
  if (moved_by_player && now != was) {
    std::vector<std::pair<size_t, int>> sets;
    if (now != custom) {
      if (was == custom) g_custom_choices = choices;
      sets = fm4::settings::PresetChoices(now);
    } else {
      // Only the rows presets set: any other changed since keeps its value.
      for (const size_t row : fm4::settings::PresetSetRows()) {
        if (row < g_custom_choices.size()) sets.push_back({row, g_custom_choices[row]});
      }
    }
    for (const auto& [row, choice] : sets) {
      g.Call(sub_824BEEF0, {objects[row], uint32_t(choice), 0});
      choices[row] = choice;
    }
    std::string name;
    {
      std::lock_guard lock(g_mutex);
      name = ChoiceText(preset_row, uint32_t(now));
    }
    REXLOG_INFO("[pc-settings] PRESET -> choice {}: {} rows set - {}", now, sets.size(), name);
  }
  // The choice moved to (or shown) stays while its rows hold: DEFAULT picked on a Linux page that STEAM DECK's rows also
  // match reads DEFAULT.
  const int matching = fm4::settings::MatchingPreset(choices, now);
  if (matching != now) g.Call(sub_824BEEF0, {objects[preset_row], uint32_t(matching), 0});
  g_preset_shown = matching;
  const uint32_t list = Load32(base, screen + 0x190);
  if (list) g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  PollRows(base);
}

// KEYBOARD + MOUSE's KEY BINDINGS row: its value is the count of actions off the layout's keys
// ("n CHANGED"), which the bindings screen changes while the page stays up (and the KEYBOARD LAYOUT row with it). The
// row has one choice, so the spinner never steps (and the scene hides its arrows, game\kbm_keyboard.cpp); that
// choice's text is rewritten whenever the count differs from the one shown - after the screen saves, after the
// layout row moves - in the value list's only item (CDynamicListDataSource: items of 0x38 bytes from +0x18, the label
// TRef at +0xC, assigned with sub_826D3250 as AddItem does), then the list redraws its rows.
void KeepBindingsValue(Guest& g, uint32_t screen) {
  const std::string text = fm4::settings::KeyBindingsValue(fm4::keyboard_input::ChangedCount());
  uint32_t object = 0;
  {
    std::lock_guard lock(g_mutex);
    if (g_page->page != Page::kControls || fm4::settings::KeyBindingsRow() >= g_rows.size()) return;
    const Row& row = g_rows[fm4::settings::KeyBindingsRow()];
    if (row.choices.size() == 1 && row.choices[0] == text) return;
    object = row.object;
  }
  if (!object) return;
  const uint8_t* base = g.base();
  const uint32_t source = Load32(base, object + 0x4);
  const uint32_t first = source ? Load32(base, source + 0x18) : 0;
  if (!first || Load32(base, source + 0x1C) - first != 0x38) return;  // one item
  const uint32_t label = g.String(text);
  g.Call(sub_826D3250, {first + 0xC, g.Slot(label)});
  g.Reset();
  g.Release(label);
  {
    std::lock_guard lock(g_mutex);
    if (fm4::settings::KeyBindingsRow() < g_rows.size() && g_rows[fm4::settings::KeyBindingsRow()].object == object) {
      g_rows[fm4::settings::KeyBindingsRow()].choices = {text};
    }
  }
  REXLOG_INFO("[pc-settings] KEY BINDINGS: {}", text);
  const uint32_t list = Load32(base, screen + 0x190);
  if (list) g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
}

void SetTitle(Guest& g, uint32_t screen) {
  const uint32_t title = g.String(CurrentPage().title);
  g.Call(sub_82360908, {screen + 0x178, g.Slot(title)});  // TEXT_SCREEN_NAME
  g.Reset();
  if (g.Call(sub_824B2350, {Load32(g.base(), kHeaderCheckGlobal)})) {
    const uint32_t header = g.CallVirtual(screen, 0xB4, {screen});
    if (header) {
      g.Call(sub_82642F68, {header, g.Slot(title)});
      g.Reset();
      g.Call(sub_82641A80, {header});
    }
  }
  g.Release(title);
}

// KEYBOARD + MOUSE's row (under CONTROLLER, shown only while the
// keyboard is in use). Its node is put in OPTIONS' vector or taken out of it; the column's id map
// keeps it either way. The menu is built anew whenever My Profile opens and whenever it comes back
// from one of its pages; in between the row follows the device as OPTIONS is entered from the menu's
// top level (OnMenuActivate), while the column's rows are not on the screen. UI thread.
constexpr uint32_t kListNodes = 0x28;  // a list's node vector {first, last, end}
constexpr uint32_t kNodeKind = 0x4, kNodeId = 0x8, kNodeList = 0x10;
constexpr uint32_t kKindColumn = 0;
constexpr uint32_t kMenuStack = 0xC0, kStackEntry = 0x14, kEntryList = 0x10;  // the menu list's stack
constexpr uint32_t kGameObject = 0x82DC3828;
constexpr uint32_t kFocusColumn = 0x10 + 0x888, kFocusItem = 0x10 + 0x88C;  // the focus put back

struct KeyboardRow {
  uint32_t menu = 0;     // the My Profile menu last built (the screen's +0x368)
  uint32_t options = 0;  // its OPTIONS column's list
  uint32_t node = 0;     // the row's node in it (0: not made)
  bool shown = false;    // in the column's vector
};
KeyboardRow g_keyboard;
// The row as an OPTIONS row last opened its page: the focus kept then (indices) counts in that layout.
bool g_keyboard_shown_at_open = false;

// The keyboard is the device the button prompts follow (app\pad_style.h): BUTTON PROMPTS AUTO with
// the keyboard in use (a key pressed last, or no controller connected), or BUTTON PROMPTS KEYBOARD.
bool KeyboardRowWanted() { return fm4::pad_style::Current() == fm4::pad_style::Style::kKeyboard; }

std::vector<uint32_t> ListNodes(const uint8_t* base, uint32_t list) {
  std::vector<uint32_t> nodes;
  const uint32_t first = Load32(base, list + kListNodes), last = Load32(base, list + kListNodes + 4);
  if (!first || last < first || (last - first) % 4 != 0 || last - first > 0x1000) return nodes;
  for (uint32_t at = first; at < last; at += 4) nodes.push_back(Load32(base, at));
  return nodes;
}

// The menu's OPTIONS column node's index in the menu's vector (-1: none).
int OptionsIndex(const uint8_t* base, uint32_t menu) {
  const std::vector<uint32_t> nodes = ListNodes(base, menu);
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (Load32(base, nodes[i] + kNodeKind) == kKindColumn && Load32(base, nodes[i] + kNodeId) == kOptionsColumn) {
      return int(i);
    }
  }
  return -1;
}

// `nodes` as the list's node vector, within its storage: false, and nothing changed, if they are more than it holds.
bool SetListNodes(uint8_t* base, uint32_t list, const std::vector<uint32_t>& nodes) {
  const uint32_t first = Load32(base, list + kListNodes), end = Load32(base, list + kListNodes + 8);
  if (!first || first + 4 * uint32_t(nodes.size()) > end) return false;
  for (size_t i = 0; i < nodes.size(); ++i) Store32(base, first + 4 * uint32_t(i), nodes[i]);
  Store32(base, list + kListNodes + 4, first + 4 * uint32_t(nodes.size()));
  return true;
}

// MULTISCREEN out of OPTIONS' vector, right after the game's build (nothing has read the rows or their indices yet).
// Its node stays in the column's id map and is not freed with the column, as the keyboard row's taken out.
void RemoveMultiscreenRow(uint8_t* base, uint32_t list) {
  std::vector<uint32_t> nodes = ListNodes(base, list);
  const auto gone = std::remove_if(nodes.begin(), nodes.end(), [base](uint32_t node) {
    return Load32(base, node + kNodeId) == kMultiscreenItem;
  });
  if (gone == nodes.end()) {
    REXLOG_WARN("[pc-settings] OPTIONS {:08X}: no MULTISCREEN row to leave out", list);
    return;
  }
  nodes.erase(gone, nodes.end());
  SetListNodes(base, list, nodes);
}

// The node in or out of the column's vector, in: right after CONTROLLER (first if there is none). It
// stays within the vector's storage (the column was built with the row in it, or the row was added
// with the game's own push_back): false, and nothing changed, if it would not.
bool PlaceKeyboardRow(uint8_t* base, uint32_t list, uint32_t node, bool show) {
  std::vector<uint32_t> nodes = ListNodes(base, list);
  nodes.erase(std::remove(nodes.begin(), nodes.end(), node), nodes.end());
  if (show) {
    size_t at = 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
      if (Load32(base, nodes[i] + kNodeId) == kControllerItem) at = i + 1;
    }
    nodes.insert(nodes.begin() + std::ptrdiff_t(at), node);
  }
  return SetListNodes(base, list, nodes);
}

// Adds the row to the column with the game's own add (id map and vector): its node, or 0.
uint32_t AddKeyboardNode(Guest& g, uint32_t list) {
  const PageInfo* page = PageOfItem(kKeyboardItem);
  const uint32_t label = g.String(page->title);  // AddItem consumes the label reference
  g.Call(sub_82675768, {list, g.Slot(label), kKeyboardItem, 1, 0});
  g.Reset();
  const std::vector<uint32_t> nodes = ListNodes(g.base(), list);
  if (nodes.empty() || Load32(g.base(), nodes.back() + kNodeId) != kKeyboardItem) {
    REXLOG_WARN("[pc-settings] OPTIONS {:08X}: {} not found after adding it", list, page->title);
    return 0;
  }
  return nodes.back();
}

// My Profile's menu was built (the other pages added to `column`, OPTIONS).
void SetUpKeyboardRow(Guest& g, uint32_t menu, uint32_t column) {
  uint8_t* base = g.base();
  g_keyboard = KeyboardRow{menu, column, 0, false};
  bool want = KeyboardRowWanted();
  // Coming back from a page inside OPTIONS, the focus the init puts back (sub_82649160) is an index
  // into the rows as they were when that page opened: the row is as it was then, so the focus lands
  // on the same row (and never past the last one). Entering OPTIONS again follows the device.
  const char* why = "the device in use";
  if (const uint32_t game = Load32(base, kGameObject)) {
    const int32_t focus_column = int32_t(Load32(base, game + kFocusColumn));
    const int32_t focus_item = int32_t(Load32(base, game + kFocusItem));
    if (focus_item >= 0 && focus_column >= 0 && focus_column == OptionsIndex(base, menu)) {
      want = g_keyboard_shown_at_open;
      why = "as when the page opened";
    }
  }
  if (want) {
    g_keyboard.node = AddKeyboardNode(g, column);  // added last, then moved
    g_keyboard.shown = g_keyboard.node != 0;
    if (g_keyboard.shown) PlaceKeyboardRow(base, column, g_keyboard.node, true);
  }
  REXLOG_INFO("[pc-settings] My Profile > OPTIONS: {} {} ({})", PageOfItem(kKeyboardItem)->title,
              g_keyboard.shown ? "shown" : "hidden", why);
}

}  // namespace

namespace fm4::pc_settings_menu {

// A menu list's activate (A; sub_82648E98, hooked in game\benchmark.cpp), before the game's: on My
// Profile's menu at its top level, OPTIONS' rows are not on the screen and are read again if this
// enters OPTIONS, so the row follows the device in use now.
void OnMenuActivate(PPCContext& ctx, uint8_t* base) {
  KeyboardRow& row = g_keyboard;
  if (!row.menu || !row.options) return;
  const uint32_t list = ctx.r3.u32;
  const uint32_t first = Load32(base, list + kMenuStack), last = Load32(base, list + kMenuStack + 4);
  if (!first || last - first != kStackEntry || Load32(base, first + kEntryList) != row.menu) return;
  const int options = OptionsIndex(base, row.menu);
  if (options < 0 || Load32(base, ListNodes(base, row.menu)[size_t(options)] + kNodeList) != row.options) return;
  const bool want = KeyboardRowWanted();
  if (want == row.shown) return;
  if (want && !row.node) {
    Guest g(ctx, base);
    row.node = AddKeyboardNode(g, row.options);
    if (!row.node) return;
    row.shown = true;  // added last, then moved
  }
  // Taken out, the node stays in the column's id map and is not freed with the column (its
  // destructor frees the vector's nodes): one small node, only after a change of device.
  if (PlaceKeyboardRow(base, row.options, row.node, want)) row.shown = want;
  REXLOG_INFO("[pc-settings] My Profile > OPTIONS: {} {} (the device in use)", PageOfItem(kKeyboardItem)->title,
              row.shown ? "shown" : "hidden");
}

// KEYBOARD + MOUSE is opening (its row activated in the last 10 s, its screen not made yet) or open: its scene's
// files read now are its own (game\kbm_keyboard.cpp). Any thread.
bool KeyboardPageOpening() {
  std::lock_guard lock(g_mutex);
  if (g_pending) return g_pending->item == kKeyboardItem && Clock::now() - g_pending_since < std::chrono::seconds(10);
  return g_screen && g_page->item == kKeyboardItem;
}

// KEYBOARD + MOUSE's screen exists (created, not yet gone). Any thread, cheap.
bool KeyboardPageShown() { return g_keyboard_page.load(std::memory_order_relaxed); }

}  // namespace fm4::pc_settings_menu

// CMyProfile: builds the menu tree; OPTIONS gets FM4ever's pages last, KEYBOARD + MOUSE under CONTROLLER.
REX_HOOK_RAW(sub_82572478) {
  const uint32_t profile = ctx.r3.u32;
  __imp__sub_82572478(ctx, base);
  Guest g(ctx, base);
  const uint32_t menu = Load32(base, profile + 0x368);
  fm4::achievements_menu::AddRow(g, menu);  // ACHIEVEMENTS after AFFINITY
  const uint32_t column = menu ? g.Call(sub_82665840, {menu, kOptionsColumn}) : 0;
  if (!column) {
    REXLOG_WARN("[pc-settings] My Profile menu {:08X}: no OPTIONS column", menu);
    return;
  }
  if (!fm4::multiscreen::Available()) RemoveMultiscreenRow(base, column);
  for (const PageInfo& page : kPages) {
    if (page.item == kKeyboardItem) continue;  // SetUpKeyboardRow
    // AddItem consumes the label reference.
    const uint32_t label = g.String(page.title);
    g.Call(sub_82675768, {column, g.Slot(label), page.item, 1, 0});
    g.Reset();
  }
  REXLOG_INFO("[pc-settings] My Profile > OPTIONS: {} pages added", std::size(kPages) - 1);
  SetUpKeyboardRow(g, menu, column);
  // Opened by SELECT on the mode select: the focus the init puts back (sub_8255B100, after this build) is
  // OPTIONS' first row - indices in the lists as built, so found here, with ACHIEVEMENTS and the keyboard row in.
  if (fm4::mode_select_options::TakeOpenOptions()) {
    const int options = OptionsIndex(base, menu);
    const uint32_t game = Load32(base, kGameObject);
    if (options >= 0 && game) {
      Store32(base, game + kFocusColumn, uint32_t(options));
      Store32(base, game + kFocusItem, 0);
    }
    REXLOG_INFO("[pc-settings] My Profile opened by SELECT on the mode select: focus on OPTIONS (column {})", options);
  }
}

// CMyProfile: item -> action map; FM4ever's pages open the HUD options' screen.
REX_HOOK_RAW(sub_8258CFF0) {
  const uint32_t profile = ctx.r3.u32;
  __imp__sub_8258CFF0(ctx, base);
  Guest g(ctx, base);
  for (const PageInfo& page : kPages) {
    const uint32_t action = g.Alloc(8);
    Store32(base, action, 1);
    Store32(base, action + 4, kHudOptionsScene);
    g.Call(sub_82588FE8, {profile + 0x354, page.item, action, 0});
    g.Reset();
  }
}

// CMyProfile: an item was activated.
REX_HOOK_RAW(sub_8258F868) {
  // An OPTIONS row's page opens and the game keeps the focus (indices) to come back to.
  const uint32_t item = ctx.r4.u32;
  if ((item >= kFirstGameOption && item <= kLastGameOption) || PageOfItem(item)) {
    g_keyboard_shown_at_open = g_keyboard.shown;
  }
  if (const PageInfo* page = PageOfItem(item)) {
    std::lock_guard lock(g_mutex);
    g_pending = page;
    g_pending_since = Clock::now();
    g_profile_screen = ctx.r3.u32;
  }
  __imp__sub_8258F868(ctx, base);
}

// CHudOptions constructor: the one created right after one of FM4ever's items was activated is FM4ever's.
REX_HOOK_RAW(sub_824B3C48) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_824B3C48(ctx, base);
  std::lock_guard lock(g_mutex);
  if (g_pending && Clock::now() - g_pending_since < std::chrono::seconds(10)) {
    g_screen = screen;
    g_page = g_pending;
    g_rows.clear();
    g_keyboard_page = g_page->item == kKeyboardItem;
    REXLOG_INFO("[pc-settings] screen {:08X} created ({})", screen, g_page->title);
  } else if (screen == g_screen) {
    g_screen = 0;  // a HUD options screen at the same address
    g_rows.clear();
    g_keyboard_page = false;
  }
  g_pending = nullptr;
}

// CHudOptions: is HUD row i hidden? On FM4ever's every HUD row is, and the first query (init, with the
// list model created and not yet bound) adds FM4ever's rows instead.
REX_HOOK_RAW(sub_82523888) {
  const uint32_t screen = ctx.r3.u32;
  if (!IsOurs(screen)) {
    __imp__sub_82523888(ctx, base);
    return;
  }
  bool build;
  {
    std::lock_guard lock(g_mutex);
    build = g_rows.empty();
  }
  if (build && ctx.r4.u32 == 0) {
    Guest g(ctx, base);
    BuildRows(g, screen);
    ShowRows(g, screen, false);  // the list is not bound yet: it reads them then
  }
  ctx.r3.u64 = 1;
}

// CHudOptions shown: titles.
REX_HOOK_RAW(sub_82523A00) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_82523A00(ctx, base);
  Guest g(ctx, base);
  if (!IsOurs(screen)) {
    fm4::pause_hud::OnShown(g, screen);  // the game's HUD page: COCKPIT FOV, POWER UNITS
    return;
  }
  SetTitle(g, screen);
}

// CHudOptions input (every frame): the game moves the spinners; changes are previewed after it.
REX_HOOK_RAW(sub_8253D878) {
  const uint32_t screen = ctx.r3.u32;
  const bool ours = IsOurs(screen);
  t_dialog_title = ours ? CurrentPage().title : nullptr;
  __imp__sub_8253D878(ctx, base);
  t_dialog_title = nullptr;
  if (!ours) fm4::pause_hud::OnInput(base, screen);
  // GAMEPLAY's credit line under its rows (app\gameplay_credit.h), while the page is up.
  if (ours && CurrentPage().page == Page::kGameplay) fm4::gameplay_credit::Show();
  if (ours && CurrentPage().page == Page::kControls) {
    Guest g(ctx, base);
    KeepBindingsValue(g, screen);
  }
  if (ours && PollRows(base)) {
    Guest g(ctx, base);
    FollowPreset(g, screen, true);
    ShowRows(g, screen, true);
  }
  // Back from the benchmark: the focus on RUN BENCHMARK, the last row shown, where the
  // player left the page (the page is made anew, focused on its first row).
  if (ours && CurrentPage().page == Page::kGraphics && fm4::benchmark::TakeReturnFocus()) {
    const uint32_t model = Load32(base, screen + 0x194), list = Load32(base, screen + 0x190);
    if (model && list) {
      const uint32_t count = (Load32(base, model + 0x1C) - Load32(base, model + 0x18)) / 4;
      if (count) {
        Guest g(ctx, base);
        g.Call(sub_82626E28, {list, count - 1, 1});
        g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
      }
    }
  }
}

namespace fm4::car_tokens {
bool OverrideString(PPCContext& ctx, uint8_t* base);
}
namespace fm4::bigshot {
bool OverrideString(PPCContext& ctx, uint8_t* base);
}

// A localized string (out TRef*, table name, string id) -> out: while FM4ever's screen's input runs, the
// "ScreenTitles" table's (the HUD options' name, the title of the dialogs it raises) is FM4ever's page's
// title - a CUserString with the one reference the TRef holds, as the game's own.
REX_HOOK_RAW(sub_822B1A18) {
  if (fm4::car_tokens::OverrideString(ctx, base)) return;  // car_tokens.cpp
  if (fm4::bigshot::OverrideString(ctx, base)) return;     // bigshot.cpp
  if (t_dialog_title) {
    const char* table = reinterpret_cast<const char*>(base + ctx.r4.u32);
    if (std::strcmp(table, "ScreenTitles") == 0) {
      const uint32_t out = ctx.r3.u32;
      Guest g(ctx, base);
      Store32(base, out, g.String(t_dialog_title));
      ctx.r3.u64 = out;
      return;
    }
  }
  __imp__sub_822B1A18(ctx, base);
}

// CHudOptions SAVE: the HUD options go to the profile; FM4ever's to fm4.user.toml. Then close.
REX_HOOK_RAW(sub_82523DA0) {
  const uint32_t screen = ctx.r3.u32;
  if (!IsOurs(screen)) {
    fm4::pause_hud::OnSave(base, screen);
    __imp__sub_82523DA0(ctx, base);
    fm4::pause_hud::AfterSave(base, screen);
    return;
  }
  PollRows(base);
  // SAVE on PC GRAPHICS's RUN BENCHMARK row also starts the benchmark, on DIAGNOSTICS's DELETE
  // LOGS AND REPORTS row deletes them: the focused row is the list's selected index (+0x6C +0xEC)
  // into the rows shown (the model's vector at +0x18, ShowRows).
  bool benchmark = false, delete_logs = false, key_bindings = false;
  {
    std::lock_guard lock(g_mutex);
    const uint32_t list = Load32(base, screen + 0x190), model = Load32(base, screen + 0x194);
    auto focused = [&](size_t row) {
      if (!list || !model || row >= g_rows.size()) return false;
      const int32_t index = int32_t(Load32(base, list + 0x6C + 0xEC));
      const uint32_t first = Load32(base, model + 0x18), last = Load32(base, model + 0x1C);
      return index >= 0 && uint32_t(index) < (last - first) / 4 &&
             Load32(base, first + 4 * uint32_t(index)) == g_rows[row].object;
    };
    benchmark = g_page->page == Page::kGraphics && focused(fm4::settings::BenchmarkRow());
    delete_logs = g_page->page == Page::kDiagnostics && focused(fm4::settings::DeleteLogsRow());
    key_bindings = g_page->page == Page::kControls && focused(fm4::settings::KeyBindingsRow());
  }
  // SAVE on KEYBOARD + MOUSE's KEY BINDINGS row: the bindings screen opens over the page, which
  // stays up as it is (nothing saved, nothing closed; its other rows keep their previews for its own SAVE / CANCEL).
  // The screen saves the bindings itself; the row's value follows (KeepBindingsValue).
  if (key_bindings) {
    REXLOG_INFO("[pc-settings] screen {:08X}: KEY BINDINGS", screen);
    fm4::keybind_dialog::Open();
    return;
  }
  // Rows applied at SAVE take their choice now, once, before the values are written (ApplyOnSave
  // and Save run on the UI thread in call order).
  bool enhancements = false;
  {
    std::vector<std::pair<size_t, int>> on_save;
    Page page;
    {
      std::lock_guard lock(g_mutex);
      page = g_page->page;
      for (size_t k = 0; k < g_rows.size(); ++k) {
        if (g_rows[k].selected != g_rows[k].initial && fm4::settings::AppliesOnSave(page, k)) {
          REXLOG_INFO("[pc-settings] row {} -> choice {} applied at SAVE - {}", k, g_rows[k].selected,
                      ChoiceText(k, g_rows[k].selected));
          on_save.push_back({k, int(g_rows[k].selected)});
        }
      }
    }
    fm4::settings::ApplyOnSave(page, std::move(on_save));
    enhancements = page == Page::kEnhancements;
  }
  fm4::settings::Save();
  // INFINITE MONEY's spinner took effect as it moved;
  // the on-screen credits are pushed, not read.
  if (enhancements) fm4::enhancements::RefreshCredits(ctx, base);
  if (delete_logs) {
    REXLOG_INFO("[pc-settings] DELETE LOGS AND REPORTS");
    fm4::settings::DeleteLogsAndReports();  // after the save (both on the UI thread, in order)
  }
  {
    std::lock_guard lock(g_mutex);
    g_saved = true;
  }
  Guest g(ctx, base);
  const uint32_t manager = g.Call(sub_822B9418, {});
  const uint32_t handle = Load32(base, screen + 0x114);
  uint32_t profile;
  {
    std::lock_guard lock(g_mutex);
    profile = g_profile_screen;
  }
  g.CallVirtual(manager, 0x38, {manager, handle});
  REXLOG_INFO("[pc-settings] screen {:08X}: saved, closed", screen);
  if (benchmark) {
    REXLOG_INFO("[pc-settings] RUN BENCHMARK (My Profile {:08X})", profile);
    fm4::benchmark::Start(ctx, base, profile);
  }
}

// CHudOptions RESET TO DEFAULT: every row to fm4.toml's value (previewed like a spinner move).
REX_HOOK_RAW(sub_8253CF10) {
  const uint32_t screen = ctx.r3.u32;
  if (!IsOurs(screen)) {
    fm4::pause_hud::BeforeReset(base, screen);
    __imp__sub_8253CF10(ctx, base);
    Guest g(ctx, base);
    fm4::pause_hud::AfterReset(g, screen);
    return;
  }
  std::vector<Row> rows;
  {
    std::lock_guard lock(g_mutex);
    rows = g_rows;
  }
  Guest g(ctx, base);
  for (const Row& row : rows) g.Call(sub_824BEEF0, {row.object, row.default_choice, 0});
  // As the game's reset: the list redraws its rows, and the screen counts as changed.
  const uint32_t list = Load32(base, screen + 0x190);
  if (list) g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  base[screen + 0x198] = 1;
  KeepBindingsValue(g, screen);  // RESET TO DEFAULT leaves the key bindings as they are
  PollRows(base);
  FollowPreset(g, screen, false);
  ShowRows(g, screen, true);
  REXLOG_INFO("[pc-settings] screen {:08X}: reset to defaults", screen);
}

// CHudOptions goes (its rows are freed): unless saved, the previewed values go back.
REX_HOOK_RAW(sub_82523CF0) {
  const uint32_t screen = ctx.r3.u32;
  fm4::pause_hud::OnGone(screen);
  // GAMEPLAY's credit line goes with its screen (app\gameplay_credit.h).
  if (IsOurs(screen) && CurrentPage().page == Page::kGameplay) fm4::gameplay_credit::Hide();
  if (IsOurs(screen)) {
    std::vector<Row> rows;
    bool saved;
    Page page;
    {
      std::lock_guard lock(g_mutex);
      rows = std::move(g_rows);
      g_rows.clear();
      saved = g_saved;
      page = g_page->page;
      g_screen = 0;
      g_keyboard_page = false;
    }
    size_t reverted = 0;
    for (size_t k = 0; k < rows.size(); ++k) {
      // A row applied at SAVE was never previewed: nothing to put back.
      if (!saved && rows[k].selected != rows[k].initial &&
          !fm4::settings::AppliesOnSave(page, k)) {
        fm4::settings::Preview(page, k, int(rows[k].initial));
        ++reverted;
      }
    }
    REXLOG_INFO("[pc-settings] screen {:08X} gone: {}", screen,
                saved ? std::string("saved") : fmt::format("cancelled, {} values put back", reverted));
  }
  __imp__sub_82523CF0(ctx, base);
}
