// The 3D scene's tiling scenario.
//
// How FM4 lays its scene out in EDRAM (default.xex 0.0.4.8, from FM4ever's own analysis):
//   A tiling scenario is a row of the table at 0x82D88518, 1232 bytes each: its name, width (+4),
//   height (+8), MSAA (+12), tile count (+16) and tile rectangles (getters sub_82397538,
//   sub_822B1DC0, sub_822E4078, sub_82889728 / 82889758, each taking the row in r3). The row sits
//   at +7832 of the scene object, where every lookup reads it (lwz r3,7832(rX) before each
//   getter). sub_82878C60 sets a scene's targets up, at its load, through sub_8288AC98 (row in r7);
//   every frame CRenderThread slot 8 (sub_822D73A8) and sub_822D7BE8 set the row again through
//   sub_82889820 (scene, row), from the scenario's setting (sub_823911B0). Races use
//   row 1 ("1280x720 2xMSAA Horizontal Split": two bands), 1-car races, replays and photo mode row
//   0 (4x, three bands), the menus row 2 ("1280x720 1xMSAA No Split"; RenderScenarios\*.xml
//   TilingScenario, Global.xml UITilingScenario).
// A temporal upscaler (FSR) needs the whole scene at once, with one sample per pixel: with
// fm4_renderer_upscaler on (or the test aid fm4_scene_single_sample) the scene takes row 2 instead
// of 0 or 1: one band, 1x, colour at EDRAM 0
// and depth at 720, resolved once (checked on the opening race, frame 2600). The game sets
// everything else up from the row (EDRAM bases, resolves), as for its menus. Rows 3 (1120x584)
// and 4 (split screen) stay. The choice is made when a scene's targets are set up (its load), so
// a change applies from the next race or menu scene.
//
// MSAA by internal resolution: with UPSCALING OFF the scene takes the same
// single-sample row once the internal picture is 4K-class - INTERNAL RESOLUTION's
// scale 3 or 4 (3840x2160 or 5120x2880; an ultrawide's picture is drawn squeezed into
// the same size and widened when shown, so any screen shape; MATCH DISPLAY when the
// display's scale is 3 or more). Scale 1 (the Xbox 360's 1280x720) and 2 (1440 lines)
// keep the game's MSAA. The scale is an integer, so nothing lies between 1440p and
// 4K. That rule is PC GRAPHICS > AA (MSAA)'s DEFAULT (fm4_scene_msaa); its OFF takes
// the single-sample row at every resolution (the LOW preset), its 2X and 4X the
// game's rows 1 and 0 in place of either of them, at every resolution (the hardware
// and the game's table have no other sample counts). fm4_debug_msaa (development
// build) forces either way for A/B. At 4K the game's MSAA costs about 2 ms of GPU and
// 2.5 ms of the command thread a frame in the benchmark replay (a draw reaching
// several bands is drawn once per band: 3,000 draws a frame against 2,200 in one
// band). Like UPSCALING, a change of INTERNAL RESOLUTION applies from the next race
// or menu scene. The garage thumbnail keeps the game's row either way (below).
//
// The scene clear's stencil. The scene clear sub_82380F20 (scene, colour, ?, stencil,
// clear, depth in f1) takes one of two paths. Tiled (scene+0x1EAD set): the clear values go to the
// XDK's BeginTiling (sub_82374170), which clears the first tile with them; the later tiles are
// cleared by the resolve that ends each tile, whose stencil is 0. One band: a D3D Clear
// (sub_8236D358: dev, count, rects, flags, colour, Z in f1, stencil in r9) of the whole target.
// The garage thumbnail (the purchase photo, rendered in the scene of the dealership or the main
// menu, row 0) clears with stencil 1, and its drop shadow is drawn only where the stencil is 0 (the
// car's shadow box marks bit 7 where its stencil is 0; the shadow tests for 128). On the Xbox 360
// the shadow, at the bottom of the picture, lies in the third band, stencil 0. With the
// single-sample row the whole picture got stencil 1 and no shadow (frames compared: same draws,
// only the clear differs; skipping the stencil-1 clear offline brings the shadow back). So after a
// one-band scene clear with a stencil other than 0, under FM4ever's row in place of a tiled one, the
// tiles after the first of the game's own row get stencil 0, as its resolves leave them.
//
// The garage thumbnail itself keeps the game's row. The picture is the thumbnail pass
// sub_824CCD28 (CUI4PresentationRenderer vtable 0x8202BD34 slot 17, the only caller of the scene
// clear with stencil 1): it draws in the front end's scene ([[[0x82DC387C] + 0x1EC0] + 0x10]) under
// whatever row that scene has at +7832 - its intermediate target's size from the row, mode 3 of the
// row's EDRAM set-up (sub_82889950), the clear, the draws, the end of tiling and resolve
// (sub_82376AA0). The picture is read back and saved, never upscaled, and the Xbox 360 draws it
// with 4x MSAA in three bands; on FM4ever's row it came out 1x (and jittered, as the upscaler's scene),
// with harder edges. The scene has the EDRAM set-up of every row (sub_8288AC38 builds rows 0-4, six
// modes each, through sub_8288AAF0), so for the length of the pass the scene's row is the one the
// game asked for; afterwards FM4ever's row again, with the last mode re-selected on it, as the pass
// would have left it on FM4ever's row. The pass is then tiled, so the stencil clear above no longer
// applies to it. Checked: with FSR and DLSS the saved picture is byte-identical to FSR off.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "capture/frame_recorder.h"  // FrameRecorder::SetSceneMode: captures record the scene mode
#include "exec/edram.h"  // Edram::SetOversized: the one-pass scene's targets
#include "app/dev_tools.h"
#include "game/loop_rate.h"  // SessionLoading: one pass from a session's load on



