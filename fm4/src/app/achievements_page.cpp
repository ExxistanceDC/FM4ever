// My Profile > ACHIEVEMENTS; see achievements_page.h.
//
// The game's My Profile menu enters and leaves its ACHIEVEMENTS column itself (game\
// achievements_menu.cpp): the breadcrumb, the side title, the menu's animation and sounds, B and
// the Back button's home are the game's. The page is what the game's own pages put in the right-hand
// pane: it shows while the menu is in the column and the screen takes input, and leaves the game's
// input alone (its keys only move its own focus). It comes and goes as MY STATS' page does
// (measured on the presented images of a test run, 60 a second): on entering, the pane under the
// profile card goes black at once and the page fades in over 0.6 s (the game: 33-40 frames); on
// leaving, the page goes at once and its black fades out over 0.75 s (the game's home pane fading in
// again: 45 frames). The Back button's home has no fade: the game cuts from My Profile to its loading
// screen in one frame, and the
// page goes in that frame (kQuietFrames).
//
// The layout: the frame of the game's own pages under the
// profile card (OPPONENTS: a main column with CATEGORIES / STATS heads, the
// divider, the BIO panel), measured on the frames of the screen (3440x1440 and
// 5160x2160) and kept in the game's 1280x720 frame (16:9, as large as the window
// holds, centred; on a wide screen the pane reaches the presented frame's right
// edge R = 640 + 640 k, k the menus' width factor, aspect::TitleFactor):
//   - the frame, x 353.5 (the menu column's right edge) to R: the card band's lower rule (y 169-170,
//     grey 54), the head band (black to y 214), a rule (y 214-215, grey 54), the content (grey 11 to
//     the button bar's rule at y 653; black to x 358 and shading up to 11 at x 371); the divider at
//     x 995-996 (grey 52) with black from x 990 before it;
//   - the heads (capitals 10.3 from y 187, tan 150,143,112, FM4's B): ACHIEVEMENTS at x 375.3,
//     GAMERSCORE at 863, DETAILS at 1011.7;
//   - the rows: from y 215, 35 apart, 12 shown: the picture 26 square at x 376.5, y + 4.5; the name
//     (capitals 10 from y + 16.3, B) at x 410; the gamerscore (capitals 11.6 from y + 15.7, A) at x
//     865.3 and its circled G 3 after it; grey 170, a locked one 105 (its picture in grey at 42 %),
//     the focused one 235 on the game's focused menu row (from grey 55 to black, red rules above and
//     below) across the main column (x 353.6 to 990). The game's red scroll thumb on the divider (x
//     993.6 to 996.6, y 215 to 652);
//   - DETAILS, as BIO (its flag's place for the picture): the picture 78 square at x 1010, y 218; the
//     name (capitals 13.5 from y 306, A, 235) at x 1010.7; the gamerscore (capitals 11.6 from y 328,
//     170); the description (capitals 9.2 from y 354, B, 170) in lines 21.4 apart to R - 40; 8 below,
//     UNLOCKED <date> (209,200,157) or LOCKED (105); at the foot UNLOCKED n / N and GAMERSCORE g / G
//     (capitals 9.2 from y 600 and 622, tan);
//   - the button bar: as on AFFINITY's page, B BACK and the Back button's home. In the column the
//     game's own bar also offers A SELECT (there is nothing to select), so the page draws AFFINITY's
//     bar over it: the prompt area under the bar's rule (x 353.5 to its divider at 1209.5, y 654.5
//     down) in the bar's colour; the B picture 22 across from x 1064.7, y 662.7; BACK (capitals 9
//     tall from y 667.7, right edge 1131.3, grey 160); the Back button's picture 22 across from x
//     1151.5, y 662.3; the home icon's ink in x 1179.7-1193.3, y 665.7-680.3, grey 88 (the game's
//     UI4/B_Button_F3, Back_Button_F3 and Common/icon_home_helpbar).
// Every text is drawn into one picture, pixel for pixel (again when the window's size changes), in
// FM4's own fonts (game_font: A, Swiss 721 Bold Condensed, for the numbers and the DETAILS name; B,
// Swiss 721 Medium, for the heads, names, descriptions and dates), read from the player's game files;
// should they not load, with GDI in Windows' Bahnschrift Bold SemiCondensed and Arial.
// The achievements' pictures are the game's own, from the XDBF resource of the player's executable
// (64x64 PNGs), in one picture with their grey copies. So the page is rectangles and pictures only,
// which a screenshot (F12) gets drawn into it on the CPU as they are on screen (Composite).
#include "app/achievements_page.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>  // GDI (the texts), GetDateFormatEx
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/xdbf_utils.h>
#include <rex/ui/image_decode.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#if !defined(_WIN32)
#include "app/cpu_text.h"
#endif
#include "app/dlc_achievements.h"
#include "app/game_font.h"
#include "app/game_panel.h"
#include "app/game_ui_art.h"
#include "app/pad_glyphs.h"
#include "app/pad_style.h"
#include "app/shot_raster.h"
#include "app/base_resolution_steps.h"
#include "app/user_settings.h"
#include "app/guide.h"
#include "game/aspect.h"
#include "game/ui_sound.h"
#include "gpu/screenshot.h"

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_debug_achievements_page, 0, "FM4",
                     "Test aid (development build): opens My Profile's ACHIEVEMENTS page "
                     "this many seconds after the start, over whatever screen shows (0 = off)");
REXCVAR_DEFINE_INT32(fm4_debug_achievements_focus, 0, "FM4",
                     "Test aid (development build): the row the ACHIEVEMENTS page opens on "
                     "(0 = the first)");
#endif

