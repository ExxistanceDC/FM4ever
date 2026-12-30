// Original FM4 bug: a factory colour picked in the paint shop keeps the stripes the car
// had (the colour it was bought in) - fixed by Turn 10 only in Forza Motorsport 7.
//
// A livery keeps its factory colour's index (its Combo_Colors Sequence) twice: in its colour record
// at +0x5C (index byte +0x70) and in the embedded one at +0x98 (index byte +0xAC, the one saved
// with the livery). Everything stripe-related is looked up by that index when the car model is set
// up:
//   - the body texture (Combo_Colors.BaseTexture, e.g. nodamageRedStripe / nodamagenostripe),
//   - the stripe exception colour (Combo_Colors_Exceptions.HasStripe / ColorStripe, sub_8240A268),
//   - the stripe tint (StripeColors, via sub_8283C8C8 in car setup and in the paint screen).
// The paint shop's colour screen (CLiveryColorSelect) never touches it:
//   - highlighting a colour previews it: sub_82530900(screen, item) hands the item's CLiveryColor
//     (+4) to sub_823FB798, which paints the edited livery's body;
//   - A accepts it: sub_82526FE8(screen, item) -> sub_8241DB90;
//   - B without accepting restores the colour: sub_823FBDD8(paint context), from sub_8252D480.
// The item's Sequence (+8; only manufacturer-colour items have one) is ignored, so the stripes stay
// those of the colour the car was bought in.
//
// The fix keeps the index with the colour on the screen: a highlighted or accepted factory colour
// sets it to that colour's Sequence, any other colour (custom, special, previous) to the index the
// livery had when the screen opened, and B restores that. The livery is the paint shop's working
// copy: leaving the paint shop without saving drops the change as it drops the colour.
//
// The preview shows the stripes live. The stripe tint is drawn into the livery's texture (the
// livery render's g_CarStripeColor), which the paint shop draws once when it loads the livery; a
// highlighted colour only repaints the body (the car's paint material), so the fix sets the tint of
// the colour now on the screen and has the livery drawn again, as loading a livery does
// (sub_82850AF0). A colour whose Combo_Colors row names another body texture (no stripes, other
// stripes, other decals) gets it at once too: its body textures are loaded into the livery's
// texture set as loading the livery does (sub_828502E0) and requested from the streamer, and the
// showroom car applies the livery again once they are in memory so its materials take them, then the livery is drawn again on the new
// texture.
//
// In the paint shop the texture set does not hold the body texture, though: it holds the livery's own
// render target ("LivPristine0"), the body texture with the stripe tint and the vinyls drawn over it.
// Loading a color's sheet into that set put the plain sheet on the car, and from then on every color
// showed the stripes as they are painted on the sheet, whatever tint was drawn into the target nobody
// showed any more (seen on a car with eight colors on one sheet and one on another; red
// stripes on all of them once the odd one was involved). There the sheet goes to the livery's renderer
// as its source instead (LoadSource, HandOver, sub_82850068), and the car keeps the render target.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32) && FM4EVER_DEV_TOOLS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"

REX_EXTERN(__imp__sub_82530900);
REX_EXTERN(__imp__sub_82526FE8);
REX_EXTERN(__imp__sub_823FBDD8);
REX_EXTERN(__imp__sub_824DB470);
REX_EXTERN(__imp__sub_82850068);

namespace {

constexpr uint32_t kManufacturerColorsSource = 0x82030A4C;  // CLiveryManufacturerColorsDataSource
constexpr uint32_t kColorDataItem = 0x820373D8;             // CLiveryColorDataItem
// CLiveryColorSelect: current tab, its data sources by tab, the paint context.
constexpr uint32_t kScreenTab = 0x164, kScreenSources = 0x17C, kScreenContext = 0x194;
constexpr uint32_t kItemSequence = 8;  // CLiveryColorDataItem: Combo_Colors.Sequence
// Paint context: the edited livery's reference at +0x70, whose pointer is at +0x1C.
constexpr uint32_t kContextLiveryRef = 0x70, kContextLivery = kContextLiveryRef + 0x1C;
// The livery's two colour records: car id (+0x10) and index byte (+0x14).
constexpr uint32_t kRecords[] = {0x5C, 0x98};
constexpr uint32_t kRecordCar = 0x10, kRecordIndex = 0x14;

// The livery's loaded state in CLiverySetup (what sub_823BA850 finds for a livery reference) is
// the livery's record at +0x98 (car id +0x10, index +0x14). Its +4 is the livery's render data:
// the stripe tint at +0xD0 (RGBA, handed to the livery render's shader as g_CarStripeColor by
// sub_828463E0) and the bytes asking for a full draw (+0x54, +0x56..+0x5B, +0x5E; sub_82850AF0
// and sub_8284FB68 set them all).
//   - CLiverySetup (sub_823A04A0) slot 3 (sub_82415D80) sets the tint from StripeColors(car,
//     index): (RGB / 255, 1), or 0 without a row, which keeps the stripe colour painted into the
//     body texture. It takes the render data as a reference (sub_82479318 makes one; the callee
//     releases it), under the livery lock ([0x82DC381C], sub_8283B5D8 / sub_8283B640 with owner 1,
//     as the paint screen edits).
//   - CLiverySetup slot 21 is the CDeferredLiveryRenderManager, whose slot 9 (sub_82448318:
//     reference, force) queues the livery's draw on the render thread. Force wakes the livery's
//     renderer (sub_82850068 sets its +0x16), which goes idle once the paint shop has drawn the
//     livery; sub_82850AF0 asks without it, while the livery is still loading.
constexpr uint32_t kRecordJob = 0x98;  // the livery's loaded state
constexpr uint32_t kJobRender = 4, kJobCar = 0x10, kJobIndex = 0x14;
constexpr uint32_t kRenderDrawAll = 0x54, kRenderDrawParts = 0x56, kRenderDrawn = 0x5E;
constexpr uint32_t kLiverySetup = 0x823A04A0, kSetupStripeTint = 0xC, kSetupRenderManager = 0x54;
constexpr uint32_t kRenderManagerDraw = 0x24, kMakeReference = 0x82479318;
constexpr uint32_t kLiveryLockGlobal = 0x82DC381C, kLock = 0x8283B5D8, kUnlock = 0x8283B640;

// The body textures. A colour's Combo_Colors.BaseTexture (and DamageTexture) are loaded into the
// job's texture set at +0x170 by CLiverySetup slot 10 (sub_82416158: setup, car, index, set, mode,
// sync), which the livery's load step sub_828502E0 calls with the mode sub_8283B860([job+0x200])
// gives and sync 1. The set holds four texture handles at +4 + 0x20 i, the ones whose byte +i is
// set being loaded; a handle's resource is at +0x1C (its texture at +0xD0), and loading into a
// handle that has one is how the game works (slot 11 resets a set to nul_car_00's textures the same
// way). The car's materials take the textures when the livery is applied, and the livery render
// takes its stripe mask from the body texture (g_TextureSrc5).
constexpr uint32_t kJobTextureSet = 0x170, kJobPresentation = 0x200, kTextureMode = 0x8283B860;
constexpr uint32_t kSetupLoadTextures = 0x28;

// The game database: [0x82DC3830] -> sub_82377E28 -> [result] is the connection the stripe lookup
// uses (sub_82415D80); its vtable +0x18 prepares and runs a statement (r3 = out, r5 = text), the
// statement's +0x48 (r4-r6 = 0) is the first column of the first row as an integer and +0x8
// releases it (as garage.cpp uses the profile database).
constexpr uint32_t kGameDatabase = 0x82DC3830, kDatabaseConnection = 0x82377E28;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// Guest calls from a hook with their own registers; scratch lives on the guest stack below the
// hooked call's frame.
class Guest {
 public:
  Guest(const PPCContext& parent, uint8_t* base) : base_(base) {
    ctx_.r13 = parent.r13;
    ctx_.fpscr = parent.fpscr;
    scratch_ = (parent.r1.u32 - 0x200) & ~0xFu;
    stack_ = scratch_ - kScratchBytes - 0x100;
  }
  uint32_t Alloc(uint32_t bytes) {
    scratch_ = (scratch_ - bytes) & ~0xFu;
    std::memset(base_ + scratch_, 0, bytes);
    return scratch_;
  }
  uint32_t Call(uint32_t fn, std::initializer_list<uint32_t> args) {
    PPCRegister* regs[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6, &ctx_.r7, &ctx_.r8};
    size_t i = 0;
    for (uint32_t a : args) regs[i++]->u64 = a;
    ctx_.r1.u32 = stack_;
    fm4::guest::ThreadRegisters keep(ctx_);  // the hook's own registers left as they were
    rex::runtime::ResolveIndirectFunction(fn)(ctx_, base_);
    return ctx_.r3.u32;
  }
  uint32_t CallVirtual(uint32_t object, uint32_t offset, std::initializer_list<uint32_t> args) {
    return Call(Load32(base_, Load32(base_, object) + offset), args);
  }
  // A NUL-terminated copy of `text` in the scratch.
  uint32_t Text(const char* text) {
    const uint32_t n = uint32_t(std::strlen(text)) + 1;
    const uint32_t at = Alloc(n);
    std::memcpy(base_ + at, text, n);
    return at;
  }