#include "game/scene_tiling.h"
#include "gpu/render_rate.h"  // GameHasRaceWorld: one pass for the race and replay scene only
#include "gpu/shadow_capture.h"

REXCVAR_DEFINE_BOOL(fm4_scene_single_sample, false, "FM4",
                    "Test aid: the 3D scene uses the game's own 1280x720 1x no-split "
                    "tiling scenario (the menus') instead of 2x / 4x MSAA in bands")
    .debug_only();
REXCVAR_DEFINE_STRING(fm4_scene_msaa, "default", "FM4",
                      "PC GRAPHICS > AA (MSAA), with UPSCALING OFF. default = the game's MSAA up "
                      "to 1440p internal, none at 4K internal or more; off = none; 2x, 4x = that "
                      "at every internal resolution. From the next race or menu scene")
    .allowed({"default", "off", "2x", "4x"});
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_STRING(fm4_debug_msaa, "auto", "FM4",
                      "Test aid: the game's MSAA with UPSCALING OFF. auto = the rule (MSAA up "
                      "to 1440p internal, the single-sample scene at 4K internal or more); on = "
                      "the game's MSAA at every internal resolution; off = the single-sample "
                      "scene at every one. From the next race or menu scene")
    .allowed({"auto", "on", "off"})
    .debug_only();
#endif

// One pass for the 3D scene: the game's MSAA rows 0 and 1 given one tile with the
// whole 1280x720 rectangle, so the scene is drawn once at full size instead of in
// the Xbox 360's three (two) bands - fewer draws and EDRAM transfers, the picture
// different from the 360's in the last bits of some pixels (the bands' viewports
// round differently). First PC GRAPHICS > FAST SCENE (the Linux build's, the MSAA
// bands cost the render thread ~1.5 ms a frame at 3440x1440); always, the row
// gone. The Xbox 360's bands come back only by a hand-written config line,
// fm4_xbox360_scene_bands = true; FAST SCENE's saved key, fm4_scene_one_pass, is
// no longer read (app\user_settings.cpp kRetiredKeys), as most saved OFFs were
// only the old default. Read at the first scene set-up: from the next start.
REXCVAR_DEFINE_BOOL(fm4_xbox360_scene_bands, false, "FM4",
                    "The 3D scene with the game's MSAA drawn in the Xbox 360's bands, its exact picture, "
                    "instead of in one pass at its full size (a higher frame rate); from the next start");
#define FM4_SCENE_ONE_PASS 1

REXCVAR_DECLARE(int32_t, fm4_renderer_upscaler);  // gpu\shadow_capture.cpp: FSR on

