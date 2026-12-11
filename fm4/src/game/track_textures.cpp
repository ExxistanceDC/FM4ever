// Track textures added by a content
// pack to an existing environment.
//
// A track's texture slots are the 28-byte records of its .pvs (u32 id, u32 resident index, 4 floats
// atlas scale / offset, u32 kind), plus those a .pvspatch appends (the title update's for Le Mans, and a
// layout pack's own). At load, sub_8292F918 makes one stream object per slot (table at track+2232):
// +24 = kind bit 0 (resident only), +25 = kind bit 2 (a .bix pair rather than a .bin), +26 = the
// container, 1 when the patch added the slot (sub_8288E308) and 0 otherwise, +44 = the slot file's entry
// in the container's archive (-1 for the patch container). Paths are built by sub_8291E208(path, id,
// is_bix, container): game:\Media\tracks\<env>\bin\ or \patch_bin\ + "_0x" + 8 hex digits + ".bin" /
// ".bix". The streamed texture (TCommonTrackTextureResource<CBixTextureChain / Base>) is read by
// sub_82868370(texture, path, &archive), which opens the file through the archive's Open (vtable +0x70).
//
// That archive is the container's: the IOSys::CCompressedVolume holding the environment's .stx.bin
// (track+1892 for bin\, track+1896 for patch_bin\, set by the PVS loader sub_82931408), i.e. the disc's
// bin.zip or the title update's patch_bin.zip - never a content pack's zip, whatever its mount point or
// priority (tried: a pack zip mounted at patch_bin\ with priority 65, 100 and 30000, and the main pack zip
// at game:\; every load of a new slot's file failed, resource state 6, and the slot drew its resident
// atlas tile). So a pack cannot add a texture to an environment. Fix (base port): when the track texture
// loader's open fails in its archive, the other zip volumes are tried, newest first; the first that has the
// file serves it. Stock content never reaches the fallback with a file it would find (a stock slot's file
// is in its own archive; the two the title update lists but does not ship, _0x1f9 / _0x48a, stay missing),
// so stock drawing is unchanged.
//
// fm4_debug_track_textures logs the paths built for container 1 and for ids above the disc's, the stream
// objects of the last slots after the load, the loads of patch_bin textures and the fallback's finds.
#include <atomic>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>

#include "game/guest_debug.h"
#include "game/stream_log.h"
#include "game/stream_retry.h"
#include "app/dev_tools.h"

FM4_DEV_CVAR_BOOL(fm4_debug_track_textures, false, "FM4",
                  "Test runs: log the track texture slots of a content pack (paths of patch slots, "
                  "stream objects, patch_bin texture loads, the volume fallback's finds)");
FM4_DEV_CVAR_INT32(fm4_debug_track_textures_from, 4500, "FM4",
                   "Test runs, with fm4_debug_track_textures: the first slot whose stream object is "
                   "logged after the load");

REX_EXTERN(__imp__sub_8291E208);
REX_EXTERN(__imp__sub_8292F918);
REX_EXTERN(__imp__sub_829763E8);
REX_EXTERN(__imp__sub_82979AD0);
REX_EXTERN(__imp__sub_82868370);

namespace {

uint32_t Load32(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); }

// A guest std::string (this build's layout: the characters inline at +0 while the capacity at +0x14 is
// under 16, else a pointer at +0).
std::string GuestStdString(const uint8_t* base, uint32_t s) {
  if (!s) return {};
  const uint32_t cap = Load32(base, s + 0x14);
  return fm4::GuestString(base, cap >= 16 ? Load32(base, s) : s);
}

// A zip volume made in this session: its address and the vtable its constructor left in it.
struct Volume {
  uint32_t address;
  uint32_t vtable;
};

std::mutex g_vol_mutex;
std::vector<Volume> g_volumes;              // every zip volume, in creation order
thread_local int t_track_texture_load = 0;  // inside the track texture loader
std::atomic<int> g_found{0};

// Still that volume. The game can destroy a volume (its deleting destructor sub_82978740, vtable slot,
// runs ~CCompressedVolume sub_82977E98, then the base's destructor sub_8296FED8, which stores the
// base's vtable), and its memory can be freed and reused: a destroyed or reused object no longer
// holds the volume's vtable, unless it is a newer volume at the same address, which is as good.
bool StillVolume(const uint8_t* base, const Volume& v) {
  if (v.address < 0x1000 || !fm4::GuestReadable(base, v.address, 4)) return false;
  return Load32(base, v.address) == v.vtable;
}

}  // namespace

// sub_8291E208(path object, id, is_bix, container): writes the id's hex digits into the container's path
// buffer and returns the path.
REX_HOOK_RAW(sub_8291E208) {
  const uint32_t id = ctx.r4.u32, is_bix = ctx.r5.u32 & 0xFF, container = ctx.r6.u32;
  __imp__sub_8291E208(ctx, base);
  if (REXCVAR_GET(fm4_debug_track_textures) && (container != 0 || id >= 0x11C0)) {
    REXLOG_INFO("[tracktex] path id {:#x} bix {} container {}: {}", id, is_bix, container,
                fm4::GuestString(base, ctx.r3.u32));
  }
}

