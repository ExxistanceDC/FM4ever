// The game's LZX decoder (XMemDecompress, the "method 21" of Forza's zips) turns a corrupt block into
// an access violation instead of an error (45 at Free Play car select).
//
// A block's trees start with a pre-tree: 20 code lengths of 4 bits each. sub_82C92848 reads them and
// builds the pre-tree's decode table with sub_82C92EF0(ctx, symbols, lengths, table bits, table,
// tree), which checks that the lengths fill the code space exactly and returns 0 when they do not -
// only possible with a corrupt or misaligned bit stream. sub_82C92848 ignores that result (its two
// sibling calls in sub_82C92D88, for the main and length trees, do check it) and decodes through the
// table left unbuilt: uninitialized stack, whose symbols index past the 20 lengths (the crash read
// lengths[0x67A0]).
//
// The fix, in two parts:
//   - When that build fails, the table is filled with symbol 0 (valid, no tree walk) and the decoder's
//     error flag ctx+0x2EB7 is set, the flag sub_82C92848 already raises when the input runs out; it
//     then stops at its next check (before writing any code length) and returns 0.
//   - sub_82C92848 is then run again from the bit-stream state it started with (input cursor
//     ctx+0x2B04, bit buffer +0x2EB0, bit count +0x2EB4, flag +0x2EB7; the bit reader sub_82C8FA28
//     uses nothing else), up to kRetries times with a short pause. A momentary corruption - the
//     bytes or the context changed by another thread - then decodes as it should; a lasting one
//     ends as a decompression error (sub_82C92D88 fails), not a crash. A forced failure on the race
//     load showed what the game makes of that error: the loading screen waits for ever.
// Valid input is untouched; the log says which case happened.
//
// What corrupted the input is not known (not the reads: NtReadFile completes before returning; not
// a GPU write-back: the buffers are in the virtual heap). One suspect is two threads in one decoder
// context, so XMemDecompressStream (sub_82C84CC8, r3 = the context) also logs any context entered
// by a second thread while the first is still in it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/thread_state.h>
#include <rex/thread/global_lock_stats.h>
#include <vector>
#include "app/dev_tools.h"
#include "game/lzx_stats.h"

FM4_DEV_CVAR_INT32(fm4_debug_lzx_fail_pretree, 0, "FM4",
                   "Test runs: treat the Nth LZX pre-tree build of the session as corrupt (0 = "
                   "never), to exercise the decoder guard (retry, then error)");
FM4_DEV_CVAR_INT32(fm4_debug_lzx_fail_pretree_count, 1, "FM4",
                   "Test runs, with fm4_debug_lzx_fail_pretree: how many builds in a row fail "
                   "(1 = only the first attempt: the retry recovers; more than the retries: an "
                   "error)");

REX_EXTERN(__imp__sub_82C92EF0);
REX_EXTERN(__imp__sub_82C92848);
REX_EXTERN(__imp__sub_82C84CC8);

namespace {

constexpr uint32_t kPretreeSymbols = 20, kPretreeTableBits = 8;
constexpr uint32_t kErrorFlag = 0x2EB7;                       // u8: input exhausted / error
constexpr uint32_t kInputCursor = 0x2B04, kInputEnd = 0x2B08;  // bit-stream bytes still to read
constexpr uint32_t kBitBuffer = 0x2EB0, kBitCount = 0x2EB4;   // u32, s8
constexpr int kRetries = 3;

// Set by the table build when it turned a failed pre-tree into the error flag (same host thread
// as the sub_82C92848 call around it).
thread_local bool t_pretree_failed = false;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

uint32_t GuestThread() {
  auto* state = rex::runtime::ThreadState::Get();
  return state ? state->thread_id() : 0;
}

std::atomic<uint32_t> g_pretrees{0};
std::atomic<uint32_t> g_logged{0};

std::mutex g_mutex;
std::unordered_map<uint32_t, uint32_t> g_active;  // decoder context -> guest thread inside it
std::atomic<uint32_t> g_shared_logged{0};

}  // namespace

