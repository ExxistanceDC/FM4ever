// The ported tracks' menu pictures in a zip of their own at priority 70
// (the zips are written by scripts\data\fm3track.py write_offer_zips): the
// development build's check that every answer stays the one the game gave
// before, fm4_debug_ui_zip_verify. The end-user build has the same hook,
// calling through only, so both builds fill the same fm4_game.dll slots.
//
// How the game finds a file (our disassembly of default.xex 0.0.4.8): one list of every mounted entry - game:\ and
// game:\media's zips (zipmanifest.xml, priority 80 and 95), the title update, each content package's zips and its loose
// <offer>_pri_65 folder (sub_824321A0 reads the priority from "_pri_<n>" in the name) - sorted by priority, highest
// first (CMultiVolume::Mount, sub_82978570). sub_82973900 walks it and returns the first entry whose prefix matches
// and whose volume holds the file (vtable +0x54: a zip looks in its directory, sub_82978EE0; a loose folder asks the
// file system, sub_82972F98 -> NtQueryFullAttributesFile, as only game:\ has a file index, hash.manifest). FM4's own
// pictures are in game:\media\ui\textures.zip (80): found before any package. A ported track's pictures were in its
// offer zip at 65, behind ~210 package folders at 65 that each asked the file system, every step.
//
// sub_82973900: r3 the list, r4 TReference<IVolume>* (out), r5 std::string* (out: the path in the entry), r6 const
// std::string* (the path), r7 / r8 / r9 flags, r10 the entry found (out, or 0); returns found. The list: +0x1C its
// lock (+0 a reader count, negative while a writer has it; +0x24 the readers' event; sub_82CBA250 a reader's release),
// +0x20 / +0x24 the entries' begin / end, 0x24 bytes each: +0 the priority, +4 the volume, +8 the prefix
// (std::string: its text inline below 16 bytes, else a pointer at +0; size +0x10, capacity +0x14).
//
// The check: an answer from a pictures' zip (priority above 65 and below 80) could differ from the one before only if
// another entry from 65 up held the same path (the entries from 80 up come first either way, and the pictures' bytes
// are the offer zip's, scripts check that offline). So for each such answer the game's own lookup runs again over a
// copy of the list without the pictures' zips - every ask the game made before, on every other entry - and must find
// nothing. Answers from elsewhere cannot have changed: a pictures' zip holding the path would have answered first.
// The summary also gives, per kind of answer, how far down the list the walk went (the measured branch).

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"

FM4_DEV_CVAR_BOOL(fm4_debug_ui_zip_verify, false, "FM4",
                  "Test aid: every file lookup answered by a ported track's pictures' zip (priority 70) runs "
                  "the game's lookup again without those zips, which must find nothing; a summary "
                  "([ui-zip verify]) every 10 s with how far down the mounted list each kind of answer walked");

FM4_DEV_CVAR_STRING(fm4_debug_lookup_watch, "", "FM4",
                    "Test aid: every file lookup whose path contains this text (case ignored; e.g. a car's "
                    "MediaName) is logged ([lookup]) with the entry that answered (priority, prefix, position in the "
                    "mounted list); the list's entries above priority 80 or between 65 and 80 are logged once");

REX_EXTERN(__imp__sub_82973900);  // the mounted list's lookup (CMultiVolume)
REX_EXTERN(sub_8238C178);         // wait on an event handle (r4 = -1: no timeout)
REX_EXTERN(sub_82CBA250);         // a reader's release of a reader / writer lock
REX_EXTERN(sub_82334380);         // std::string (this, free its buffer, new size): emptied

