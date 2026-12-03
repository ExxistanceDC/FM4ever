// The few Win32 calls FM4ever's own code makes (timing, waits, a memory query), for the Linux build.
// Included in place of <windows.h> only where _WIN32 is not defined, so the Windows build never sees it.
//
// The clocks: QueryPerformanceCounter counts nanoseconds of CLOCK_MONOTONIC (frequency 10^9), the unit every file
// shares, as they share QPC ticks on Windows. QueryThreadCycleTime gives the thread's CPU time in TSC ticks, as
// Windows does, so the callers' TSC-based conversions hold.
//
// Keys (GetAsyncKeyState), the foreground window and sounds (PlaySoundW) come from SDL, the SDK's copy.
#pragma once

#if defined(_WIN32)
#error "win32_shim.h is for builds without Windows"
#endif

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>

#include <SDL3/SDL.h>  // keys, the focused window and sounds

#include "app/sdl_sound.h"

using BOOL = int;
using DWORD = uint32_t;
using LONG = int32_t;
using ULONG = uint32_t;
using ULONG64 = uint64_t;
using SIZE_T = size_t;
using HANDLE = void*;
using HWND = void*;
using LPCWSTR = const wchar_t*;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
union LARGE_INTEGER {
  int64_t QuadPart;
};
struct FILETIME {
  DWORD dwLowDateTime;
  DWORD dwHighDateTime;
};

namespace fm4::win32_shim {

inline int64_t MonotonicNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// The wall clock in nanoseconds since 1601-01-01 (FILETIME's epoch).
inline int64_t WallNs() {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t(ts.tv_sec) + 11644473600LL) * 1000000000 + ts.tv_nsec;
}

// When the process started, near enough: at static initialisation.
inline const int64_t g_process_start_wall_ns = WallNs();

inline int64_t ThreadCpuNs() {
  timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// TSC ticks per nanosecond, measured once over 2 ms.
inline double TscPerNs() {
  static const double rate = [] {
    const int64_t n0 = MonotonicNs();
    const uint64_t t0 = __rdtsc();
    while (MonotonicNs() - n0 < 2000000) _mm_pause();
    const int64_t n1 = MonotonicNs();
    const uint64_t t1 = __rdtsc();
    return double(t1 - t0) / double(n1 - n0);
  }();
  return rate;
}

inline void To100ns(int64_t ns, FILETIME* out) {
  const uint64_t v = uint64_t(ns / 100);
  out->dwLowDateTime = DWORD(v);
  out->dwHighDateTime = DWORD(v >> 32);
}

inline void TimevalTo100ns(const timeval& tv, FILETIME* out) {
  To100ns(int64_t(tv.tv_sec) * 1000000000 + int64_t(tv.tv_usec) * 1000, out);
}

// An event or a waitable timer behind a HANDLE.
struct WaitObject {
  enum Kind { kEvent, kTimer } kind;
  bool manual_reset = false;
  bool signalled = false;
  int64_t due_ns = 0;  // a timer's deadline (CLOCK_MONOTONIC)
  std::mutex mutex;
  std::condition_variable cv;
};

}  // namespace fm4::win32_shim

inline BOOL QueryPerformanceCounter(LARGE_INTEGER* v) {
  v->QuadPart = fm4::win32_shim::MonotonicNs();
  return TRUE;
}
inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* v) {
  v->QuadPart = 1000000000;
  return TRUE;
}
inline uint64_t GetTickCount64() { return uint64_t(fm4::win32_shim::MonotonicNs() / 1000000); }
inline DWORD GetCurrentThreadId() { return DWORD(syscall(SYS_gettid)); }
inline DWORD GetCurrentProcessId() { return DWORD(getpid()); }
// Pseudo handles, as Windows': only ever the calling thread / process.
inline HANDLE GetCurrentThread() { return reinterpret_cast<HANDLE>(intptr_t(-2)); }
inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(intptr_t(-1)); }

inline BOOL QueryThreadCycleTime(HANDLE, ULONG64* cycles) {
  *cycles = ULONG64(double(fm4::win32_shim::ThreadCpuNs()) * fm4::win32_shim::TscPerNs());
  return TRUE;
}

inline BOOL GetThreadTimes(HANDLE, FILETIME* creation, FILETIME* exit, FILETIME* kernel, FILETIME* user) {
  rusage u{};
  if (getrusage(RUSAGE_THREAD, &u) != 0) return FALSE;
  *creation = {};
  *exit = {};
  fm4::win32_shim::TimevalTo100ns(u.ru_stime, kernel);
  fm4::win32_shim::TimevalTo100ns(u.ru_utime, user);
  return TRUE;
}

inline void GetSystemTimeAsFileTime(FILETIME* out) {
  fm4::win32_shim::To100ns(fm4::win32_shim::WallNs(), out);
}

