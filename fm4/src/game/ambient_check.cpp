// A check of the scene's ambient light at each scene load (once the car came out magenta
// in the career home).
//
// What the game does (default.xex 0.0.4.8, from FM4ever's own analysis): sub_828DE830 (r3 the scene, r4
// the probe, r5 the output) locks the scene's ambient probe - a 256x128 float16 panorama of the
// scene rendered and resolved at its load (0x1C0C1000) - through sub_826E4C00 (lock rectangle at
// its r1+96: pitch in bytes, +100 the pointer), sums it into second-order spherical harmonics
// (loops over 128 rows, 256 columns) and stores them at r5: three vec4 of floats (red, green,
// blue; big-endian), which become the vertex shader constants c37-c39. Normal values are about
// 0.1 (e.g. 0.13, -0.07, -0.02, 0.002); the bad load had red = blue = (5.69, -1.74, 0, 0), green 0.
//
// Always: one warning when a result is implausible (a component beyond +-2 or not finite). With
// fm4_debug_ambient_check every load is logged, with the panorama's statistics, and an implausible
// one's panorama is written next to the log (ambient-probe-<frame>.bin, raw bytes as the CPU read
// them, pitch in the log line).
//
// Guard (a bug fix of the port, not an enhancement): a result that is broken beyond doubt - not
// finite, a component beyond +-8, or no green at all while red or blue is lit, as in the report -
// is replaced with the last plausible result of an earlier load (the same scene before, in the
// report's case: the career home before the options). Normal results are untouched.
//
// Why (reproduced on a copy of a career save): the caller sub_828DEC68 renders the
// probe (scene vtable +196) and then computes from it (+200, this function). At every homespace
// change it runs twice: first while the new scene is not ready, when the whole panorama is one
// colour, (32, 0, 32) - giving red = blue = (3.34, -1.02, 0, 0), green 0, the report's values up to
// the scene's brightness scale - and again 7-15 frames later with the real scene, which overwrites
// it (same output). Seen with the native renderer (readback fast and full) and with Xenos alike, so
// it is the game's own sequence, not a write-back fault. When the second pass does not come, as
// in the report, the magenta result stays: the guard turns it into the last good one instead.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

#include "game/aspect.h"
#include "app/dev_tools.h"
#include "app/path_text.h"

FM4_DEV_CVAR_BOOL(fm4_debug_ambient_check, false, "FM4",
                  "Test aid: log the ambient light (spherical harmonics) the game "
                  "computes at every scene load, with its probe panorama's statistics")
    .debug_only();
FM4_DEV_CVAR_INT32(fm4_debug_ambient_break, 0, "FM4",
                   "Test aid: the Nth scene load's ambient light is overwritten with the "
                   "reported magenta values before the check, to see the guard replace it "
                   "(0 = off)")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_ambient_guard, true, "FM4",
                  "Test aid: false = a broken scene ambient light is only logged, not "
                  "replaced (the original behaviour)")
    .debug_only();

REX_EXTERN(__imp__sub_828DE830);  // the scene's ambient light from its probe (scene, probe, out)

namespace {

float Half(uint16_t h) {
  const int exponent = (h >> 10) & 31, mantissa = h & 1023;
  float value;
  if (exponent == 0) {
    value = std::ldexp(float(mantissa), -24);
  } else if (exponent == 31) {
    value = mantissa ? NAN : INFINITY;
  } else {
    value = std::ldexp(float(mantissa | 1024), exponent - 25);
  }
  return (h & 0x8000) ? -value : value;
}

// The panorama's per-channel range and mean, its non-finite texels, and the texels shaped like the
// bad result (green 0, red = blue, not 0).
std::string ProbeStats(const uint8_t* base, uint32_t pointer, uint32_t pitch) {
  constexpr uint32_t kWidth = 256, kHeight = 128;
  if (!pointer || pitch < kWidth * 8 || pitch > 65536) {
    return fmt::format("probe {:08X} pitch {}: not read", pointer, pitch);
  }
  float lo[4] = {INFINITY, INFINITY, INFINITY, INFINITY};
  float hi[4] = {-INFINITY, -INFINITY, -INFINITY, -INFINITY};
  double sum[4] = {};
  uint32_t non_finite = 0, magenta = 0;
  for (uint32_t y = 0; y < kHeight; ++y) {
    const uint8_t* row = base + pointer + y * pitch;
    for (uint32_t x = 0; x < kWidth; ++x) {
      float c[4];
      for (int i = 0; i < 4; ++i) {
        c[i] = Half(rex::memory::load_and_swap<uint16_t>(row + x * 8 + i * 2));
        if (!std::isfinite(c[i])) {
          ++non_finite;
          continue;
        }
        lo[i] = std::min(lo[i], c[i]);
        hi[i] = std::max(hi[i], c[i]);
        sum[i] += c[i];
      }
      if (c[1] == 0 && c[0] == c[2] && c[0] != 0) ++magenta;
    }
  }
  constexpr double kTexels = double(kWidth) * kHeight;
  return fmt::format(
      "probe {:08X} pitch {}: r {:.3g}..{:.3g} ({:.3g}) g {:.3g}..{:.3g} ({:.3g}) b {:.3g}..{:.3g} "
      "({:.3g}) a {:.3g}..{:.3g}; {} non-finite, {} green-0 red=blue",
      pointer, pitch, lo[0], hi[0], sum[0] / kTexels, lo[1], hi[1], sum[1] / kTexels, lo[2], hi[2],
      sum[2] / kTexels, lo[3], hi[3], non_finite, magenta);
}

void WriteProbe(const uint8_t* base, uint32_t pointer, uint32_t pitch, uint32_t frame) {
  if (!pointer || pitch > 65536) return;
  std::filesystem::path dir = std::filesystem::path(rex::cvar::GetFlagByName("log_file")).parent_path();
  const std::filesystem::path path = dir / fmt::format("ambient-probe-{}.bin", frame);
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(base + pointer), std::streamsize(pitch) * 128);
  if (file) REXLOG_INFO("[ambient] wrote {}", fm4::PathText(path));
}

}  // namespace

