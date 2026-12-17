// A line under the car colour screen's swatches that follows the highlighted swatch (the UI half). In
// both builds since 0.7.5 (the development build can turn it off and move it, fm4_debug_paint_name*):
// it shows the swatch's paint name from the table bin\paint-names.tsv (game\paint_names.h, section
// 12) over the names of the ports converted on this PC (the saves folder's fm4_port_paints.tsv,
// section 16), nothing for a race livery or for a car with a single swatch (paint_names.h Decide: the
// screen hides its picker then), and for a swatch the table does not cover nothing in the end-user
// build and in the development build a placeholder, "PAINT <n> - <RRGGBB>" (the swatch's place and
// its Combo_Colors RGB); in the button bar's font, size and colour.
//
// The table's key is the car's Data_Car.MediaName and the swatch's Combo_Colors.Sequence, read from the colour list's
// item (+8), never the swatch's place: 12 cars' Sequences have gaps (FER_360_99 has no 4 and 6, so its 4th swatch is
// Sequence 5). The list is in the table's row order, which is Sequence order on every car (section 12). The media name
// comes from one query per car, cached: "SELECT MediaName FROM Data_Car WHERE Id=<the list's car>" on the game's
// connection (game\garage.cpp's: [0x82DC44B4], vtable +0x18 prepares and runs it), its text by the record set's
// GetText(row, column) (CRecordSet vtable 0x820D2E04 slot 14, +0x38, sub_82857D30: the cell's std::string - cell
// + 0x10, sub_828570F0 - or an empty one at 0x82DFDB9C when there is no such row; a std::string, not a char pointer:
// read as one, a name of 16 characters or more came out as its heap pointer and stale bytes, the first build's fault
// on FIA_500AbarthSS_10 and the ARX cars; its +0x74 is the by-name form, as sub_823C5838 reads MediaName).
//
// Guest pieces (default.xex 0.0.4.8, own analysis):
//   ForzaUI::CCarColorSelect (vtable 0x82027E34): the dealership's colour pick, MY CARS' VIEW CAR, Free Play's car colour.
//     slot 0 sub_82518930(this, event, -, index): the chip bar's listener (the set-up registers the screen for the bar's
//       events 1 and 2, sub_8250BA70+0x660 / +0x680). Event 1 -> sub_824EB0F0(this, index): the highlight moved (the 3D
//       car takes the swatch's colour, sub_824CDDF0(item +8)); event 2 -> sub_82517F38(this, index): A on a swatch (it
//       keeps the index at state +0x844; the buy, sub_82515B18, stores the colour's Sequence at state +0x300 - the one
//       store of +0x300 in the code, so +0x300 is the colour bought, not the highlight).
//     slot 2 sub_824FFFD8(this): its update, every frame the screen is up (only CCarColorSelect's vtable holds it).
//     slot 5 sub_8250BA70: the set-up. It binds the scene's texts into 12-byte handles (sub_82987738(this, name, handle);
//       handle vtable 0x820028DC, +4 the element, +8 its scene; the constructor sub_824C0C30 makes them): +0x190
//       TEXT_CAR_PRICE, +0x19C TEXT_AVAILABLE_CREDITS, +0x1A8 TEXT_AVAILABLE_TOKENS, +0x1B4 TEXT_COST_TOKENS. It makes the
//       colour list (+0x168) and hands it to the CAR_PAINT_CHIP_BAR component (+0x164) with the first highlight: state
//       +0x844 when the byte +0x120 is set and that is not -1, else 0 (+0x6FC..+0x75C of the function).
//     state: *(0x82DC3828) + 0x10 (sub_8251BA08); its +0 is the flow, 0xB the dealership (the set-up's test, +0x20).
//   The colour list (+0x168; for one car, sub_8266D658: "SELECT RGB, Metallic, Sequence FROM Combo_Colors WHERE
//     Ordinal =" the list's +0x28): 0x14-byte items in a vector at +0x18 / +0x1C (sub_8265DEF8 = the item at an index).
//     An item (sub_82526EE8): +0 vtable 0x820373D8, +4 its paint (the RGB word at +0xC, sub_8283ACD8 with slot 0), +8 the
//     Sequence, +0xC a stripe, +0x10 the stripe's colour.
//   Texts: sub_82360908(handle, TRef<IDisplayString>*) sets the string; the handle's vtable +0xC (sub_829990C8(handle,
//     &width, &height)) measures it, as the help bar's buttons do (CHelpButton's update sub_82648840+0x1FC).
//     sub_822FECC0(scene, element, hash, f1) sets a float attribute the element has (it changes none it lacks):
//     position.x 027C230D, position.y 027D234C, scale.x 0465440C, scale.y 0466444B, opacity 0191C315 (h = h * 0x1003F + c
//     over the name and its 0, low 27 bits). sub_8233C638(element, hash) finds the attribute's 8-byte record (+0 hash
//     << 5 | type, +4 the value; the records at element +0x44 when the u16 at +0x1C has bit 0, else at +0x20; their count
//     the byte at +0x1F): Read() below walks them the same way.
// The scene (scenes\ui4\114_c_buy_buycar_color in Media\UI.zip, read only): TEXT_COST_TOKENS is a text of BUY_CAR_INFO,
// the price block: font "d bold" size 21, white, right-aligned, at (568, 514) in the frame of the screen's lower group,
// the frame the chip bar (via BG_Blade, at 0 once slid in) and HELP_BUTTON_BAR share: chip 1's swatch is 16 units wide
// at x -561 (chips 18 apart), the help bar's row at y -20 + 1 (a button's text). Checked on the baseline capture
// 1578-showroom-car (the same screen, 1280x720): chip 1 at x 71-87 px, the buttons' row at y 672 px, i.e. the group at
// y -293. The block's slides: SHOW_BUY_INFO -> NO_TOKENS (both token lines at opacity 0), SHOW_TOKEN_INFO -> TOKENS (not
// sent while fm4_hide_car_tokens), HIDE_BUY_INFO -> HIDDEN (the whole block at opacity 0).
// So with the tokens hidden TEXT_COST_TOKENS is a free text element. The label takes it: its string, its place (the
// buttons' row, its left edge at chip 1's), a smaller scale, and opacity 100 again whenever the slide puts it to 0.
// The other uses of the screen (own analysis):
//   The set-up sends HIDE_BUY_INFO (hash global 0x82DDDD10, sub_822B1C88(this, hash) at +0xB48..+0xB54) in every game
//   mode but the dealership's (the test at +0xA64: [state] != 0xB). SHOW_BUY_INFO (0x82DDDCCC) is never sent by the
//   code: NO_TOKENS is the component's first slide, the one the dealership keeps. The scene's actions (element 1):
//   SHOW_BUY_INFO -> NO_TOKENS, HIDE_BUY_INFO -> HIDDEN, SHOW_TOKEN_INFO -> TOKENS, all on the component BUY_CAR_INFO,
//   whose one child is the group BUY_CAR_INFO (UIContract path ...Group.BUY_CAR_INFO.BUY_CAR_INFO.TEXT_COST_TOKENS).
//   HIDDEN sets that group's opacity to 0 (the texts keep theirs); NO_TOKENS and TOKENS set it to 100. The group's
//   texts: TEXT_COST twice (the Swiss "COST" label and an e-bold copy at 0), TEXT_CAR_PRICE, TEXT_COST_TOKENS,
//   TEXT_AVAILABLE twice, TEXT_AVAILABLE_CREDITS, TEXT_AVAILABLE_TOKENS.
//   So outside the dealership the label shows the group again (opacity 100) with every other text of the group at
//   opacity 0, kept so each frame, and puts back the values it read when the aid goes off or the screen is torn down.
//   The colour list there: the set-up queries Combo_Colors for modes 9, 7, 0x12 and the default case; modes 0xA and
//   0x1F, and the default case when [state +0x104] is -1 or -3, set +0x1F4 and make an empty list (+0x278..+0x6F8);
//   with fewer than 2 colours it sends HIDE_COLOR_PICKER (+0x9D8..+0xA54). An empty list shows no label (nothing to
//   follow), so the block is not touched there.
//   The element tree (scene vtable 0x82004810, used by the path walk sub_82998480: +0x5C sub_82CFC878 finds a child
//   by name, +0x60 sub_82CFC8C0 the parent): an element's +0 is its name hash, all 32 bits (the path walk hashes each
//   name part without sub_82998C58's 27-bit mask before +0x5C compares it with +0; the .bgf stores the same:
//   BUY_CAR_INFO B946148E, TEXT_COST_TOKENS 7C56C9E6; fm4::paint_names::SceneNameHash), +0xC its parent, +0x14 its
//   first child, +0x10 its next sibling. (Earlier the check used the 27-bit form, so it never matched and
//   the line showed in the dealership only.)
//   Slot 4, sub_824E8708 (only in this vtable), the set-up's counterpart: it leaves the chip bar's events 2 and 1 and
//   deletes the colour list (+0x168). Hooked to put the elements back while the scene is still there.
// The button bar's look (the bar's Text_BUTTON in the same scene's .bgf: font "b_swiss_721_medium medium", size 10,
// textcolor 160 160 160 255, left-aligned; TEXT_COST_TOKENS: "d bold", 21, white). The element's font is a string
// attribute, which sub_822FECC0 cannot set, so the string carries it in the text engine's own markup, as FM4's strings
// do ("{font='B'}{colour='94 125 128 255'}{0}{font_pop}", Clan.str; the code's own "{font='SYM'}%s{font_pop}" at
// 0x82029428). The engine's tags (sub_82892BE8+0x2D8: font sub_8288E608, font_pop sub_82889238, colour sub_8288D6C8,
// registered by name with sub_82CB21E0; the library's own size / scale / ... in sub_82CB4A18):
//   font: pushes font, size and colour for font_pop, reads "%S , %d" (a name, else the whole value; an optional
//     size), looks the name up (fontmap.xml in Media\UI\Fonts.zip: "B" and "B_Swiss_721_Medium" both map to the font
//     file b_vector_aa.dt), sets it and the size, and sets the colour to white (so the colour tag comes after it);
//   colour: "%d %d %d %d", each channel through the same sRGB-to-linear step as an element's textcolor
//     (sub_822FEC58 there, sub_8234C1E0 / sub_823466A8 for the element, sub_8234BF70+0x168), so 160 here is the
//     bar's 160.
//   The tag's value reaches the handler without its quotes (the colour handler scans "%d" from its first character).
// The size stays the element's 21, scaled by 10/21 with scale.x / .y: the engine's size is itself a scale of one
// base glyph size (sub_82354ED0 sets +0x198C / +0x1990 from it), so the line has the bar's size-10 letters, and
// "{font='B'}" is the form FM4's own strings use (no FM4 string gives a size in the font tag).
#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>

