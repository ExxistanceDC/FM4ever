// ENHANCEMENTS > SOURCE GAME LABELS: see port_labels.h.
//
// Guest pieces (default.xex 0.0.4.8, own analysis):
//   The car tile's control, CAR_BUTTON (factory sub_824C9960 under the name at 0x82023E30; constructor sub_824C6638,
//     0x164 bytes, vtable 0x8202A39C; destructor sub_824C66C8). Its handles ({+0 vtable, +4 element, +8 scene}, made
//     by the contract binder sub_8299A810 from the scene's CAR_BUTTON contract): +0xB0 MATERIAL_IMAGE (the car's
//     picture), +0xFC / +0x114 / +0x12C MATERIAL_ICON_1..3 (the badges), +0x144 MATERIAL_ICON (ICON_LG's material,
//     Material287). +0x6C the row bound to it (null for an empty slot), +0x15C the badges in use.
//   Its bind, slot 25 sub_82637108 (from slot 3 sub_82636ED0 when its row changes): with no row it clears the
//     picture and +0x144 (sub_8299BA60); a row whose key is 777777 (0xBDE31) or more is a non-car tile (the strip's
//     search and grid tiles): +0x144 gets the row's picture and SHOW_ICON is sent. A car row: SHOW_CAR is sent first
//     (global 0x82DDEF8C, the hash of "SHOW_CAR" at 0x82034F48), then the badges (sub_82627B28: a texture path from
//     the table at 0x82D6E998 into the next MATERIAL_ICON_n, sub_8299B8E0, and its opacity 100), the padlock from the
//     row's IsUnlocked (sub_826257A0), the thumbnail. The row's calls: vtable +0x4 (row, column name) has the column,
//     +0x14 (row, column name) its integer; "ModelId" at 0x8201E5A4 is the car (Data_Car.Id), "IsUnlocked" at
//     0x820314A8.
//   The scene's actions (contract of each CAR_LIST_ITEM_n): SHOW_CAR sets the car picture's group (CAR_SMALL_UV_NEW)
//     to opacity 100 and ICON_LG to 0; SHOW_ICON the other way round. ICON_LG (a child of the tile's Group, beside
//     the badges, the padlock and the picture; z -1 in the strip, -30 in the grid view) has an opacity attribute.
//   Events are queued, not run when sent: sub_822B1D58 (from the control's send, sub_823989C0) puts them in the
//     presentation's event / command queue (a ring of 0x14-byte entries at +0x144), and the presentation's update
//     runs it, sub_82382B90 ("ProcessEventCommandQueue has exceeded maximum loop count", 0x82219520), from
//     sub_822BA988 and sub_82CFC5F8. So the bind's SHOW_CAR reaches ICON_LG after the bind: the label's opacity is
//     set again right after each run of the queue, for the tiles that carry a label.
//   Setting an attribute: sub_822FECC0(scene, element, 27-bit name hash, f1), as game\paint_name.cpp; an element's
//     +0 is its full 32-bit name hash, +0xC its parent (ICON_LG is Material287's parent).
//   The car's MediaName: one query per car, cached, on the game's connection, as game\paint_name.cpp.
#include "game/port_labels.h"

#include <atomic>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

#include <fmt/format.h>

#include <fm4setup/install_layout.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/path_text.h"
#include "game/guest_call.h"

REXCVAR_DEFINE_BOOL(fm4_source_game_labels, true, "FM4",
                    "ENHANCEMENTS > SOURCE GAME LABELS: a ported car's tile in the car lists shows the game "
                    "it comes from (FM3, FH, FH2, F&F, FM2023). Read at each tile's bind");

REX_EXTERN(__imp__sub_82637108);  // CAR_BUTTON's bind (slot 25)
REX_EXTERN(__imp__sub_824C66C8);  // CAR_BUTTON's destructor
REX_EXTERN(__imp__sub_82382B90);  // a presentation's event / command queue run
REX_EXTERN(sub_8299B8E0);         // a material's texture: set (handle, path)
REX_EXTERN(sub_822FECC0);         // an element's float attribute: set (scene, element, hash, f1)