REX_EXTERN(__imp__sub_8288AC98);  // a scene's targets set up (scene, ?, ?, out desc, row, ...)
REX_EXTERN(__imp__sub_82889820);  // a scene's row set (scene, row), every frame
REX_EXTERN(__imp__sub_82380F20);  // the scene clear (scene, colour, ?, stencil, clear, depth f1)
REX_EXTERN(sub_8236D358);         // D3D Clear (dev, count, rects, flags, colour, Z f1, stencil r9)
REX_EXTERN(__imp__sub_824CCD28);  // the thumbnail pass (CUI4PresentationRenderer slot 17)
REX_EXTERN(sub_82889950);         // a scene's EDRAM set-up for its row (scene, mode, clear, ?)

namespace {

constexpr int kRowFourSamples = 0, kRowTwoSamples = 1, kRowSingleSample = 2;
constexpr int kRowGames = -1;  // the row the game asks for
// The first internal resolution without MSAA, in multiples of 1280x720's pixels (9 = 3840x2160:
// the ultrawide sizes below it, 3840x1440 and 5120x1440, keep it).
constexpr uint32_t kMsaaOffArea = 9;

// The tiling scenario table: a row's tile count and tile rectangles (D3DRECT: x1, y1, x2, y2).
// +0x18 holds the tile count again (3, 2, 1, 1, 1 in rows 0-4).
constexpr uint32_t kRowTable = 0x82D88518, kRowSize = 0x4D0, kRowTileCount = 0x10,
                   kRowTileCount2 = 0x18, kRowTileRects = 0x20, kRectSize = 16;
// The scene object: its D3D device, the row in use (+7832), the tiled-clear flag.
constexpr uint32_t kSceneDevice = 0x1E90, kSceneRow = 0x1E98, kSceneTiledClear = 0x1EAD,
                   kSceneMode = 0x1E78;
// The thumbnail pass's scene: [[[0x82DC387C] + 0x1EC0] + 0x10] (sub_824CCD28 at 0x824CCD68).
constexpr uint32_t kFrontEndRoot = 0x82DC387C, kRootView = 0x1EC0, kViewScene = 0x10;
constexpr uint32_t kClearStencil = 0x20;  // D3DCLEAR_STENCIL (the scene clear passes 0x3F)

// Decided when a scene's targets are set up and kept until the next set-up: the targets' size and
// sample count come from the row then, so the rows set every frame must keep matching them.
std::atomic<int> g_row{kRowGames};        // what the scene uses in place of rows 0 and 1
std::atomic<bool> g_scene_set_up{false};  // a scene's targets were set up since the start

// The row each scene asked for before SceneRow (render thread; a few scenes at most).
struct AskedRow {
  uint32_t scene = 0, row = 0;
};
std::mutex g_asked_mutex;
AskedRow g_asked[4];

void NoteAskedRow(uint32_t scene, uint32_t row) {
  std::lock_guard lock(g_asked_mutex);
  AskedRow* slot = &g_asked[0];
  for (AskedRow& a : g_asked) {
    if (a.scene == scene) {
      slot = &a;
      break;
    }
    if (!a.scene) slot = &a;
  }
  *slot = {scene, row};
}

bool AskedRowOf(uint32_t scene, uint32_t* row) {
  std::lock_guard lock(g_asked_mutex);
  for (const AskedRow& a : g_asked) {
    if (a.scene == scene) {
      *row = a.row;
      return true;
    }
  }
  return false;
}

uint32_t Load32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + a, &v, 4);
}

// The row the scene uses instead of `row`; each mapping logged once.
uint32_t SceneRow(uint32_t row, const char* where) {
  const int forced = g_row.load(std::memory_order_relaxed);
  const uint32_t used = forced != kRowGames && (row == 0 || row == 1) ? uint32_t(forced) : row;
  static std::atomic<uint64_t> seen{0};  // bit row * 8 + used
  const uint64_t bit = row < 8 && used < 8 ? 1ull << (row * 8 + used) : 0;
  if (bit && !(seen.fetch_or(bit, std::memory_order_relaxed) & bit)) {
    REXLOG_INFO("[tiling] {}: tiling scenario {}{}", where, row,
                used != row ? fmt::format(" -> {}", used) : std::string());
  }
  return used;
}