REX_HOOK_RAW(sub_828DE830) {
  const uint32_t out = ctx.r5.u32;
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  // The function's frame (stwu r1,-624(r1)), still intact when it returns: its lock rectangle.
  const uint32_t frame_base = ctx.r1.u32 - 624;
  __imp__sub_828DE830(ctx, base);

  static std::atomic<uint32_t> loads{0};
  const uint32_t load = loads.fetch_add(1, std::memory_order_relaxed) + 1;
  if (const int32_t n = REXCVAR_GET(fm4_debug_ambient_break); n > 0 && uint32_t(n) == load) {
    constexpr float kReported[12] = {5.69f, -1.74f, 0, 0, 0, 0, 0, 0, 5.69f, -1.74f, 0, 0};
    for (int i = 0; i < 12; ++i) {
      rex::memory::store_and_swap<float>(base + out + i * 4, kReported[i]);
    }
  }
  std::array<float, 12> sh;
  bool plausible = true, broken = false;
  for (int i = 0; i < 12; ++i) {
    sh[i] = rex::memory::load_and_swap<float>(base + out + i * 4);
    if (!std::isfinite(sh[i]) || std::fabs(sh[i]) > 2.0f) plausible = false;
    if (!std::isfinite(sh[i]) || std::fabs(sh[i]) > 8.0f) broken = true;
  }
  const bool no_green = sh[4] == 0 && sh[5] == 0 && sh[6] == 0 && sh[7] == 0;
  if (no_green && (std::fabs(sh[0]) > 0.5f || std::fabs(sh[8]) > 0.5f)) broken = true;
  static std::mutex last_mutex;
  static std::array<float, 12> last_good;
  static uint32_t last_good_frame = 0;  // 0: none yet
  const uint32_t frame = fm4::aspect::RenderFrame();
  std::array<float, 12> replacement;
  uint32_t replacement_frame = 0;
  {
    std::lock_guard lock(last_mutex);
    if (plausible && !broken) {
      last_good = sh;
      last_good_frame = frame ? frame : 1;
    } else if (broken && last_good_frame && REXCVAR_GET(fm4_debug_ambient_guard)) {
      replacement = last_good;
      replacement_frame = last_good_frame;
    }
  }
  const bool verbose = REXCVAR_GET(fm4_debug_ambient_check);
  if (plausible && !verbose) return;
  const std::string values = fmt::format(
      "r ({:.3g}, {:.3g}, {:.3g}, {:.3g}) g ({:.3g}, {:.3g}, {:.3g}, {:.3g}) b ({:.3g}, {:.3g}, "
      "{:.3g}, {:.3g})",
      sh[0], sh[1], sh[2], sh[3], sh[4], sh[5], sh[6], sh[7], sh[8], sh[9], sh[10], sh[11]);
  if (!plausible) {
    REXLOG_WARN("[ambient] render frame {}: implausible scene ambient light {} (from {:08X}){}",
                frame, values, lr,
                replacement_frame
                    ? fmt::format("; replaced with the one of render frame {}", replacement_frame)
                    : std::string(broken ? "; no earlier one to replace it with" : ""));
    if (replacement_frame) {
      for (int i = 0; i < 12; ++i) {
        rex::memory::store_and_swap<float>(base + out + i * 4, replacement[i]);
      }
    }
  }
  if (!verbose) return;
  const uint32_t pitch = rex::memory::load_and_swap<uint32_t>(base + frame_base + 96);
  const uint32_t pointer = rex::memory::load_and_swap<uint32_t>(base + frame_base + 100);
  REXLOG_INFO("[ambient] load {} render frame {}{}: {} into {:08X} (from {:08X}); {}", load, frame,
              plausible ? "" : " BAD", values, out, lr, ProbeStats(base, pointer, pitch));
  if (!plausible) WriteProbe(base, pointer, pitch, frame);
}