namespace {

using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kEntryBytes = 0x24;
constexpr uint32_t kContentPriority = 65;  // every content package's zips and loose folders
constexpr uint32_t kBasePriority = 80;     // game:\media's zips; game:\ (100) and the overrides above

bool PicturesZip(uint32_t priority) { return priority > kContentPriority && priority < kBasePriority; }

enum Kind { kBase, kPictures, kContent, kNotFound, kKinds };

std::atomic<uint64_t> g_calls[kKinds]{}, g_position[kKinds]{};
std::atomic<uint64_t> g_checked{0}, g_found_elsewhere{0};
std::atomic<int> g_lines{0};
std::atomic<int64_t> g_last_summary{0};

// A guest buffer of this thread's own: the copy of the list (never freed; a test aid).
thread_local uint32_t t_buffer = 0, t_buffer_bytes = 0;

uint32_t Buffer(uint32_t bytes) {
  if (bytes > t_buffer_bytes) {
    const uint32_t want = (bytes + 0xFFFF) & ~0xFFFFu;
    t_buffer = rex::system::kernel_state()->memory()->SystemHeapAlloc(want);
    t_buffer_bytes = t_buffer ? want : 0;
  }
  return t_buffer;
}

std::string GuestStdString(const uint8_t* base, uint32_t s) {
  const uint32_t size = Load32(base, s + 0x10), capacity = Load32(base, s + 0x14);
  const uint32_t text = capacity >= 0x10 ? Load32(base, s) : s;
  if (!text || size > 0x1000) return "?";
  return std::string(reinterpret_cast<const char*>(base + text), size);
}

// The list's lock for reading, as sub_82973900 takes it: the count up by one (compare-and-swap, as the recompiled
// lwarx / stwcx. do), and while a writer has it (the count went negative) a wait on the readers' event.
void LockForReading(fm4::guest::Guest& g, uint8_t* base, uint32_t lock) {
  auto* word = reinterpret_cast<uint32_t*>(base + lock);
  uint32_t old = __atomic_load_n(word, __ATOMIC_ACQUIRE), now;
  do {
    now = __builtin_bswap32(__builtin_bswap32(old) + 1);
  } while (!__atomic_compare_exchange_n(word, &old, now, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
  if (int32_t(__builtin_bswap32(now)) < 0) g.Call(sub_8238C178, {Load32(base, lock + 0x24), 0xFFFFFFFFu});
}

void Summary(const char* head) {
  uint64_t n[kKinds], pos[kKinds];
  for (int k = 0; k < kKinds; ++k) {
    n[k] = g_calls[k].exchange(0, std::memory_order_relaxed);
    pos[k] = g_position[k].exchange(0, std::memory_order_relaxed);
  }
  const uint64_t checked = g_checked.exchange(0, std::memory_order_relaxed);
  const uint64_t elsewhere = g_found_elsewhere.exchange(0, std::memory_order_relaxed);
  const uint64_t all = n[kBase] + n[kPictures] + n[kContent] + n[kNotFound];
  if (!all) return;
  auto mean = [&](int k) { return n[k] ? double(pos[k]) / double(n[k]) : 0.0; };
  REXLOG_INFO("[ui-zip verify] {}: {} lookups; found at priority 80 and up {} (the walk stopped at entry {:.0f} on "
              "average), in the pictures' zips {} (entry {:.0f}), at 65 or below {} (entry {:.0f}), not found {} "
              "(walked to entry {:.0f}); the pictures' zips' answers checked against the game's lookup without "
              "them: {}, found elsewhere {}",
              head, all, n[kBase], mean(kBase), n[kPictures], mean(kPictures), n[kContent], mean(kContent),
              n[kNotFound], mean(kNotFound), checked, elsewhere);
}

void Verify(PPCContext& ctx, uint8_t* base) {
  const uint32_t list = ctx.r3.u32, path = ctx.r6.u32;
  const uint32_t flag7 = ctx.r7.u32, flag8 = ctx.r8.u32, flag9 = ctx.r9.u32;
  const uint32_t caller_entry = ctx.r10.u32;
  const uint32_t lock = Load32(base, list + 0x1C);
  // The answering entry: the caller's slot, or one of ours when it passed none.
  uint32_t entry_slot = caller_entry;
  if (!entry_slot) {
    entry_slot = Buffer(0x10);
    if (!entry_slot) {
      __imp__sub_82973900(ctx, base);
      return;
    }
    ctx.r10.u64 = entry_slot;
  }
  __imp__sub_82973900(ctx, base);
  const bool found = ctx.r3.u32 & 0xFF;
  const uint32_t entry = found ? Load32(base, entry_slot) : 0;
  const uint32_t begin = Load32(base, list + 0x20), end = Load32(base, list + 0x24);
  const uint32_t priority = entry ? Load32(base, entry) : 0;
  const Kind kind = !found || !entry          ? kNotFound
                    : priority >= kBasePriority ? kBase
                    : PicturesZip(priority)     ? kPictures
                                                : kContent;
  g_calls[kind].fetch_add(1, std::memory_order_relaxed);
  g_position[kind].fetch_add(entry ? (entry - begin) / kEntryBytes : (end - begin) / kEntryBytes,
                             std::memory_order_relaxed);
  if (kind == kPictures) {
    // The game's lookup over the list without the pictures' zips. The copy is made under the list's lock; the
    // lookup takes the lock itself (a reader's: the entries copied stay alive while no unmount runs).
    fm4::guest::Guest g(ctx, base);
    const uint32_t results = g.Alloc(0x20);  // +0 the volume reference, +4 the entry, +8 the path in it
    Store32(base, results, 0);
    Store32(base, results + 4, 0);
    g.Call(sub_82334380, {results + 8, 0, 0});
    LockForReading(g, base, lock);
    const uint32_t count = (Load32(base, list + 0x24) - Load32(base, list + 0x20)) / kEntryBytes;
    const uint32_t copy = Buffer(0x40 + count * kEntryBytes + 0x10);
    uint32_t kept = 0;
    if (copy) {
      const uint32_t from = Load32(base, list + 0x20), entries = copy + 0x40;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t e = from + i * kEntryBytes;
        if (PicturesZip(Load32(base, e))) continue;
        std::memcpy(base + entries + kept * kEntryBytes, base + e, kEntryBytes);
        ++kept;
      }
      Store32(base, copy + 0x1C, lock);
      Store32(base, copy + 0x20, entries);
      Store32(base, copy + 0x24, entries + kept * kEntryBytes);
    }
    g.Call(sub_82CBA250, {lock});
    if (copy) {
      const bool elsewhere =
          g.Call(__imp__sub_82973900, {copy, results, results + 8, path, flag7, flag8, flag9, results + 4}) & 0xFF;
      g_checked.fetch_add(1, std::memory_order_relaxed);
      if (elsewhere) {
        g_found_elsewhere.fetch_add(1, std::memory_order_relaxed);
        const uint32_t other = Load32(base, results + 4);
        if (g_lines.fetch_add(1, std::memory_order_relaxed) < 20) {
          REXLOG_WARN("[ui-zip verify] {} is in a pictures' zip (priority {}) and also in an entry of priority {} "
                      "(prefix {}): the answer may differ from the one before",
                      GuestStdString(base, path), priority, other ? Load32(base, other) : 0,
                      other ? GuestStdString(base, other + 8) : std::string("?"));
        }
      }
      const uint32_t volume = Load32(base, results);
      if (volume) g.CallVirtual(volume, 0x8, {volume});  // the reference the lookup gave: released
    }
    g.Call(sub_82334380, {results + 8, 1, 0});
  }
  // A summary every 10 s while the game looks files up.
  const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
  int64_t last = g_last_summary.load(std::memory_order_relaxed);
  if (!last) {
    g_last_summary.compare_exchange_strong(last, now, std::memory_order_relaxed);
  } else if (std::chrono::steady_clock::duration(now - last) >= std::chrono::seconds(10) &&
             g_last_summary.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
    Summary("the last 10 s");
  }
}

std::atomic<int> g_watch_lines{0};
std::atomic<bool> g_watch_listed{false};

std::string Lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// fm4_debug_lookup_watch: true when this lookup's path holds the watched text.
bool Watched(const uint8_t* base, uint32_t path) {
  const std::string& want = REXCVAR_GET(fm4_debug_lookup_watch);
  if (want.empty()) return false;
  return Lower(GuestStdString(base, path)).find(Lower(want)) != std::string::npos;
}

// The lookup, then a line with its answer (and, the first time, the list's entries other than the 80s and 65s).
void Watch(PPCContext& ctx, uint8_t* base) {
  const uint32_t list = ctx.r3.u32, path = ctx.r6.u32;
  uint32_t entry_slot = ctx.r10.u32;
  if (!entry_slot) {
    entry_slot = Buffer(0x10);
    if (entry_slot) ctx.r10.u64 = entry_slot;
  }
  const std::string p = GuestStdString(base, path);
  __imp__sub_82973900(ctx, base);
  const bool found = ctx.r3.u32 & 0xFF;
  const uint32_t entry = found && entry_slot ? Load32(base, entry_slot) : 0;
  const uint32_t begin = Load32(base, list + 0x20), end = Load32(base, list + 0x24);
  if (!g_watch_listed.exchange(true)) {
    const uint32_t count = (end - begin) / kEntryBytes;
    REXLOG_INFO("[lookup] the mounted list: {} entries", count);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t e = begin + i * kEntryBytes, pr = Load32(base, e);
      if (pr == kBasePriority || pr == kContentPriority) continue;
      REXLOG_INFO("[lookup]   entry {}: priority {}, prefix {}", i, pr, GuestStdString(base, e + 8));
    }
  }
  if (g_watch_lines.fetch_add(1, std::memory_order_relaxed) < 400) {
    if (entry) {
      REXLOG_INFO("[lookup] {}: found at entry {} (priority {}, prefix {})", p, (entry - begin) / kEntryBytes,
                  Load32(base, entry), GuestStdString(base, entry + 8));
    } else {
      REXLOG_INFO("[lookup] {}: {}", p, found ? "found (no entry given back)" : "not found");
    }
  }
}

}  // namespace

REX_HOOK_RAW(sub_82973900) {
  if (Watched(base, ctx.r6.u32)) {
    Watch(ctx, base);
    return;
  }
  if (!REXCVAR_GET(fm4_debug_ui_zip_verify)) {
    __imp__sub_82973900(ctx, base);
    return;
  }
  Verify(ctx, base);
}