// sub_8292F918(track, pvs patch): the stream objects of the texture slots.
REX_HOOK_RAW(sub_8292F918) {
  const uint32_t track = ctx.r3.u32;
  __imp__sub_8292F918(ctx, base);
  fm4::stream_retry::Clear();
  fm4::stream_log::OnTrackLoad(base, track);  // development build
  if (!REXCVAR_GET(fm4_debug_track_textures)) return;
  const uint32_t slots = Load32(base, track + 2352), slots_end = Load32(base, track + 2356);
  const uint32_t n = (slots_end - slots) / 28;
  const uint32_t table = Load32(base, track + 2232);
  REXLOG_INFO("[tracktex] {} texture slots", n);
  for (uint32_t i = static_cast<uint32_t>(REXCVAR_GET(fm4_debug_track_textures_from)); i < n; ++i) {
    const uint32_t s = slots + 28 * i, o = Load32(base, table + 4 * i);
    REXLOG_INFO("[tracktex] slot {} id {:#x} res {} kind {} | container {} entry {:08X}", i, Load32(base, s),
                Load32(base, s + 4), Load32(base, s + 24), base[o + 26], Load32(base, o + 44));
  }
}

// IOSys::CCompressedVolume (a zip mounted in the game's tree): constructor sub_829763E8(this, zip path, ...).
// A volume made again at an address an older one had moves to the end (the newest); entries no longer
// holding a volume go as the list is walked.
REX_HOOK_RAW(sub_829763E8) {
  const uint32_t volume = ctx.r3.u32;
  __imp__sub_829763E8(ctx, base);
  if (!volume) return;
  const Volume made{volume, Load32(base, volume)};
  std::lock_guard lock(g_vol_mutex);
  std::erase_if(g_volumes, [&](const Volume& v) { return v.address == volume || !StillVolume(base, v); });
  g_volumes.push_back(made);
}

// CCompressedVolume::Open (vtable +0x70, sub_82979AD0): r3 = out stream, r4 = volume, r5 = path
// (std::string), r6 = flags; *out = 0 when the volume has no such file.
REX_HOOK_RAW(sub_82979AD0) {
  const uint32_t out = ctx.r3.u32, volume = ctx.r4.u32, path = ctx.r5.u32, flags = ctx.r6.u32;
  const uint32_t r1 = ctx.r1.u32;
  __imp__sub_82979AD0(ctx, base);
  if (Load32(base, out) != 0) return;
  if (!t_track_texture_load) {
    // render objects a pack adds after the title update's are read the same way (from patch_bin):
    // [V] LeMansout.05113+ .rmb.bin open from the pack's zip only through this
    std::string p = GuestStdString(base, path);
    for (auto& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (p.find("\\patch_bin\\") == std::string::npos) return;
  }
  std::vector<Volume> others;
  {
    std::lock_guard lock(g_vol_mutex);
    others.assign(g_volumes.rbegin(), g_volumes.rend());
  }
  for (const Volume& other : others) {
    const uint32_t v = other.address;
    if (v == volume) continue;
    // A volume the game has destroyed since is never called.
    if (!StillVolume(base, other)) continue;
    ctx.r3.u64 = out;
    ctx.r4.u64 = v;
    ctx.r5.u64 = path;
    ctx.r6.u64 = flags;
    ctx.r1.u32 = r1;
    __imp__sub_82979AD0(ctx, base);
    if (Load32(base, out) != 0) {
      if (g_found.fetch_add(1) < 400 && REXCVAR_GET(fm4_debug_track_textures)) {
        REXLOG_INFO("[tracktex] {} found in volume {:08X}", GuestStdString(base, path), v);
      }
      return;
    }
  }
}

// sub_82868370(texture, path, &archive): reads a track texture (.bix) through the archive's Open, checks
// 'BIX0' / 'BIX1', returns 1 when loaded.
REX_HOOK_RAW(sub_82868370) {
  const uint32_t texture = ctx.r3.u32, path = ctx.r4.u32;
  fm4::stream_log::OnLoadBegin(base, texture, path, false, ctx);  // development build
  ++t_track_texture_load;
  if (fm4::stream_log::InjectFailure(base, path)) {  // Aid, development build
    rex::memory::store_and_swap<uint32_t>(base + texture, 0);
    ctx.r3.u64 = 0;
  } else {
    __imp__sub_82868370(ctx, base);
  }
  --t_track_texture_load;
  fm4::stream_log::OnLoadEnd(base, ctx.r3.u32);
  if (!REXCVAR_GET(fm4_debug_track_textures) || !path) return;
  std::string p = fm4::GuestString(base, path);
  if (p.find("patch_bin") != std::string::npos) REXLOG_INFO("[tracktex] bix load {} -> {}", p, ctx.r3.u32);
}