 private:
  static constexpr uint32_t kScratchBytes = 0x300;
  PPCContext ctx_{};
  uint8_t* base_;
  uint32_t scratch_ = 0, stack_ = 0;
};

// The first column of the first row of `sql` on the game database, as an integer.
uint32_t QueryInt(Guest& g, uint8_t* base, const char* sql) {
  const uint32_t holder = g.Call(kDatabaseConnection, {Load32(base, kGameDatabase)});
  const uint32_t connection = holder ? Load32(base, holder) : 0;
  if (!connection) return 0;
  const uint32_t out = g.Alloc(8);
  g.CallVirtual(connection, 0x18, {out, connection, g.Text(sql)});
  const uint32_t statement = Load32(base, out);
  if (!statement) return 0;
  const uint32_t value = g.CallVirtual(statement, 0x48, {statement, 0, 0, 0});
  g.CallVirtual(statement, 0x8, {statement});
  return value;
}

// True when factory colours `a` and `b` of `car` use the same body texture.
bool SameBodyTexture(Guest& g, uint8_t* base, uint32_t car, uint32_t a, uint32_t b) {
  char sql[256];
  std::snprintf(sql, sizeof(sql),
                "SELECT COUNT(*) FROM Combo_Colors a, Combo_Colors b WHERE a.Ordinal=%u AND "
                "a.Sequence=%u AND b.Ordinal=%u AND b.Sequence=%u AND a.BaseTexture=b.BaseTexture "
                "COLLATE NOCASE",
                car, a, car, b);
  return QueryInt(g, base, sql) != 0;
}

// Newly loaded body textures, for the showroom car's update (another thread) to take: it applies
// the livery again, then the livery's texture is drawn again on them.
//
// The swap ran one colour behind (a plain colour highlighted after a
// striped one drew striped, and the reverse), then not at all. The car
// applied the livery again before the new texture was loaded and kept
// the one it had (see LoadBodyTextures: the textures are now requested
// from the streamer). The car waits until they are in memory (at most
// kSwapWait updates), applies the livery, and applies it a second time
// kSettle updates later when it had to apply it before they came in.
struct Reload {
  uint32_t livery = 0, job = 0, serial = 0, set = 0;
  uint8_t index = 0, loaded[4] = {};
  bool source = false;  // a sheet for the livery's renderer (LoadSource), not the car's own set
  uint32_t render = 0, sheet = 0;  // with it: the job's render data and the sheet's resource (SourceStands)
  uint32_t res_before[4] = {}, tex_before[4] = {};
  bool resident = false;  // every loaded texture in memory when the car applied the livery
  bool predrawn = false;  // the job's copies refreshed and the livery drawn from them
  bool reapplying = false, second = false;
  int frames = 0, wait = 0, waited = 0;
};
constexpr int kSwapWait = 300, kSettle = 10, kPredraw = 4;  // showroom car updates
constexpr uint32_t kSetHandles = 4, kHandleStride = 0x20, kHandleResource = 0x1C, kResourceTexture = 0xD0;
// A texture resource (vtable 0x8200384C, built by sub_82867618): its streaming state at +0x24 / +0x28
// (4 / 4 when in memory) and its D3D texture header at +0xD0, whose first word (Common: 3, a texture)
// is set once the texture is loaded.
constexpr uint32_t kResourceStreamed = 0x24, kResourceState = 0x28, kResourceLoaded = 4;
// The resource streamer [0x82DC3888]. sub_82A7EA58(streamer, resource, priority) requests a
// resource that is not in memory (sub_82A7E820): a priority from 0x60000 up queues it on the
// streamer's fast list (+0x220) and wakes its thread (event +0x54). 0x7FFFFFFF instead reads it in on
// the calling thread before returning (sub_822C6748); used from the paint shop's hooks that crashed the
// game (see LoadBodyTextures), so it is not used here. Its +0x560 counts the holds that
// pause its background loading (sub_82A78F50 / sub_82A78F80).
constexpr uint32_t kStreamer = 0x82DC3888, kStreamerRequest = 0x82A7EA58, kRequestSoon = 0x7FFFFFFE;
constexpr uint32_t kStreamerPaused = 0x560;
std::atomic<uint32_t> g_pause_lr{0};  // the caller of the last first hold (development builds)

// The resource and texture of the set's handle `i` now.
void HandleState(const uint8_t* base, uint32_t set, int i, uint32_t& res, uint32_t& tex) {
  res = Load32(base, set + kSetHandles + kHandleStride * i + kHandleResource);
  tex = res ? Load32(base, res + kResourceTexture) : 0;
}

// True when every loaded handle of the set holds its new resource and that resource is in memory: its
// header word at +0xD0 set (3) and its streaming state +0x24 at 4 (or 6), which comes a frame after the
// header (fm4_debug_paint_swap_test: state 0, then header 3 with state 3, then state 4). A frame of
// the paint shop (F10 18010, the C8 on a plain colour drawn striped) drew the striped sheet: the
// livery was applied again while the new resource was still 0, and the car kept the texture it had.
bool Swapped(const uint8_t* base, const struct Reload& r) {
  bool any = false;
  for (int i = 0; i < 4; ++i) {
    if (!r.loaded[i]) continue;
    uint32_t res, tex;
    HandleState(base, r.set, i, res, tex);
    const uint32_t streamed = res ? Load32(base, res + kResourceStreamed) : 0;
    if (!res || tex == 0 || (streamed != 4 && streamed != 6)) return false;
    any = true;
  }
  return any;
}
// The job's copies of its texture set's handle 0 (each a handle, its resource at +0x1C; a copied set
// holds its flags at +0 and handle 0 at +4): the set itself (+0x170), the copies sub_82848730 and
// sub_82842CF8 take of it (+0xE8, +0x60, the livery render texture or body texture +0x40) and the
// snapshots sub_82848730 takes of those (+0x20C <- +0x40, +0x22C <- +0x60, +0x2B4 <- +0xE8,
// +0x33C <- +0x170). Logged to see which one the car and the livery render are behind on.
// Each as resource:texture base address (the D3D header's fetch constant dword 1 at resource +0xEC + 4,
// as an F10 capture shows the address a draw samples).
std::string JobCopies(const uint8_t* base, uint32_t job) {
  auto res = [&](uint32_t handle) {
    const uint32_t r = Load32(base, job + handle + kHandleResource);
    return fmt::format("{:08X}:{:08X}", r, r ? Load32(base, r + kResourceTexture + 0x20) & 0x1FFFF000 : 0);
  };
  return fmt::format("set {} e8 {} 60 {} 40 {} | 33c {} 2b4 {} 22c {} 20c {} | presentation {} state {:X}",
                     res(0x174), res(0xEC), res(0x64), res(0x40), res(0x340), res(0x2B8), res(0x230), res(0x20C),
                     Load32(base, job + kJobPresentation), Load32(base, job + 0x1FC));
}

// A resource handle's resource:texture address.
std::string HandleText(const uint8_t* base, uint32_t handle) {
  const uint32_t r = Load32(base, handle + kHandleResource);
  return fmt::format("{:08X}:{:08X}", r, r ? Load32(base, r + kResourceTexture + 0x20) & 0x1FFFF000 : 0);
}

// The showroom car's model and what its materials hold. The car's presentation is [car+0x10]
// (CCarPresentationDeferred, vtable 0x820074C4, forwards to the presentation at +4; vtable
// 0x82007B6C), whose slot +0xE0 (sub_82952E38, SetLivery) the re-apply calls: it copies the livery
// job's set into the model (sub_82951F58 -> sub_828FF108(model = presentation+0x1588, set)): the set
// to model+0x440 and, unless model+0x8BA0 is set, handle 0 to the eight material slots +0x4254,
// +0x4894, +0x4ED4, +0x5514, +0x5B54, +0x6194, +0x67D4, +0x6E14. Without a model it only marks
// presentation+0x12C2.
constexpr uint32_t kDeferredPresentationVtable = 0x820074C4, kPresentationVtable = 0x82007B6C;
constexpr uint32_t kModelMaterialSlots[] = {0x4254, 0x4894, 0x4ED4, 0x5514, 0x5B54, 0x6194, 0x67D4, 0x6E14};
uint32_t CarPresentation(const uint8_t* base, uint32_t car) {
  uint32_t p = car ? Load32(base, car + 0x10) : 0;
  if (p && Load32(base, p) == kDeferredPresentationVtable) p = Load32(base, p + 4);
  return p && Load32(base, p) == kPresentationVtable ? p : 0;
}
std::string ModelState(const uint8_t* base, uint32_t car) {
  const uint32_t p = CarPresentation(base, car);
  const uint32_t model = p ? Load32(base, p + 0x1588) : 0;
  if (!model) return fmt::format("presentation {:08X}, no model", p);
  std::string slots;
  for (uint32_t s : kModelMaterialSlots) slots += " " + HandleText(base, model + s);
  return fmt::format("presentation {:08X} (+0x12C2 {}) model {:08X} (+0x8BA0 {}): set {} materials{}", p,
                     base[p + 0x12C2], model, base[model + 0x8BA0], HandleText(base, model + 0x440 + 4), slots);
}

// fm4_debug_paint_texture_car (development builds, a test aid): the colours' body textures taken from
// that car's Combo_Colors rows instead of the edited car's, so the live swap can be reproduced in the
// paint shop on a car without per-colour body textures (data\user-test's Toyota Aygo).
uint32_t TextureCar(uint32_t car);

void DebugScan(const uint8_t* base, const struct Reload& r);  // fm4_debug_paint_scan
int DebugSheetWait();                                         // fm4_debug_paint_sheet_wait
std::atomic<uint32_t> g_showroom_car{0};  // the showroom car that last took a reload (logs)
std::mutex g_reload_mutex;
Reload g_reload;
uint32_t g_reload_serial = 0;  // UI thread

// Requests the loaded handles' textures that are not in memory from the streamer's thread, at a high
// priority (returns at once). Returns the milliseconds taken.
double RequestTextures(Guest& g, const uint8_t* base, uint32_t set, const uint8_t loaded[4]) {
  const uint32_t streamer = Load32(base, kStreamer);
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 4 && streamer; ++i) {
    uint32_t res, tex;
    HandleState(base, set, i, res, tex);
    if (loaded[i] && res && Load32(base, res + kResourceState) != kResourceLoaded) {
      g.Call(kStreamerRequest, {streamer, res, kRequestSoon});
    }
  }
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// Loads the body textures of the job's factory colour into the job's texture set, as loading the
// livery does (sub_828502E0), and requests them from the streamer.
//
// Slot 10 only finds a texture by name (in memory already: the texture the car came with) or
// makes a new resource for it, which the streamer then reads in the background. The live swap
// relied on that background read being done before the car applied the livery again (~1
// frame). In the paint shop it no longer ran at all (the 2010 and 2013 Shelby GT500, the C8, a
// new texture's header stayed 0 for 6 s and more, so the car kept the texture it came with),
// while outside it (fm4_debug_paint_swap_test, the main menu) the same loads finish in 1-7
// frames: there something else requests them; in the paint shop nothing does (the streamer was
// not paused). Each new texture is now requested at a high priority; the showroom car waits
// until it is in memory. Reading it in on this thread instead (priority 0x7FFFFFFF, ~22 ms)
// crashed the game on the 2013 GT500's first swatch: the hooked preview call then ran with r3
// = 0x0500FFFF, the guest code's file reading and waits having run inside the hook.
void LoadBodyTextures(const PPCContext& ctx, uint8_t* base, uint32_t livery, uint32_t job, uint32_t set) {
  Guest g(ctx, base);
  Reload r;
  r.source = set != job + kJobTextureSet;
  r.livery = livery;
  r.job = job;
  r.set = set;
  r.index = base[job + kJobIndex];
  for (int i = 0; i < 4; ++i) {
    r.loaded[i] = base[set + i];
    HandleState(base, set, i, r.res_before[i], r.tex_before[i]);
  }
  const uint32_t mode = g.Call(kTextureMode, {Load32(base, job + kJobPresentation)});
  const uint32_t setup = g.Call(kLiverySetup, {});
  g.CallVirtual(setup, kSetupLoadTextures,
                {setup, TextureCar(Load32(base, job + kJobCar)), base[job + kJobIndex], set, mode, 1});
  const bool queued = !Swapped(base, r);  // a new resource, not read in yet
  const double ms = queued ? RequestTextures(g, base, set, r.loaded) : 0.0;
  uint32_t res1, tex1;
  HandleState(base, set, 0, res1, tex1);
  const bool resident = Swapped(base, r);
  const uint32_t streamer = Load32(base, kStreamer);
  REXLOG_INFO("[paint] car {}: colour {}'s body textures loaded{} (handles {}{}{}{}; handle 0 resource {:08X} -> {:08X}, "
              "texture {:08X} -> {:08X}{}){}",
              Load32(base, job + kJobCar), r.index, r.source ? " for the livery's renderer" : "", r.loaded[0],
              r.loaded[1], r.loaded[2], r.loaded[3],
              r.res_before[0], res1, r.tex_before[0], tex1,
              queued ? fmt::format(", requested in {:.2f} ms; streamer paused {} (last first hold lr {:08X})", ms,
                                   streamer ? Load32(base, streamer + kStreamerPaused) : 0, g_pause_lr.load())
                     : std::string(),
              resident ? "" : ": the car waits for them");
  r.render = Load32(base, job + kJobRender);
  r.sheet = res1;
  std::lock_guard lock(g_reload_mutex);
  r.serial = ++g_reload_serial;
  g_reload = r;
}

// Gives the livery's texture the stripe tint of the livery's factory colour and has it drawn again;
// false when the livery has no render data. `job` is the livery's loaded state (livery + 0x98).
bool DrawStripes(const PPCContext& ctx, uint8_t* base, uint32_t job) {
  Guest g(ctx, base);
  const uint32_t render = job ? Load32(base, job + kJobRender) : 0;
  if (render) {
    const uint32_t setup = g.Call(kLiverySetup, {});
    const uint32_t lock = Load32(base, kLiveryLockGlobal);
    if (lock) g.Call(kLock, {lock, 1});
    const uint32_t tinted = g.Call(kMakeReference, {g.Alloc(8), job + kJobRender});
    g.Call(Load32(base, Load32(base, setup) + kSetupStripeTint),
           {setup, tinted, Load32(base, job + kJobCar), base[job + kJobIndex]});
    base[render + kRenderDrawAll] = 1;
    for (uint32_t i = 0; i < 6; ++i) base[render + kRenderDrawParts + i] = 1;
    base[render + kRenderDrawn] = 1;
    if (lock) g.Call(kUnlock, {lock, 1});
    const uint32_t manager = g.Call(Load32(base, Load32(base, setup) + kSetupRenderManager), {setup});
    if (manager) {
      const uint32_t drawn = g.Call(kMakeReference, {g.Alloc(8), job + kJobRender});
      g.Call(Load32(base, Load32(base, manager) + kRenderManagerDraw), {manager, drawn, 1});
    }
  }
  return render != 0;
}

// The job's own copies of its texture set, refreshed as the job's state machine (sub_828513A0) does
// once a livery's body textures are loaded: handle 0 copied to +0x40 for presentations 0-3 (0x82851640;
// otherwise +0x40 is the livery render texture), then sub_82848730 (0x828517A4) copies the set to
// +0xE8 and takes the snapshots +0x20C / +0x22C / +0x2B4 / +0x33C, and the livery is drawn
// (sub_82850AF0). Slot 10 changes only the set; the copies feed the livery render and the
// presentation.
constexpr uint32_t kJobBodyCopy = 0x40, kHandleAssign = 0x823ECC48, kJobSnapshot = 0x82848730;
void RefreshJobTextures(const PPCContext& ctx, uint8_t* base, uint32_t job) {
  Guest g(ctx, base);
  const uint32_t lock = Load32(base, kLiveryLockGlobal);
  if (lock) g.Call(kLock, {lock, 1});
  if (Load32(base, job + kJobPresentation) <= 3) {
    g.Call(kHandleAssign, {job + kJobBodyCopy, job + kJobTextureSet + kSetHandles});
  }
  g.Call(kJobSnapshot, {job});
  if (lock) g.Call(kUnlock, {lock, 1});
}

// A livery whose set holds its render target, drawn by the livery's renderer. The load step
// sub_828502E0 asks sub_828407F0 (kept at job+0x1F5): presentation 2, the paint shop's, always is, and
// its renderer stays set up once the livery is loaded (sub_828512D8 leaves it alone).
//
// The renderer (CLiveryRenderer) is CLiveryRenderManager's, found by the livery's render data
// (sub_82840340: out reference, manager, render data reference). It keeps the parameters the load gave
// it at +0x14: the target, the set of source sheets at +0x24 (job+0x60 when they were given) and the
// vinyls' masks. The job let its own copies of these go, so handing it all of them again would lose the
// masks: only the source set is replaced. The manager and its list are the render thread's, so that is
// done there, at the start of the draw asked for after it (sub_82850068), under the livery lock with
// the render thread's owner, 2, which keeps out owner 1's.
constexpr uint32_t kJobDrawn = 0x1F5, kPaintShopPresentation = 2, kJobSourceSet = 0x60;
constexpr uint32_t kJobState = 0x1FC, kJobDone = 0x10;  // sub_828513A0's step; the last one: the livery is loaded
constexpr uint32_t kSetReset = 0x82444CD8, kSetAssign = 0x823BB9B8, kSetCopy = 0x823BBFD8, kSetBytes = 0x88;
constexpr uint32_t kOperatorNew = 0x82853370, kFindRenderer = 0x82840340, kRendererSourceSet = 0x14 + 0x24;
uint32_t g_source_set = 0;               // guest memory, made once: the set on its way (livery lock)
std::atomic<uint32_t> g_source_render{0};  // the render data it is for, 0 = none (livery lock)

bool DrawnLivery(const uint8_t* base, uint32_t job) {
  return base[job + kJobDrawn] && Load32(base, job + kJobPresentation) == kPaintShopPresentation;
}

// Lets go of a set's textures (its two levels, as sub_828512D8 does).
void ResetSet(Guest& g, uint32_t set) {
  for (uint32_t level = 0; level < 2; ++level) g.Call(kSetReset, {set, level});
}

// The body sheet of the job's color into the job's source set, as the load's step 9 does
// (sub_828482F0). The set is empty between loads.
void LoadSource(const PPCContext& ctx, uint8_t* base, uint32_t livery, uint32_t job) {
  Guest g(ctx, base);
  ResetSet(g, job + kJobSourceSet);
  base[job + kJobSourceSet] = 1;
  LoadBodyTextures(ctx, base, livery, job, job + kJobSourceSet);
}

// The job's source set, in memory now, on its way to the livery's renderer: it takes it at its next draw.
void HandOver(const PPCContext& ctx, uint8_t* base, uint32_t job) {
  Guest g(ctx, base);
  const uint32_t lock = Load32(base, kLiveryLockGlobal), source = job + kJobSourceSet;
  if (lock) g.Call(kLock, {lock, 1});
  if (g_source_set) {
    g.Call(kSetAssign, {g_source_set, source});
  } else if ((g_source_set = g.Call(kOperatorNew, {kSetBytes})) != 0) {
    g.Call(kSetCopy, {g_source_set, source});
  }
  g_source_render = g_source_set ? Load32(base, job + kJobRender) : 0;
  if (lock) g.Call(kUnlock, {lock, 1});
  REXLOG_INFO("[paint] car {}: colour {}'s sheet {} goes to the livery's renderer", Load32(base, job + kJobCar),
              base[job + kJobIndex], HandleText(base, source + kSetHandles));
  ResetSet(g, source);
}

// The render thread: the renderer of the render data `reference` names takes the set.
void TakeSource(const PPCContext& ctx, uint8_t* base, uint32_t manager, uint32_t reference) {
  Guest g(ctx, base);
  const uint32_t lock = Load32(base, kLiveryLockGlobal);
  if (lock) g.Call(kLock, {lock, 2});
  if (g_source_render.load() == Load32(base, reference)) {
    const uint32_t out = g.Alloc(4);
    g.Call(kFindRenderer, {out, manager, reference});
    if (const uint32_t renderer = Load32(base, out)) {
      g.Call(kSetAssign, {renderer + kRendererSourceSet, g_source_set});
      g.CallVirtual(renderer, 8, {renderer});
    }
    ResetSet(g, g_source_set);
    g_source_render = 0;
  }
  if (lock) g.Call(kUnlock, {lock, 2});
}

// The showroom car showing the colour screen's livery (its update records it), for ApplyToModelNow.
std::atomic<uint32_t> g_paint_car{0};

// The car's presentation takes the livery's texture set now: its SetLivery (presentation slot
// +0xE0, sub_82952E38) copies the set into the model (sub_82951F58 -> sub_828FF108: the model's
// set and its eight material slots), as the re-apply does through the deferred presentation a
// frame or more later. The colour screen's paint, which the hooks run right after, refreshes the
// car body's material parameters from those slots - and only when the colour changes, so a slot
// filled after the paint stays unseen until the next colour: the swap one swatch behind on two
// earlier builds (reproduced in the paint shop with fm4_debug_menu_walk: the body's draws
// sampled the previous colour's texture while every copy and the model's slots held the new one,
// and the body's material parameter took the previous header in the paint of the next colour).
constexpr uint32_t kCopyReference = 0x824F1D78, kPresentationSetLivery = 0x82952E38;
constexpr uint32_t kPaintCarLiveryRef = 0xAE0, kPaintReferencePointer = 0x1C;
void ApplyToModelNow(const PPCContext& ctx, uint8_t* base, uint32_t livery) {
  const uint32_t car = g_paint_car.load();
  if (!car || Load32(base, car + kPaintCarLiveryRef + kPaintReferencePointer) != livery) return;
  const uint32_t presentation = CarPresentation(base, car);
  if (!presentation) return;
  Guest g(ctx, base);
  const uint32_t ref = g.Alloc(0x20);
  g.Call(kCopyReference, {ref, car + kPaintCarLiveryRef});
  g.Call(kPresentationSetLivery, {presentation, ref});
  REXLOG_INFO("[paint] the car's model took the colour's textures: {}", ModelState(base, car));
}
// The edited livery of a colour screen, or 0 when its records do not name one car.
uint32_t EditedLivery(const uint8_t* base, uint32_t screen) {
  const uint32_t context = Load32(base, screen + kScreenContext);
  const uint32_t livery = context ? Load32(base, context + kContextLivery) : 0;
  if (!livery) return 0;
  const uint32_t car = Load32(base, livery + kRecords[1] + kRecordCar);
  return car && Load32(base, livery + kRecords[0] + kRecordCar) == car ? livery : 0;
}

// The Combo_Colors Sequence of a manufacturer-colour item of the screen's current tab, else 0.
uint32_t FactorySequence(const uint8_t* base, uint32_t screen, uint32_t item) {
  const uint32_t tab = Load32(base, screen + kScreenTab);
  const uint32_t source = tab < 8 ? Load32(base, screen + kScreenSources + 4 * tab) : 0;
  if (!source || Load32(base, source) != kManufacturerColorsSource || !item ||
      Load32(base, item) != kColorDataItem) {
    return 0;
  }
  const uint32_t sequence = Load32(base, item + kItemSequence);
  return sequence >= 1 && sequence <= 0xFF ? sequence : 0;
}

// The colour screen open now (the UI runs on one thread): its livery, that livery's index when the
// screen opened, the index whose body textures are loaded and the one whose stripe tint the
// livery's texture shows.
struct Session {
  uint32_t screen = 0, livery = 0;
  uint8_t original = 0, textured = 0;
  int shown = 0;  // -1 = none: another sheet, to be drawn again whatever its tint
};
Session g_session;

// Starts or continues the session of `screen`; false when its livery is not usable.
bool Track(const uint8_t* base, uint32_t screen) {
  const uint32_t livery = EditedLivery(base, screen);
  if (!livery) return false;
  if (g_session.screen != screen || g_session.livery != livery) {
    const uint8_t index = base[livery + kRecords[1] + kRecordIndex];
    g_session = {screen, livery, index, index, index};
  }
  return true;
}

// Sets both index bytes.
void SetIndex(uint8_t* base, uint32_t livery, uint8_t index) {
  for (uint32_t record : kRecords) base[livery + record + kRecordIndex] = index;
}

// After the game's own paint call: sets both index bytes again when the call
// changed one. The paint shop's preview drew the colour highlighted before
// although the textures and tint loaded were the new colour's [I: the paint writes
// its colour record back with the index it held before; logged to confirm].
void KeepIndex(uint8_t* base, uint32_t livery, uint8_t index, const char* where) {
  const uint8_t a = base[livery + kRecords[0] + kRecordIndex], b = base[livery + kRecords[1] + kRecordIndex];
  if (a != index || b != index) {
    REXLOG_INFO("[paint] car {}: the {} left the colour index at {} / {} (set {}): set again",
                Load32(base, livery + kRecords[1] + kRecordCar), where, a, b, index);
    SetIndex(base, livery, index);
  }
}

// True while the job a sheet was loaded for is still that livery's. The paint shop can be left while the
// sheet is being read in, and the game makes the next car's livery at the same address: its load step
// uses the same set and waits for its own sheet there, which must not be taken from it.
bool SourceStands(const uint8_t* base, const Reload& r) {
  return Load32(base, r.job + kJobState) == kJobDone && Load32(base, r.job + kJobRender) == r.render &&
         Load32(base, r.set + kSetHandles + kHandleResource) == r.sheet;
}

// A sheet loaded for the livery's renderer handed over once it is in memory; true when it was. For a
// livery known to be there (the color screen's, or the one the showroom car shows).
bool TakeReadySource(const PPCContext& ctx, uint8_t* base) {
  uint32_t job;
  {
    std::lock_guard lock(g_reload_mutex);
    if (!g_reload.job || !g_reload.source) return false;
    if (!SourceStands(base, g_reload)) {
      REXLOG_INFO("[paint] colour {}'s sheet dropped: its livery is gone", g_reload.index);
      g_reload = {};
      return false;
    }
    if (!Swapped(base, g_reload) || g_reload.frames < DebugSheetWait()) return false;
    job = g_reload.job;
    g_reload = {};
  }
  HandOver(ctx, base, job);
  return true;
}

// Before the paint context paints the livery: loads the body textures of the livery's factory
// colour when they are other textures than the loaded ones. The painting marks the livery's
// layers for the game thread to rebuild their materials, which must find the new textures (a
// first load takes a while; a rebuild before it ends keeps the old ones).
void LoadTextures(const PPCContext& ctx, uint8_t* base, Session& session) {
  const uint32_t job = session.livery + kRecordJob;
  const uint8_t index = base[job + kJobIndex];
  if (index == session.textured) return;
  bool same;
  {
    Guest g(ctx, base);
    same = SameBodyTexture(g, base, TextureCar(Load32(base, job + kJobCar)), index, session.textured);
  }
  if (!same && DrawnLivery(base, job)) {
    LoadSource(ctx, base, session.livery, job);
    TakeReadySource(ctx, base);
    session.shown = -1;
  } else if (!same) {
    LoadBodyTextures(ctx, base, session.livery, job, job + kJobTextureSet);
    RefreshJobTextures(ctx, base, job);
    ApplyToModelNow(ctx, base, session.livery);
  }
  session.textured = index;
}

// After the paint context has painted the livery: shows the stripes of the livery's factory colour
// when the livery's texture shows another colour's.
void ShowStripes(const PPCContext& ctx, uint8_t* base, Session& session) {
  const uint32_t job = session.livery + kRecordJob;
  const uint8_t index = base[job + kJobIndex];
  if (index != session.shown && DrawStripes(ctx, base, job)) session.shown = index;
}

// The showroom car (sub_824DB470's r3) shows the livery referenced at +0xAE0 (livery at +0x1C);
// its +0xB01 asks its update to apply the livery again in place (materials rebuilt, presentation
// +0xE0 SetLivery), as sub_824CDDF0 does when the paint shop changes a car's look.
constexpr uint32_t kCarLiveryRef = 0xAE0, kReferencePointer = 0x1C, kCarReapplyLivery = 0xB01;
constexpr int kReloadTimeout = 600;  // showroom car updates

}  // namespace