inline BOOL GetProcessTimes(HANDLE, FILETIME* creation, FILETIME* exit, FILETIME* kernel, FILETIME* user) {
  rusage u{};
  if (getrusage(RUSAGE_SELF, &u) != 0) return FALSE;
  fm4::win32_shim::To100ns(fm4::win32_shim::g_process_start_wall_ns, creation);
  *exit = {};
  fm4::win32_shim::TimevalTo100ns(u.ru_stime, kernel);
  fm4::win32_shim::TimevalTo100ns(u.ru_utime, user);
  return TRUE;
}

inline void Sleep(DWORD ms) {
  if (ms == 0) {
    sched_yield();
    return;
  }
  timespec ts{time_t(ms / 1000), long(ms % 1000) * 1000000};
  while (nanosleep(&ts, &ts) != 0) {
  }
}

// Events and waitable timers.
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#define TIMER_ALL_ACCESS 0x001F0003u

inline HANDLE CreateEventW(void*, BOOL manual_reset, BOOL initial_state, const wchar_t*) {
  auto* o = new fm4::win32_shim::WaitObject{fm4::win32_shim::WaitObject::kEvent};
  o->manual_reset = manual_reset != FALSE;
  o->signalled = initial_state != FALSE;
  return o;
}
inline BOOL SetEvent(HANDLE h) {
  auto* o = static_cast<fm4::win32_shim::WaitObject*>(h);
  {
    std::lock_guard lock(o->mutex);
    o->signalled = true;
  }
  if (o->manual_reset) {
    o->cv.notify_all();
  } else {
    o->cv.notify_one();
  }
  return TRUE;
}
inline BOOL ResetEvent(HANDLE h) {
  auto* o = static_cast<fm4::win32_shim::WaitObject*>(h);
  std::lock_guard lock(o->mutex);
  o->signalled = false;
  return TRUE;
}
inline HANDLE CreateWaitableTimerExW(void*, const wchar_t*, DWORD, DWORD) {
  return new fm4::win32_shim::WaitObject{fm4::win32_shim::WaitObject::kTimer};
}
// Relative due times only (negative, in 100 ns units), as FM4ever's callers use; no period, no completion routine.
inline BOOL SetWaitableTimerEx(HANDLE h, const LARGE_INTEGER* due, LONG, void*, void*, void*, ULONG) {
  if (due->QuadPart >= 0) return FALSE;
  auto* o = static_cast<fm4::win32_shim::WaitObject*>(h);
  std::lock_guard lock(o->mutex);
  o->due_ns = fm4::win32_shim::MonotonicNs() + (-due->QuadPart) * 100;
  o->signalled = false;
  return TRUE;
}
inline DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
  auto* o = static_cast<fm4::win32_shim::WaitObject*>(h);
  const int64_t now = fm4::win32_shim::MonotonicNs();
  const int64_t limit = ms == INFINITE ? INT64_MAX : now + int64_t(ms) * 1000000;
  if (o->kind == fm4::win32_shim::WaitObject::kTimer) {
    int64_t due;
    {
      std::lock_guard lock(o->mutex);
      due = o->due_ns;
    }
    const int64_t until = std::min(due, limit);
    timespec ts{time_t(until / 1000000000), long(until % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) != 0) {
    }
    return until == due ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
  }
  std::unique_lock lock(o->mutex);
  const auto ready = [o] { return o->signalled; };
  if (ms == INFINITE) {
    o->cv.wait(lock, ready);
  } else if (!o->cv.wait_for(lock, std::chrono::milliseconds(ms), ready)) {
    return WAIT_TIMEOUT;
  }
  if (!o->manual_reset) o->signalled = false;
  return WAIT_OBJECT_0;
}
inline BOOL CloseHandle(HANDLE h) {
  delete static_cast<fm4::win32_shim::WaitObject*>(h);
  return TRUE;
}

// A thread's name (only the calling thread's, as its callers use it; Linux keeps 15 characters).
inline long SetThreadDescription(HANDLE, const wchar_t* name) {
  char narrow[16] = {};
  for (int i = 0; i < 15 && name && name[i]; ++i) narrow[i] = char(name[i]);
  pthread_setname_np(pthread_self(), narrow);
  return 0;
}

// The CRT's localtime_s (MSVC's argument order).
inline int localtime_s(std::tm* out, const std::time_t* t) { return localtime_r(t, out) ? 0 : 1; }

// MSVC's __cpuid(int[4], leaf).
inline void __cpuid(int regs[4], int leaf) {
  unsigned a, b, c, d;
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(0));
  regs[0] = int(a);
  regs[1] = int(b);
  regs[2] = int(c);
  regs[3] = int(d);
}

// Keys and the foreground window, from SDL (one copy, in the runtime, initialized by the SDK): a key is down while
// SDL's keyboard state says so (it follows FM4ever's own windows only); the "foreground window" is the FM4ever window
// with the keyboard focus, null when none has it.
#define VK_ESCAPE 0x1B
inline short GetAsyncKeyState(int vk) {
  if (vk != VK_ESCAPE || !SDL_WasInit(SDL_INIT_VIDEO)) return 0;
  int count = 0;
  const bool* keys = SDL_GetKeyboardState(&count);
  return keys && SDL_SCANCODE_ESCAPE < count && keys[SDL_SCANCODE_ESCAPE] ? short(0x8000) : short(0);
}
inline HWND GetForegroundWindow() { return SDL_WasInit(SDL_INIT_VIDEO) ? HWND(SDL_GetKeyboardFocus()) : nullptr; }
inline DWORD GetWindowThreadProcessId(HWND hwnd, DWORD* pid) {
  if (pid) *pid = hwnd ? DWORD(getpid()) : 0;
  return 0;
}

