// The check behind track_lod_guard.cpp: whether FM4's
// per-frame texture LOD pass may walk a track render model, from the few words it reads. Pure, so
// fm4_track_lod_guard_test can run it without the game.
#pragma once

#include <cstdint>

namespace fm4::track_lod_guard {

// CTrackRenderModel_Unified's resource handle (+0x40): state +0x24 / target +0x28 (4 = loaded, 6 = failed).
// The model's slot 3 (sub_82965B20) calls it done loading when the state is 6, or 4 with target 4.
inline bool DoneLoading(uint32_t state, uint32_t target) { return state == 6 || (state == 4 && target == 4); }

// What the pass reads of one model: its model record's slot ids (u32 vector begin / end at record +0x50 /
// +0x54) and its two per-slot vectors, +0x70 (48-byte entries) and +0xA0 (u32), as begin / end words.
struct Model {
  uint32_t ids_begin = 0, ids_end = 0;
  uint32_t entries_begin = 0, entries_end = 0;  // +0x70 / +0x74
  uint32_t words_begin = 0, words_end = 0;      // +0xA0 / +0xA4
};

constexpr uint32_t kEntryBytes = 48;

// The slot count the pass loops over: (end - begin) / 4 as the game's srawi computes it; none if negative.
inline uint32_t SlotCount(const Model& m) {
  const int32_t bytes = static_cast<int32_t>(m.ids_end - m.ids_begin);
  return bytes > 0 ? static_cast<uint32_t>(bytes >> 2) : 0;
}

// True when the pass, walking every slot, would write outside one of the two vectors: one is empty (begin 0,
// also the vector a failed allocation leaves with a size) or holds fewer entries than the model has slots.
// The bind (sub_829668D8) sizes both to the slot count; until it has, the walk is skipped.
inline bool WalkUnsafe(const Model& m) {
  const uint32_t slots = SlotCount(m);
  if (slots == 0) return false;
  if (m.entries_begin == 0 || m.words_begin == 0) return true;
  if (m.entries_end < m.entries_begin || m.words_end < m.words_begin) return true;
  return (m.entries_end - m.entries_begin) / kEntryBytes < slots || (m.words_end - m.words_begin) / 4 < slots;
}

}  // namespace fm4::track_lod_guard
