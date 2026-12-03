// The game's CONTROLLER page (My Profile > OPTIONS > CONTROLLER): FM4ever's rows after the game's,
// BUTTON PROMPTS (AUTO / XBOX / PLAYSTATION / NINTENDO), the DualSense rows (THROTTLE, THROTTLE
// FEEL - shown only with THROTTLE on -, BRAKE, ABS PULSE, LIGHT EFFECTS; shown only while the
// controller in use is a DualSense), TRIGGER RUMBLE (shown only while the controller in use is an
// Xbox One / Series pad whose trigger motors the game reaches; it comes and goes as the pad in
// hand changes, the page asking every frame) and SWAP A / B (the last, shown with the Nintendo
// style only), and the page's callout lines aimed at the buttons of the pad picture in use.
//
// The rows are fm4::settings::Page::kController (app\user_settings.cpp): a change is previewed at once
// (the prompts and pictures follow), the page's SAVE writes them to fm4.user.toml with the game's own
// values to the profile, and leaving without saving puts them back. The game finds its seven rows by
// their ids (0-6), never by place, so FM4ever's (ids 0x40 on) after them are left alone by its load,
// save and callout code; the list already scrolls (4 visible slots for 7 rows).
//
// The pad picture itself (Options\OPT_Controller) is swapped by the renderer by its hash
// (gpu\wide_art.cpp); the page's callout lines are laid out again in their meshes (game\controller_lines.cpp).
// The lines go by place (the game's A to the bottom button, its B to the right-hand one); with SWAP A / B
// the game's A is the right-hand button, so the page shows the game's A and B texts in each other's
// labels: the right-hand button's line then reads HANDBRAKE.
//
// Guest pieces used (default.xex 0.0.4.8, all from FM4ever's own analysis):
//   CControllerLayout (scene 0x28, 831_C_OPT_CONTROLLER; factory sub_824C32F0, 0x230 bytes):
//     +0x8 scene, +0x160 LIST_SPINNER, +0x168 its model (rows vector at +0x18, as CHudOptions'),
//     +0x224 device (0 controller, 1 wheel, 2 Bristol), +0x225 advanced view shown.
//     sub_82501780 builds the spinner rows (only from the page's show, sub_82510B28);
//     sub_82514C28 runs every frame with the input; sub_8250E520 writes the basic rows to the profile
//     (A, or Save in the unsaved-changes dialog); sub_82513648 RESET TO DEFAULT (basic);
//     sub_824F8388 (vtable slot 7) frees the rows when the page goes.
//   Its labels: 12-byte holders bound by sub_82510B28 (sub_82987738(screen, name, holder)), TEXT_A at
//     +0x194 (404), TEXT_B at +0x170 (368); +4 the element. sub_82360958(holder, text) sets a label's
//     UTF-16 text (every caller of the label setter sub_82360908 ends there); the text object is
//     **(element + 4), its std::wstring at +132 (size +148, capacity +152; inline below 8).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/pad_style.h"
#include "app/dev_tools.h"
#include "app/user_settings.h"
#include "game/guest_call.h"
#include "game/controller_lines.h"

REX_EXTERN(sub_826773F0);  // CDynamicListDataSource ctor
REX_EXTERN(sub_82678460);  // CDynamicListDataSource::AddItem
REX_EXTERN(sub_828B5AA8);  // vector<T*>::push_back
REX_EXTERN(sub_824BEEF0);  // CDataSrcDataItem::SetValue(id)


REX_EXTERN(__imp__sub_82501780);
REX_EXTERN(__imp__sub_82514C28);
REX_EXTERN(__imp__sub_8250E520);
REX_EXTERN(__imp__sub_82513648);
REX_EXTERN(__imp__sub_824F8388);
REX_EXTERN(__imp__sub_82360958);

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
using fm4::settings::Page;

constexpr uint32_t kRowVtable = 0x82027CA4;  // CDataSrcDataItem
constexpr uint32_t kFirstRowId = 0x40;       // after the game's ids 0-6
constexpr uint32_t kList = 0x160, kModel = 0x168, kDevice = 0x224, kAdvanced = 0x225;
struct Row {
  uint32_t object = 0;
  uint32_t selected = 0, initial = 0, default_choice = 0;
  std::string label;  // for the log: the row's name and its choices' texts
  std::vector<std::string> choices;
};

