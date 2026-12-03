// SMOOTH REFLECTIONS and SMOOTH MIRROR (PC GRAPHICS rows).
// Both change only how much the game draws in a rendered
// frame - never the game loop, its dt or the vblank.
//
// The cars' reflection cube (default.xex 0.0.4.8, from FM4ever's own disassembly):
//   sub_822E3B40 draws the cube's faces ("Face %u", 0x82001500). It takes N = sub_822B5F20() at
//   0x822E3C30 (`mr r18, r3` at 0x822E3C38 keeps it as the loop count), draws faces
//   order[(this+0x189C + i) mod 6] (table 0x8214C2F4) for i < N, then advances this+0x189C by N.
//   sub_822B5F20 = clamp(int(EnvMapFrequencyScale * M), 1, 6), M = 6 or the car presentation's
//   +0x160: 3 in races (three faces a frame, the other three the next), 6 in the replays and the
//   menus (measured, fm4_debug_reflection_log) - so the row changes races only. Both
//   callers of sub_822E3B40 sit inside the per-view env-map update sub_823703A8, which returns at
//   once when the scenario's EnvMapFrequencyScale is <= 0 (16-car and split-screen races: the
//   track's fixed reflection picture, no live cube) - so those races are left as they are.
//   SMOOTH REFLECTIONS (mid-asm hook FM4ReflectionFaces at 0x822E3C38, fm4\config\hooks.toml):
//   N = 6, every face every rendered frame. The counter then advances by 6, a whole turn: OFF again
//   picks up the game's alternation where it was.
//   The scene setup sub_823967A8 asks sub_822B5F20 too (0x82396E3C) and keeps N at +0x1844; from it
//   sub_8291A208 (0x8291A690, the same counter and table) lists the faces that get objects. The same
//   hook sits on that store (0x82396E40): with only the draw loop at 6, the three faces past the
//   game's N drew the sky and nothing else, so a car in a tunnel reflected the sun (F10 18262).
//
// The rear-view mirror:
//   The frame render sub_822ED820 (CPresentationView slot 9) walks its four sub-views (r30 = 0..3)
//   and draws each through the view's vtable +0xEC (0x822EE068). Before that, with the scenario's
//   HalfRateMirror set (control 31, getter sub_826D4118 at 0x822EDFE4), a sub-view the view may
//   halve (vtable +0x154) and already drawn once (this+0x1CB+r30) is skipped while the render
//   state 0x82D8C180 says present interval 1 (+4, the device's +0xB4C, stored at 0x822DB080) and
//   either its +0x30 is set or the last draw happened (this+0x1CF, set by a draw, cleared by a
//   skip). The 12- and 16-car races set HalfRateMirror (RenderScenarios\12-Car_Race.xml /
//   16-Car_Race.xml; the 1- and 8-car races and the replays leave it unset). +0x30 is set at the
//   end of the render's phase 3 (0x822D77B4) and cleared by its phase 4, the present (0x822D76CC);
//   the frame render runs between them, so it reads 1 at every check after the first frame
//   (logged in the opening race and the benchmark replay, at 60 and 120): with the flag
//   forced the mirror was not redrawn in 0 of 24 frames - not every other frame, not at all.
//   Whether the 12- and 16-car races show a still mirror that way is for the player to check.
//   SMOOTH MIRROR (mid-asm hook FM4MirrorHalfRate at 0x822EDFE8, after the getter returned):
//   r3 = 0, as in the races that never halve it. The getter's other reader, sub_822B9428
//   (0x822B9640, the cars' digital gauges: it reads CarDigitalGaugeFrequency, control 16, through
//   sub_826D4058), keeps the game's value: it latches a per-gauge byte, and it is not the mirror.
//
// OFF (both false, the defaults) the hooks return without touching a register: the Xbox 360's
// behaviour.
#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>

#include "gpu/render_rate.h"

REXCVAR_DEFINE_BOOL(fm4_smooth_reflections, false, "FM4",
                    "Enhancement (PC GRAPHICS > SMOOTH REFLECTIONS): the cars' "
                    "reflection cube draws all six faces every rendered frame (false: three a "
                    "frame, the other three the next - the Xbox 360's)");