// Highlight: preview a colour item on the edited livery.
REX_HOOK_RAW(sub_82530900) {
  const uint32_t screen = ctx.r3.u32, item = ctx.r4.u32;
  if (Track(base, screen)) {
    const uint32_t sequence = FactorySequence(base, screen, item);
    const uint8_t index = uint8_t(sequence ? sequence : g_session.original);
    SetIndex(base, g_session.livery, index);
    const PPCContext saved = ctx;  // the guest calls below run on their own registers; kept intact
    LoadTextures(ctx, base, g_session);
    const uint32_t livery = g_session.livery;
    ctx = saved;
    __imp__sub_82530900(ctx, base);
    REXLOG_INFO("[paint] colour {} after the preview's paint: {}", index, JobCopies(base, livery + kRecordJob));
    KeepIndex(base, livery, index, "preview");
    ShowStripes(ctx, base, g_session);
    return;
  }
  __imp__sub_82530900(ctx, base);
}

// A: accept a colour item.
REX_HOOK_RAW(sub_82526FE8) {
  const uint32_t screen = ctx.r3.u32, item = ctx.r4.u32;
  if (Track(base, screen)) {
    const uint32_t sequence = FactorySequence(base, screen, item);
    const uint8_t index = uint8_t(sequence ? sequence : g_session.original);
    SetIndex(base, g_session.livery, index);
    if (index != g_session.original) {
      REXLOG_INFO("[paint] car {}: factory colour {} accepted, the stripes follow it (were colour {})",
                  Load32(base, g_session.livery + kRecords[1] + kRecordCar), index, g_session.original);
    }
    Session session = g_session;
    g_session = {};
    const PPCContext saved = ctx;
    LoadTextures(ctx, base, session);
    ctx = saved;
    __imp__sub_82526FE8(ctx, base);
    KeepIndex(base, session.livery, index, "accept");
    ShowStripes(ctx, base, session);
    return;
  }
  __imp__sub_82526FE8(ctx, base);
}