std::mutex g_mutex;
uint32_t g_screen = 0;  // the CONTROLLER page with FM4ever's rows (0 = none)
std::vector<Row> g_rows;
bool g_saved = false;
std::vector<bool> g_shown;  // per row of FM4ever's: in the list (ShowRows)
uint32_t g_game_rows = 0;  // the game's rows before FM4ever's in the model's vector
int g_rows_style = -1;    // the style the rows' names were last read in (-1: not yet)
// SWAP A / B: the page's TEXT_A and TEXT_B label holders (0 = no page), and whether the texts the game
// writes into them go to each other's (sub_82360958's hook). Atomics: that setter runs for every label.
constexpr uint32_t kLabelA = 404, kLabelB = 368;
std::atomic<uint32_t> g_label_a{0}, g_label_b{0};
std::atomic<bool> g_labels_swapped{false};

// A label's text as shown (UTF-16, big-endian as in the guest), with its terminator.
std::vector<uint8_t> LabelText(const uint8_t* base, uint32_t holder) {
  const uint32_t element = Load32(base, holder + 4);
  const uint32_t link = element ? Load32(base, element + 4) : 0;
  const uint32_t text = link ? Load32(base, link) : 0;
  if (!text) return {};
  const uint32_t size = Load32(base, text + 148), capacity = Load32(base, text + 152);
  if (size > 256 || size > capacity) return {};
  const uint32_t chars = capacity >= 8 ? Load32(base, text + 132) : text + 132;
  std::vector<uint8_t> out(base + chars, base + chars + size * 2);
  out.push_back(0);
  out.push_back(0);
  return out;
}

// The labels swapped (or back) as the style asks: the two texts shown change places, and from then on
// the game's writes go to each other's label.
void SwapLabels(Guest& g, uint32_t screen, bool swap) {
  if (swap == g_labels_swapped.load()) return;
  uint8_t* base = g.base();
  const uint32_t a = screen + kLabelA, b = screen + kLabelB;
  const std::vector<uint8_t> text_a = LabelText(base, a), text_b = LabelText(base, b);
  if (text_a.empty() || text_b.empty()) return;
  g_labels_swapped.store(swap);
  for (const auto& [holder, text] : {std::pair{a, &text_b}, std::pair{b, &text_a}}) {
    const uint32_t at = g.Alloc(uint32_t(text->size()));
    std::memcpy(base + at, text->data(), text->size());
    g.Call(__imp__sub_82360958, {holder, at});
    g.Reset();
  }
  REXLOG_INFO("[controller page] HANDBRAKE and SHIFT UP texts {}", swap ? "swapped" : "back");
}
bool IsOurs(uint32_t screen) {
  std::lock_guard lock(g_mutex);
  return screen && screen == g_screen;
}