namespace fm4::port_labels {

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kButtonVtable = 0x8202A39C;
constexpr uint32_t kRow = 0x6C, kIconHandle = 0x144, kHandleElement = 4, kHandleScene = 8;
constexpr uint32_t kRowHas = 0x4, kRowInt = 0x14;
constexpr uint32_t kModelIdName = 0x8201E5A4, kIsUnlockedName = 0x820314A8;
constexpr uint32_t kFirstNonCar = 0xBDE31;  // 777777: the bind's test for the strip's search / grid tiles
constexpr uint32_t kElementName = 0, kElementParent = 0xC;
constexpr uint32_t kNameIconLg = 0x80BA329F;  // "ICON_LG"
static_assert(kNameIconLg == SceneNameHash("ICON_LG"));
constexpr uint32_t kOpacity = 0x0191C315;  // "opacity", 27 bits
// The game's database connection and its record set's calls (game\paint_name.cpp).
constexpr uint32_t kDatabaseGlobal = 0x82DC44B4, kDatabasePrepare = 0x18;
constexpr uint32_t kRecordRelease = 0x8, kRecordText = 0x38;
constexpr size_t kMaxTiles = 512;  // a screen has 27 + 9; more means stale entries

bool Plausible(uint32_t a) { return a >= 0x00100000u && a < 0xE0000000u && !(a & 3); }

// The attribute's value (its 8-byte record: hash << 5 | type, value; at +0x44 when the u16 at +0x1C has bit 0, else
// at +0x20; the count the byte at +0x1F); false when the element has none.
bool Read(const uint8_t* base, uint32_t element, uint32_t hash, float* value) {
  uint16_t flags;
  std::memcpy(&flags, base + element + 0x1C, 2);
  flags = __builtin_bswap16(flags);
  uint32_t at = element + ((flags & 1) ? 0x44 : 0x20);
  const uint8_t count = base[element + 0x1F];
  for (uint8_t i = 0; i < count; ++i, at += 8) {
    if ((Load32(base, at) >> 5) == hash) {
      *value = std::bit_cast<float>(Load32(base, at + 4));
      return true;
    }
  }
  return false;
}

std::atomic<uint32_t> g_art_ready{0};

std::mutex g_table_mutex;
Table g_table;
bool g_table_loaded = false;

// A tile that carries a label: ICON_LG (scene and element) shown with the label's texture for this row.
struct Tile {
  uint32_t row = 0, scene = 0, icon = 0;
  int label = -1;
};
std::mutex g_mutex;
std::unordered_map<uint32_t, Tile> g_tiles;  // by the CAR_BUTTON's address
std::atomic<size_t> g_tile_count{0};
std::mutex g_media_mutex;                           // g_media and g_paths
std::unordered_map<uint32_t, std::string> g_media;  // car id -> MediaName ("" = none)
uint32_t g_paths[kLabelCount] = {};                   // the signal textures' guest paths, made once
bool g_logged_first = false;

bool ReadFile(const std::filesystem::path& path, std::string* text) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  text->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

// One registry file's cars added to `table`.
void AddFile(const std::filesystem::path& path, std::string_view array, Table& table, bool required) {
  std::string text;
  if (!ReadFile(path, &text)) {
    if (required) REXLOG_WARN("[port labels] {}: not read; no source game labels", fm4::PathText(path));
    return;
  }
  fm4setup::JsonValue root;
  std::string error;
  if (!fm4setup::ParseJson(text, root, &error)) {
    REXLOG_WARN("[port labels] {}: not read ({})", fm4::PathText(path), error);
    return;
  }
  const size_t added = AddCars(root, array, table);
  REXLOG_INFO("[port labels] {}: {} ported cars with a source game label", fm4::PathText(path), added);
}

// The car's MediaName, asked of the game's database once per car; "" when that fails.
const std::string& MediaName(Guest& g, uint32_t car) {
  const auto cached = g_media.find(car);
  if (cached != g_media.end()) return cached->second;
  std::string& media = g_media[car];
  uint8_t* base = g.base();
  const uint32_t db = Load32(base, kDatabaseGlobal);
  if (!Plausible(db)) return media;
  const std::string sql = fmt::format("SELECT MediaName FROM Data_Car WHERE Id={}", car);
  const uint32_t text = g.Alloc(uint32_t(sql.size() + 1));
  std::memcpy(base + text, sql.c_str(), sql.size() + 1);
  const uint32_t slot = g.Alloc(4);
  Store32(base, slot, 0);
  g.CallVirtual(db, kDatabasePrepare, {slot, db, text});
  const uint32_t records = Load32(base, slot);
  g.Reset();
  if (!Plausible(records)) return media;
  const uint32_t string = g.CallVirtual(records, kRecordText, {records, 0, 0, 0});
  if (string >= 0x00100000u && string < 0xE0000000u) media = GuestString(base, string, 128);
  g.CallVirtual(records, kRecordRelease, {records});
  return media;
}

uint32_t Path(Guest& g, int label) {
  if (!g_paths[label]) {
    const std::string path = GuestPath(kLabels[label].member);
    const uint32_t at = g.Call(sub_82853370, {uint32_t(path.size() + 1)});
    if (!at) return 0;
    std::memcpy(g.base() + at, path.c_str(), path.size() + 1);
    g_paths[label] = at;
  }
  return g_paths[label];
}

void SetOpacity(Guest& g, uint32_t scene, uint32_t icon, float value) {
  g.Call(sub_822FECC0, {scene, icon, kOpacity}, value);
}

// ICON_LG's element (MATERIAL_ICON's parent) when it is the one the scenes describe, else 0.
uint32_t IconOf(const uint8_t* base, uint32_t button, uint32_t* scene) {
  const uint32_t material = Load32(base, button + kIconHandle + kHandleElement);
  *scene = Load32(base, button + kIconHandle + kHandleScene);
  if (!Plausible(material) || !Plausible(*scene)) return 0;
  const uint32_t icon = Load32(base, material + kElementParent);
  float opacity;
  if (!Plausible(icon) || Load32(base, icon + kElementName) != kNameIconLg || !Read(base, icon, kOpacity, &opacity)) {
    return 0;
  }
  return icon;
}

// After the game's bind: the label for a ported car's row (or none). No lock is held across a call into the game
// (g_media_mutex only around the MediaName query, which runs no presentation).
void Bind(PPCContext& ctx, uint8_t* base, uint32_t button) {
  if (!Plausible(button) || Load32(base, button) != kButtonVtable) return;
  const uint32_t row = Load32(base, button + kRow);
  Guest g(ctx, base);
  int label = -1;
  uint32_t car = 0;
  std::string media;
  if (Plausible(row) && REXCVAR_GET(fm4_source_game_labels) && g_art_ready.load(std::memory_order_relaxed)) {
    if (g.CallVirtual(row, kRowHas, {row, kModelIdName}) & 0xFF) car = g.CallVirtual(row, kRowInt, {row, kModelIdName});
    // A locked car shows the game's padlock in the middle of the tile: no label over it.
    const bool locked = (g.CallVirtual(row, kRowHas, {row, kIsUnlockedName}) & 0xFF) &&
                        g.CallVirtual(row, kRowInt, {row, kIsUnlockedName}) == 0;
    if (car > 0 && car < kFirstNonCar && !locked) {
      {
        std::lock_guard lock(g_media_mutex);
        media = MediaName(g, car);
      }
      {
        std::lock_guard lock(g_table_mutex);
        label = media.empty() ? -1 : Find(g_table, media);
      }
      if (label >= 0 && !(g_art_ready.load(std::memory_order_relaxed) & (1u << label))) label = -1;
    }
  }
  uint32_t scene = 0;
  const uint32_t icon = IconOf(base, button, &scene);
  if (label < 0 || !icon) {
    bool had = false;
    {
      std::lock_guard lock(g_mutex);
      const auto old = g_tiles.find(button);
      if (old != g_tiles.end()) {
        had = icon && old->second.icon == icon;
        g_tiles.erase(old);
        g_tile_count = g_tiles.size();
      }
    }
    // Off at once: the game's SHOW_CAR (car rows) does the same when the queue runs; an empty slot gets nothing
    // from the game. (A non-car tile's SHOW_ICON, queued, shows it again.)
    if (had) SetOpacity(g, scene, icon, 0.0f);
    return;
  }
  uint32_t path;
  {
    std::lock_guard lock(g_media_mutex);  // g_paths
    path = Path(g, label);
  }
  if (!path) return;
  g.Call(sub_8299B8E0, {button + kIconHandle, path});
  SetOpacity(g, scene, icon, 100.0f);
  bool first = false;
  {
    std::lock_guard lock(g_mutex);
    if (g_tiles.size() >= kMaxTiles) g_tiles.clear();
    g_tiles[button] = Tile{row, scene, icon, label};
    g_tile_count = g_tiles.size();
    first = !g_logged_first;
    g_logged_first = true;
  }
  if (first) REXLOG_INFO("[port labels] car {} ({}): {} on its tile", car, media, kLabels[label].text);
}

// After a presentation ran its event queue: the labelled tiles' ICON_LG back at 100 (the bind's SHOW_CAR, run now,
// put it at 0). Entries whose tile no longer looks as it did at the bind are dropped. The settings are made after the
// lock is let go.
void Hold(PPCContext& ctx, uint8_t* base) {
  if (!g_tile_count.load(std::memory_order_relaxed)) return;
  const bool on = REXCVAR_GET(fm4_source_game_labels);
  struct Change {
    uint32_t scene, icon;
  };
  Change changes[64];
  size_t count = 0;
  {
    std::lock_guard lock(g_mutex);
    for (auto it = g_tiles.begin(); it != g_tiles.end();) {
      const uint32_t button = it->first;
      const Tile& t = it->second;
      uint32_t scene = 0;
      const bool same = Load32(base, button) == kButtonVtable && Load32(base, button + kRow) == t.row &&
                        IconOf(base, button, &scene) == t.icon && scene == t.scene;
      float opacity = 0;
      if (!same || !Read(base, t.icon, kOpacity, &opacity)) {
        it = g_tiles.erase(it);
        continue;
      }
      if ((on ? 100.0f : 0.0f) != opacity && count < std::size(changes)) changes[count++] = {t.scene, t.icon};
      if (!on) {
        it = g_tiles.erase(it);
        continue;
      }
      ++it;
    }
    g_tile_count = g_tiles.size();
  }
  if (!count) return;
  Guest g(ctx, base);
  for (size_t i = 0; i < count; ++i) SetOpacity(g, changes[i].scene, changes[i].icon, on ? 100.0f : 0.0f);
}

void Forget(uint32_t button) {
  if (!g_tile_count.load(std::memory_order_relaxed)) return;
  std::lock_guard lock(g_mutex);
  g_tiles.erase(button);
  g_tile_count = g_tiles.size();
}

}  // namespace