// UPSCALING OFF: the row AA (MSAA) gives at the internal resolution in effect, or the one
// fm4_debug_msaa forces. With `log`, a change is logged.
int MsaaRow(bool log) {
  const uint32_t area = fm4::gpu::InternalResolutionArea();
  const std::string& msaa = REXCVAR_GET(fm4_scene_msaa);
  int row = msaa == "off"  ? kRowSingleSample
            : msaa == "2x" ? kRowTwoSamples
            : msaa == "4x" ? kRowFourSamples
            : area >= kMsaaOffArea ? kRowSingleSample
                                   : kRowGames;
  const char* why = msaa == "default" ? "internal resolution" : "AA (MSAA)";
#if FM4EVER_DEV_TOOLS
  if (const std::string& mode = REXCVAR_GET(fm4_debug_msaa); mode == "on" || mode == "off") {
    row = mode == "off" ? kRowSingleSample : kRowGames;
    why = "fm4_debug_msaa";
  }
#endif
  static std::atomic<int> logged{-2};
  if (log && logged.exchange(row, std::memory_order_relaxed) != row) {
    REXLOG_INFO("[tiling] scene MSAA {} ({}, {} times 1280x720's pixels): from this scene on",
                row == kRowSingleSample ? "off"
                : row == kRowTwoSamples ? "2x"
                : row == kRowFourSamples ? "4x"
                                         : "on",
                why, area);
  }
  return row;
}

// The row a scene set up now uses in place of rows 0 and 1.
int RowNow(bool log) {
  if (REXCVAR_GET(fm4_scene_single_sample) || REXCVAR_GET(fm4_renderer_upscaler) != 0) {
    return kRowSingleSample;
  }



  return MsaaRow(log);
}

}  // namespace

bool fm4::game::SceneSingleSample() {
  const int row = g_scene_set_up.load(std::memory_order_relaxed)
                      ? g_row.load(std::memory_order_relaxed)
                      : RowNow(false);
  return row == kRowSingleSample;
}

uint32_t fm4::game::SceneSampleCounts() {
  switch (RowNow(false)) {
    case kRowSingleSample:
      return 0b001;
    case kRowTwoSamples:
      return 0b011;
    case kRowFourSamples:
      return 0b101;
    default:
      return 0b111;
  }
}

#if FM4_SCENE_ONE_PASS
FM4_DEV_CVAR_BOOL(fm4_debug_one_pass_race_only, false, "FM4",
                  "Test aid: the one-pass scene for race and replay sessions only, the "
                  "menus' 3D scenes (showroom, paint, livery editor) in the Xbox 360's bands, "
                  "as earlier; from the next start");

// Rows 0 and 1 as one tile (unless fm4_xbox360_scene_bands) for every scene: the front end's MSAA scenes (the
// career menu's and showroom's car, the paint shop, the livery editor; row 0, 4x in three bands on
// the Xbox 360) as well as the race and replay session.
// One scene object draws the front end, the loading pages and the race (40054B3C in the Deck's
// runs, logged by its set-up; the front end's scene pointer [[[0x82DC387C]+0x1EC0]+0x10] is the
// same object). With the table one tile from the first set-up on, nothing switches between bands
// and one tile but the thumbnail pass below: the session's pre-recorded command buffers bake the
// row's first tile as their scissor, so a switch at a session's load (the scope
// earlier) had to come no later than the load - a live race's cockpit, recorded while the
// load still had the bands, kept a 1280x512 scissor (row 1's first band) and lost its top rows in
// one pass (20e). fm4_debug_one_pass_race_only brings that
// scope back: from its load's start (fm4::game::SessionLoading, the game loop's test of the
// session's loaded flag) and while its race world exists (from its first update, sub_826E2B20 /
// sub_826E3498, to its destructor sub_826E39A0; fm4::gpu::GameHasRaceWorld). The loading pages'
// grey in one pass was the renderer's, fixed in exec\edram.cpp. The menus' objects draw pass 5 in
// one tile, as on the single-sample row (an upscaler, AA OFF, 4K) where the front end is one tile
// too; a change of their sample count redoes their render-target fix-ups (sub_82311888's hook
// below). The thumbnail pass (the garage's purchase photo) keeps the bands. The rows are
// one table for every scene: the state is written where a scene's targets are set up (this hook -
// one tile, before the scene load builds every row's EDRAM set-ups: sub_8288BD80 -> sub_8288AC38 at
// 0x82879074, after sub_8288AC98 at 0x82878D78 in sub_82878C60; drawn with the bands on those
// set-ups the menus are right - the Deck's run d1) and where a scene sets its row before drawing,
// every frame (sub_82889820, from CRenderThread slot 8 and sub_822D7BE8). The rows' other
// rectangles stay in the table either way: the scene clear's stencil fix below uses them. Render
// thread.
static bool g_one_pass = false;
static uint32_t g_one_pass_tiles[2] = {};       // rows 0 and 1's own tile counts
static uint32_t g_one_pass_rect0[2][4] = {};    // and first rectangles
static int g_rows_state = 0;                    // what the table holds: 0 the game's, 1 one tile