// B without accepting: the paint context puts the original colour back; the index goes back too.
REX_HOOK_RAW(sub_823FBDD8) {
  const uint32_t context = ctx.r3.u32;
  if (g_session.livery && context && Load32(base, context + kContextLivery) == g_session.livery) {
    SetIndex(base, g_session.livery, g_session.original);
    Session session = g_session;
    g_session = {};
    const PPCContext saved = ctx;
    LoadTextures(ctx, base, session);
    ctx = saved;
    __imp__sub_823FBDD8(ctx, base);
    ShowStripes(ctx, base, session);
    return;
  }
  __imp__sub_823FBDD8(ctx, base);
}

// CLiveryRenderManager's draw of a livery (manager, render data reference, force), on the render thread:
// a sheet handed over for that livery is taken first.
REX_HOOK_RAW(sub_82850068) {
  const uint32_t render = g_source_render.load();
  if (render && Load32(base, ctx.r4.u32) == render) TakeSource(ctx, base, ctx.r3.u32, ctx.r4.u32);
  __imp__sub_82850068(ctx, base);
}

// The showroom car's update (every frame, on the game thread): the car showing a livery with newly
// loaded body textures applies the livery again (asked by +0xB01, done by the next update), so its
// materials take them, then the livery's texture is drawn again on the new body texture. A reload
// no car takes (the paint shop left) is dropped.
REX_HOOK_RAW(sub_824DB470) {
  const uint32_t car = ctx.r3.u32;
  const bool asked = base[car + kCarReapplyLivery] != 0;
  if (g_session.livery && Load32(base, car + kCarLiveryRef + kReferencePointer) == g_session.livery) g_paint_car = car;
  __imp__sub_824DB470(ctx, base);
  Reload r;
  {
    std::lock_guard lock(g_reload_mutex);
    if (!g_reload.job) return;
    r = g_reload;
  }
  bool draw = false, predraw = false;
  const bool shown = Load32(base, car + kCarLiveryRef + kReferencePointer) == r.livery;
  if (r.source) {  // the car keeps its render target: only the livery is drawn again
    if (shown && TakeReadySource(ctx, base)) {
      DrawStripes(ctx, base, r.job);
      return;
    }
  } else if (shown) {
    g_showroom_car = car;
    if (r.wait > 0) {
      --r.wait;  // the settle pass's delay
    } else if (!r.reapplying) {
      const bool swapped = Swapped(base, r);
      if (swapped || r.second || ++r.waited > kSwapWait) {
        REXLOG_INFO("[paint] car {}: colour {}'s body textures applied ({} pass) after {} updates{}; the livery's index "
                    "bytes {} / {}",
                    Load32(base, r.job + kJobCar), r.index, r.second ? "second" : "first", r.waited,
                    swapped || r.second ? "" : " (still not in memory: applied anyway)",
                    base[r.livery + kRecords[0] + kRecordIndex], base[r.livery + kRecords[1] + kRecordIndex]);
        if (!r.predrawn) {
          // The job's copies again now the texture is in memory, the livery drawn from them, and the
          // livery applied again kPredraw updates later (below).
          RefreshJobTextures(ctx, base, r.job);
          REXLOG_INFO("[paint] colour {} in memory, the job's copies refreshed and the livery drawn: {}; car: {}",
                      r.index, JobCopies(base, r.job), ModelState(base, car));
          predraw = true;
          r.predrawn = true;
          r.wait = kPredraw;
          if (!r.second) r.resident = swapped;
        } else {
          REXLOG_INFO("[paint] colour {} applied again ({} pass); car before: {}", r.index,
                      r.second ? "second" : "first", ModelState(base, car));
          base[car + kCarReapplyLivery] = 1;
          r.reapplying = true;
        }
      }
    } else if (asked && !base[car + kCarReapplyLivery]) {
      draw = true;
    }
  }
  if (predraw) DrawStripes(ctx, base, r.job);
  if (draw) {
    REXLOG_INFO("[paint] colour {} applied, livery drawn again ({} pass): {}; car after: {}", r.index,
                r.second ? "second" : "first", JobCopies(base, r.job), ModelState(base, car));
    DrawStripes(ctx, base, r.job);
    if (r.second) DebugScan(base, r);
  }
  std::lock_guard lock(g_reload_mutex);
  if (g_reload.serial != r.serial) return;  // a newer reload
  if (draw && !r.second) {
    // Once more after kSettle updates: the livery applied again on what the last draw made (and a
    // texture that came in after the first apply).
    r.second = true;
    r.reapplying = false;
    r.wait = kSettle;
    r.frames = 0;
    g_reload = r;
    return;
  } else if (draw || ++r.frames > kReloadTimeout) {
    g_reload = {};
  } else {
    g_reload = r;
  }
}