#include <fm4setup/install_layout.h>
#include <rex/filesystem.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/content_manager.h>

#include "game/paint_names.h"

REX_EXTERN(__imp__sub_82518930);
REX_EXTERN(__imp__sub_824FFFD8);
REX_EXTERN(__imp__sub_824E8708);

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_paint_name, true, "FM4",
                    "Test aid: on the car colour screen (the dealership, Free Play, MY CARS), a line under the "
                    "swatches shows the highlighted swatch's paint name (bin\\paint-names.tsv; nothing for a race "
                    "livery; its place and RGB when the table has no name for it). Read every frame");
REXCVAR_DEFINE_DOUBLE(fm4_debug_paint_name_x, -569.0, "FM4",
                      "Test aid: the paint name line's left edge in the screen's 1280 x 720 units, from the "
                      "centre (-569 = the first swatch's left edge)");
REXCVAR_DEFINE_DOUBLE(fm4_debug_paint_name_y, -19.0, "FM4",
                      "Test aid: the paint name line's height in the lower group's units (-19 = the help "
                      "bar's row; the swatches' row is about +50)");
REXCVAR_DEFINE_DOUBLE(fm4_debug_paint_name_scale, 1.0, "FM4",
                      "Test aid: the paint name line's size (1 = the button bar's labels)");