static void ApplyRows(uint8_t* base, bool one_tile) {
  if (!g_one_pass || int(one_tile) == g_rows_state) return;
  g_rows_state = int(one_tile);
  for (uint32_t row = 0; row < 2; ++row) {
    const uint32_t a = kRowTable + row * kRowSize;
    const uint32_t tiles = one_tile ? 1 : g_one_pass_tiles[row];
    Store32(base, a + kRowTileCount, tiles);
    Store32(base, a + kRowTileCount2, tiles);
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t whole = i == 2 ? Load32(base, a + 4) : i == 3 ? Load32(base, a + 8) : 0;
      Store32(base, a + kRowTileRects + i * 4, one_tile ? whole : g_one_pass_rect0[row][i]);
    }
  }
}

// Whether `scene` draws in one pass now: every scene, or with fm4_debug_one_pass_race_only a race
// session's, loading or loaded (above). The test aid is read once, with the rest at the first set-up.
static bool g_one_pass_race_only = false;
static bool OnePassScene(uint8_t* /*base*/, uint32_t scene) {
  if (!g_one_pass || !scene) return false;
  return !g_one_pass_race_only || fm4::gpu::GameHasRaceWorld() || fm4::game::SessionLoading();
}

static void SetUpOnePass(uint8_t* base) {
  static bool done = false;
  if (done) return;
  done = true;
  if (REXCVAR_GET(fm4_xbox360_scene_bands)) {
    REXLOG_INFO("[tiling] the 3D scene in the Xbox 360's bands (fm4_xbox360_scene_bands): tiling scenarios 0 "
                "and 1 in {} and {} bands",
                Load32(base, kRowTable + kRowTileCount), Load32(base, kRowTable + kRowSize + kRowTileCount));
    renderer::capture::FrameRecorder::SetSceneMode(renderer::ir::SceneMode::kBands);  // F10 captures say so
    return;
  }
  for (uint32_t row = 0; row < 2; ++row) {
    const uint32_t a = kRowTable + row * kRowSize;
    g_one_pass_tiles[row] = Load32(base, a + kRowTileCount);
    for (uint32_t i = 0; i < 4; ++i) g_one_pass_rect0[row][i] = Load32(base, a + kRowTileRects + i * 4);
  }
  g_one_pass = true;
  g_one_pass_race_only = REXCVAR_GET(fm4_debug_one_pass_race_only);
  renderer::exec::Edram::SetOversized(true);  // its targets are taller than the EDRAM
  renderer::capture::FrameRecorder::SetSceneMode(renderer::ir::SceneMode::kOnePass);  // F10 captures say so
  REXLOG_INFO("[tiling] the 3D scene in one pass: tiling scenarios 0 and 1 "
              "as one {}x{} tile {} ({} and {} bands on the Xbox 360){}",
              Load32(base, kRowTable + 4), Load32(base, kRowTable + 8),
              g_one_pass_race_only ? "in race and replay sessions" : "in every scene, the menus' too",
              g_one_pass_tiles[0], g_one_pass_tiles[1],
              g_one_pass_race_only ? "; every other scene keeps the bands (fm4_debug_one_pass_race_only)" : "");
}

// Each scene's set-up logged once.
static void LogOnePassSetUp(uint32_t scene, uint32_t row) {
  static uint32_t seen[8] = {};
  for (uint32_t& s : seen) {
    if (s == scene) return;
    if (!s) {
      s = scene;
      REXLOG_INFO("[tiling] scene {:08X} set up (tiling scenario {})", scene, row);
      return;
    }
  }
}

// The frame's choice (OnePassScene), its first changes logged.
static bool FrameOnePass(uint8_t* base, uint32_t scene, uint32_t row) {
  static int last = -1, changes = 0;
  const bool now = OnePassScene(base, scene);
  if (int(now) != last && changes < 24) {
    ++changes;
    last = int(now);
    REXLOG_INFO("[tiling] scene {:08X} (tiling scenario {}, world mode {}): {}", scene, row,
                fm4::gpu::GameWorldMode(),
                now ? (g_one_pass_race_only ? "one pass (a race session)" : "one pass")
                    : "the Xbox 360's bands (no race session)");
  }
  return now;
}
#endif