REXCVAR_DEFINE_BOOL(fm4_smooth_mirror, false, "FM4",
                    "Enhancement (PC GRAPHICS > SMOOTH MIRROR): the rear-view mirror is "
                    "drawn every frame in the races whose scenario sets HalfRateMirror (12- and 16-car "
                    "races), as in the others; false: the game's own rule there");
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_half_rate_mirror, false, "FM4",
                    "Test aid: HalfRateMirror read as set in every scene, as the 12- and 16-car "
                    "races' scenario has it (fm4_smooth_mirror still wins), to see what it does "
                    "where no such race can be reached (the opening race, the benchmark replay)")
    .debug_only();
REXCVAR_DEFINE_INT32(fm4_debug_reflection_faces, 0, "FM4",
                     "Test aid: the reflection cube's faces a frame in every scene (1-6; "
                     "fm4_smooth_reflections still wins) - e.g. 3, a race's, in the benchmark "
                     "replay, whose scenario draws all six anyway; 0 = the game's")
    .range(0, 6)
    .debug_only();
REXCVAR_DEFINE_BOOL(fm4_debug_reflection_log, false, "FM4",
                    "Test aid: log each new combination of the reflection cube's face count "
                    "(the game's and the one drawn) and the world mode, and of the mirror's "
                    "half-rate flag (the game's and the one used)")
    .debug_only();
#endif

namespace {

// A combination seen before is not logged again (game and render threads; a few dozen at most).
void LogOnce([[maybe_unused]] uint32_t id, [[maybe_unused]] const char* what,
             [[maybe_unused]] uint32_t game, [[maybe_unused]] uint32_t used) {
#if FM4EVER_DEV_TOOLS
  if (!REXCVAR_GET(fm4_debug_reflection_log)) return;
  static std::atomic<uint32_t> seen[64] = {};
  const int32_t mode = fm4::gpu::GameWorldMode();
  const uint32_t key = (id << 24) | ((game & 0xFF) << 16) | ((used & 0xFF) << 8) |
                       (uint32_t(mode) & 0xFF);
  for (auto& slot : seen) {
    uint32_t v = slot.load(std::memory_order_relaxed);
    if (v == key) return;
    if (v == 0 && slot.compare_exchange_strong(v, key)) break;
    if (v == key) return;
  }
  REXLOG_INFO("[reflections] {}: {}, {} (world mode {})", what, game, used,
              mode);
#endif
}

}  // namespace

// 0x822E3C38 (`mr r18, r3`) and 0x82396E40 (`stw r3,6212(r31)`): r3 = the faces the reflection cube
// draws this frame (1-6), and the faces the scene setup lists objects for.
void FM4ReflectionFaces(PPCRegister& r3) {
  const uint32_t game = r3.u32;
#if FM4EVER_DEV_TOOLS
  if (const int32_t faces = REXCVAR_GET(fm4_debug_reflection_faces); faces > 0) r3.u64 = faces;
#endif
  if (REXCVAR_GET(fm4_smooth_reflections)) r3.u64 = 6;
  LogOnce(1, "cube faces (the game's, drawn)", game, r3.u32);
}

// 0x822EDFE8 (`clrlwi. r11, r3, 0x18`, after `bl sub_826D4118`): r3 = HalfRateMirror (a byte).
void FM4MirrorHalfRate(PPCRegister& r3) {
  const uint32_t game = r3.u32 & 0xFF;
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_half_rate_mirror)) r3.u64 = 1;
  if (REXCVAR_GET(fm4_debug_reflection_log)) {
    // The render state's gate bytes the skip reads next (0x822EDFF0: +0x30; 0x822EE008: +4).
    const uint8_t* mem = rex::system::kernel_state()->memory()->virtual_membase();
    uint32_t interval;
    std::memcpy(&interval, mem + 0x82D8C184, 4);
    LogOnce(3, "mirror gate (+0x30, +4)", mem[0x82D8C1B0], __builtin_bswap32(interval));
  }
#endif
  if (REXCVAR_GET(fm4_smooth_mirror)) r3.u64 = 0;
  LogOnce(2, "mirror half rate (the game's, used)", game, r3.u32 & 0xFF);
}