#endif
REXCVAR_DECLARE(bool, fm4_hide_car_tokens);  // game\car_tokens.cpp

namespace {
// The line's switch and place: the development build's test aids above, the end-user build their defaults.
#if FM4EVER_DEV_TOOLS
bool LineOn() { return REXCVAR_GET(fm4_debug_paint_name); }
double LineX() { return REXCVAR_GET(fm4_debug_paint_name_x); }
double LineY() { return REXCVAR_GET(fm4_debug_paint_name_y); }
double LineScale() { return REXCVAR_GET(fm4_debug_paint_name_scale); }
#else
constexpr bool LineOn() { return true; }
constexpr double LineX() { return -569.0; }
constexpr double LineY() { return -19.0; }
constexpr double LineScale() { return 1.0; }
#endif
}  // namespace

REX_EXTERN(sub_82360908);  // text element: set text (handle, TRef*)
REX_EXTERN(sub_822FECC0);  // an element's float attribute: set (scene, element, hash, f1)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kScreenVtable = 0x82027E34;   // ForzaUI::CCarColorSelect
constexpr uint32_t kText = 0x1B4;                // TEXT_COST_TOKENS's handle
constexpr uint32_t kTextVtable = 0x820028DC;     // a text element's handle
constexpr uint32_t kHandleElement = 4, kHandleScene = 8;
constexpr uint32_t kMeasure = 0xC;               // handle vtable: (handle, &width, &height)
constexpr uint32_t kColours = 0x168;             // the colour list
constexpr uint32_t kColoursBegin = 0x18, kColoursEnd = 0x1C, kColoursCar = 0x28;
constexpr uint32_t kItemSize = 0x14, kItemVtable = 0x820373D8, kItemPaint = 4, kItemSequence = 8;
constexpr uint32_t kPaintRgb = 0xC;
constexpr uint32_t kResume = 0x120;              // the byte: the first highlight is state +0x844
constexpr uint32_t kStateGlobal = 0x82DC3828, kStateOffset = 0x10;
constexpr uint32_t kStateLastPick = 0x844;
constexpr uint32_t kFlowDealership = 0xB;
constexpr uint32_t kEventHighlight = 1;
constexpr uint32_t kPositionX = 0x027C230D, kPositionY = 0x027D234C, kScaleX = 0x0465440C, kScaleY = 0x0466444B,
                   kOpacity = 0x0191C315;
