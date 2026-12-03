// FM4ever Setup: which x86-64 level this PC's CPU runs, for the game code's build. Setup builds
// the game code for x86-64-v3 (AVX2, FMA, BMI1/2, F16C, LZCNT, MOVBE: Intel Haswell, 2013, and AMD
// Excavator / Zen or later) where the CPU and the operating system support it, else for x86-64-v2 as
// before; FM4ever.exe (always x86-64-v2) checks the same before it calls the game code, so an install
// built on one PC and copied to an older one stops with a message instead of an illegal instruction.
//
// Header-only and portable (Windows, Linux, macOS on x86-64; any other CPU reports kV2): CPUID for the
// instructions, XGETBV for the operating system's YMM state (AVX needs the OS to save the upper
// halves of the registers on a thread switch).
#pragma once

#include <cstdlib>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
#include <intrin.h>  // __cpuidex (MSVC and Clang for the MSVC target: <cpuid.h> would clash with it)
#else
#include <cpuid.h>
#endif
#endif

namespace fm4setup {

enum class CpuLevel : int {
  kV2 = 2,  // x86-64-v2: SSE4.2, POPCNT, CMPXCHG16B (FM4ever's own minimum)
  kV3 = 3,  // x86-64-v3: + AVX, AVX2, FMA, BMI1, BMI2, F16C, LZCNT, MOVBE, OS-enabled YMM state
};

// The level's name as Clang's -march spells it, and as expected.json keys its hashes.
inline const char* CpuLevelName(CpuLevel level) { return level == CpuLevel::kV3 ? "x86-64-v3" : "x86-64-v2"; }

namespace cpu_level_detail {
#if defined(__x86_64__) || defined(_M_X64)
inline void Cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
#if defined(_MSC_VER)
  int v[4];
  __cpuidex(v, int(leaf), int(sub));
  for (int i = 0; i < 4; ++i) r[i] = unsigned(v[i]);
#else
  __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
#endif
}
// XCR0, read only once CPUID says OSXSAVE (XGETBV faults otherwise). Inline assembly where it is
// available: the _xgetbv intrinsic needs the xsave target feature in Clang.
inline unsigned long long Xcr0() {
#if defined(__GNUC__) || defined(__clang__)
  unsigned lo, hi;
  __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
  return (unsigned long long)hi << 32 | lo;
#else
  return _xgetbv(0);
#endif
}
#endif
}  // namespace cpu_level_detail

// The higher of the two levels this CPU and operating system run. The environment variable
// FM4EVER_CPU_LEVEL=2 holds it at x86-64-v2 (a test of the fallback, or a way round a v3 build that
// misbehaves on some PC); it can only lower the level.
inline CpuLevel HostCpuLevel() {
#if defined(__x86_64__) || defined(_M_X64)
  using cpu_level_detail::Cpuid;
  if (const char* force = std::getenv("FM4EVER_CPU_LEVEL"); force && force[0] == '2' && !force[1]) {
    return CpuLevel::kV2;
  }
  unsigned r[4];
  Cpuid(0, 0, r);
  if (r[0] < 7) return CpuLevel::kV2;
  Cpuid(1, 0, r);
  constexpr unsigned kLeaf1 = 1u << 12 /* FMA */ | 1u << 22 /* MOVBE */ | 1u << 27 /* OSXSAVE */ |
                              1u << 28 /* AVX */ | 1u << 29 /* F16C */;
  if ((r[2] & kLeaf1) != kLeaf1) return CpuLevel::kV2;
  // The OS saves the SSE (bit 1) and AVX (bit 2) state.
  if ((cpu_level_detail::Xcr0() & 6) != 6) return CpuLevel::kV2;
  Cpuid(7, 0, r);
  constexpr unsigned kLeaf7 = 1u << 3 /* BMI1 */ | 1u << 5 /* AVX2 */ | 1u << 8 /* BMI2 */;
  if ((r[1] & kLeaf7) != kLeaf7) return CpuLevel::kV2;
  Cpuid(0x80000000u, 0, r);
  if (r[0] < 0x80000001u) return CpuLevel::kV2;
  Cpuid(0x80000001u, 0, r);
  if (!(r[2] & 1u << 5)) return CpuLevel::kV2;  // LZCNT (ABM)
  return CpuLevel::kV3;
#else
  return CpuLevel::kV2;
#endif
}

}  // namespace fm4setup
