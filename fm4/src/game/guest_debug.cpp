#include "game/guest_debug.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <fmt/format.h>

#include <rex/memory/utils.h>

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