void AddRows(Guest& g, uint32_t screen) {
  uint8_t* base = g.base();
  const uint32_t model = Load32(base, screen + kModel);
  if (!model) return;
  const std::vector<fm4::settings::Setting> settings = fm4::settings::Snapshot(Page::kController);
  std::vector<Row> rows;
  for (size_t k = 0; k < settings.size(); ++k) {
    const fm4::settings::Setting& s = settings[k];
    const uint32_t row = g.Call(sub_82853370, {0x1C});
    for (uint32_t offset = 0; offset < 0x1C; offset += 4) Store32(base, row + offset, 0);
    Store32(base, row + 0x0, kRowVtable);
    Store32(base, row + 0xC, kFirstRowId + uint32_t(k));
    Store32(base, row + 0x10, g.String(s.label));
    Store32(base, row + 0x14, g.String(s.description));
    const uint32_t source = g.Call(sub_82853370, {0x28});
    g.Call(sub_826773F0, {source, 2});
    for (size_t j = 0; j < s.choices.size(); ++j) {
      const uint32_t label = g.String(s.choices[j]);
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
    const uint32_t selected = Load32(base, row + 0x8);
    rows.push_back({row, selected, selected, uint32_t(s.default_choice), s.label, s.choices});
  }
  const uint32_t in_vector = (Load32(base, model + 0x1C) - Load32(base, model + 0x18)) / 4;
  std::lock_guard lock(g_mutex);
  g_screen = screen;
  g_game_rows = in_vector >= rows.size() ? in_vector - uint32_t(rows.size()) : 0;
  g_shown.assign(rows.size(), true);
  g_rows = std::move(rows);
  g_saved = false;
  g_rows_style = -1;
  g_labels_swapped = false;
  g_label_b = screen + kLabelB;
  g_label_a = screen + kLabelA;
  REXLOG_INFO("[controller page] {:08X}: {} rows added (BUTTON PROMPTS ... SWAP A / B)", screen,
              g_rows.size());
}

// The spinner moved one of FM4ever's rows: preview it. True when one changed.
bool PollRows(const uint8_t* base) {
  std::vector<std::pair<size_t, int>> changes;
  std::vector<std::string> texts;  // "BUTTON PROMPTS: XBOX"
  {
    std::lock_guard lock(g_mutex);
    for (size_t k = 0; k < g_rows.size(); ++k) {
      const uint32_t selected = Load32(base, g_rows[k].object + 0x8);
      if (selected != g_rows[k].selected) {
        g_rows[k].selected = selected;
        changes.push_back({k, int(selected)});
        const Row& r = g_rows[k];
        texts.push_back(
            fmt::format("{}: {}", r.label, selected < r.choices.size() ? r.choices[selected] : std::string("?")));
      }
    }
  }
  for (size_t i = 0; i < changes.size(); ++i) {
    const auto& [row, choice] = changes[i];
    REXLOG_INFO("[controller page] row {} -> choice {} - {}", row, choice, texts[i]);
    fm4::settings::Preview(Page::kController, row, choice);
  }
  return !changes.empty();
}

// FM4ever's rows in the model's vector after the game's: the shown ones, in their order. The vector was
// built with all of them, so its capacity holds them. False when it does not fit (left as it was).
bool WriteRows(uint8_t* base, uint32_t model, const std::vector<Row>& rows,
               const std::vector<bool>& shown, uint32_t game_rows) {
  const uint32_t first = Load32(base, model + 0x18), capacity = Load32(base, model + 0x20);
  uint32_t at = first + 4 * game_rows;
  for (size_t k = 0; k < rows.size(); ++k) {
    if (k < shown.size() && !shown[k]) continue;
    if (at + 4 > capacity) return false;
    Store32(base, at, rows[k].object);
    at += 4;
  }
  Store32(base, model + 0x1C, at);
  return true;
}

// The rows that come and go (fm4::settings::HiddenRows): SWAP A / B with the Nintendo style only,
// DUALSENSE THROTTLE FEEL only with DUALSENSE THROTTLE on. The model's vector is written again with
// the shown ones and the list re-reads its rows (as pc_settings_menu.cpp); a hidden row keeps its
// object and value.
void ShowRows(Guest& g, uint32_t screen) {
  uint8_t* base = g.base();
  std::vector<int> choices;
  std::vector<Row> rows;
  std::vector<bool> was;
  uint32_t game_rows;
  {
    std::lock_guard lock(g_mutex);
    if (g_rows.empty()) return;
    for (const Row& row : g_rows) choices.push_back(int(row.selected));
    rows = g_rows;
    was = g_shown;
    game_rows = g_game_rows;
  }
  const std::vector<bool> hidden = fm4::settings::HiddenRows(Page::kController, choices);
  std::vector<bool> shown(rows.size(), true);
  for (size_t k = 0; k < rows.size() && k < hidden.size(); ++k) shown[k] = !hidden[k];
  if (shown == was) return;
  const uint32_t model = Load32(base, screen + kModel);
  const uint32_t list = Load32(base, screen + kList);
  if (!model || !list || !WriteRows(base, model, rows, shown, game_rows)) return;
  {
    std::lock_guard lock(g_mutex);
    g_shown = shown;
  }
  g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  std::string hidden_rows;
  for (size_t k = 0; k < shown.size(); ++k) {
    if (!shown[k]) hidden_rows += fmt::format("{}{}", hidden_rows.empty() ? "" : ", ", k);
  }
  REXLOG_INFO("[controller page] rows hidden: {}", hidden_rows.empty() ? "none" : hidden_rows);
}

}  // namespace

// CControllerLayout: the spinner rows built (when the page shows); FM4ever's after the game's, for a
// controller (the wheel's pages keep theirs).
REX_HOOK_RAW(sub_82501780) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_82501780(ctx, base);
  if (base[screen + kDevice] != 0) return;
  Guest g(ctx, base);
  AddRows(g, screen);
  ShowRows(g, screen);
  fm4::controller_lines::OnPageOpen(base);
  const uint32_t list = Load32(base, screen + kList);
  if (list) g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
}