// Decode-table build (r3 ctx, r4 symbols, r5 lengths, r6 table bits, r7 table, r8 tree) -> 1 / 0.
REX_HOOK_RAW(sub_82C92EF0) {
  const uint32_t decoder = ctx.r3.u32, symbols = ctx.r4.u32, lengths = ctx.r5.u32;
  const uint32_t table_bits = ctx.r6.u32 & 0xFF, table = ctx.r7.u32;
  __imp__sub_82C92EF0(ctx, base);
  if (symbols != kPretreeSymbols || table_bits != kPretreeTableBits) return;  // checked by the caller
  const uint32_t n = g_pretrees.fetch_add(1) + 1;
  const int32_t forced = REXCVAR_GET(fm4_debug_lzx_fail_pretree);
  const int32_t forced_count = std::max(1, REXCVAR_GET(fm4_debug_lzx_fail_pretree_count));
  const bool force = forced > 0 && n >= uint32_t(forced) && n < uint32_t(forced) + uint32_t(forced_count);
  if (forced > 0 && n % 500 == 0) REXLOG_INFO("[lzx] pre-tree #{}", n);  // to aim the forced failure
  if (ctx.r3.u32 != 0 && !force) return;
  // The table: 1 << 8 entries of a big-endian 16-bit symbol; 0 is a leaf with a real length.
  std::memset(base + table, 0, size_t(2) << table_bits);
  base[decoder + kErrorFlag] = 1;
  ctx.r3.u64 = 0;
  t_pretree_failed = true;
  if (g_logged.fetch_add(1) < 40) {
    std::string lens;
    for (uint32_t i = 0; i < symbols; ++i) lens += fmt::format("{}{}", i ? " " : "", base[lengths + i]);
    REXLOG_WARN("[lzx] {}pre-tree #{} with invalid code lengths [{}] (decoder {:08X}, guest thread "
                "{:X}, input {:08X}..{:08X}); the game would crash here",
                force ? "forced: " : "", n, lens, decoder, GuestThread(),
                Load32(base, decoder + kInputCursor), Load32(base, decoder + kInputEnd));
  }
}

// Read a tree's code lengths through its pre-tree (r3 ctx, r4 symbols, r5 lengths, r6 ...) -> 1 / 0:
// run again from its starting bit-stream state when its pre-tree was invalid.
REX_HOOK_RAW(sub_82C92848) {
  const uint32_t decoder = ctx.r3.u32;
  const uint64_t args[4] = {ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.r6.u64};
  uint8_t state[10];
  std::memcpy(state, base + decoder + kInputCursor, 4);
  std::memcpy(state + 4, base + decoder + kBitBuffer, 4);
  state[8] = base[decoder + kBitCount];
  state[9] = base[decoder + kErrorFlag];
  for (int attempt = 0;; ++attempt) {
    t_pretree_failed = false;
    ctx.r3.u64 = args[0];
    ctx.r4.u64 = args[1];
    ctx.r5.u64 = args[2];
    ctx.r6.u64 = args[3];
    __imp__sub_82C92848(ctx, base);
    if (!t_pretree_failed) {
      if (attempt > 0) {
        REXLOG_WARN("[lzx] decoder {:08X}: pre-tree read again {} time(s) and valid: the corruption "
                    "was momentary",
                    decoder, attempt);
      }
      return;
    }
    if (attempt == kRetries) {
      REXLOG_ERROR("[lzx] decoder {:08X}: pre-tree still invalid after {} retries: decompression "
                   "fails with an error instead of the game's crash",
                   decoder, kRetries);
      return;
    }
    std::memcpy(base + decoder + kInputCursor, state, 4);
    std::memcpy(base + decoder + kBitBuffer, state + 4, 4);
    base[decoder + kBitCount] = state[8];
    base[decoder + kErrorFlag] = state[9];
    std::this_thread::sleep_for(std::chrono::milliseconds(1 << attempt));
  }
}