namespace fm4::achievements_page {
namespace {

using namespace fm4::panel;
using game_ui_art::Image;
using Clock = std::chrono::steady_clock;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};  // a page exists (shown, fading or waiting)
std::atomic<bool> g_leaving{false};  // the column was left: the page fades out and goes
std::atomic<bool> g_visible{false};  // the page is on screen (for screenshots)
std::atomic<bool> g_test{false};     // opened by the test aid: shown without My Profile
std::atomic<int64_t> g_alive{0};     // Clock ticks: My Profile's input last ran in the column
std::atomic<int> g_inputs{0};        // My Profile's input runs in the column since the game's last frame
std::atomic<int> g_quiet{0};         // the game's frames since one with My Profile's input
std::atomic<uint64_t> g_frames{0};   // the game's frames (swaps) since the start

// The layout in the game's 720-tall frame (see the header comment).
constexpr float kPaneLeft = 353.5f, kPaneTop = 169.0f, kPaneBottom = 653.0f;
constexpr float kBarLeft = 353.5f, kBarRight = 1208.5f, kBarTop = 654.5f, kBarBottom = 720.0f;
constexpr float kBBallX = 1064.7f, kBallTop = 662.7f, kBall = 22.0f;
constexpr float kBackLabelRight = 1131.3f, kBackLabelCapTop = 667.7f, kBackLabelCap = 9.0f;
constexpr float kBackBallX = 1151.5f, kBackBallTop = 662.3f;
constexpr float kHomeX0 = 1179.7f, kHomeY0 = 665.7f, kHomeX1 = 1193.3f, kHomeY1 = 680.3f;
// The frame (OPPONENTS' page).
constexpr float kCardRuleBottom = 170.0f, kHeadBottom = 214.0f, kHeadRuleBottom = 215.0f;
constexpr float kShadeLeft = 358.0f, kShadeRight = 371.0f;
constexpr float kDividerShadow = 990.0f, kDivider = 995.0f, kDividerRight = 996.0f;
// The heads.
constexpr float kHeadCapTop = 187.0f, kHeadCap = 10.3f;
constexpr float kHeadListX = 375.3f, kHeadScoreX = 863.0f, kHeadDetailsX = 1011.7f;
// The rows.
constexpr float kListTop = 215.0f, kRowPitch = 35.0f;
constexpr int kRowsShown = 12;
constexpr float kFocusLeft = 353.6f, kFocusRight = 990.0f, kFocusRule = 1.0f;
constexpr float kIconX = 376.5f, kIconY = 4.5f, kIcon = 26.0f;
constexpr float kNameX = 410.0f, kNameCapTop = 16.3f, kNameCap = 10.0f;
constexpr float kScoreX = 865.3f, kScoreCapTop = 15.7f, kScoreCap = 11.6f, kRingGap = 3.0f;
constexpr float kScrollX = 993.6f, kScrollWidth = 3.0f, kScrollBottom = 652.0f;
constexpr float kRingShare = 0.62f;  // the circled G's radius, a share of the capitals beside it
// DETAILS.
constexpr float kDetailX = 1010.7f, kDetailIconX = 1010.0f, kDetailIconY = 218.0f, kDetailIcon = 78.0f;
constexpr float kDetailNameCapTop = 306.0f, kDetailNameCap = 13.5f, kDetailNamePitch = 18.0f;
constexpr float kDetailScoreGap = 22.0f, kDetailDescGap = 26.0f;
constexpr float kDetailCap = 9.2f, kDetailPitch = 21.4f, kDetailStatusGap = 8.0f, kDetailRight = 40.0f;
constexpr float kTotalUnlockedCapTop = 600.0f, kTotalScoreCapTop = 622.0f;

// The page fades in over kFadeIn after the pane goes black; leaving, the black fades out over
// kFadeOut (see the header comment). It also goes, at once, when the screen goes (the Back button's
// home, anything else): the game cuts from My Profile to its loading screen in one frame, two or three
// of its frames after My Profile's input last ran as the swaps see it (measured on the presented
// images at 60 and 120 frames a second). The page is hidden once kQuietFrames swaps have
// gone by without that input: in 3 of 5 runs right as the loading screen was presented, in 2 one
// frame after it (hiding a frame early instead would show the game's own home pane, a bright
// picture, for that frame). While the page shows, never more than one swap goes by without the input.
// Also hidden when the input has not run for kStale (no frames at all). Gone after kGone (a dialog
// over the screen pauses its input; the page shows again after it).
constexpr double kFadeIn = 0.6, kFadeOut = 0.75;
constexpr int kQuietFrames = 4;
constexpr auto kStale = std::chrono::milliseconds(250);
constexpr auto kGone = std::chrono::seconds(3);

constexpr ImU32 kWhite = IM_COL32(235, 235, 235, 255);
constexpr ImU32 kGrey = IM_COL32(170, 170, 170, 255), kDim = IM_COL32(105, 105, 105, 255);
constexpr ImU32 kTan = IM_COL32(150, 143, 112, 255);
constexpr ImU32 kGold = IM_COL32(209, 200, 157, 255);
constexpr ImU32 kRed = IM_COL32(214, 44, 17, 255);
constexpr ImU32 kFrameRule = IM_COL32(54, 54, 54, 255), kFrameContent = IM_COL32(11, 11, 11, 255);
constexpr ImU32 kFrameShade = IM_COL32(2, 2, 2, 255), kDividerColour = IM_COL32(52, 52, 52, 255);
constexpr ImU32 kBarColour = IM_COL32(11, 11, 11, 255);
constexpr ImU32 kPromptLabel = IM_COL32(160, 160, 160, 255);
constexpr ImU32 kHomeIcon = IM_COL32(88, 88, 88, 255);
constexpr ImU32 kBlack = IM_COL32(0, 0, 0, 255);
constexpr int kFocusTop = 55;  // the focused row: grey from 55 at the top to black
constexpr float kLockedBrightness = 0.42f;

int64_t Ticks() { return Clock::now().time_since_epoch().count(); }
int64_t TicksOf(Clock::duration d) { return d.count(); }

// ---------------------------------------------------------------------------------------------
// The data: the SDK's catalogue (the executable's order) and the player's unlocks.

using Entry = Achievement;  // (achievements_page.h: the in-game guide reads the same list)

// An unlock time (FILETIME, UTC) as the system's short date in local time; empty when it cannot be
// written.
std::string ShortDate(uint64_t filetime) {
  if (filetime == 0) return {};
#ifdef _WIN32
  FILETIME ft;
  ft.dwLowDateTime = DWORD(filetime);
  ft.dwHighDateTime = DWORD(filetime >> 32);
  SYSTEMTIME utc, local;
  if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) {
    return {};
  }
  wchar_t text[128] = {};
  const int n = GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, text,
                                int(std::size(text)), nullptr);
  if (n <= 1) return {};
  std::u16string wide;
  for (int i = 0; i < n - 1; ++i) {
    // Without the direction marks some locales put around the parts (no glyph for them).
    if (text[i] != 0x200E && text[i] != 0x200F) wide.push_back(char16_t(text[i]));
  }
  return rex::string::to_utf8(wide);
#else
  constexpr uint64_t kEpochDelta = 116'444'736'000'000'000ULL;  // 1601 to 1970, in 100 ns
  if (filetime < kEpochDelta) return {};
  const std::time_t t = std::time_t((filetime - kEpochDelta) / 10'000'000ULL);
  std::tm tm{};
  if (!localtime_r(&t, &tm)) return {};
  std::ostringstream out;
  try {
    out.imbue(std::locale(""));  // the user's locale (LC_TIME and the rest from the environment)
  } catch (const std::exception&) {
  }
  out << std::put_time(&tm, "%x");
  return out.str();
#endif
}

std::vector<Entry> Snapshot() {
  std::vector<Entry> entries;
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel) return entries;
  auto& manager = kernel->achievements();
  for (const rex::system::AchievementInfo& a : manager.ListAchievements()) {
    Entry e;
    e.id = a.id;
    e.image_id = a.image_id;
    e.gamerscore = a.gamerscore;
    e.name = UpperUtf8(a.label);
    while (!e.name.empty() && (e.name.back() == ' ' || e.name.back() == '\t')) e.name.pop_back();  // "Pieces Of Flare "
    e.description = a.description;
    e.locked_description = a.unachieved_description.empty() ? a.description : a.unachieved_description;
    e.unlocked = manager.IsUnlocked(a.id);
    if (e.unlocked) {
      const std::string date = ShortDate(manager.GetUnlockTime(a.id));
      e.status = date.empty() ? "UNLOCKED" : "UNLOCKED " + date;
    } else {
      e.status = "LOCKED";
    }
    entries.push_back(std::move(e));
  }
  return entries;
}

// ---------------------------------------------------------------------------------------------
// The texts, drawn with GDI into one picture.

enum GdiFace { kGdiTitle, kGdiText, kGdiArial, kGdiArialBold, kGdiFaceCount };

struct TextRequest {
  std::u16string text;
  GdiFace face = kGdiText;
  float cap = 10.0f;   // the capitals' height, pixels
  float ring = 0.0f;   // > 0: the text centred in a ring this radius (pixels): the circled G
  float ring_width = 0.0f;
};

struct DrawnText {
  float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;  // in the picture
  int width = 0, height = 0;                         // the piece, pixels
  int baseline = 0, left = 0;  // the text's baseline row and origin column in it (a ring: its centre)
  int advance = 0;             // the text's width
  // In FM4's font: the font and the request (a screenshot draws the text again at its own size).
  const game_font::Font* font = nullptr;
  TextRequest request;
};

struct TextPicture {
  Image image;
  std::vector<DrawnText> texts;  // by request
  std::string note;              // for the log
};