REX_HOOK_RAW(sub_8288AC98) {
#if FM4_SCENE_ONE_PASS
  SetUpOnePass(base);
  if (g_one_pass) {
    LogOnePassSetUp(ctx.r3.u32, ctx.r7.u32);
    ApplyRows(base, true);  // the set-ups for one tile (above)
  }
#endif



  g_row.store(RowNow(true), std::memory_order_relaxed);
  g_scene_set_up.store(true, std::memory_order_relaxed);
  NoteAskedRow(ctx.r3.u32, ctx.r7.u32);
  ctx.r7.u64 = SceneRow(ctx.r7.u32, "scene targets");
  __imp__sub_8288AC98(ctx, base);
}

// Under one pass the views' objects draw pass 5 (-19): sub_823147E8 and
// sub_822F8C70 pick the objects' pass from the row's tile count (one tile pass 5, two pass 3, three pass 4), and the
// draw blocks of passes 3 and 4 in the track files carry the 360's band scissors and window offsets (SET_CONSTANT2 to
// 0x2080, one set per band, predicated per tile): drawn in one tile, only their first band's rows are drawn. Pass 5,
// the one-band pass, is the only one a one-tile scene can draw.
//
// Each render model keeps one command buffer per pass slot (model + 68, 128 bytes a slot, slot pass * 3 + n), and each
// instance remembers per slot which of the game's fix-ups it has applied to it: bit 1 << slot at instance + 144 (all
// done: the buffer is run as it is), + 148 (the render-target group, sub_823904E0: the device's current colour and
// depth surfaces - their sample count among them - the viewport and a rectangle), + 152 and + 156 (the others). The
// render-target group runs once and is never redone (sub_82311888, the per-pass draw: r4 pass, r6 slot, r7 -> + 16 the
// instance). With the bands the pre-race (row 0, 4x) draws pass 4 and the race (row 1, 2x) pass 3: other slots. In one
// pass both draw pass 5, so a race's pre-race cameras fixed the buffers up at 4x and the race ran them over its 2x scene
// - most of a track in 8-row strips, every track with pre-race cameras. So when the scene's sample count changes under
// one pass, each instance's pass-5 bits in + 144 and + 148 are cleared before its next draw: the game redoes its own
// render-target fix-up, inside its Begin / EndReconstruction (sub_826E71E8, which waits for the buffer's fence). The
// Xbox 360's 4x pre-race and 2x race both stand.
//
// fm4_debug_one_pass_race_2x (test aid, the earlier fix): a race session draws its row 0 as row 1 instead (2x
// throughout; the replays of the menu keep 4x).
#if FM4_SCENE_ONE_PASS
FM4_DEV_CVAR_BOOL(fm4_debug_one_pass_race_2x, false, "FM4",
                  "Test aid: in one pass a race session draws its pre-race cameras at 2x like the race "
                  "(the earlier fix) instead of redoing the objects' render-target fix-ups at the change");

REX_EXTERN(__imp__sub_82311888);  // the per-pass draw of an instance (view, pass, ?, slot, inst, ...)

constexpr uint32_t kInstanceDoneBits = 144, kInstanceTargetBits = 148, kInstancePtr = 16;
constexpr uint32_t kPass5Slots = 0x7u << 15;  // slots 15-17: pass 5

// The sample count the objects' pass-5 draws are made in (the row of the scene the per-pass draw reads, as
// sub_823147E8 reads it: [[[0x82DC387C] + 0x1EC0] + 0x10] + 0x1E98; the table's MSAA field). Taken at the draws, not
// where rows are set: the game sets rows more than once a frame (seen: rows 2 and 1 in turn around a session's
// hand-over), and only a change seen by the objects' draws needs their fix-ups redone. Render thread (the mutex for
// any other).
static std::mutex g_instance_mutex;
static uint32_t g_draw_samples = UINT32_MAX;
static uint32_t g_samples_generation = 0;  // raised at each change of g_draw_samples under one pass
static std::unordered_map<uint32_t, uint32_t> g_instance_generation;  // instance -> the generation it was redone for
static uint32_t g_instances_redone = 0, g_generations_logged = 0;