#if FM4EVER_DEV_TOOLS
// Debug: the paint shop's live body-texture load without the paint shop. With
// fm4_debug_paint_swap_test = "car:colour", the first CLiverySetup slot 10 load of that car's body
// textures (a garage thumbnail render, fm4_debug_render_thumbnails = "car:other colour", sets one up)
// is captured. Once its texture is in memory, the main menu's input (the UI thread, as the paint
// shop's hooks) loads into the same set, logging each load and the set's handle 0 frame by frame:
//   1. the colour's body textures, requested as the paint shop does (RequestTextures);
//   2. the first colour's again (found by name, in memory);
//   3. the colour's again, left to the streamer's background read.
// The test ends when the thumbnail's car goes away (its render done).
REXCVAR_DEFINE_STRING(fm4_debug_paint_swap_test, "", "FM4",
                      "Debug: 'car:colour' - load the colour's body textures into the first loaded livery "
                      "of the car (e.g. a garage thumbnail render) as the paint shop's live swap does, and log "
                      "the texture set; empty = off");

REXCVAR_DEFINE_INT32(fm4_debug_paint_texture_car, 0, "FM4",
                     "Debug: the paint shop's colours take their body textures from this car's "
                     "Combo_Colors rows (the live swap reproduced on any car); 0 = off");
