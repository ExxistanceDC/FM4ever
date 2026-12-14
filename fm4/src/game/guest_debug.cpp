#include "game/guest_debug.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <atomic>
#include <iterator>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"

FM4_DEV_CVAR_BOOL(fm4_debug_guest_registers_kept_off, false, "FM4",
                  "Test aid: a guest call made from a hook on registers of its own no longer puts the "
                  "thread's registers back afterwards (0.7.6's behaviour); what a call changed is logged "
                  "either way")
    .debug_only();

// A guest call made on registers of its own leaves the thread's as it found them (guest_call.h). The
// development build compares first and logs the first calls that changed them: with the registers put
// back, those lines are the only trace of the fault (the r3 / lr a fibre left), so a session's log shows
// whether any hook still reaches one.
void fm4::guest::ThreadRegisters::PutBack(PPCContext& thread, const PPCContext& saved) {
#if FM4EVER_DEV_TOOLS
  static constexpr PPCRegister PPCContext::*kGprs[] = {
      &PPCContext::r0,  &PPCContext::r1,  &PPCContext::r2,  &PPCContext::r3,  &PPCContext::r4,  &PPCContext::r5,
      &PPCContext::r6,  &PPCContext::r7,  &PPCContext::r8,  &PPCContext::r9,  &PPCContext::r10, &PPCContext::r11,
      &PPCContext::r12, &PPCContext::r13, &PPCContext::r14, &PPCContext::r15, &PPCContext::r16, &PPCContext::r17,
      &PPCContext::r18, &PPCContext::r19, &PPCContext::r20, &PPCContext::r21, &PPCContext::r22, &PPCContext::r23,
      &PPCContext::r24, &PPCContext::r25, &PPCContext::r26, &PPCContext::r27, &PPCContext::r28, &PPCContext::r29,
      &PPCContext::r30, &PPCContext::r31};
  std::string changed;
  for (size_t i = 0; i < std::size(kGprs); ++i) {
    const uint64_t before = (saved.*kGprs[i]).u64, after = (thread.*kGprs[i]).u64;
    if (before != after) changed += fmt::format("{}r{} {:08X} -> {:08X}", changed.empty() ? "" : ", ", i,
                                                uint32_t(before), uint32_t(after));
  }
  if (saved.lr != thread.lr) {
    changed += fmt::format("{}lr {:08X} -> {:08X}", changed.empty() ? "" : ", ", uint32_t(saved.lr),
                           uint32_t(thread.lr));
  }
  if (!changed.empty()) {
    static std::atomic<uint32_t> calls{0};
    const bool kept_off = REXCVAR_GET(fm4_debug_guest_registers_kept_off);
    const uint32_t n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 20) {
      REXLOG_INFO("[guest] a guest call changed the thread's registers (call {}): {}; {}", n, changed,
                  kept_off ? "left changed (fm4_debug_guest_registers_kept_off)" : "put back");
    }
    if (kept_off) return;
  }
#endif
  thread = saved;
}

namespace fm4 {

namespace {
bool IsGuestCode(uint32_t a) { return a >= 0x82000000 && a < 0x8A000000 && (a & 3) == 0; }
bool IsGuestStack(uint32_t a) { return a >= 0x70000000 && a < 0x80000000 && (a & 3) == 0; }

// Whether 4 bytes at a guest address are mapped. The back chain of a thread's outermost frame can
// point past its stack into an unmapped page, and a fault there is a fatal "guest access
// violation" (it ended the process while reporting a lost device).
bool Readable(const uint8_t* base, uint32_t address, uint32_t bytes = 4) {
#if defined(_WIN32)
  MEMORY_BASIC_INFORMATION info{};
  if (!VirtualQuery(base + address, &info, sizeof(info))) return false;
  constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                              PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  return info.State == MEM_COMMIT && (info.Protect & kReadable) && !(info.Protect & PAGE_GUARD) &&
         reinterpret_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize >= base + address + bytes;
#else
  (void)base, (void)address, (void)bytes;
  return true;
#endif
}
}  // namespace

bool GuestReadable(const uint8_t* base, uint32_t address, uint32_t bytes) {
  return Readable(base, address, bytes);
}

std::string GuestCallStack(const PPCContext& ctx, const uint8_t* base, int max_frames) {
  std::string out = fmt::format("{:08X}", static_cast<uint32_t>(ctx.lr));
  uint32_t frame = ctx.r1.u32;
  for (int i = 1; i < max_frames && IsGuestStack(frame) && Readable(base, frame); ++i) {
    uint32_t back_chain = rex::memory::load_and_swap<uint32_t>(base + frame);
    if (!IsGuestStack(back_chain) || back_chain <= frame || !Readable(base, back_chain - 8)) break;
    uint32_t lr = rex::memory::load_and_swap<uint32_t>(base + back_chain - 8);
    if (!IsGuestCode(lr)) break;
    out += fmt::format(" <- {:08X}", lr);
    frame = back_chain;
  }
  return out;
}

std::string GuestString(const uint8_t* base, uint32_t address, size_t max_len) {
  if (!address) return "(null)";
  const char* p = reinterpret_cast<const char*>(base + address);
  size_t n = 0;
  while (n < max_len && p[n]) ++n;
  return std::string(p, n);
}

}  // namespace fm4