namespace {

// The saving text: the 360's "do not turn off your console." reads "computer" here. The
// saving dialogs carry it as built-in text in seven UI scenes (UI.zip scenes/ui4/*.bgf, the first screen
// the game draws) and in the English string tables, all inside LZX-compressed zips, so the text is
// changed where it comes out of the decoder: "console." -> "PC.     " (8 characters both: the scenes'
// length-prefixed strings and section sizes stay valid, the full stop stays). Only the two exact spellings
// the game's data uses (sentence case, and capitals); the other languages' tables are replaced by the
// shared strings pack. The scenes hold ASCII; the string tables (LSB2) hold big-endian UTF-16, so both
// are matched. A phrase split across two decode calls is left as the game has it.
constexpr char kSaveTextOld[2][24] = {"turn off your console.", "TURN OFF YOUR CONSOLE."};
// "PC." keeps the full stop; the 5 spaces keep the length (the scenes' and tables' sizes) and trail the sentence
constexpr char kSaveTextNew[2][24] = {"turn off your PC.     ", "TURN OFF YOUR PC.     "};
constexpr size_t kSaveTextLen = 22;
std::atomic<uint32_t> g_save_text_swaps{0};

// `text` as big-endian UTF-16 (ASCII only).
std::string Utf16Be(const char* text) {
  std::string out;
  for (; *text; ++text) {
    out.push_back('\0');
    out.push_back(*text);
  }
  return out;
}

void SwapSaveText(uint8_t* data, uint32_t size) {
  static const std::string kOld16[2] = {Utf16Be(kSaveTextOld[0]), Utf16Be(kSaveTextOld[1])};
  static const std::string kNew16[2] = {Utf16Be(kSaveTextNew[0]), Utf16Be(kSaveTextNew[1])};
  if (size < kSaveTextLen) return;
  auto swapped = [](int v, bool utf16) {
    if (g_save_text_swaps.fetch_add(1) < 20) {
      REXLOG_INFO("[lzx] save text: 'console.' -> 'PC.' ({}, {})", v ? "capitals" : "sentence case",
                  utf16 ? "UTF-16" : "ASCII");
    }
  };
  const uint32_t last = size - uint32_t(kSaveTextLen);
  for (uint32_t i = 0; i <= last; ++i) {
    // cheap first test: 'T'/'t' then 'U'/'u'
    if ((data[i] | 0x20) == 't' && (data[i + 1] | 0x20) == 'u') {
      for (int v = 0; v < 2; ++v) {
        if (std::memcmp(data + i, kSaveTextOld[v], kSaveTextLen) == 0) {
          std::memcpy(data + i, kSaveTextNew[v], kSaveTextLen);
          swapped(v, false);
          break;
        }
      }
    } else if (data[i] == 0 && (data[i + 1] | 0x20) == 't' && data[i + 2] == 0 && (data[i + 3] | 0x20) == 'u' &&
               size - i >= 2 * kSaveTextLen) {
      for (int v = 0; v < 2; ++v) {
        if (std::memcmp(data + i, kOld16[v].data(), kOld16[v].size()) == 0) {
          std::memcpy(data + i, kNew16[v].data(), kNew16[v].size());
          swapped(v, true);
          break;
        }
      }
    }
  }
}

}  // namespace

#if FM4EVER_DEV_TOOLS
namespace {

// The development counters (lzx_stats.h).
std::atomic<bool> g_counting{false};
std::mutex g_stats_mutex;
std::unordered_map<uint32_t, fm4::lzx_stats::ThreadStats> g_stats;  // by host thread

uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

}  // namespace

namespace fm4::lzx_stats {

void Enable() { g_counting.store(true, std::memory_order_relaxed); }

std::vector<ThreadStats> Take() {
  std::vector<ThreadStats> out;
  std::lock_guard lock(g_stats_mutex);
  for (const auto& [thread, s] : g_stats) out.push_back(s);
  g_stats.clear();
  return out;
}

}  // namespace fm4::lzx_stats
#endif

// XMemDecompressStream(context, dst, &dst size, src, &src size): one context, one thread at a time.
REX_HOOK_RAW(sub_82C84CC8) {
  const uint32_t context = ctx.r3.u32, thread = GuestThread();
  const uint32_t dst = ctx.r4.u32, dst_size_ptr = ctx.r5.u32;
#if FM4EVER_DEV_TOOLS
  // In: the compressed bytes offered; out: those consumed.
  const uint32_t src_size_ptr = ctx.r7.u32;
  const bool counting = g_counting.load(std::memory_order_relaxed);
  const uint64_t start_ns = counting ? NowNs() : 0;
  uint64_t decoded_ns = 0;
#endif
  bool entered = false;
  {
    std::lock_guard lock(g_mutex);
    auto [it, inserted] = g_active.try_emplace(context, thread);
    entered = inserted;
    if (!inserted && it->second != thread && g_shared_logged.fetch_add(1) < 20) {
      REXLOG_WARN("[lzx] decoder context {:08X} entered by guest thread {:X} while thread {:X} is "
                  "still in it",
                  context, thread, it->second);
    }
  }
  __imp__sub_82C84CC8(ctx, base);
#if FM4EVER_DEV_TOOLS
  if (counting) decoded_ns = NowNs();
#endif
  uint32_t produced = 0;
  if (dst != 0 && dst_size_ptr != 0) {
    produced = Load32(base, dst_size_ptr);  // in: room, out: bytes written
    if (produced != 0 && produced < (64u << 20)) SwapSaveText(base + dst, produced);
  }
  if (entered) {
    std::lock_guard lock(g_mutex);
    g_active.erase(context);
  }
#if FM4EVER_DEV_TOOLS
  if (counting) {
    const uint64_t end_ns = NowNs();
    const uint32_t host_thread = rex::thread::GlobalLockThreadId();
    std::lock_guard lock(g_stats_mutex);
    fm4::lzx_stats::ThreadStats& s = g_stats[host_thread];
    s.thread = host_thread;
    ++s.calls;
    s.bytes_in += src_size_ptr ? Load32(base, src_size_ptr) : 0;
    s.bytes_out += produced < (64u << 20) ? produced : 0;
    s.decode_ns += decoded_ns - start_ns;
    s.scan_ns += end_ns - decoded_ns;
  }
#endif
}