void SetArtReady(uint32_t mask) { g_art_ready = mask; }
uint32_t ArtReady() { return g_art_ready.load(); }

void LoadSources() {
  std::lock_guard lock(g_table_mutex);
  if (g_table_loaded) return;
  g_table_loaded = true;
  const std::filesystem::path exe = rex::filesystem::GetExecutableFolder();
  // Every released port, with its source game: the list setup installs from, in every release's bin\.
  AddFile(fm4setup::BinFolder(exe) / "inventory.json", "ports", g_table, true);







}

}  // namespace fm4::port_labels

// CAR_BUTTON's bind: the game's, then the label.
REX_HOOK_RAW(sub_82637108) {
  const uint32_t button = ctx.r3.u32;
  __imp__sub_82637108(ctx, base);
  fm4::port_labels::Bind(ctx, base, button);
}

// CAR_BUTTON's destructor: its entry goes first.
REX_HOOK_RAW(sub_824C66C8) {
  fm4::port_labels::Forget(ctx.r3.u32);
  __imp__sub_824C66C8(ctx, base);
}

// A presentation's event / command queue: run, then the labels held.
REX_HOOK_RAW(sub_82382B90) {
  __imp__sub_82382B90(ctx, base);
  fm4::port_labels::Hold(ctx, base);
}