// The element tree (header) and the names checked on it (full 32-bit hashes, as the tree keeps them).
constexpr uint32_t kElementName = 0, kElementParent = 0xC, kElementNext = 0x10, kElementFirstChild = 0x14;
constexpr uint32_t kNameBuyCarInfo = 0xB946148E;    // "BUY_CAR_INFO" (the component and its group)
constexpr uint32_t kNameCostTokens = 0x7C56C9E6;    // "TEXT_COST_TOKENS"
static_assert(kNameBuyCarInfo == fm4::paint_names::SceneNameHash("BUY_CAR_INFO"));
static_assert(kNameCostTokens == fm4::paint_names::SceneNameHash("TEXT_COST_TOKENS"));
constexpr size_t kMaxBlockTexts = 16;               // the group has 8 texts
// The button bar's look in the text engine's markup, and its size against the element's (header).
constexpr const char* kBarStyle = "{font='B'}{colour='160 160 160 255'}";
constexpr const char* kBarStyleEnd = "{font_pop}";
constexpr double kBarSize = 10.0, kElementSize = 21.0;
// The names (header): the game's database connection and its record set's calls.
constexpr uint32_t kDatabaseGlobal = 0x82DC44B4;
constexpr uint32_t kDatabasePrepare = 0x18;              // (out record set, connection, SQL text)
constexpr uint32_t kRecordRelease = 0x8, kRecordText = 0x38;  // GetText(record set, row, column, 0)
constexpr const char* kTableFile = "paint-names.tsv";    // in bin\ (fm4setup::BinFolder)
// the names of the ports converted on this PC, in the saves folder (PROFILE_TABLE)
constexpr const char* kPortsTableFile = "fm4_port_paints.tsv";



constexpr size_t kMaxMediaName = 128;

bool Plausible(uint32_t a) { return a >= 0x00100000u && a < 0xE0000000u && !(a & 3); }

// The attribute's value as sub_8233C638 finds its record; false when the element has none.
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

struct Element {
  uint32_t handle = 0, element = 0, scene = 0;
};

void Set(Guest& g, const Element& e, uint32_t hash, double v) { g.Call(sub_822FECC0, {e.scene, e.element, hash}, v); }

void SetText(Guest& g, const Element& e, const std::string& text) {
  const uint32_t string = g.String(text);
  g.Call(sub_82360908, {e.handle, g.Slot(string)});
  g.Reset();
  g.Release(string);
}

float Measure(Guest& g, const Element& e) {
  uint8_t* base = g.base();
  const uint32_t out = g.Alloc(8);
  Store32(base, out, 0);
  Store32(base, out + 4, 0);
  g.CallVirtual(e.handle, kMeasure, {e.handle, out, out + 4});
  const float width = std::bit_cast<float>(Load32(base, out));
  g.Reset();
  return width;
}