namespace {
uint32_t TextureCar(uint32_t car) {
  const int32_t other = REXCVAR_GET(fm4_debug_paint_texture_car);
  return other > 0 ? uint32_t(other) : car;
}
}  // namespace

REXCVAR_DEFINE_INT32(fm4_debug_paint_sheet_wait, 0, "FM4",
                     "Debug: a colour's body sheet counts as still being read in for this many "
                     "showroom car updates (the paint shop left meanwhile); 0 = off");
namespace {
int DebugSheetWait() { return REXCVAR_GET(fm4_debug_paint_sheet_wait); }
}  // namespace

REXCVAR_DEFINE_BOOL(fm4_debug_paint_scan, false, "FM4",
                    "Debug: after each live swap, log where guest memory still holds the previous "
                    "body texture's header pointer and fetch constant, and where the new one's");
namespace {
// Guest addresses in [first, last) whose big-endian word is `value` (committed host pages only).
std::vector<uint32_t> FindWord(const uint8_t* base, uint32_t first, uint32_t last, uint32_t value) {
  std::vector<uint32_t> found;
#if defined(_WIN32)
  const uint32_t want = __builtin_bswap32(value);
  for (uint32_t a = first; a < last && found.size() < 24;) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(base + a, &mbi, sizeof(mbi))) break;
    const uint64_t region_end = uint64_t(reinterpret_cast<const uint8_t*>(mbi.BaseAddress) - base) + mbi.RegionSize;
    const uint32_t end = uint32_t(std::min<uint64_t>(region_end, last));
    if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
      for (uint32_t x = a & ~3u; x + 4 <= end && found.size() < 24; x += 4) {
        uint32_t v;
        std::memcpy(&v, base + x, 4);
        if (v == want) found.push_back(x);
      }
    }
    a = end > a ? end : a + 0x1000;
  }
