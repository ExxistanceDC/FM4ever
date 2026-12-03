// Fixes to FM4's own visibility data (.pvs),
// applied when a track loads (base port).
//
// A track's .pvs (FPVS version 27) has one section per 25 AI
// waypoints (about 50 m of the line). Each section lists the instances drawn there (A), their models
// (B), the texture slots streamed there (C) and a flag per slot (D). A view's section follows the
// followed car's waypoint (sub_822A74E8), and the view streams that section and its two neighbours
// (sub_82924268). A slot no streamed section lists draws its small resident tile (the .stx.bin copy).
//
// Amalfi Coast, ribbon 1 (track 121, the short circuit; the reverse layout reads the same
// file): the first pre-race shot (Ribbon_01\preracecams.xml, a world-space camera at
// about (-327, -1, 140) looking along yaw -146) looks across the hairpins at the FORZA
// MOTORSPORT 4 banner on the stone wall, instance 1636 (model 132, about 87 m away). The
// grid sections (31-37) list that instance as drawn, with pixel weights of 4-20 from the
// racing line, but not its texture slots: slot 229 (texture 0x25C, the banner, 512x256
// DXT5) and slot 835 (texture 0x25E, 256x256 DXT1, the same model's second map). So the
// banner draws its 32x16 resident tile in that shot [draw 386 binds a 32x16 texture with
// no mips beyond the tile where the race's F10 frame-7611, draw 466, binds 0x25C at
// 512x256; the race reaches the banner through sections 0-5 and 21-28, which list slot
// 229]. The renderer draws what the game binds; the same on the Xbox 360 [I].
//
// Fix: those two slots are added (flag 0, as the sections that already list slot 229 have it) to
// sections 31-37 right after the .pvs is read (sub_82899B20), through the game's own vector resize
// (so the game owns the memory). About 260 KB more streamed while the car is in those sections;
// Amalfi's whole streamed set is 115 MB of the 201 MB pool. The file is recognised by its
// content (ribbon, section and slot counts, the slots' texture ids), so other tracks are untouched.
// fm4_debug_no_pvs_fixes turns it off (A/B test runs).
#include <cstdint>
#include <initializer_list>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"
#include "app/dev_tools.h"

FM4_DEV_CVAR_BOOL(fm4_debug_no_pvs_fixes, false, "FM4",
                  "Test runs: leave FM4's visibility data as shipped (no added streamed texture "
                  "slots for the Amalfi Coast pre-race shot)");

REX_EXTERN(__imp__sub_82899B20);
REX_EXTERN(sub_8288F260);  // std::vector<u32>::resize(vector, count)
REX_EXTERN(sub_82891088);  // std::vector<u8>::resize(vector, count)