// The highlight the chip bar last reported (its listener runs before the update that shows it).
struct Highlight {
  uint32_t screen = 0, element = 0;  // the screen and its text element then (a new screen at the same address differs)
  uint32_t index = 0;
};

// An element's opacity as read before the label changed it.
struct Saved {
  uint32_t element = 0;
  float opacity0 = 0;
};

struct Label {
  uint32_t screen = 0, element = 0;
  bool applied = false;
  bool failed = false;  // the price block's tree was not as expected: nothing is changed on this screen
  float x0 = 0, y0 = 0, sx0 = 1, sy0 = 1, opacity0 = 0;  // the element's own values, put back when the aid goes off
  bool has_x = false, has_y = false, has_sx = false, has_sy = false, has_opacity = false;
  int64_t shown = -1;  // the swatch shown
  double x = 0, y = 0, scale = 0;  // the layout applied
  uint32_t opacity_sets = 0;
  // Outside the dealership (HIDE_BUY_INFO): the group shown again, its other texts hidden.
  bool block = false;
  Saved group;
  Saved texts[kMaxBlockTexts];
  size_t text_count = 0;
};

std::mutex g_mutex;
Highlight g_highlight;
Label g_label;
std::unordered_map<uint32_t, std::string> g_media;  // car id -> its MediaName ("" = the query found none)

// One table file added to `table` (its rows over those already there); false when there is no such file.
bool AddTable(const std::filesystem::path& file, fm4::paint_names::Table& table) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return false;
  const size_t rows = table.rows, skipped = table.skipped;
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  fm4::paint_names::Parse(text, table);
  REXLOG_INFO("[paint name] {}: {} swatches{}", fm4setup::PathToUtf8(file), table.rows - rows,
              table.skipped > skipped ? fmt::format(", {} lines not understood", table.skipped - skipped)
                                      : std::string());
  return true;
}

// The table, read once, when the line is first shown (the caller holds g_mutex).
const fm4::paint_names::Table& Names() {
  static fm4::paint_names::Table table;
  static bool loaded = false;
  if (loaded) return table;
  loaded = true;
  // The ports converted on this PC: their names made at install from the player's own source game
  // files, beside the content store: in the packs folder (the saves folder
  // unless Setup moved the packs). Read first, so the hand-made tables' rows below win over it.
  if (auto* kernel = REX_KERNEL_STATE(); kernel && kernel->content_manager()) {
    AddTable(kernel->content_manager()->shared_content_root() / kPortsTableFile, table);
  }
  const std::filesystem::path path = fm4setup::BinFolder(rex::filesystem::GetExecutableFolder()) / kTableFile;
  if (!AddTable(path, table)) {
    REXLOG_WARN("[paint name] no {}: a swatch its table would name shows the placeholder", fm4setup::PathToUtf8(path));
    return table;
  }





  return table;
}

// The car's MediaName, asked of the game's database once per car (header); "" when that fails.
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
  if (!Plausible(records)) {
    REXLOG_WARN("[paint name] car {}: the MediaName query failed", car);
    return media;
  }
  const uint32_t string = g.CallVirtual(records, kRecordText, {records, 0, 0, 0});  // a std::string (header)
  if (string >= 0x00100000u && string < 0xE0000000u) media = fm4::paint_names::GuestString(base, string, kMaxMediaName);
  g.CallVirtual(records, kRecordRelease, {records});
  REXLOG_INFO("[paint name] car {}: MediaName '{}'", car, media);
  return media;
}

// The line's text for a swatch of a car with `swatches` colours, and what it is (for the log).
std::string LineText(Guest& g, uint32_t car, uint32_t sequence, uint32_t index, uint32_t swatches, uint32_t rgb,
                     std::string* what) {
  const std::string& media = MediaName(g, car);
  std::string name;
  const fm4::paint_names::Found found = fm4::paint_names::Decide(Names(), media, sequence, swatches, &name);
  switch (found) {
    case fm4::paint_names::Found::kName:
      *what = fmt::format("{} {}: '{}'", media, sequence, name);
      return fm4::paint_names::Display(name);
    case fm4::paint_names::Found::kLivery:
      *what = fmt::format("{} {}: a race livery, no line", media, sequence);
      return std::string();
    case fm4::paint_names::Found::kSingle:
      *what = fmt::format("{} {}: the car's only swatch (the picker is hidden), no line", media, sequence);
      return std::string();
    case fm4::paint_names::Found::kNone:
      break;
  }
#if FM4EVER_DEV_TOOLS
  *what = media.empty() ? std::string("no MediaName: the placeholder")
                        : fmt::format("{} {}: not in the table, the placeholder", media, sequence);
  return fmt::format("PAINT {} - {:06X}", index + 1, rgb);
#else
  // The player's build shows no placeholder: a swatch no table names has no line.
  (void)index, (void)rgb;
  *what = media.empty() ? std::string("no MediaName, no line") : fmt::format("{} {}: not in the table, no line", media,
                                                                             sequence);
  return std::string();
#endif
}