#endif
  return found;
}
std::string Addresses(const std::vector<uint32_t>& v) {
  std::string s;
  for (uint32_t a : v) s += fmt::format(" {:08X}", a);
  return s.empty() ? " none" : s;
}
void DebugScan(const uint8_t* base, const Reload& r) {
  if (!REXCVAR_GET(fm4_debug_paint_scan)) return;
  uint32_t now_res, now_tex;
  HandleState(base, r.set, 0, now_res, now_tex);
  const uint32_t old_res = r.res_before[0];
  struct Range { uint32_t first, last; };
  const Range ranges[] = {{0x2E000000, 0x30000000}, {0x40000000, 0x50000000}, {0x70000000, 0x72000000}};
  for (const auto& [label, res] : {std::pair<const char*, uint32_t>{"previous", old_res}, {"new", now_res}}) {
    if (!res) continue;
    const uint32_t header = res + kResourceTexture, dword1 = Load32(base, res + kResourceTexture + 0x20);
    std::string where, where_fetch;
    for (const Range& g : ranges) {
      where += Addresses(FindWord(base, g.first, g.last, header));
      where_fetch += Addresses(FindWord(base, g.first, g.last, dword1));
    }
    REXLOG_INFO("[paint-scan] colour {}: {} resource {:08X} (texture {:08X}): header {:08X} at{}; fetch dword {:08X} at{}",
                r.index, label, res, dword1 & 0x1FFFF000, header, where, dword1, where_fetch);
  }
  // Around where the previous header is still held outside the resources: the holder's object.
  if (old_res) {
    for (uint32_t at : FindWord(base, 0x40000000, 0x50000000, old_res + kResourceTexture)) {
      for (uint32_t row = (at & ~0x1Fu) - 0x400; row <= (at & ~0x1Fu) + 0x40; row += 0x20) {
        std::string words;
        for (uint32_t w = 0; w < 8; ++w) words += fmt::format(" {:08X}", Load32(base, row + 4 * w));
        REXLOG_INFO("[paint-scan] around {:08X}: {:08X}:{}", at, row, words);
      }
    }
  }
  const uint32_t car = g_showroom_car.load(), presentation = CarPresentation(base, car);
  REXLOG_INFO("[paint-scan] showroom car {:08X} presentation {:08X} model {:08X} livery {:08X} job {:08X}", car,
              presentation, presentation ? Load32(base, presentation + 0x1588) : 0, r.livery, r.job);
}
}  // namespace
REX_EXTERN(__imp__sub_82416158);
REX_EXTERN(__imp__sub_82A78F50);
REX_EXTERN(__imp__sub_828FF108);

namespace fm4::gpu {
void RequestFrameDump();  // gpu\shadow_capture.cpp
}