// CControllerLayout input (every frame): FM4ever's rows previewed, SWAP A / B shown or hidden, the lines
// aimed at the style in use (again for a few frames whenever the basic view comes back, in case its
// state put them back).
REX_HOOK_RAW(sub_82514C28) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_82514C28(ctx, base);
  if (!IsOurs(screen)) return;
  PollRows(base);
  Guest g(ctx, base);
  ShowRows(g, screen);
  const bool basic = base[screen + kAdvanced] == 0;
  const int style = int(fm4::pad_style::StyleIndex());
  bool relabel;
  {
    std::lock_guard lock(g_mutex);
    // The rows' names that follow the style (REWIND ON BACK: game\prompt_strings.cpp) are read
    // again when the style changes.
    relabel = g_rows_style >= 0 && style != g_rows_style;
    g_rows_style = style;
  }
  if (relabel) {
    const uint32_t list = Load32(base, screen + kList);
    if (list) g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  }
  // FM4_DEBUG_PAGE_LINES=off (test aid): the lines as the game has them.
  static const bool lines_off = [] {
    const char* v = FM4_DEV_GETENV("FM4_DEBUG_PAGE_LINES");
    return v && std::strcmp(v, "off") == 0;
  }();
  if (basic && !lines_off) fm4::controller_lines::Aim(base, style);
  SwapLabels(g, screen, style == 3);
}
// CControllerLayout SAVE (basic rows; A or the dialog's Save): the game's to the profile, FM4ever's to
// fm4.user.toml.
REX_HOOK_RAW(sub_8250E520) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_8250E520(ctx, base);
  if (!IsOurs(screen)) return;
  PollRows(base);
  fm4::settings::Save();
  std::lock_guard lock(g_mutex);
  g_saved = true;
  REXLOG_INFO("[controller page] {:08X}: saved", screen);
}

// CControllerLayout RESET TO DEFAULT (basic rows): FM4ever's to fm4.toml's values too.
REX_HOOK_RAW(sub_82513648) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_82513648(ctx, base);
  if (!IsOurs(screen)) return;
  std::vector<Row> rows;
  {
    std::lock_guard lock(g_mutex);
    rows = g_rows;
  }
  Guest g(ctx, base);
  for (const Row& row : rows) g.Call(sub_824BEEF0, {row.object, row.default_choice, 0});
  const uint32_t list = Load32(base, screen + kList);
  if (list) g.CallVirtual(list + 0x6C, 0x28, {list + 0x6C});
  PollRows(base);
  ShowRows(g, screen);
}

// CControllerLayout goes (its rows are freed): unless saved, the previewed values go back.
REX_HOOK_RAW(sub_824F8388) {
  const uint32_t screen = ctx.r3.u32;
  if (IsOurs(screen)) {
    fm4::controller_lines::OnPageClose();
    g_label_a = 0;
    g_label_b = 0;
    g_labels_swapped = false;
    std::vector<Row> rows;
    bool saved;
    {
      std::lock_guard lock(g_mutex);
      rows = std::move(g_rows);
      g_rows.clear();
      saved = g_saved;
      g_screen = 0;
      // Every row of FM4ever's must be in the vector when the game frees its rows.
      if (std::find(g_shown.begin(), g_shown.end(), false) != g_shown.end() && !rows.empty()) {
        const uint32_t model = Load32(base, screen + kModel);
        if (model) WriteRows(base, model, rows, {}, g_game_rows);
      }
      g_shown.clear();
    }
    size_t reverted = 0;
    for (size_t k = 0; k < rows.size(); ++k) {
      if (!saved && rows[k].selected != rows[k].initial) {
        fm4::settings::Preview(Page::kController, k, int(rows[k].initial));
        ++reverted;
      }
    }
    REXLOG_INFO("[controller page] {:08X} gone: {}", screen,
                saved ? std::string("saved") : std::to_string(reverted) + " values put back");
  }
  __imp__sub_824F8388(ctx, base);
}

// A label's text set (every label of every page): on the CONTROLLER page with SWAP A / B, the game's A
// and B texts go into each other's labels.
REX_HOOK_RAW(sub_82360958) {
  if (g_labels_swapped.load(std::memory_order_relaxed)) {
    const uint32_t holder = ctx.r3.u32, a = g_label_a.load(), b = g_label_b.load();
    if (holder && holder == a) {
      ctx.r3.u64 = b;
    } else if (holder && holder == b) {
      ctx.r3.u64 = a;
    }
  }
  __imp__sub_82360958(ctx, base);
}