#ifdef _WIN32
bool DrawTexts(const std::vector<TextRequest>& requests, TextPicture* out) {
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) return false;
  // The faces (Bahnschrift's are GDI families of the variable font's named instances); Arial Bold
  // where a PC lacks Bahnschrift (Windows before 10 1709).
  struct FaceInfo {
    const wchar_t* name;
    int weight;
  };
  const FaceInfo wanted[kGdiFaceCount] = {{L"Bahnschrift Condensed", FW_BOLD},
                                          {L"Bahnschrift SemiCondensed", FW_BOLD},
                                          {L"Arial", FW_NORMAL},
                                          {L"Arial", FW_BOLD}};
  FaceInfo faces[kGdiFaceCount];
  float cap_ratio[kGdiFaceCount] = {0.71f, 0.71f, 0.716f, 0.716f};
  auto make = [](const FaceInfo& face, int em) {
    return CreateFontW(-em, 0, 0, 0, face.weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face.name);
  };
  const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
  std::string note;
  for (int f = 0; f < kGdiFaceCount; ++f) {
    faces[f] = wanted[f];
    // The capitals' share of the em: the H's ink height at a 1000-pixel em.
    for (int attempt = 0; attempt < 2; ++attempt) {
      HFONT probe = make(faces[f], 1000);
      HGDIOBJ old = SelectObject(dc, probe);
      wchar_t got[LF_FACESIZE] = {};
      GetTextFaceW(dc, LF_FACESIZE, got);
      GLYPHMETRICS gm{};
      const bool metrics = GetGlyphOutlineW(dc, L'H', GGO_METRICS, &gm, 0, nullptr, &identity) != GDI_ERROR;
      SelectObject(dc, old);
      DeleteObject(probe);
      if (_wcsicmp(got, faces[f].name) != 0 && attempt == 0) {
        faces[f] = {L"Arial", FW_BOLD};
        continue;
      }
      if (metrics && gm.gmBlackBoxY > 0) cap_ratio[f] = float(gm.gmBlackBoxY) / 1000.0f;
      break;
    }
  }
  // FM4's own fonts where they load (game_font): A for the names, numbers and the ring's G, B for the
  // descriptions and labels; Windows' fonts above otherwise.
  const game_font::Font* game[kGdiFaceCount] = {game_font::Get(game_font::Face::kA),
                                                game_font::Get(game_font::Face::kA),
                                                game_font::Get(game_font::Face::kB),
                                                game_font::Get(game_font::Face::kA)};
  for (int f : {int(kGdiText), int(kGdiArial)}) {
    if (game[f]) {
      note += std::string(note.empty() ? "" : ", ") + (f == kGdiText ? "FM4's A" : "FM4's B");
    } else {
      std::u16string name(reinterpret_cast<const char16_t*>(faces[f].name));
      note += std::string(note.empty() ? "" : ", ") + rex::string::to_utf8(name);
    }
  }

  // Each text's piece: measured with its font, then placed on shelves.
  struct Placed {
    int em = 0, x = 0, y = 0, width = 0, height = 0, ascent = 0, advance = 0, cap = 0;
    float game_em = 0.0f;  // > 0: drawn in FM4's font at this em (pixels)
  };
  constexpr int kPad = 3;
  std::vector<Placed> placed(requests.size());
  std::map<std::pair<int, int>, HFONT> fonts;  // (face, em)
  auto font_of = [&](int face, int em) {
    auto& font = fonts[{face, em}];
    if (!font) font = make(faces[face], em);
    return font;
  };
  int widest = 0;
  for (size_t i = 0; i < requests.size(); ++i) {
    const TextRequest& r = requests[i];
    Placed& p = placed[i];
    p.cap = int(std::lround(r.cap));
    if (const game_font::Font* gf = game[r.face]) {
      const float em = r.cap / game_font::CapHeight(gf);
      const std::u16string_view text(r.text);
      p.game_em = em;
      p.advance = int(std::lround(game_font::Advance(gf, text) * em));
      p.ascent = int(std::ceil(game_font::Ascent(gf) * em)) + 1;
      if (r.ring > 0.0f) {
        const int side = int(std::ceil(2.0f * r.ring + r.ring_width)) + 2 + kPad * 2;
        p.width = p.height = side;
      } else {
        p.width = p.advance + kPad * 2 + 2;
        p.height = p.ascent + int(std::ceil(game_font::Descent(gf) * em)) + 1 + kPad * 2;
      }
      widest = std::max(widest, p.width);
      continue;
    }
    p.em = std::max(4, int(std::lround(r.cap / cap_ratio[r.face])));
    HGDIOBJ old = SelectObject(dc, font_of(r.face, p.em));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SIZE extent{};
    GetTextExtentPoint32W(dc, reinterpret_cast<const wchar_t*>(r.text.c_str()), int(r.text.size()), &extent);
    SelectObject(dc, old);
    p.advance = extent.cx;
    p.ascent = tm.tmAscent;
    if (r.ring > 0.0f) {
      const int side = int(std::ceil(2.0f * r.ring + r.ring_width)) + 2 + kPad * 2;
      p.width = p.height = side;
    } else {
      p.width = extent.cx + tm.tmOverhang + kPad * 2;
      p.height = tm.tmAscent + tm.tmDescent + kPad * 2;
    }
    widest = std::max(widest, p.width);
  }
  const int width = std::max(2048, widest);
  int x = 0, y = 0, shelf = 0;
  for (Placed& p : placed) {
    if (x + p.width > width) {
      x = 0;
      y += shelf;
      shelf = 0;
    }
    p.x = x;
    p.y = y;
    x += p.width;
    shelf = std::max(shelf, p.height);
  }
  const int height = std::max(1, y + shelf);

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height;  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bitmap = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  bool ok = false;
  if (bitmap && bits) {
    HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
    std::memset(bits, 0, size_t(width) * height * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    for (size_t i = 0; i < requests.size(); ++i) {
      const TextRequest& r = requests[i];
      const Placed& p = placed[i];
      if (p.game_em > 0.0f) continue;  // FM4's font: drawn below
      HGDIOBJ old = SelectObject(dc, font_of(r.face, p.em));
      if (r.ring > 0.0f) {
        // Centred: the capitals' middle on the ring's centre.
        SetTextAlign(dc, TA_BASELINE | TA_CENTER);
        TextOutW(dc, p.x + p.width / 2, p.y + p.height / 2 + p.cap / 2,
                 reinterpret_cast<const wchar_t*>(r.text.c_str()), int(r.text.size()));
      } else {
        SetTextAlign(dc, TA_BASELINE | TA_LEFT);
        TextOutW(dc, p.x + kPad, p.y + kPad + p.ascent, reinterpret_cast<const wchar_t*>(r.text.c_str()),
                 int(r.text.size()));
      }
      SelectObject(dc, old);
    }
    GdiFlush();
    out->image.width = uint32_t(width);
    out->image.height = uint32_t(height);
    out->image.rgba.assign(size_t(width) * height * 4, 255);
    const uint8_t* src = static_cast<const uint8_t*>(bits);
    for (size_t i = 0; i < size_t(width) * height; ++i) {
      // Grey-scale antialiasing: the coverage is any channel.
      out->image.rgba[i * 4 + 3] = std::max({src[i * 4], src[i * 4 + 1], src[i * 4 + 2]});
    }
    out->texts.resize(requests.size());
    for (size_t i = 0; i < requests.size(); ++i) {
      const TextRequest& r = requests[i];
      const Placed& p = placed[i];
      DrawnText& t = out->texts[i];
      if (p.game_em > 0.0f) {
        const game_font::Font* gf = game[r.face];
        t.font = gf;
        t.request = r;
        const std::u16string_view text(r.text);
        if (r.ring > 0.0f) {
          // Centred: the capitals' middle on the ring's centre.
          const float advance = game_font::Advance(gf, text) * p.game_em;
          game_font::Draw(gf, text, p.game_em, float(p.x) + float(p.width) * 0.5f - advance * 0.5f,
                          float(p.y) + float(p.height) * 0.5f + r.cap * 0.5f, &out->image);
        } else {
          game_font::Draw(gf, text, p.game_em, float(p.x + kPad), float(p.y + kPad + p.ascent), &out->image);
        }
      }
      if (r.ring > 0.0f) {
        // The ring, antialiased: coverage by the distance from its middle line.
        const float cx = float(p.width) * 0.5f, cy = float(p.height) * 0.5f;
        for (int py = 0; py < p.height; ++py) {
          for (int px = 0; px < p.width; ++px) {
            const float d = std::hypot(float(px) + 0.5f - cx, float(py) + 0.5f - cy);
            const float cover = std::clamp(r.ring_width * 0.5f - std::abs(d - r.ring) + 0.5f, 0.0f, 1.0f);
            uint8_t& a = out->image.rgba[(size_t(p.y + py) * width + size_t(p.x + px)) * 4 + 3];
            a = std::max(a, uint8_t(cover * 255.0f + 0.5f));
          }
        }
        t.left = p.width / 2;
        t.baseline = p.height / 2;
      } else {
        t.left = kPad;
        t.baseline = kPad + p.ascent;
      }
      t.u0 = float(p.x) / float(width);
      t.v0 = float(p.y) / float(height);
      t.u1 = float(p.x + p.width) / float(width);
      t.v1 = float(p.y + p.height) / float(height);
      t.width = p.width;
      t.height = p.height;
      t.advance = p.advance;
    }
    out->note = note;
    SelectObject(dc, old_bitmap);
    ok = true;
  }
  if (bitmap) DeleteObject(bitmap);
  for (auto& [key, font] : fonts) DeleteObject(font);
  DeleteDC(dc);
  return ok;
}
#else
// The Linux build (no GDI): the same picture, FM4's own fonts where they load as above, else the open faces beside
// FM4ever (cpu_text: Liberation Sans Bold for Windows' Bahnschrift Bold and Arial Bold, Liberation Sans for Arial).
bool DrawTexts(const std::vector<TextRequest>& requests, TextPicture* out) {
  const game_font::Font* game[kGdiFaceCount] = {game_font::Get(game_font::Face::kA),
                                                game_font::Get(game_font::Face::kA),
                                                game_font::Get(game_font::Face::kB),
                                                game_font::Get(game_font::Face::kA)};
  const cpu_text::Font* open[kGdiFaceCount] = {};
  for (int f = 0; f < kGdiFaceCount; ++f) {
    if (!game[f]) open[f] = cpu_text::Get(f == kGdiArial ? cpu_text::Face::kRegular : cpu_text::Face::kBold);
    if (!game[f] && !open[f]) return false;
  }
  std::string note;
  for (int f : {int(kGdiText), int(kGdiArial)}) {
    note += std::string(note.empty() ? "" : ", ") +
            (game[f] ? (f == kGdiText ? "FM4's A" : "FM4's B")
                     : (f == kGdiText ? "Liberation Sans Bold" : "Liberation Sans"));
  }
  // Each text's piece: measured with its font, then placed on shelves.
  struct Placed {
    int x = 0, y = 0, width = 0, height = 0, ascent = 0, advance = 0;
    float em = 0.0f;
  };
  constexpr int kPad = 3;
  std::vector<Placed> placed(requests.size());
  int widest = 0;
  for (size_t i = 0; i < requests.size(); ++i) {
    const TextRequest& r = requests[i];
    Placed& p = placed[i];
    const std::u16string_view text(r.text);
    const game_font::Font* gf = game[r.face];
    const cpu_text::Font* of = open[r.face];
    const float cap_em = gf ? game_font::CapHeight(gf) : cpu_text::CapHeight(of);
    p.em = r.cap / cap_em;
    p.advance = int(std::lround((gf ? game_font::Advance(gf, text) : cpu_text::Advance(of, text)) * p.em));
    p.ascent = int(std::ceil((gf ? game_font::Ascent(gf) : cpu_text::Ascent(of)) * p.em)) + 1;
    if (r.ring > 0.0f) {
      const int side = int(std::ceil(2.0f * r.ring + r.ring_width)) + 2 + kPad * 2;
      p.width = p.height = side;
    } else {
      p.width = p.advance + kPad * 2 + 2;
      p.height = p.ascent + int(std::ceil((gf ? game_font::Descent(gf) : cpu_text::Descent(of)) * p.em)) + 1 + kPad * 2;
    }
    widest = std::max(widest, p.width);
  }
  const int width = std::max(2048, widest);
  int x = 0, y = 0, shelf = 0;
  for (Placed& p : placed) {
    if (x + p.width > width) {
      x = 0;
      y += shelf;
      shelf = 0;
    }
    p.x = x;
    p.y = y;
    x += p.width;
    shelf = std::max(shelf, p.height);
  }
  const int height = std::max(1, y + shelf);
  out->image.width = uint32_t(width);
  out->image.height = uint32_t(height);
  out->image.rgba.assign(size_t(width) * size_t(height) * 4, 255);
  for (size_t i = 0; i < size_t(width) * size_t(height); ++i) out->image.rgba[i * 4 + 3] = 0;
  out->texts.resize(requests.size());
  for (size_t i = 0; i < requests.size(); ++i) {
    const TextRequest& r = requests[i];
    const Placed& p = placed[i];
    DrawnText& t = out->texts[i];
    const std::u16string_view text(r.text);
    const game_font::Font* gf = game[r.face];
    const cpu_text::Font* of = open[r.face];
    float ox = float(p.x + kPad), base = float(p.y + kPad + p.ascent);
    if (r.ring > 0.0f) {
      // Centred: the capitals' middle on the ring's centre.
      ox = float(p.x) + float(p.width) * 0.5f - float(p.advance) * 0.5f;
      base = float(p.y) + float(p.height) * 0.5f + r.cap * 0.5f;
    }
    if (gf) {
      // FM4's font: a screenshot draws it again from the font at its own size.
      t.font = gf;
      t.request = r;
      game_font::Draw(gf, text, p.em, ox, base, &out->image);
    } else {
      cpu_text::Draw(of, text, p.em, ox, base, &out->image);
    }
    if (r.ring > 0.0f) {
      // The ring, antialiased: coverage by the distance from its middle line.
      const float cx = float(p.width) * 0.5f, cy = float(p.height) * 0.5f;
      for (int py = 0; py < p.height; ++py) {
        for (int px = 0; px < p.width; ++px) {
          const float d = std::hypot(float(px) + 0.5f - cx, float(py) + 0.5f - cy);
          const float cover = std::clamp(r.ring_width * 0.5f - std::abs(d - r.ring) + 0.5f, 0.0f, 1.0f);
          uint8_t& a = out->image.rgba[(size_t(p.y + py) * size_t(width) + size_t(p.x + px)) * 4 + 3];
          a = std::max(a, uint8_t(cover * 255.0f + 0.5f));
        }
      }
      t.left = p.width / 2;
      t.baseline = p.height / 2;
    } else {
      t.left = kPad;
      t.baseline = kPad + p.ascent;
    }
    t.u0 = float(p.x) / float(width);
    t.v0 = float(p.y) / float(height);
    t.u1 = float(p.x + p.width) / float(width);
    t.v1 = float(p.y + p.height) / float(height);
    t.width = p.width;
    t.height = p.height;
    t.advance = p.advance;
  }
  out->note = note;
  return true;
}
#endif

