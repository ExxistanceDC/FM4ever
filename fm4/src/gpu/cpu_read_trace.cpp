#include "gpu/cpu_read_trace.h"
#include "app/path_text.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>

#include <rex/logging.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

namespace fm4::gpu {

namespace {

constexpr uintptr_t kPage = 4096;
// The guest views of physical memory the game's code reads through.
constexpr uint32_t kViews[] = {0xA0000000u, 0xC0000000u, 0xE0000000u};

struct Trap {
  DWORD old_protect = 0;
  uint32_t dest = 0, length = 0;
  uint64_t frame = 0;  // of the write-back
  bool delayed = false;
  bool active = false;  // cleared by the handler (no allocation or erasing there)
};

struct Event {
  uintptr_t host = 0;
  Trap trap;
  uint8_t op = 0;  // 0 read, 1 write, 8 execute
  uint64_t rip = 0;
  uint32_t lr = 0;
  uint32_t thread = 0;
  bool guest = false;
};

SRWLOCK g_trap_lock = SRWLOCK_INIT;
std::unordered_map<uintptr_t, Trap>* g_traps = nullptr;  // host page -> trap
SRWLOCK g_event_lock = SRWLOCK_INIT;
std::vector<Event>* g_events = nullptr;  // capacity reserved up front: the handler never grows it
std::atomic<uint64_t> g_dropped{0};
uint8_t* g_virtual_base = nullptr;

LONG CALLBACK OnException(EXCEPTION_POINTERS* pointers) {
  const EXCEPTION_RECORD& record = *pointers->ExceptionRecord;
  if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  const uintptr_t address = record.ExceptionInformation[1];
  const uintptr_t page = address & ~(kPage - 1);
  Trap trap;
  AcquireSRWLockExclusive(&g_trap_lock);
  auto it = g_traps->find(page);
  if (it == g_traps->end() || !it->second.active) {
    ReleaseSRWLockExclusive(&g_trap_lock);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  trap = it->second;
  it->second.active = false;
  // Someone else changed the page's protection since (the memory tracker arming a write watch
  // makes it read-only): the fault is theirs.
  MEMORY_BASIC_INFORMATION info = {};
  if (VirtualQuery(reinterpret_cast<void*>(page), &info, sizeof(info)) != sizeof(info) ||
      info.Protect != PAGE_NOACCESS) {
    ReleaseSRWLockExclusive(&g_trap_lock);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  DWORD previous = 0;
  VirtualProtect(reinterpret_cast<void*>(page), kPage, trap.old_protect, &previous);
  ReleaseSRWLockExclusive(&g_trap_lock);

  Event event;
  event.host = address;
  event.trap = trap;
  event.op = uint8_t(record.ExceptionInformation[0]);
  event.rip = pointers->ContextRecord->Rip;
  event.thread = GetCurrentThreadId();
  auto* state = rex::runtime::ThreadState::Get();
  event.guest = state && state->context();
  event.lr = event.guest ? uint32_t(state->context()->lr) : 0;
  AcquireSRWLockExclusive(&g_event_lock);
  if (g_events->size() < g_events->capacity()) {
    g_events->push_back(event);
  } else {
    g_dropped.fetch_add(1, std::memory_order_relaxed);
  }
  ReleaseSRWLockExclusive(&g_event_lock);
  return EXCEPTION_CONTINUE_EXECUTION;
}

std::string ModuleAndRva(uint64_t address) {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(address), &module)) {
    return fmt::format("{:016X}", address);
  }
  wchar_t path[MAX_PATH];
  const DWORD n = GetModuleFileNameW(module, path, MAX_PATH);
  return fmt::format("{}+0x{:X}", fm4::PathText(std::filesystem::path(std::wstring(path, n)).filename()),
                     address - reinterpret_cast<uint64_t>(module));
}

// Command processor thread only.
struct Reader {
  uint64_t reads = 0, writes = 0, first_frame = 0, last_frame = 0, from_delayed = 0;
  uint64_t max_age = 0;  // frames between the write-back and the touch
};
std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint64_t>, Reader> g_readers;  // dest, len, lr, rip
std::map<std::pair<uint32_t, uint32_t>, uint64_t> g_writebacks;                  // dest, len -> count
uint64_t g_trapped_pages = 0;

}  // namespace

CpuReadTrace* CpuReadTrace::Install(rex::memory::Memory* memory) {
  static CpuReadTrace* trace = nullptr;
  if (trace || !memory) return trace;
  g_traps = new std::unordered_map<uintptr_t, Trap>();
  g_traps->reserve(1 << 16);
  g_events = new std::vector<Event>();
  g_events->reserve(1 << 16);
  g_virtual_base = memory->virtual_membase();
  AddVectoredExceptionHandler(1, OnException);
  trace = new CpuReadTrace(memory);
  REXLOG_INFO("[cpu-read] tracing CPU reads of resolve output (diagnostic; slower)");
  return trace;
}

void CpuReadTrace::OnWriteback(uint32_t address, uint32_t length, uint64_t frame, bool delayed) {
  if (!length || address >= 0x20000000u) return;
  ++g_writebacks[{address, length}];
  for (uint32_t view : kViews) {
    const auto host = reinterpret_cast<uintptr_t>(memory_->TranslateVirtual<uint8_t*>(view + address));
    const uintptr_t first = host & ~(kPage - 1);
    const uintptr_t end = (host + length + kPage - 1) & ~(kPage - 1);
    for (uintptr_t page = first; page < end; page += kPage) {
      AcquireSRWLockExclusive(&g_trap_lock);
      Trap& trap = (*g_traps)[page];
      if (trap.active) {
        trap.dest = address;
        trap.length = length;
        trap.frame = frame;
        trap.delayed = delayed;
        ReleaseSRWLockExclusive(&g_trap_lock);
        continue;
      }
      MEMORY_BASIC_INFORMATION info = {};
      DWORD old = 0;
      if (VirtualQuery(reinterpret_cast<void*>(page), &info, sizeof(info)) == sizeof(info) &&
          info.State == MEM_COMMIT && info.Protect != PAGE_NOACCESS &&
          !(info.Protect & PAGE_GUARD) &&
          VirtualProtect(reinterpret_cast<void*>(page), kPage, PAGE_NOACCESS, &old)) {
        trap = {old, address, length, frame, delayed, true};
        ++g_trapped_pages;
      }
      ReleaseSRWLockExclusive(&g_trap_lock);
    }
  }
}

void CpuReadTrace::OnSwap(uint64_t frame) {
  std::vector<Event> events;
  AcquireSRWLockExclusive(&g_event_lock);
  events.swap(*g_events);
  g_events->reserve(1 << 16);
  ReleaseSRWLockExclusive(&g_event_lock);
  for (const Event& e : events) {
    auto [it, fresh] = g_readers.try_emplace({e.trap.dest, e.trap.length, e.lr, e.rip});
    Reader& r = it->second;
    (e.op == 1 ? r.writes : r.reads)++;
    if (e.trap.delayed) ++r.from_delayed;
    if (fresh) r.first_frame = frame;
    r.last_frame = frame;
    r.max_age = std::max(r.max_age, frame - std::min(frame, e.trap.frame));
    // New readers are logged; the game reusing a destination's memory (a write) only counts.
    if (fresh && e.op != 1) {
      const uint32_t guest = uint32_t(e.host - reinterpret_cast<uintptr_t>(g_virtual_base));
      REXLOG_INFO(
          "[cpu-read] frame {}: {} {:08X} in resolve {:08X}+{:X} (written frame {}, {}) by {} thread "
          "{:X}, lr {:08X}, host {}",
          frame, e.op == 1 ? "write to" : e.op == 8 ? "execute at" : "read of", guest, e.trap.dest,
          e.trap.length, e.trap.frame, e.trap.delayed ? "previous copy" : "exact",
          e.guest ? "guest" : "host", e.thread, e.lr, ModuleAndRva(e.rip));
    }
  }
  if (frame % 3600 != 0) return;
  // Pages the handler released are dropped here (it only flags them).
  uint64_t active = 0;
  AcquireSRWLockExclusive(&g_trap_lock);
  for (auto it = g_traps->begin(); it != g_traps->end();) {
    if (it->second.active) {
      ++active;
      ++it;
    } else {
      it = g_traps->erase(it);
    }
  }
  ReleaseSRWLockExclusive(&g_trap_lock);
  REXLOG_INFO("[cpu-read] frame {}: {} destinations written back, {} pages armed so far ({} armed "
              "now), {} reader combinations, {} events dropped",
              frame, g_writebacks.size(), g_trapped_pages, active, g_readers.size(),
              g_dropped.load());
  // Per destination the CPU read: how often, and how often the bytes were the previous copy.
  struct Destination {
    uint64_t reads = 0, from_delayed = 0, first_frame = ~0ull, last_frame = 0, max_age = 0;
    std::vector<uint32_t> lrs;
  };
  std::map<std::pair<uint32_t, uint32_t>, Destination> read;
  for (const auto& [key, r] : g_readers) {
    const auto& [dest, length, lr, rip] = key;
    if (!r.reads) continue;
    Destination& d = read[{dest, length}];
    d.reads += r.reads;
    d.from_delayed += r.from_delayed;
    d.first_frame = std::min(d.first_frame, r.first_frame);
    d.last_frame = std::max(d.last_frame, r.last_frame);
    d.max_age = std::max(d.max_age, r.max_age);
    if (d.lrs.size() < 4 && std::find(d.lrs.begin(), d.lrs.end(), lr) == d.lrs.end()) {
      d.lrs.push_back(lr);
    }
  }
  uint64_t one_off = 0;
  for (const auto& [key, d] : read) {
    const uint64_t writebacks = g_writebacks[key];
    if (writebacks <= 1 && !d.from_delayed) {
      ++one_off;  // read once, exactly: the race-load buffers
      continue;
    }
    std::string lrs;
    for (uint32_t lr : d.lrs) lrs += fmt::format("{}{:08X}", lrs.empty() ? "" : ",", lr);
    REXLOG_INFO("[cpu-read]   {:08X}+{:X}: {} write-backs, {} page reads ({} of a previous copy), "
                "frames {}-{}, max age {}, lr {}",
                key.first, key.second, writebacks, d.reads, d.from_delayed, d.first_frame,
                d.last_frame, d.max_age, lrs);
  }
  REXLOG_INFO("[cpu-read]   and {} destinations resolved once and read exactly", one_off);
}

}  // namespace fm4::gpu