// PlaySoundW, as FM4ever's callers use it: a WAV file in memory played once (SND_MEMORY | SND_ASYNC), or null to stop
// the one playing. Through SDL's audio, one sound at a time and safe across the audio driver's restarts of SDL's audio
// (app/sdl_sound.h); the caller keeps the memory until it is stopped, as with Windows' (the samples are copied into
// SDL's stream here anyway).
#define SND_MEMORY 0x0004u
#define SND_ASYNC 0x0001u
#define SND_NODEFAULT 0x0002u
#define SND_PURGE 0x0040u
namespace fm4::win32_shim {
inline fm4::SdlSound& Sound() {
  static fm4::SdlSound sound;
  return sound;
}
}  // namespace fm4::win32_shim
inline BOOL PlaySoundW(const void* sound, void*, DWORD flags) {
  if (!sound || !(flags & SND_MEMORY)) {
    fm4::win32_shim::Sound().Stop();
    return TRUE;
  }
  const auto* bytes = static_cast<const uint8_t*>(sound);
  // RIFF size + 8: the whole file.
  const size_t size = 8 + (size_t(bytes[4]) | size_t(bytes[5]) << 8 | size_t(bytes[6]) << 16 | size_t(bytes[7]) << 24);
  return fm4::win32_shim::Sound().Play(sound, size) ? TRUE : FALSE;
}

// VirtualQuery from /proc/self/maps: a mapped range is committed (MEM_COMMIT) with its protection; a range mapped
// without access is reserved; a gap is free.
#define MEM_COMMIT 0x00001000u
#define MEM_RESERVE 0x00002000u
#define MEM_FREE 0x00010000u
#define PAGE_NOACCESS 0x01u
#define PAGE_READONLY 0x02u
#define PAGE_READWRITE 0x04u
#define PAGE_WRITECOPY 0x08u
#define PAGE_EXECUTE 0x10u
#define PAGE_EXECUTE_READ 0x20u
#define PAGE_EXECUTE_READWRITE 0x40u
#define PAGE_EXECUTE_WRITECOPY 0x80u
#define PAGE_GUARD 0x100u
struct MEMORY_BASIC_INFORMATION {
  void* BaseAddress;
  void* AllocationBase;
  DWORD AllocationProtect;
  SIZE_T RegionSize;
  DWORD State;
  DWORD Protect;
  DWORD Type;
};
inline SIZE_T VirtualQuery(const void* address, MEMORY_BASIC_INFORMATION* info, SIZE_T size) {
  if (size < sizeof(MEMORY_BASIC_INFORMATION)) return 0;
  const uintptr_t page = uintptr_t(address) & ~uintptr_t(0xFFF);
  FILE* maps = std::fopen("/proc/self/maps", "r");
  if (!maps) return 0;
  uintptr_t next_start = UINTPTR_MAX;
  char line[512];
  bool found = false;
  while (std::fgets(line, sizeof(line), maps)) {
    unsigned long long lo = 0, hi = 0;
    char perms[5] = {};
    if (std::sscanf(line, "%llx-%llx %4s", &lo, &hi, perms) != 3) continue;
    if (page >= uintptr_t(hi)) continue;
    if (page < uintptr_t(lo)) {
      next_start = std::min(next_start, uintptr_t(lo));
      continue;
    }
    const bool r = perms[0] == 'r', w = perms[1] == 'w', x = perms[2] == 'x';
    DWORD protect = PAGE_NOACCESS;
    if (x) {
      protect = w ? PAGE_EXECUTE_READWRITE : (r ? PAGE_EXECUTE_READ : PAGE_EXECUTE);
    } else if (r) {
      protect = w ? PAGE_READWRITE : PAGE_READONLY;
    }
    *info = {};
    info->BaseAddress = reinterpret_cast<void*>(page);
    info->AllocationBase = reinterpret_cast<void*>(uintptr_t(lo));
    info->RegionSize = SIZE_T(uintptr_t(hi) - page);
    info->State = (r || w || x) ? MEM_COMMIT : MEM_RESERVE;
    info->Protect = (r || w || x) ? protect : 0;
    info->AllocationProtect = protect;
    found = true;
    break;
  }
  std::fclose(maps);
  if (!found) {
    *info = {};
    info->BaseAddress = reinterpret_cast<void*>(page);
    info->RegionSize = SIZE_T((next_start == UINTPTR_MAX ? page + 0x10000 : next_start) - page);
    info->State = MEM_FREE;
    info->Protect = PAGE_NOACCESS;
  }
  return sizeof(MEMORY_BASIC_INFORMATION);
}