// A text's width in the face DrawTexts draws it in, capitals `cap` tall (the same units). In FM4's
// font where it loads; else estimated (Arial's characters average some 0.53 of the em).
float Width(GdiFace face, std::string_view text, float cap) {
  const std::u16string wide = rex::string::to_utf16(text);
  const game_font::Font* font = game_font::Get(face == kGdiArial ? game_font::Face::kB : game_font::Face::kA);
  if (font) return game_font::Advance(font, wide) * cap / game_font::CapHeight(font);
  return float(wide.size()) * cap * 0.74f;
}

// ---------------------------------------------------------------------------------------------
// The achievements' pictures: the executable's XDBF images, each with a grey copy, in one picture
// (cells with a 1-texel apron of their border, so a picture drawn scaled does not bleed).

constexpr int kIconSize = kPictureSize, kIconCell = kPictureCell, kIconColumns = kPictureColumns;

struct IconPicture {
  Image image;
  std::vector<bool> present;  // by entry
  int loaded = 0;
};

bool DrawIcons(const std::vector<Entry>& entries, IconPicture* out) {
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel || entries.empty()) return false;
  // A content pack's table when it replaced the executable's (its own pictures are in it).
  const auto table = fm4::dlc_achievements::Table();
  const auto db = table ? rex::system::util::XdbfGameData(table->data(), table->size()) : kernel->title_xdbf();
  if (!db.is_valid()) return false;
  const int cells = int(entries.size()) * 2;
  const int rows = (cells + kIconColumns - 1) / kIconColumns;
  Image& image = out->image;
  image.width = uint32_t(kIconColumns * kIconCell);
  image.height = uint32_t(rows * kIconCell);
  image.rgba.assign(size_t(image.width) * image.height * 4, 0);
  out->present.assign(entries.size(), false);
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto block = db.GetEntry(rex::system::util::XdbfSection::kImage, uint64_t(entries[i].image_id));
    if (!block || !block.buffer || block.size == 0) continue;
    int w = 0, h = 0;
    const std::vector<uint8_t> rgba = rex::ui::DecodeImageRGBA(block.buffer, block.size, w, h);
    if (rgba.empty() || w <= 0 || h <= 0) continue;
    for (int copy = 0; copy < 2; ++copy) {
      const int cell = int(i) * 2 + copy;
      const int cx = (cell % kIconColumns) * kIconCell + 1, cy = (cell / kIconColumns) * kIconCell + 1;
      for (int y = -1; y <= kIconSize; ++y) {
        for (int x = -1; x <= kIconSize; ++x) {
          // The picture at 64x64 (nearest, should a title's be another size), the apron clamped.
          const int sx = std::clamp(x, 0, kIconSize - 1) * w / kIconSize;
          const int sy = std::clamp(y, 0, kIconSize - 1) * h / kIconSize;
          const uint8_t* s = &rgba[(size_t(sy) * w + sx) * 4];
          uint8_t* d = &image.rgba[(size_t(cy + y) * image.width + size_t(cx + x)) * 4];
          if (copy == 0) {
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
          } else {
            const float grey = (0.299f * s[0] + 0.587f * s[1] + 0.114f * s[2]) * kLockedBrightness;
            d[0] = d[1] = d[2] = uint8_t(std::clamp(grey, 0.0f, 255.0f));
          }
          d[3] = s[3];
        }
      }
    }
    out->present[i] = true;
    ++out->loaded;
  }
  return out->loaded > 0;
}

// ---------------------------------------------------------------------------------------------
// Screenshots: the page as drawn (its triangles and pictures), drawn again on the CPU into the
// screenshot's image (shot_raster).

using shot_raster::Capture;
using shot_raster::Rasterize;

std::mutex g_capture_mutex;
std::condition_variable g_capture_cv;
int64_t g_capture_wanted = 0;      // under g_capture_mutex: a screenshot asked for at (ticks; 0 none)
std::shared_ptr<const Capture> g_capture;  // under g_capture_mutex: the page drawn after it

// Each of the game's frames (its swap, GPU thread): whether My Profile's input ran since the last.
void OnGameFrame() {
  g_frames.fetch_add(1);
  g_quiet = g_inputs.exchange(0) ? 0 : g_quiet.load() + 1;
}

void OnScreenshotRequested() {
  if (!g_visible) return;
  std::lock_guard lock(g_capture_mutex);
  g_capture_wanted = Ticks();
}

void CompositeScreenshot(uint32_t width, uint32_t height, std::vector<uint8_t>* rgb) {
  std::shared_ptr<const Capture> capture;
  {
    std::unique_lock lock(g_capture_mutex);
    if (!g_capture_wanted) return;
    // The page draws itself at the window's next refresh after the request.
    const int64_t wanted = g_capture_wanted;
    g_capture_cv.wait_for(lock, std::chrono::milliseconds(300),
                          [&] { return g_capture && g_capture->taken >= wanted; });
    if (g_capture && g_capture->taken >= wanted) capture = g_capture;
    g_capture_wanted = 0;
  }
  if (!capture) {
    REXLOG_WARN("[achievements] screenshot: the page was not drawn in time; the game's frame alone");
    return;
  }
  const auto start = Clock::now();
  Rasterize(*capture, width, height, rgb);
  REXLOG_INFO("[achievements] screenshot: the page drawn in ({} triangles, {:.0f} ms)", capture->triangles.size(),
              std::chrono::duration<double, std::milli>(Clock::now() - start).count());
}

// ---------------------------------------------------------------------------------------------

std::shared_ptr<Image> ImageOf(const pad_glyphs::Picture* picture) {
  if (!picture || !picture->rgba || !picture->width || !picture->height) return nullptr;
  auto image = std::make_shared<Image>();
  image->width = picture->width;
  image->height = picture->height;
  image->rgba.assign(picture->rgba, picture->rgba + size_t(picture->width) * picture->height * 4);
  return image;
}