namespace fm4::paint {
namespace {

constexpr uint32_t kTextureVtable = 0x8200384C, kResourceStreamState = 0x24;

struct SwapTest {
  uint32_t car = 0, colour = 0;
  uint32_t load_car = 0;  // 'car:load car:colour': that car's textures, applied as the paint shop does
  std::string last_model;
  // captured from the game's own slot 10 call
  uint32_t set = 0, index = 0, mode = 0;
  int phase = 0, frames = 0;
  uint32_t last_res = 0xFFFFFFFF, last_word = 0xFFFFFFFF, last_state = 0xFFFFFFFF;
  std::string last_copies;
};
std::mutex g_test_mutex;
SwapTest g_test;
std::atomic<int> g_test_state{-1};  // -1 not read yet, 0 off, 1 running, 2 done
thread_local bool t_own_call = false;

bool TestOn() {
  if (g_test_state.load() < 0) {
    std::lock_guard lock(g_test_mutex);
    if (g_test_state.load() < 0) {
      const std::string text = REXCVAR_GET(fm4_debug_paint_swap_test);
      unsigned car = 0, colour = 0, third = 0;
      const int n = std::sscanf(text.c_str(), "%u:%u:%u", &car, &colour, &third);
      if (n == 3 && car && colour && third) {
        g_test.load_car = colour;
        colour = third;
      }
      if (n >= 2 && car && colour) {
        g_test.car = car;
        g_test.colour = colour;
        REXLOG_INFO("[paint-test] on: car {} colour {}", car, colour);
        g_test_state = 1;
      } else {
        g_test_state = 0;
      }
    }
  }
  return g_test_state.load() == 1;
}

uint32_t State(const uint8_t* base, uint32_t res) {
  return res ? Load32(base, res + kResourceStreamState) << 8 | Load32(base, res + kResourceState) : 0;
}

void LoadInto(PPCContext& ctx, uint8_t* base, uint32_t colour, bool now) {
  Guest g(ctx, base);
  const uint32_t setup = g.Call(kLiverySetup, {});
  uint32_t res0, word0;
  HandleState(base, g_test.set, 0, res0, word0);
  t_own_call = true;
  g.CallVirtual(setup, kSetupLoadTextures,
                {setup, g_test.load_car ? g_test.load_car : g_test.car, colour, g_test.set, g_test.mode, 1});
  t_own_call = false;
  uint32_t res, word;
  HandleState(base, g_test.set, 0, res, word);
  const uint32_t state = State(base, res);
  double ms = 0;
  if (now) {
    const uint8_t loaded[4] = {base[g_test.set], base[g_test.set + 1], base[g_test.set + 2], base[g_test.set + 3]};
    ms = RequestTextures(g, base, g_test.set, loaded);
  }
  uint32_t res1, word1;
  HandleState(base, g_test.set, 0, res1, word1);
  const uint32_t streamer = Load32(base, kStreamer);
  REXLOG_INFO("[paint-test] car {} colour {} loaded into set {:08X} (mode {}): handle 0 resource {:08X} -> {:08X}, "
              "word {:08X} -> {:08X} state {}/{}; {} -> word {:08X} state {}/{} ({:.1f} ms); streamer paused {}",
              g_test.car, colour, g_test.set, g_test.mode, res0, res, word0, word, state >> 8, state & 0xFF,
              now ? "requested" : "not requested", word1, State(base, res1) >> 8,
              State(base, res1) & 0xFF, ms, streamer ? Load32(base, streamer + kStreamerPaused) : 0);
}

}  // namespace

// The main menu's input (thumbnail_render.cpp), every frame on the UI thread.
void DebugSwapTick(PPCContext& ctx, uint8_t* base) {
  if (!TestOn()) return;
  std::lock_guard lock(g_test_mutex);
  SwapTest& t = g_test;
  if (!t.set) return;
  uint32_t res, word;
  HandleState(base, t.set, 0, res, word);
  ++t.frames;
  // The thumbnail's car (and its set) goes away once its render is done.
  if (Load32(base, t.set - kJobTextureSet + kJobCar) != t.car || !res || Load32(base, res) != kTextureVtable) {
    REXLOG_INFO("[paint-test] frame {} of phase {}: the set is gone, stopped", t.frames, t.phase);
    t.phase = 4;
    g_test_state = 2;
    return;
  }
  const uint32_t state = State(base, res);
  const std::string copies = JobCopies(base, t.set - kJobTextureSet);
  if (t.phase > 0 && copies != t.last_copies) {
    REXLOG_INFO("[paint-test] frame {} of phase {}: {}", t.frames, t.phase, copies);
    t.last_copies = copies;
  }
  if (t.phase > 0 && (res != t.last_res || word != t.last_word || state != t.last_state)) {
    REXLOG_INFO("[paint-test] frame {} of phase {}: handle 0 resource {:08X} word {:08X} state {}/{}", t.frames,
                t.phase, res, word, state >> 8, state & 0xFF);
  }
  t.last_res = res;
  t.last_word = word;
  t.last_state = state;
  if (t.phase == 0) {  // the game's own load
    if (word && t.load_car) {
      // The paint shop's swap on this car's livery: the textures loaded and requested here, the rest by
      // the showroom car's update (sub_824DB470's hook) as in the paint shop.
      REXLOG_INFO("[paint-test] the game's load is in memory after {} frames; car {} colour {} applied as the paint shop does",
                  t.frames, t.load_car, t.colour);
      const uint32_t job = t.set - kJobTextureSet;
      Reload r;
      r.livery = job - kRecordJob;
      r.job = job;
      r.set = t.set;
      r.index = uint8_t(t.colour);
      for (int i = 0; i < 4; ++i) {
        r.loaded[i] = base[t.set + i];
        HandleState(base, t.set, i, r.res_before[i], r.tex_before[i]);
      }
      REXLOG_INFO("[paint-test] frame dump requested (before the swap)");
      fm4::gpu::RequestFrameDump();
      LoadInto(ctx, base, t.colour, true);
      {
        std::lock_guard reload_lock(g_reload_mutex);
        r.serial = ++g_reload_serial;
        g_reload = r;
      }
      t.phase = 5;
      t.frames = 0;
    } else if (word) {
      REXLOG_INFO("[paint-test] the game's load is in memory after {} frames", t.frames);
      LoadInto(ctx, base, t.colour, true);
      t.phase = 1;
      t.frames = 0;
    } else if (t.frames > 1800) {
      REXLOG_INFO("[paint-test] the game's own load never came in");
      t.phase = 4;
      g_test_state = 2;
    }
  } else if (t.phase == 1 && t.frames >= 3) {
    RefreshJobTextures(ctx, base, t.set - kJobTextureSet);  // as the paint shop's apply does
    REXLOG_INFO("[paint-test] the job's copies refreshed: {}", JobCopies(base, t.set - kJobTextureSet));
    LoadInto(ctx, base, t.index, false);
    t.phase = 2;
    t.frames = 0;
  } else if (t.phase == 2 && t.frames >= 3) {
    LoadInto(ctx, base, t.colour, false);
    t.phase = 3;
    t.frames = 0;
  } else if (t.phase == 5) {
    if (t.frames == 90) {
      REXLOG_INFO("[paint-test] frame dump requested (90 frames after the swap)");
      fm4::gpu::RequestFrameDump();
    }
    const std::string model = ModelState(base, g_showroom_car.load());
    if (model != t.last_model) {
      REXLOG_INFO("[paint-test] frame {} of phase 5: showroom car {:08X}: {}", t.frames, g_showroom_car.load(), model);
      t.last_model = model;
    }
    if (t.frames >= 900) {
      REXLOG_INFO("[paint-test] done");
      t.phase = 4;
      g_test_state = 2;
    }
  } else if (t.phase == 3 && t.frames >= 600) {
    REXLOG_INFO("[paint-test] done");
    t.phase = 4;
    g_test_state = 2;
  }
}

// True while the test watches a set (the thumbnail render keeps its car until then).
bool DebugSwapHolding() {
  if (!TestOn()) return false;
  std::lock_guard lock(g_test_mutex);
  return g_test.set != 0;
}

}  // namespace fm4::paint

// CLiverySetup slot 10: the game's own body-texture loads, logged while the test runs; the first of the
// test's car is captured.
REX_HOOK_RAW(sub_82416158) {
  if (fm4::paint::t_own_call || !fm4::paint::TestOn()) {
    __imp__sub_82416158(ctx, base);
    return;
  }
  const uint32_t car = ctx.r4.u32, index = ctx.r5.u32 & 0xFF, set = ctx.r6.u32, mode = ctx.r7.u32;
  __imp__sub_82416158(ctx, base);
  uint32_t res, word;
  HandleState(base, set, 0, res, word);
  REXLOG_INFO("[paint-test] the game's slot 10: car {} colour {} set {:08X} mode {} flags {}{}{}{}: handle 0 resource "
              "{:08X} word {:08X}",
              car, index, set, mode, base[set], base[set + 1], base[set + 2], base[set + 3], res, word);
  std::lock_guard lock(fm4::paint::g_test_mutex);
  auto& t = fm4::paint::g_test;
  if (!t.set && car == t.car && base[set]) {
    t.set = set;
    t.index = index;
    t.mode = mode;
    t.frames = 0;
    REXLOG_INFO("[paint-test] captured set {:08X} (colour {}, mode {})", set, index, mode);
  }
}

// The holds that pause the streamer's background loading (streamer +0x560: sub_82A78F50 adds one,
// sub_82A78F80 removes one): the caller of the first hold is kept for the paint shop's log line. Most
// holds come through sub_823AFD08 (hold + the lock at 0x82E11370); for those its own caller is kept
// (its saved LR, at its frame + 0x70 - 8).
REX_HOOK_RAW(sub_82A78F50) {
  const uint32_t streamer = ctx.r3.u32;
  const uint32_t lr = uint32_t(ctx.lr) == 0x823AFD2C ? Load32(base, ctx.r1.u32 + 0x70 - 8) : uint32_t(ctx.lr);
  __imp__sub_82A78F50(ctx, base);
  if (Load32(base, streamer + kStreamerPaused) == 1) g_pause_lr = lr;
}
// The model's texture set from a livery's (sub_828FF108: model, set): logged while the test runs, with
// the model's +0x8BA0 (when set, the eight material slots keep their handle 0) and the caller.
REX_HOOK_RAW(sub_828FF108) {
  if (!fm4::paint::TestOn()) {
    __imp__sub_828FF108(ctx, base);
    return;
  }
  const uint32_t model = ctx.r3.u32, set = ctx.r4.u32, lr = uint32_t(ctx.lr);
  const uint8_t flag = base[model + 0x8BA0];
  __imp__sub_828FF108(ctx, base);
  REXLOG_INFO("[paint-test] model {:08X} takes set {:08X} (lr {:08X}, +0x8BA0 {}): set {} material 0 {}", model, set,
              lr, flag, HandleText(base, model + 0x440 + 4), HandleText(base, model + 0x4254));
}
#else
namespace {
uint32_t TextureCar(uint32_t car) { return car; }
void DebugScan(const uint8_t*, const Reload&) {}
int DebugSheetWait() { return 0; }
}  // namespace
namespace fm4::paint {
void DebugSwapTick(PPCContext&, uint8_t*) {}
bool DebugSwapHolding() { return false; }
}  // namespace fm4::paint
#endif