uint32_t State(const uint8_t* base) {
  const uint32_t p = Load32(base, kStateGlobal);
  return Plausible(p) ? p + kStateOffset : 0;
}

// Finds the price block's group (TEXT_COST_TOKENS's parent, itself a child of the component of the same name) and
// reads the opacity of the group and of its other texts. False when the tree is not the one the scene file describes.
bool FindBlock(const uint8_t* base, uint32_t element, Label& l, std::string* why) {
  if (Load32(base, element + kElementName) != kNameCostTokens) {
    *why = fmt::format("the text's name is {:08X}, not TEXT_COST_TOKENS {:08X}", Load32(base, element + kElementName),
                       kNameCostTokens);
    return false;
  }
  const uint32_t group = Load32(base, element + kElementParent);
  if (!Plausible(group) || Load32(base, group + kElementName) != kNameBuyCarInfo) {
    *why = fmt::format("its parent {:08X} is not BUY_CAR_INFO", group);
    return false;
  }
  const uint32_t component = Load32(base, group + kElementParent);
  if (!Plausible(component) || Load32(base, component + kElementName) != kNameBuyCarInfo) {
    *why = fmt::format("the group's parent {:08X} is not BUY_CAR_INFO", component);
    return false;
  }
  l.group = {group, 0};
  if (!Read(base, group, kOpacity, &l.group.opacity0)) {
    *why = fmt::format("the group {:08X} has no opacity", group);
    return false;
  }
  l.text_count = 0;
  bool found_self = false;
  *why = "the group's children are not as expected";
  uint32_t child = Load32(base, group + kElementFirstChild);
  for (size_t n = 0; child; ++n, child = Load32(base, child + kElementNext)) {
    if (n >= kMaxBlockTexts || !Plausible(child) || Load32(base, child + kElementParent) != group) return false;
    if (child == element) {
      found_self = true;
      continue;
    }
    Saved& s = l.texts[l.text_count];
    s.element = child;
    if (Read(base, child, kOpacity, &s.opacity0)) ++l.text_count;  // one without an opacity is not drawn text
  }
  return found_self;
}

void Restore(Guest& g, Label& l) {
  const uint32_t scene = Load32(g.base(), l.screen + kText + kHandleScene);
  const Element e{l.screen + kText, l.element, scene};
  SetText(g, e, "");
  if (l.has_x) Set(g, e, kPositionX, l.x0);
  if (l.has_y) Set(g, e, kPositionY, l.y0);
  if (l.has_sx) Set(g, e, kScaleX, l.sx0);
  if (l.has_sy) Set(g, e, kScaleY, l.sy0);
  if (l.has_opacity) Set(g, e, kOpacity, l.opacity0);
  if (l.block) {
    for (size_t i = 0; i < l.text_count; ++i) Set(g, {0, l.texts[i].element, scene}, kOpacity, l.texts[i].opacity0);
    Set(g, {0, l.group.element, scene}, kOpacity, l.group.opacity0);
  }
  REXLOG_INFO("[paint name] off: TEXT_COST_TOKENS{} back as it was (screen {:08X})",
              l.block ? " and the price block" : "", l.screen);
  const uint32_t screen = l.screen, element = l.element;
  l = Label{};
  l.screen = screen, l.element = element;
}

