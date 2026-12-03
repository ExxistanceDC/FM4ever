// Calling guest code from a hook: big-endian loads and stores, and a register set of its own with
// scratch memory on the guest stack (pc_settings_menu.cpp, benchmark.cpp).
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string_view>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

REX_EXTERN(sub_82853370);  // operator new(size)
REX_EXTERN(sub_822CC078);  // CUserString::CUserString(const wchar_t*, int length)
REX_EXTERN(sub_828DE280);  // IDisplayString AddRef
REX_EXTERN(sub_824B0F20);  // IDisplayString Release

namespace fm4::guest {

inline uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

inline void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, 4);
}

// Calls into guest code from a hook with its own registers, and scratch memory on the guest stack
// below the hook's frame (free: the hooked function would have used it itself).
class Guest {
 public:
  Guest(PPCContext& parent, uint8_t* base) : base_(base) {
    ctx_.r13 = parent.r13;
    ctx_.fpscr = parent.fpscr;
    scratch_top_ = (parent.r1.u32 - 0x200) & ~0xFu;
    scratch_ = scratch_top_;
    ctx_.r1.u32 = scratch_top_ - kScratchBytes - 0x100;
  }

  uint8_t* base() const { return base_; }

  uint32_t Call(PPCFunc* fn, std::initializer_list<uint32_t> args, double f1 = 0.0) {
    PPCRegister* regs[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6, &ctx_.r7, &ctx_.r8, &ctx_.r9,
                           &ctx_.r10};
    size_t i = 0;
    for (uint32_t a : args) regs[i++]->u64 = a;
    ctx_.f1.f64 = f1;
    const uint32_t r1 = ctx_.r1.u32;
    fn(ctx_, base_);
    ctx_.r1.u32 = r1;
    return ctx_.r3.u32;
  }

  // A virtual call: slot `offset` of the object's vtable.
  uint32_t CallVirtual(uint32_t object, uint32_t offset, std::initializer_list<uint32_t> args) {
    const uint32_t fn = Load32(base_, Load32(base_, object) + offset);
    return Call(rex::runtime::ResolveIndirectFunction(fn), args);
  }

  // Scratch bytes (valid until Reset).
  uint32_t Alloc(uint32_t bytes) {
    scratch_ = (scratch_ - bytes) & ~0x7u;
    return scratch_;
  }
  void Reset() { scratch_ = scratch_top_; }

  // A new CUserString holding `text`, with one reference owned by the caller.
  uint32_t String(std::string_view text) {
    const uint32_t buffer = Alloc(uint32_t(text.size() + 1) * 2);
    for (size_t i = 0; i <= text.size(); ++i) {
      const uint16_t c = i < text.size() ? uint16_t(uint8_t(text[i])) : 0;
      base_[buffer + 2 * i] = uint8_t(c >> 8);
      base_[buffer + 2 * i + 1] = uint8_t(c);
    }
    const uint32_t string = Call(sub_82853370, {0x10});
    Call(sub_822CC078, {string, buffer, 0xFFFFFFFFu});
    Call(sub_828DE280, {string});
    Reset();
    return string;
  }
  void Release(uint32_t display_string) { Call(sub_824B0F20, {display_string}); }

  // A TRef<IDisplayString> slot in scratch memory holding `string` (no reference change).
  uint32_t Slot(uint32_t string) {
    const uint32_t slot = Alloc(4);
    Store32(base_, slot, string);
    return slot;
  }

 private:
  static constexpr uint32_t kScratchBytes = 0x800;
  PPCContext ctx_{};
  uint8_t* base_;
  uint32_t scratch_top_ = 0, scratch_ = 0;
};

}  // namespace fm4::guest