class Page final : public rex::ui::ImGuiDialog {
 public:
  explicit Page(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {
    entries_ = Snapshot();
    size_t unlocked = 0;
    uint32_t score = 0, total = 0;
    for (const Entry& e : entries_) {
      total += e.gamerscore;
      if (e.unlocked) {
        ++unlocked;
        score += e.gamerscore;
      }
    }
    REXLOG_INFO("[achievements] page open: {} achievements, {} unlocked, {} / {} G", entries_.size(),
                unlocked, score, total);
#if FM4EVER_DEV_TOOLS
    const int count = int(entries_.size());
    focus_ = std::clamp(REXCVAR_GET(fm4_debug_achievements_focus), 0, std::max(0, count - 1));
    first_ = std::clamp(focus_ - kRowsShown / 2, 0, std::max(0, count - kRowsShown));
#endif
  }

 protected:
  void OnClose() override {
    textures_.clear();
    pictures_.clear();
    g_visible = false;
    g_showing = false;
    g_leaving = false;
    g_test = false;
    REXLOG_INFO("[achievements] page closed");
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    const int64_t ticks = Ticks();
    // Shown while the game's menu is in the column and the screen takes input (My Profile's input
    // hook says so). Entering: the pane black at once, the page fading in; leaving: the page gone at
    // once, the black fading out; the screen away (its input stopped): nothing drawn, and gone after
    // a while.
    const int64_t since = ticks - g_alive.load();
    const int quiet = g_quiet.load();
    const bool alive = g_test || (since < TicksOf(kStale) && quiet < kQuietFrames);
    const bool leaving = g_leaving;
    if (shown_ && !alive && !leaving) {
      REXLOG_INFO("[achievements] the screen went (game frame {}, {} without My Profile's input)", g_frames.load(),
                  quiet);
    }
    double content = 0.0, backing = 0.0;
    if (leaving) {
      if (leaving_ < 0.0) leaving_ = now;
      shown_ = false;
      backing = std::max(0.0, 1.0 - (now - leaving_) / kFadeOut);
      if (backing <= 0.0) {
        Close();
        return;
      }
    } else {
      leaving_ = -1.0;
      if (alive && !shown_) opened_ = now;  // (again after the screen was away)
      shown_ = alive;
      if (alive) {
        content = std::clamp((now - opened_) / kFadeIn, 0.0, 1.0);
        backing = 1.0;
      } else if (!g_test && since > TicksOf(kGone)) {
        Close();
        return;
      }
    }
    g_visible = backing > 0.0;  // something of the page is on screen (a screenshot draws it in)
    pad_.Update(now);
    if (shown_) Input(io, now);
    if (now - refreshed_ > 0.5) Refresh(now);
    const ImVec2 display = io.DisplaySize;
    if (display.x < 1.0f || display.y < 1.0f || backing <= 0.0) {
      first_frame_ = false;
      return;
    }
    // The presented frame: 16:9 times the menus' factor, as large as the window holds, centred; the
    // game's 2D layer in its middle 16:9.
    const float k = std::max(1.0f, fm4::aspect::TitleFactor());
    const float s = std::min(display.y, display.x / (16.0f / 9.0f * k)) / 720.0f;
    MakeTextures(s, k);
    // Under the in-game guide it fades out with the game behind.
    const float behind = fm4::guide::BehindVisibility();
    Render(display, s, k, float(backing) * behind, shown_ ? behind : 0.0f, float(content) * behind);
    first_frame_ = false;
  }

 private:
  // The pictures the page draws with (their textures; their CPU copies for screenshots).
  enum Picture { kPicTexts, kPicIcons, kPicB, kPicBack, kPicHome, kPicCount };

  void Totals(size_t* unlocked, uint32_t* score, uint32_t* total) const {
    *unlocked = 0;
    *score = *total = 0;
    for (const Entry& e : entries_) {
      *total += e.gamerscore;
      if (e.unlocked) {
        ++*unlocked;
        *score += e.gamerscore;
      }
    }
  }

  // The unlocks can change while the page shows (the game unlocks by itself): read again.
  void Refresh(double now) {
    refreshed_ = now;
    std::vector<Entry> fresh = Snapshot();
    bool changed = fresh.size() != entries_.size();
    for (size_t i = 0; !changed && i < fresh.size(); ++i) {
      changed = fresh[i].id != entries_[i].id || fresh[i].unlocked != entries_[i].unlocked ||
                fresh[i].status != entries_[i].status;
    }
    if (!changed) return;
    const bool new_list = fresh.size() != entries_.size();
    entries_ = std::move(fresh);
    text_scale_ = 0.0f;  // the texts are drawn again
    if (new_list) {
      textures_.erase(kPicIcons);
      pictures_.erase(kPicIcons);
      icons_tried_ = false;
      focus_ = std::min(focus_, std::max(0, int(entries_.size()) - 1));
    }
    REXLOG_INFO("[achievements] unlocks changed while the page shows");
  }

  // The page's own keys: moving the focus. B, the Back button and the rest are the game's menu's.
  void Input(const ImGuiIO& io, double now) {
    using namespace rex::input;
    const int count = int(entries_.size());
    if (count == 0 || first_frame_) return;
    int dx = 0, dy = 0;
    PadDirection(pad_.state(), &dx, &dy);
    int move = 0, step = 0, page = 0;  // step / page: the presses' directions, for the sounds
    if (up_.Update(dy < 0, now)) move -= 1, step = -1;
    if (down_.Update(dy > 0, now)) move += 1, step = 1;
    if (pad_.Pressed(X_INPUT_GAMEPAD_LEFT_SHOULDER)) move -= kRowsShown, page = -1;
    if (pad_.Pressed(X_INPUT_GAMEPAD_RIGHT_SHOULDER)) move += kRowsShown, page = 1;
    // The keys: the arrows as such only without the keyboard's pad (with it, the D-pad's keys reach
    // the pad by the bindings, read above); a page jump on LIST UP / DOWN's keys (Page Up / Page Down by default,
    // which the keyboard's pad gives as the right stick); Home / End, the page's own, while the menus' bindings leave
    // them free.
    if (FixedKeys() && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) move -= 1, step = -1;
    if (FixedKeys() && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) move += 1, step = 1;
    if (MenuActionPressed("list_up", keyboard_pad::key::kPageUp, true)) move -= kRowsShown, page = -1;
    if (MenuActionPressed("list_down", keyboard_pad::key::kPageDown, true)) move += kRowsShown, page = 1;
    // The wheel scrolls, unless the menus' key bindings use its direction (then the binding has it).
    if (const float wheel = keyboard_input::FreeWheel(io.MouseWheel); wheel != 0.0f) move -= int(std::lround(wheel));
    int focus = std::clamp(focus_ + move, 0, count - 1);
    if (OwnKeyPressed(keyboard_pad::key::kHome, false)) focus = 0, page = -1;
    if (OwnKeyPressed(keyboard_pad::key::kEnd, false)) focus = count - 1, page = 1;
    // FM4's list sounds: a row step "Hscroll", a page (LB / RB) its fast scroll's "TabLeft" /
    // "TabRight", either at the first / last row "GridScroll_end", as the game's own lists; the mouse wheel's
    // steps sound as a step.
    if (page) {
      ui_sound::Page(page, focus != focus_);
    } else if (step || focus != focus_) {
      ui_sound::Focus(focus != focus_);
    }
    if (focus != focus_) {
      focus_ = focus;
      REXLOG_INFO("[achievements] focus {} of {}: '{}'", focus_ + 1, count, entries_[size_t(focus_)].name);
    }
    if (focus_ < first_) first_ = focus_;
    if (focus_ >= first_ + kRowsShown) first_ = focus_ - kRowsShown + 1;
    first_ = std::clamp(first_, 0, std::max(0, count - kRowsShown));
  }

  void Upload(Picture which, std::shared_ptr<Image> image) {
    if (!image || !image->width || !image->height) return;
    textures_[which] = imgui_drawer()->CreateTexture(image->width, image->height, image->rgba.data());
    pictures_[which] = std::move(image);
  }

  void MakeTextures(float s, float k) {
    auto* drawer = imgui_drawer();
    if (!drawer) return;
    if (!icons_tried_) {
      icons_tried_ = true;
      IconPicture icons;
      if (DrawIcons(entries_, &icons)) {
        icon_present_ = icons.present;
        Upload(kPicIcons, std::make_shared<Image>(std::move(icons.image)));
      }
      REXLOG_INFO("[achievements] pictures: {} of {} from the executable", icons.loaded, entries_.size());
    }
    if (bar_tried_ && bar_generation_ != pad_style::Generation()) {
      // The controller style changed: B and Back again.
      bar_generation_ = pad_style::Generation();
      for (Picture which : {kPicB, kPicBack}) {
        textures_.erase(which);
        pictures_.erase(which);
      }
      Upload(kPicB, ImageOf(pad_glyphs::PictureOf(Pad::kB)));
      Upload(kPicBack, ImageOf(pad_glyphs::PictureOf(Pad::kBack)));
      if (pad_glyphs::PictureOf(Pad::kB)) b_ball_ = {pad_glyphs::PictureOf(Pad::kB)->ball_from,
                                                      pad_glyphs::PictureOf(Pad::kB)->ball_size};
      if (pad_glyphs::PictureOf(Pad::kBack)) back_ball_ = {pad_glyphs::PictureOf(Pad::kBack)->ball_from,
                                                            pad_glyphs::PictureOf(Pad::kBack)->ball_size};
    }
    if (!bar_tried_) {
      bar_tried_ = true;
      bar_generation_ = pad_style::Generation();
      // The button bar's pictures: the controller style's B and Back (pad_glyphs), the game's home
      // icon, its ink measured to place it.
      Upload(kPicB, ImageOf(pad_glyphs::PictureOf(Pad::kB)));
      Upload(kPicBack, ImageOf(pad_glyphs::PictureOf(Pad::kBack)));
      if (pad_glyphs::PictureOf(Pad::kB)) b_ball_ = {pad_glyphs::PictureOf(Pad::kB)->ball_from,
                                                      pad_glyphs::PictureOf(Pad::kB)->ball_size};
      if (pad_glyphs::PictureOf(Pad::kBack)) back_ball_ = {pad_glyphs::PictureOf(Pad::kBack)->ball_from,
                                                            pad_glyphs::PictureOf(Pad::kBack)->ball_size};
      auto home = std::make_shared<Image>();
      if (game_ui_art::LoadUiTexture("UI4/Common/icon_home_helpbar.xds", home.get()) && home->width) {
        int x0 = int(home->width), y0 = int(home->height), x1 = -1, y1 = -1;
        for (int y = 0; y < int(home->height); ++y) {
          for (int x = 0; x < int(home->width); ++x) {
            if (home->rgba[(size_t(y) * home->width + size_t(x)) * 4 + 3] > 96) {
              x0 = std::min(x0, x);
              y0 = std::min(y0, y);
              x1 = std::max(x1, x);
              y1 = std::max(y1, y);
            }
          }
        }
        if (x1 >= x0 && y1 >= y0) {
          home_ink_[0] = float(x0);
          home_ink_[1] = float(y0);
          home_ink_[2] = float(x1 + 1);
          home_ink_[3] = float(y1 + 1);
        }
        Upload(kPicHome, std::move(home));
      }
      REXLOG_INFO("[achievements] button bar pictures: B {}, Back {}, home {}", pictures_.count(kPicB) != 0,
                  pictures_.count(kPicBack) != 0, pictures_.count(kPicHome) != 0);
    }
    // The texts are drawn at the game's internal resolution (the game draws its own text there, and
    // the presenter scales the frame to the window), shown scaled to the window: again when either
    // changes.
    const float ss = Supersample(s);
    const float st = s * ss;
    // DETAILS' lines end at R - 40 (the frame's right edge with the menus' width).
    const float detail_width = 640.0f + 640.0f * k - kDetailRight - kDetailX;
    const bool same = std::abs(st - text_scale_) <= text_scale_ * 0.01f && detail_width == text_width_;
    if (same && (textures_.count(kPicTexts) || text_failed_)) return;
    text_ss_ = ss;
    text_width_ = detail_width;
    size_t unlocked = 0;
    uint32_t score = 0, total = 0;
    Totals(&unlocked, &score, &total);
    std::vector<TextRequest> requests;
    auto add = [&](std::string_view text, GdiFace face, float cap) {
      requests.push_back({rex::string::to_utf16(text), face, cap * st});
      return requests.size() - 1;
    };
    auto ring = [&](float cap) {
      const float r = cap * kRingShare * st;
      requests.push_back({u"G", kGdiArialBold, r, r, std::max(1.5f, cap * st / 9.0f)});
      return requests.size() - 1;
    };
    // A text in lines no wider than DETAILS (at word breaks; a word wider than the panel on a line of
    // its own).
    auto add_lines = [&](std::string_view text, GdiFace face, float cap) {
      std::vector<size_t> lines;
      std::string line;
      size_t at = 0;
      while (at < text.size()) {
        while (at < text.size() && text[at] == ' ') ++at;
        size_t end = text.find(' ', at);
        if (end == std::string_view::npos) end = text.size();
        if (end == at) break;
        const std::string_view word = text.substr(at, end - at);
        std::string longer = line.empty() ? std::string(word) : line + " " + std::string(word);
        if (!line.empty() && Width(face, longer, cap) > detail_width) {
          lines.push_back(add(line, face, cap));
          line = std::string(word);
        } else {
          line = std::move(longer);
        }
        at = end;
      }
      if (!line.empty()) lines.push_back(add(line, face, cap));
      return lines;
    };
    text_heads_[0] = add("ACHIEVEMENTS", kGdiArial, kHeadCap);
    text_heads_[1] = add("GAMERSCORE", kGdiArial, kHeadCap);
    text_heads_[2] = add("DETAILS", kGdiArial, kHeadCap);
    text_total_unlocked_ = add(fmt::format("UNLOCKED  {} / {}", unlocked, entries_.size()), kGdiArial, kDetailCap);
    text_total_score_ = add(fmt::format("GAMERSCORE  {} / {}", score, total), kGdiArial, kDetailCap);
    text_back_ = add("BACK", kGdiArial, kBackLabelCap);
    ring_ = ring(kScoreCap);
    text_names_.clear();
    detail_names_.clear();
    detail_lines_.clear();
    text_status_.clear();
    for (const Entry& e : entries_) {
      text_names_.push_back(add(e.name, kGdiArial, kNameCap));
      detail_names_.push_back(add_lines(e.name, kGdiText, kDetailNameCap));
      detail_lines_.push_back(add_lines(e.unlocked ? e.description : e.locked_description, kGdiArial, kDetailCap));
      text_status_.push_back(add(e.status, kGdiArial, kDetailCap));
    }
    score_text_.clear();
    for (const Entry& e : entries_) {
      if (!score_text_.count(e.gamerscore)) score_text_[e.gamerscore] = add(std::to_string(e.gamerscore), kGdiText, kScoreCap);
    }
    TextPicture picture;
    text_scale_ = st;
    if (!DrawTexts(requests, &picture)) {
      if (!text_failed_) REXLOG_WARN("[achievements] the page's texts could not be drawn");
      text_failed_ = true;
      return;
    }
    text_failed_ = false;
    texts_ = std::move(picture.texts);
    const uint32_t w = picture.image.width, h = picture.image.height;
    Upload(kPicTexts, std::make_shared<Image>(std::move(picture.image)));
    REXLOG_INFO("[achievements] texts drawn ({}): {} pieces in {}x{}, names' capitals {:.1f} px drawn at {:.2f}x",
                picture.note, texts_.size(), w, h, kNameCap * s, ss);
  }

  // How much larger than the window the game draws its frame (its text with it): the renderer's
  // internal resolution (fm4_renderer_resolution_scale: 720 lines times it; 0 = the scale nearest
  // the display's height) over the window's height, 1 to 3.
  static float Supersample(float s) {
    const float display_h = 720.0f * s;
    const int setting = std::atoi(rex::cvar::GetFlagByName("fm4_renderer_resolution_scale").c_str());
    float scale = setting <= 0 ? float(std::max(1, int(std::lround(display_h / 720.0f)))) : 1.0f;
    // 2-6: their rows (5 and 6 1.5 and 2.5 times with the exact scales).
    if (setting >= 2) {
      const fm4::settings::Rows rows = fm4::settings::InternalResolutionRows(setting, fm4::settings::ExactScales());
      scale = float(rows.p) / float(rows.q);
    }
    return std::clamp(720.0f * scale / display_h, 1.0f, 3.0f);
  }

  ImTextureRef Ref(Picture which) const {
    const auto it = textures_.find(which);
    return ImTextureRef(reinterpret_cast<ImTextureID>(it == textures_.end() ? nullptr : it->second.get()));
  }
  bool Has(Picture which) const { return textures_.count(which) != 0; }

  // A text with its baseline at y and its origin at x (the baseline on a pixel row); a ring is placed
  // by its centre. The picture holds it text_ss_ times larger.
  void DrawText(ImDrawList* draw, size_t index, float x, float baseline, ImU32 colour) {
    if (!Has(kPicTexts) || index >= texts_.size()) return;
    const DrawnText& t = texts_[index];
    const float k = 1.0f / text_ss_;
    const ImVec2 a(std::round(x) - float(t.left) * k, std::round(baseline) - float(t.baseline) * k);
    draw->AddImage(Ref(kPicTexts), a, ImVec2(a.x + float(t.width) * k, a.y + float(t.height) * k),
                   ImVec2(t.u0, t.v0), ImVec2(t.u1, t.v1), colour);
    if (t.font) frame_texts_.push_back({index, std::round(x), std::round(baseline), colour});
  }
  float Advance(size_t index) const {
    return index < texts_.size() ? float(texts_[index].advance) / text_ss_ : 0.0f;
  }

  // A button picture with its ball `ball` across from (x, top).
  void DrawBall(ImDrawList* draw, Picture which, std::pair<float, float> ball_place, float x, float top,
                float ball) const {
    if (!Has(which)) return;
    const Image& image = *pictures_.at(which);
    const float size = ball / ball_place.second;
    const ImVec2 a(std::round(x - ball_place.first * size), std::round(top - ball_place.first * size));
    draw->AddImage(Ref(which), a, ImVec2(a.x + size, a.y + size * float(image.height) / float(image.width)));
  }

  void Rect(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 colour) const { draw->AddRectFilled(a, b, colour); }

  // Entry i's picture (grey when locked), `size` square from (x, y).
  void DrawIcon(ImDrawList* draw, int i, float x, float y, float size) const {
    if (!Has(kPicIcons) || i < 0 || size_t(i) >= icon_present_.size() || !icon_present_[size_t(i)]) return;
    const int cell = i * 2 + (entries_[size_t(i)].unlocked ? 0 : 1);
    const Image& icons = *pictures_.at(kPicIcons);
    const float w = float(icons.width), h = float(icons.height);
    const float cx = float((cell % kIconColumns) * kIconCell + 1), cy = float((cell / kIconColumns) * kIconCell + 1);
    const ImVec2 a(std::round(x), std::round(y));
    const ImVec2 b(a.x + std::round(size), a.y + std::round(size));
    draw->AddImage(Ref(kPicIcons), a, b, ImVec2(cx / w, cy / h), ImVec2((cx + kIconSize) / w, (cy + kIconSize) / h));
  }

  // Everything drawn from vertex `from` on, at `alpha`.
  static void Fade(ImDrawList* draw, int from, float alpha) {
    if (alpha >= 1.0f) return;
    for (int i = from; i < draw->VtxBuffer.Size; ++i) {
      ImU32& c = draw->VtxBuffer[i].col;
      const ImU32 a = ImU32(float((c >> IM_COL32_A_SHIFT) & 0xFF) * alpha + 0.5f);
      c = (c & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
    }
  }

  // The pane's black at `backing`, the button bar at `bar`, the page at `content`.
  void Render(const ImVec2& display, float s, float k, float backing, float bar, float content) {
    // No ImGui window: nothing of the page takes the mouse or the keyboard from the game.
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const int first_vertex = draw->VtxBuffer.Size;
    const int first_command = std::max(0, draw->CmdBuffer.Size - 1);
    frame_texts_.clear();
    // The fade of the texts recorded from `from` on (as Fade does to the vertices).
    auto fade_texts = [&](size_t from, float alpha) {
      if (alpha >= 1.0f) return;
      for (size_t i = from; i < frame_texts_.size(); ++i) {
        ImU32& c = frame_texts_[i].colour;
        const ImU32 a = ImU32(float((c >> IM_COL32_A_SHIFT) & 0xFF) * alpha + 0.5f);
        c = (c & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
      }
    };
    const float ox = display.x * 0.5f - 640.0f * s, oy = display.y * 0.5f - 360.0f * s;
    auto X = [&](float x) { return ox + x * s; };
    auto Y = [&](float y) { return oy + y * s; };
    auto R = [](float v) { return std::round(v); };
    const float right = 640.0f + 640.0f * k;  // the presented frame's right edge

    // The pane: black, and the page's own background over it.
    Rect(draw, ImVec2(R(X(kPaneLeft)), R(Y(kPaneTop))), ImVec2(R(X(right)), R(Y(kPaneBottom))), kBlack);
    Fade(draw, first_vertex, backing);
    if (bar <= 0.0f && content <= 0.0f) {
      TakeCapture(draw, first_vertex, first_command, display);
      return;
    }
    const int bar_vertex = draw->VtxBuffer.Size;
    const size_t bar_texts = frame_texts_.size();
    // The button bar, as AFFINITY's page has it: B BACK and the Back button's home.
    Rect(draw, ImVec2(R(X(kBarLeft)), R(Y(kBarTop))), ImVec2(R(X(kBarRight)), R(Y(kBarBottom))), kBarColour);
    DrawBall(draw, kPicB, b_ball_, X(kBBallX), Y(kBallTop), kBall * s);
    DrawText(draw, text_back_, X(kBackLabelRight) - Advance(text_back_), Y(kBackLabelCapTop + kBackLabelCap),
             kPromptLabel);
    DrawBall(draw, kPicBack, back_ball_, X(kBackBallX), Y(kBackBallTop), kBall * s);
    if (Has(kPicHome)) {
      // The icon's ink on the measured box.
      const Image& home = *pictures_.at(kPicHome);
      const float sx = (kHomeX1 - kHomeX0) * s / (home_ink_[2] - home_ink_[0]);
      const float sy = (kHomeY1 - kHomeY0) * s / (home_ink_[3] - home_ink_[1]);
      const ImVec2 a(R(X(kHomeX0) - home_ink_[0] * sx), R(Y(kHomeY0) - home_ink_[1] * sy));
      draw->AddImage(Ref(kPicHome), a, ImVec2(a.x + float(home.width) * sx, a.y + float(home.height) * sy),
                     ImVec2(0, 0), ImVec2(1, 1), kHomeIcon);
    }

    Fade(draw, bar_vertex, bar);
    fade_texts(bar_texts, bar);
    const int content_vertex = draw->VtxBuffer.Size;
    const size_t content_texts = frame_texts_.size();
    // The frame, as the game's pages have it (OPPONENTS): the card band's rule, the head band, its
    // rule, the content with its shading at the left, the divider.
    const float left = R(X(kPaneLeft)), frame_right = R(X(right));
    auto band = [&](float x0, float x1, float y0, float y1, ImU32 colour) {
      Rect(draw, ImVec2(R(X(x0)), R(Y(y0))), ImVec2(R(X(x1)), R(Y(y1))), colour);
    };
    Rect(draw, ImVec2(left, R(Y(kPaneTop))), ImVec2(frame_right, R(Y(kCardRuleBottom))), kFrameRule);
    Rect(draw, ImVec2(left, R(Y(kCardRuleBottom))), ImVec2(frame_right, R(Y(kHeadBottom))), kBlack);
    Rect(draw, ImVec2(left, R(Y(kHeadBottom))), ImVec2(frame_right, R(Y(kHeadRuleBottom))), kFrameRule);
    band(kPaneLeft, kShadeLeft, kHeadRuleBottom, kPaneBottom, kBlack);
    draw->AddRectFilledMultiColor(ImVec2(R(X(kShadeLeft)), R(Y(kHeadRuleBottom))),
                                  ImVec2(R(X(kShadeRight)), R(Y(kPaneBottom))), kFrameShade, kFrameContent,
                                  kFrameContent, kFrameShade);
    band(kShadeRight, kDividerShadow, kHeadRuleBottom, kPaneBottom, kFrameContent);
    band(kDividerShadow, kDivider, kHeadRuleBottom, kPaneBottom, kBlack);
    band(kDivider, kDividerRight, kCardRuleBottom, kPaneBottom, kDividerColour);
    Rect(draw, ImVec2(R(X(kDividerRight)), R(Y(kHeadRuleBottom))), ImVec2(frame_right, R(Y(kPaneBottom))), kFrameContent);

    // The heads.
    DrawText(draw, text_heads_[0], X(kHeadListX), Y(kHeadCapTop + kHeadCap), kTan);
    DrawText(draw, text_heads_[1], X(kHeadScoreX), Y(kHeadCapTop + kHeadCap), kTan);
    DrawText(draw, text_heads_[2], X(kHeadDetailsX), Y(kHeadCapTop + kHeadCap), kTan);

    // A gamerscore and its circled G after it.
    auto gamerscore = [&](const Entry& e, float x, float cap_top, ImU32 colour) {
      const auto it = score_text_.find(e.gamerscore);
      if (it == score_text_.end()) return;
      DrawText(draw, it->second, x, Y(cap_top + kScoreCap), colour);
      DrawText(draw, ring_, R(x + Advance(it->second) + (kRingGap + kScoreCap * kRingShare) * s),
               Y(cap_top + kScoreCap * 0.5f), colour);
    };

    // The rows.
    const int count = int(entries_.size());
    for (int row = 0; row < kRowsShown; ++row) {
      const int i = first_ + row;
      if (i >= count) break;
      const Entry& e = entries_[size_t(i)];
      const float y0 = kListTop + kRowPitch * float(row), y1 = y0 + kRowPitch;
      const bool focused = i == focus_;
      if (focused) {
        // The game's focused menu row: grey to black (its curve in strips), a red rule above and below.
        constexpr int kStrips = 8;
        for (int k2 = 0; k2 < kStrips; ++k2) {
          auto grey = [](float t) {
            const int v = int(std::lround(float(kFocusTop) * std::pow(1.0f - t, 1.6f)));
            return IM_COL32(v, v, v, 255);
          };
          const float t0 = float(k2) / kStrips, t1 = float(k2 + 1) / kStrips;
          const ImVec2 a(R(X(kFocusLeft)), R(Y(y0 + (y1 - y0) * t0))), b(R(X(kFocusRight)), R(Y(y0 + (y1 - y0) * t1)));
          draw->AddRectFilledMultiColor(a, b, grey(t0), grey(t0), grey(t1), grey(t1));
        }
        band(kFocusLeft, kFocusRight, y0 - kFocusRule, y0 + kFocusRule, kRed);
        band(kFocusLeft, kFocusRight, y1 - kFocusRule, y1 + kFocusRule, kRed);
      }
      DrawIcon(draw, i, X(kIconX), Y(y0 + kIconY), kIcon * s);
      const ImU32 colour = e.unlocked ? (focused ? kWhite : kGrey) : (focused ? kGrey : kDim);
      if (size_t(i) < text_names_.size()) {
        DrawText(draw, text_names_[size_t(i)], X(kNameX), Y(y0 + kNameCapTop + kNameCap), colour);
      }
      gamerscore(e, X(kScoreX), y0 + kScoreCapTop, colour);
    }

    // DETAILS: the focused achievement, as BIO (the picture at its flag's place), the totals at the foot.
    if (focus_ >= 0 && focus_ < count && size_t(focus_) < detail_names_.size()) {
      const Entry& e = entries_[size_t(focus_)];
      DrawIcon(draw, focus_, X(kDetailIconX), Y(kDetailIconY), kDetailIcon * s);
      float y = kDetailNameCapTop;
      const std::vector<size_t>& name = detail_names_[size_t(focus_)];
      for (size_t l = 0; l < name.size(); ++l) {
        if (l) y += kDetailNamePitch;
        DrawText(draw, name[l], X(kDetailX), Y(y + kDetailNameCap), kWhite);
      }
      y += kDetailScoreGap;
      gamerscore(e, X(kDetailX), y, kGrey);
      y += kDetailDescGap;
      for (size_t line : detail_lines_[size_t(focus_)]) {
        DrawText(draw, line, X(kDetailX), Y(y + kDetailCap), kGrey);
        y += kDetailPitch;
      }
      y += kDetailStatusGap;
      DrawText(draw, text_status_[size_t(focus_)], X(kDetailX), Y(y + kDetailCap), e.unlocked ? kGold : kDim);
    }
    DrawText(draw, text_total_unlocked_, X(kDetailX), Y(kTotalUnlockedCapTop + kDetailCap), kTan);
    DrawText(draw, text_total_score_, X(kDetailX), Y(kTotalScoreCapTop + kDetailCap), kTan);
    // The scroll bar.
    if (count > kRowsShown) {
      // The game's red thumb on the divider (EDIT TITLE's list).
      const float top = kListTop, bottom = kScrollBottom;
      const float thumb = (bottom - top) * float(kRowsShown) / float(count);
      const float thumb_top = top + (bottom - top - thumb) * float(first_) / float(count - kRowsShown);
      band(kScrollX, kScrollX + kScrollWidth, thumb_top, thumb_top + thumb, kRed);
    }
    Fade(draw, content_vertex, content);
    fade_texts(content_texts, content);
    TakeCapture(draw, first_vertex, first_command, display);
  }

  // A screenshot was asked for: what was just drawn, for its encoder (CompositeScreenshot).
  void TakeCapture(ImDrawList* draw, int first_vertex, int first_command, const ImVec2& display) {
    {
      std::lock_guard lock(g_capture_mutex);
      if (!g_capture_wanted || (g_capture && g_capture->taken >= g_capture_wanted)) return;
    }
    auto capture = std::make_shared<Capture>();
    capture->display_w = display.x;
    capture->display_h = display.y;
    capture->vertices.assign(draw->VtxBuffer.Data + first_vertex, draw->VtxBuffer.Data + draw->VtxBuffer.Size);
    std::map<ImTextureID, int> picture_of;
    for (const auto& [which, texture] : textures_) {
      if (which == kPicTexts) capture->text_picture = int(capture->pictures.size());
      picture_of[reinterpret_cast<ImTextureID>(texture.get())] = int(capture->pictures.size());
      capture->pictures.push_back(pictures_.at(which));
    }
    // The texts in FM4's font, for the screenshot to draw again at its size (when every text is in
    // it; else the picture serves all of them).
    const bool all_game_font =
        std::all_of(texts_.begin(), texts_.end(), [](const DrawnText& t) { return t.font != nullptr; });
    for (const TextCall& call : all_game_font ? frame_texts_ : std::vector<TextCall>{}) {
      const DrawnText& t = texts_[call.index];
      const float k = 1.0f / text_ss_;
      capture->texts.push_back({t.font, t.request.text, t.request.cap * k, t.request.ring * k,
                                t.request.ring_width * k, call.x, call.baseline, call.colour});
    }
    for (int c = first_command; c < draw->CmdBuffer.Size; ++c) {
      const ImDrawCmd& cmd = draw->CmdBuffer[c];
      if (cmd.UserCallback || !cmd.ElemCount) continue;
      int picture = -1;  // ImGui's own texture: its white texel (plain colours)
      if (!cmd.TexRef._TexData) {
        const auto it = picture_of.find(cmd.TexRef._TexID);
        if (it != picture_of.end()) picture = it->second;
      }
      for (unsigned int e = 0; e + 2 < cmd.ElemCount; e += 3) {
        const uint32_t a = cmd.VtxOffset + draw->IdxBuffer[int(cmd.IdxOffset + e)];
        const uint32_t b = cmd.VtxOffset + draw->IdxBuffer[int(cmd.IdxOffset + e + 1)];
        const uint32_t d = cmd.VtxOffset + draw->IdxBuffer[int(cmd.IdxOffset + e + 2)];
        if (int(a) < first_vertex || int(b) < first_vertex || int(d) < first_vertex) continue;
        capture->triangles.push_back({a - uint32_t(first_vertex), b - uint32_t(first_vertex),
                                      d - uint32_t(first_vertex), picture});
      }
    }
    capture->taken = Ticks();
    {
      std::lock_guard lock(g_capture_mutex);
      g_capture = std::move(capture);
    }
    g_capture_cv.notify_all();
  }

  PadReader pad_;
  Repeat up_, down_;
  std::vector<Entry> entries_;
  int focus_ = 0, first_ = 0;
  double refreshed_ = 0.0;
  double opened_ = 0.0, leaving_ = -1.0;  // ImGui times: the fade in started, the fade out started
  bool shown_ = false;                    // the page is up (not leaving, the screen there)
  bool first_frame_ = true;
  std::map<Picture, std::unique_ptr<rex::ui::ImmediateTexture>> textures_;
  std::map<Picture, std::shared_ptr<const Image>> pictures_;
  std::vector<DrawnText> texts_;
  size_t text_heads_[3] = {}, text_total_unlocked_ = 0, text_total_score_ = 0, text_back_ = 0, ring_ = 0;
  std::vector<size_t> text_names_, text_status_;      // by entry
  std::vector<std::vector<size_t>> detail_names_, detail_lines_;  // by entry: DETAILS' lines
  std::map<uint32_t, size_t> score_text_;  // gamerscore -> its text
  float text_scale_ = 0.0f;
  float text_width_ = 0.0f;  // DETAILS' line width the texts were drawn for
  float text_ss_ = 1.0f;  // the texts' picture is this much larger than shown
  // The texts in FM4's font drawn this frame (a screenshot draws them again at its own size).
  struct TextCall {
    size_t index;
    float x, baseline;
    ImU32 colour;
  };
  std::vector<TextCall> frame_texts_;
  bool text_failed_ = false;
  bool icons_tried_ = false, bar_tried_ = false;
  uint32_t bar_generation_ = 0;  // pad_style::Generation() the bar's pictures were made for
  std::vector<bool> icon_present_;
  std::pair<float, float> b_ball_{4.0f / 32.0f, 24.0f / 32.0f}, back_ball_{4.0f / 32.0f, 24.0f / 32.0f};
  float home_ink_[4] = {0.0f, 0.0f, 32.0f, 32.0f};  // the home icon's ink in its picture
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) {
  g_context = context;
  fm4::gpu::AddScreenshotOverlay({OnScreenshotRequested, CompositeScreenshot, OnGameFrame});
}

void Close() { g_leaving = true; }

bool Showing() { return g_visible && !g_leaving; }

std::vector<Achievement> List() { return Snapshot(); }

bool ListPictures(const std::vector<Achievement>& list, Pictures* out) {
  IconPicture icons;
  if (!DrawIcons(list, &icons)) return false;
  out->image = std::move(icons.image);
  out->present = std::move(icons.present);
  return true;
}

void Alive() {
  g_alive = Ticks();
  g_inputs.fetch_add(1);
}

void Open() {
  g_leaving = false;  // shown again while it was fading out: it stays
  g_alive = Ticks();
  g_quiet = 0;
  if (!g_context || g_showing.exchange(true)) return;
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Page(drawer);  // the page deletes itself when closed
  });
  if (!queued) g_showing = false;
}

void StartDebugTrigger() {
#if FM4EVER_DEV_TOOLS
  const int seconds = REXCVAR_GET(fm4_debug_achievements_page);
  if (seconds <= 0) return;
  std::thread([seconds] {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    REXLOG_INFO("[achievements] test: opening the page");
    g_test = true;
    Open();
  }).detach();
#endif
}

}  // namespace fm4::achievements_page