namespace {

using fm4::guest::Load32;
using fm4::guest::Store32;

uint16_t Load16(const uint8_t* base, uint32_t a) { return uint16_t(base[a] << 8 | base[a + 1]); }

// The .pvs object (track + 0x91C) as sub_82899B20 fills it: +0 u16 ribbon, +2 u16 waypoints per
// section, +4 the sections (begin, end; 0x54 bytes each), +0x14 the texture slots (begin, end; 28 bytes
// each: u32 texture id, u32 resident index, 4 floats atlas scale / offset, u32 kind). A section holds
// four vectors of 16 bytes (begin, end, capacity, ...): +0x00 B models (u16), +0x10 C streamed slots
// (u32), +0x20 D a flag per C entry (u8), +0x30 A instances (u16).
constexpr uint32_t kSectionSize = 0x54, kSlotSize = 28;
constexpr uint32_t kSectionC = 0x10, kSectionD = 0x20;

struct SlotCheck {
  uint32_t slot, texture_id;
};

struct Fix {
  const char* what;
  // Identity: ribbon, waypoints per section, section count, slot count, and slots' texture ids.
  uint16_t ribbon, per_section;
  uint32_t sections, slots;
  std::initializer_list<SlotCheck> ids;
  // The change: these slots added to sections first..last (where not listed yet).
  uint32_t first, last;
  std::initializer_list<uint32_t> add;
};

// Amalfi Coast ribbon 1 (amalfigp_01.pvs: 38 sections, 1,282 texture slots). Slot 230 (0x25F, the
// Ferrari banner beside it) checks the neighbourhood of the table.
const Fix kFixes[] = {
    {"Amalfi Coast pre-race banner", 1, 25, 38, 1282,
     {{229, 0x25C}, {230, 0x25F}, {835, 0x25E}}, 31, 37, {229, 835}},
};

bool Matches(const uint8_t* base, uint32_t pvs, const Fix& fix) {
  if (Load16(base, pvs) != fix.ribbon || Load16(base, pvs + 2) != fix.per_section) return false;
  const uint32_t sections = Load32(base, pvs + 4), sections_end = Load32(base, pvs + 8);
  const uint32_t slots = Load32(base, pvs + 0x14), slots_end = Load32(base, pvs + 0x18);
  if (sections_end < sections || (sections_end - sections) != fix.sections * kSectionSize) return false;
  if (slots_end < slots || (slots_end - slots) != fix.slots * kSlotSize) return false;
  for (const SlotCheck& c : fix.ids) {
    if (Load32(base, slots + c.slot * kSlotSize) != c.texture_id) return false;
  }
  return true;
}

// Appends `slot` (flag 0) to a section's C / D lists unless C has it; false if the lists disagree.
bool AddSlot(fm4::guest::Guest& g, uint32_t section, uint32_t slot) {
  uint8_t* base = g.base();
  const uint32_t c = section + kSectionC, d = section + kSectionD;
  const uint32_t c_count = (Load32(base, c + 4) - Load32(base, c)) / 4;
  const uint32_t d_count = Load32(base, d + 4) - Load32(base, d);
  if (c_count != d_count) return false;
  for (uint32_t i = 0; i < c_count; ++i) {
    if (Load32(base, Load32(base, c) + 4 * i) == slot) return true;
  }
  g.Call(sub_8288F260, {c, c_count + 1});
  g.Call(sub_82891088, {d, d_count + 1});
  if ((Load32(base, c + 4) - Load32(base, c)) / 4 != c_count + 1 ||
      Load32(base, d + 4) - Load32(base, d) != d_count + 1) {
    return false;
  }
  Store32(base, Load32(base, c) + 4 * c_count, slot);
  base[Load32(base, d) + d_count] = 0;
  return true;
}

}  // namespace

// sub_82899B20(pvs r3, stream r4): serializes a track's .pvs; the PVS loader sub_82931408 reads it
// into track + 0x91C.
REX_HOOK_RAW(sub_82899B20) {
  const uint32_t pvs = ctx.r3.u32;
  __imp__sub_82899B20(ctx, base);
  if (REXCVAR_GET(fm4_debug_no_pvs_fixes)) return;
  for (const Fix& fix : kFixes) {
    if (!Matches(base, pvs, fix)) continue;
    fm4::guest::Guest g(ctx, base);
    uint32_t added = 0;
    bool ok = true;
    for (uint32_t s = fix.first; s <= fix.last && ok; ++s) {
      const uint32_t section = Load32(base, pvs + 4) + s * kSectionSize;
      for (uint32_t slot : fix.add) {
        const uint32_t before = (Load32(base, section + kSectionC + 4) - Load32(base, section + kSectionC)) / 4;
        ok = AddSlot(g, section, slot);
        if (!ok) break;
        added += (Load32(base, section + kSectionC + 4) - Load32(base, section + kSectionC)) / 4 - before;
      }
    }
    if (ok) {
      REXLOG_INFO("[pvs] {}: {} streamed slots added", fix.what, added);
    } else {
      REXLOG_WARN("[pvs] {}: stopped after {} added slots (a section's slot and flag lists differ)",
                  fix.what, added);
    }
  }
}