void Tick(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  if (!Plausible(screen) || Load32(base, screen) != kScreenVtable) return;
  const uint32_t handle = screen + kText;
  if (Load32(base, handle) != kTextVtable) return;
  const Element e{handle, Load32(base, handle + kHandleElement), Load32(base, handle + kHandleScene)};
  if (!Plausible(e.element) || !Plausible(e.scene)) return;
  const uint32_t state = State(base);
  // Outside the dealership the set-up has hidden the price block (HIDE_BUY_INFO, header).
  const bool dealership = state && Load32(base, state) == kFlowDealership;
  const bool on = LineOn() && REXCVAR_GET(fm4_hide_car_tokens);

  std::lock_guard lock(g_mutex);
  Label& l = g_label;
  if (l.screen != screen || l.element != e.element) {
    l = Label{};  // another screen: the last one's element is gone with it
    l.screen = screen, l.element = e.element;
  }
  if (!on) {
    if (l.applied) {
      Guest g(ctx, base);
      Restore(g, l);
    }
    return;
  }
  if (!state) return;

  // The swatch: the bar's last report for this screen, else the one the set-up gave the bar.
  uint32_t index = 0;
  if (g_highlight.screen == screen && g_highlight.element == e.element) {
    index = g_highlight.index;
  } else if (base[screen + kResume] && Load32(base, state + kStateLastPick) != 0xFFFFFFFFu) {
    index = Load32(base, state + kStateLastPick);
  }
  const uint32_t list = Load32(base, screen + kColours);
  if (!Plausible(list)) return;
  const uint32_t begin = Load32(base, list + kColoursBegin), end = Load32(base, list + kColoursEnd);
  if (!Plausible(begin) || end < begin || (end - begin) % kItemSize || index >= (end - begin) / kItemSize) return;
  const uint32_t item = begin + index * kItemSize;
  if (Load32(base, item) != kItemVtable) return;
  const uint32_t paint = Load32(base, item + kItemPaint);
  const uint32_t rgb = Plausible(paint) ? Load32(base, paint + kPaintRgb) & 0xFFFFFFu : 0;
  const uint32_t sequence = Load32(base, item + kItemSequence);

  if (l.failed) return;
  std::string why;
  if (!l.applied && !dealership && !FindBlock(base, e.element, l, &why)) {
    l.failed = true;
    REXLOG_WARN("[paint name] screen {:08X} (game mode {}): the price block's elements are not as expected ({}); no "
                "label on this screen", screen, Load32(base, state), why);
    return;
  }

  Guest g(ctx, base);
  if (!l.applied) {
    l.block = !dealership;
    l.has_x = Read(base, e.element, kPositionX, &l.x0);
    l.has_y = Read(base, e.element, kPositionY, &l.y0);
    l.has_sx = Read(base, e.element, kScaleX, &l.sx0);
    l.has_sy = Read(base, e.element, kScaleY, &l.sy0);
    l.has_opacity = Read(base, e.element, kOpacity, &l.opacity0);
    l.applied = true;
    REXLOG_INFO("[paint name] on, screen {:08X}, game mode {}: TEXT_COST_TOKENS {:08X} has position {}{:.1f}, "
                "{}{:.1f}, scale {}{:.2f}, {}{:.2f}, opacity {}{:.0f} ('-' = no such attribute); {} swatches",
                screen, Load32(base, state), e.element, l.has_x ? "" : "-", l.x0, l.has_y ? "" : "-", l.y0,
                l.has_sx ? "" : "-", l.sx0, l.has_sy ? "" : "-", l.sy0, l.has_opacity ? "" : "-", l.opacity0,
                (end - begin) / kItemSize);
    if (l.block) {
      REXLOG_INFO("[paint name] price block hidden by the game (not the dealership): group {:08X} at opacity {:.0f} "
                  "shown again, its {} other texts hidden", l.group.element, l.group.opacity0, l.text_count);
    }
  }
  const double x = LineX(), y = LineY();
  const double size = LineScale();
  if (int64_t(index) != l.shown || x != l.x || y != l.y || size != l.scale) {
    const uint32_t car = Load32(base, list + kColoursCar);
    std::string what;
    const std::string text = LineText(g, car, sequence, index, (end - begin) / kItemSize, rgb, &what);
    if (text.empty()) {
      // A race livery or a car's only swatch: no line (the element keeps its place and size, with nothing in it).
      SetText(g, e, "");
      REXLOG_INFO("[paint name] car {} swatch {} (Sequence {}): {}", car, index + 1, sequence, what);
    } else {
      if (l.shown < 0) {
        // Once per screen: the same text in the element's own font and in the markup's, at the element's size. Two
        // different widths show that the font tag took (the bar's font is wider than the condensed price font).
        SetText(g, e, text);
        const float plain = Measure(g, e);
        SetText(g, e, kBarStyle + text + kBarStyleEnd);
        const float styled = Measure(g, e);
        REXLOG_INFO("[paint name] font check: '{}' {:.1f} units in the element's font, {:.1f} with {} ({})", text,
                    plain, styled, kBarStyle,
                    plain != styled ? "the font tag took" : "same width: the font tag did not take");
      }
      SetText(g, e, kBarStyle + text + kBarStyleEnd);
      float width = Measure(g, e);
      const bool measured = width > 0.0f && width < 2000.0f;
      if (!measured) width = 12.0f * float(text.size());  // about an average letter at the element's size
      // The text is right-aligned at its position: the left edge at x.
      const double scale = size * kBarSize / kElementSize;
      Set(g, e, kScaleX, scale);
      Set(g, e, kScaleY, scale);
      Set(g, e, kPositionX, x + width * scale);
      Set(g, e, kPositionY, y);
      REXLOG_INFO("[paint name] car {} swatch {} (Sequence {}): {}; '{}', {} {:.1f} units at scale {:.3f} (size "
                  "{:.1f}), left edge {:.1f}, y {:.1f}", car, index + 1, sequence, what, text,
                  measured ? "measured" : "not measured, taken as", width, scale, size * kBarSize, x, y);
    }
    l.shown = index, l.x = x, l.y = y, l.scale = size;
  }
  // NO_TOKENS (SHOW_BUY_INFO) puts the token lines at opacity 0, as the slide is entered.
  float opacity = 0;
  if (l.has_opacity && Read(base, e.element, kOpacity, &opacity) && opacity != 100.0f) {
    Set(g, e, kOpacity, 100.0);
    if (++l.opacity_sets <= 3 || l.opacity_sets % 1000 == 0) {
      REXLOG_INFO("[paint name] opacity {:.0f} -> 100 ({} times on this screen)", opacity, l.opacity_sets);
    }
  }
  // Outside the dealership: the group at 100 (HIDDEN put it to 0) and its other texts at 0, as the slides leave them
  // alone otherwise (HIDDEN sets TEXT_AVAILABLE_TOKENS to 100 when the set-up runs again).
  if (l.block) {
    if (Read(base, l.group.element, kOpacity, &opacity) && opacity != 100.0f) Set(g, {0, l.group.element, e.scene},
                                                                                  kOpacity, 100.0);
    for (size_t i = 0; i < l.text_count; ++i) {
      if (Read(base, l.texts[i].element, kOpacity, &opacity) && opacity != 0.0f) {
        Set(g, {0, l.texts[i].element, e.scene}, kOpacity, 0.0);
      }
    }
  }
}