static bool GuestPointer(uint32_t a) { return a >= 0x00100000u && a < 0xE0000000u && !(a & 3); }

// The scene's sample count now, or UINT32_MAX if it cannot be read.
static uint32_t DrawSamples(const uint8_t* base) {
  const uint32_t device = Load32(base, kFrontEndRoot);
  if (!GuestPointer(device)) return UINT32_MAX;
  const uint32_t view = Load32(base, device + kRootView);
  if (!GuestPointer(view)) return UINT32_MAX;
  const uint32_t scene = Load32(base, view + kViewScene);
  if (!GuestPointer(scene)) return UINT32_MAX;
  const uint32_t row = Load32(base, scene + kSceneRow);
  return row < 5 ? Load32(base, kRowTable + row * kRowSize + 12) : UINT32_MAX;
}

REX_HOOK_RAW(sub_82311888) {
  const uint32_t pass = ctx.r4.u32;
  if (g_one_pass && pass == 5 && ctx.r7.u32) {
    const uint32_t samples = DrawSamples(base);
    const uint32_t instance = Load32(base, ctx.r7.u32 + kInstancePtr);
    std::lock_guard lock(g_instance_mutex);
    if (samples != UINT32_MAX && samples != g_draw_samples) {
      const uint32_t before = g_draw_samples;
      g_draw_samples = samples;
      if (before != UINT32_MAX) {
        ++g_samples_generation;
        g_instance_generation.clear();
        if (g_generations_logged < 16 || g_samples_generation % 100 == 0) {
          ++g_generations_logged;
          REXLOG_INFO("[tiling] one pass: the objects' draws now at MSAA field {} (was {}): their pass-5 "
                      "render-target fix-ups are redone (generation {}; {} instances redone in the last)",
                      samples, before, g_samples_generation, g_instances_redone);
        }
        g_instances_redone = 0;
      }
    }
    if (g_samples_generation && GuestPointer(instance)) {
      uint32_t& seen = g_instance_generation[instance];
      if (seen != g_samples_generation) {
        seen = g_samples_generation;
        for (const uint32_t at : {kInstanceDoneBits, kInstanceTargetBits}) {
          Store32(base, instance + at, Load32(base, instance + at) & ~kPass5Slots);
        }
        ++g_instances_redone;
      }
    }
  }
  __imp__sub_82311888(ctx, base);
}
static int g_session_kind = 0;  // 0 no race world yet, 1 a race session, 2 a replay session

// fm4_debug_one_pass_race_2x: the row a race session draws in place of `row`.
static uint32_t OnePassSessionRow(uint32_t row) {
  const int mode = fm4::gpu::GameWorldMode();
  if (mode < 0) {
    g_session_kind = 0;  // no world (the menus, a session's load): the session's kind is taken at its first mode
    return row;
  }
  if (g_session_kind == 0) {
    g_session_kind = mode == 4 || fm4::gpu::GameIsReplay() ? 2 : 1;
    static int logged = 0;
    if (logged < 8) {
      ++logged;
      REXLOG_INFO("[tiling] one pass: a {} session (world mode {}){}", g_session_kind == 1 ? "race" : "replay", mode,
                  g_session_kind == 1 && g_row.load(std::memory_order_relaxed) == kRowGames
                      ? ": tiling scenario 0 drawn as 1 (2x) for the whole session (fm4_debug_one_pass_race_2x)"
                      : "");
    }
  }
  return g_session_kind == 1 && row == 0 && g_row.load(std::memory_order_relaxed) == kRowGames ? 1 : row;
}
#endif