// The screen's tear-down: everything back while the scene is still there, and the highlight forgotten (the next
// visit's first highlight is the set-up's).
void TearDown(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  if (!Plausible(screen) || Load32(base, screen) != kScreenVtable) return;
  std::lock_guard lock(g_mutex);
  if (g_highlight.screen == screen) g_highlight = Highlight{};
  Label& l = g_label;
  if (l.screen != screen) return;
  if (l.applied && Load32(base, screen + kText) == kTextVtable &&
      Load32(base, screen + kText + kHandleElement) == l.element) {
    Guest g(ctx, base);
    Restore(g, l);
  }
  l = Label{};
}

void NoteHighlight(const uint8_t* base, uint32_t screen, uint32_t index) {
  if (!LineOn()) return;
  if (!Plausible(screen) || Load32(base, screen) != kScreenVtable) return;
  std::lock_guard lock(g_mutex);
  g_highlight = {screen, Load32(base, screen + kText + kHandleElement), index};
}

}  // namespace

// CCarColorSelect's listener for its chip bar (r4 = the event, r6 = the swatch's index).
REX_HOOK_RAW(sub_82518930) {
  if (ctx.r4.u32 == kEventHighlight) NoteHighlight(base, ctx.r3.u32, ctx.r6.u32);
  __imp__sub_82518930(ctx, base);
}

// CCarColorSelect's update, every frame the screen is up.
REX_HOOK_RAW(sub_824FFFD8) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_824FFFD8(ctx, base);
  Tick(ctx, base, screen);
}

// CCarColorSelect's tear-down (slot 4), before the game's.
REX_HOOK_RAW(sub_824E8708) {
  TearDown(ctx, base, ctx.r3.u32);
  __imp__sub_824E8708(ctx, base);
}