REX_HOOK_RAW(sub_82889820) {
#if FM4_SCENE_ONE_PASS
  if (g_one_pass) {
    ApplyRows(base, FrameOnePass(base, ctx.r3.u32, ctx.r4.u32));
  }
#endif
  NoteAskedRow(ctx.r3.u32, ctx.r4.u32);
  ctx.r4.u64 = SceneRow(ctx.r4.u32, "scene");
#if FM4_SCENE_ONE_PASS
  if (g_one_pass) {
    if (REXCVAR_GET(fm4_debug_one_pass_race_2x)) {
      const uint32_t row = OnePassSessionRow(ctx.r4.u32);  // every frame: it also notes a session's end
      if (g_rows_state == 1) ctx.r4.u64 = row;
    }
  }
#endif
  __imp__sub_82889820(ctx, base);
}// The scene clear, then (one band in place of the game's tiled row, a stencil other than 0) the
// stencil of the game's tiles after the first cleared to 0, as on the Xbox 360.
REX_HOOK_RAW(sub_82380F20) {
  const uint32_t scene = ctx.r3.u32;
  const uint32_t stencil = ctx.r6.u32 & 0xFF;
  const bool clear = (ctx.r7.u32 & 0xFF) != 0;
  const bool tiled = base[scene + kSceneTiledClear] != 0;
  PPCContext call = ctx;  // the caller's registers: r1, r13 and the stack below r1 for the Clear
  __imp__sub_82380F20(ctx, base);
  uint32_t asked = 0;
  if (!clear || !stencil || tiled || !AskedRowOf(scene, &asked)) return;
  const uint32_t used = Load32(base, scene + kSceneRow);
  if (asked >= 8) return;
  const uint32_t row = kRowTable + asked * kRowSize;
  uint32_t tiles = Load32(base, row + kRowTileCount);
#if FM4_SCENE_ONE_PASS
  // Rows 0 and 1 made one tile (PatchOnePass): their own tiles after the first, still in the table.
  if (g_rows_state == 1 && used == asked && asked < 2) tiles = g_one_pass_tiles[asked];
  else if (used == asked) return;
#else
  if (used == asked) return;
#endif
  if (tiles < 2 || tiles > 8) return;
  static std::atomic<uint64_t> logged{0};  // bit asked * 8 + used
  const uint64_t bit = 1ull << (asked * 8 + (used & 7));
  if (!(logged.fetch_or(bit, std::memory_order_relaxed) & bit)) {
    REXLOG_INFO("[tiling] scene clear with stencil {} in one band (scenario {} for {}): tiles 2-{} "
                "of scenario {} get stencil 0, as its tiled clear leaves them",
                stencil, used, asked, tiles, asked);
  }
  call.r3.u64 = Load32(base, scene + kSceneDevice);
  call.r4.u64 = tiles - 1;
  call.r5.u64 = row + kRowTileRects + kRectSize;
  call.r6.u64 = kClearStencil;
  call.r7.u64 = 0;
  call.f1.f64 = 0.0;
  call.r8.u64 = 0;  // Z's register slot
  call.r9.u64 = 0;  // stencil
  call.r10.u64 = 0;
  sub_8236D358(call, base);
}

// The thumbnail pass on the row its scene asked for (4x in bands on the Xbox 360), then FM4ever's row
// back with the last mode re-selected on it.
REX_HOOK_RAW(sub_824CCD28) {
#if FM4_SCENE_ONE_PASS
  // The thumbnail pass keeps the Xbox 360's rows (above): for the pass, then as it was.
  struct Rows {
    uint8_t* base;
    int before;
    ~Rows() { ApplyRows(base, before == 1); }
  } rows{base, g_rows_state};
  ApplyRows(base, false);
#endif
  uint32_t scene = 0, asked = 0, used = 0;
  if (g_row.load(std::memory_order_relaxed) != kRowGames) {
    const uint32_t root = Load32(base, kFrontEndRoot);
    const uint32_t view = root ? Load32(base, root + kRootView) : 0;
    scene = view ? Load32(base, view + kViewScene) : 0;
  }
  if (!scene || !AskedRowOf(scene, &asked) || asked >= 8 ||
      (used = Load32(base, scene + kSceneRow)) == asked) {
    __imp__sub_824CCD28(ctx, base);
    return;
  }
  static std::atomic<uint64_t> logged{0};  // bit asked * 8 + used
  const uint64_t bit = 1ull << (asked * 8 + (used & 7));
  if (!(logged.fetch_or(bit, std::memory_order_relaxed) & bit)) {
    REXLOG_INFO("[tiling] thumbnail pass: tiling scenario {}, the game's own, "
                "instead of {}",
                asked, used);
  }
  Store32(base, scene + kSceneRow, asked);
  __imp__sub_824CCD28(ctx, base);
  Store32(base, scene + kSceneRow, used);
  PPCContext call = ctx;
  call.r3.u64 = scene;
  call.r4.u64 = Load32(base, scene + kSceneMode);
  call.r5.u64 = 0;  // no clear
  call.r6.u64 = 0;
  sub_82889950(call, base);
}
