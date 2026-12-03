// game\state_dump.h. The race's cars as the game keeps them (default.xex 0.0.4.8, the
// project's own analysis; game\pad_effects.cpp has the pieces): [0x82DC3830] the game,
// +4 its play state, +4 the race, whose car pointers are the vector at +0x68 (begin,
// end); each CCar's dynamics object at +0x2D50. A replay moves its cars through the
// same objects (the spring follow sub_82371AD8 per car, every game frame).
//
// The record (binary, little-endian), one entry a game loop iteration while the vector has cars:
//   u32 'FM4S', u32 iteration (from 0 at the first entry), u32 game mode ([0x82DC3828] + 0x10),
//   u32 cars, then per car: u32 car, u32 dynamics, then u64 hashes of each 256-byte block of the
//   car's first kCarBytes and the dynamics' first kDynamicsBytes (guest memory as it is, big-endian).
// Blocks, not one hash a car, so a comparison can tell the fields that differ from run to run anyway
// (pointers, timers) from the ones that differ between two builds.
#include "game/state_dump.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace fm4::state_dump {
namespace {

constexpr uint32_t kGame = 0x82DC3830, kPlayState = 0x4, kRace = 0x4, kRaceCars = 0x68;
constexpr uint32_t kFrontEnd = 0x82DC3828, kMode = 0x10;
constexpr uint32_t kCarDynamics = 0x2D50;
constexpr uint32_t kCarBytes = 0x3300;       // past the last CCar field the port reads (+0x327C)
constexpr uint32_t kDynamicsBytes = 0x2500;  // past the last tyre's fields (+0x11EC + 3 x 0x420)
constexpr uint32_t kBlock = 256;
constexpr uint32_t kMaxCars = 32;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

bool Plausible(uint32_t address) { return address >= 0x00010000u && address < 0xA0000000u; }

uint64_t HashBlock(const uint8_t* p) {
  uint64_t h = 0x9E3779B97F4A7C15ull;
  for (uint32_t i = 0; i < kBlock; i += 8) {
    uint64_t w;
    std::memcpy(&w, p + i, 8);
    h = (h ^ w) * 0xFF51AFD7ED558CCDull;
    h ^= h >> 29;
  }
  return h;
}

std::FILE* Open(const char* variable) {
  const char* path = std::getenv(variable);
  return path && *path ? std::fopen(path, "wb") : nullptr;
}

std::FILE* File() {
  static std::FILE* f = Open("FM4_DEBUG_STATE_DUMP");
  return f;
}

// FM4_DEBUG_STATE_DUMP_RAW=<file>, beside the record: the same blocks as they are, entry for entry
// (per car kCarBytes then kDynamicsBytes, no header; about 270 KB a game frame with 12 cars), to
// tell what a differing block holds (a pointer to another allocation, a timer, a float).
std::FILE* RawFile() {
  static std::FILE* f = Open("FM4_DEBUG_STATE_DUMP_RAW");
  return f;
}

}  // namespace

void OnIteration(const uint8_t* base) {
  std::FILE* f = File();
  if (!f || !base) return;
  const uint32_t game = Load32(base, kGame);
  const uint32_t play = Plausible(game) ? Load32(base, game + kPlayState) : 0;
  const uint32_t race = Plausible(play) ? Load32(base, play + kRace) : 0;
  if (!Plausible(race)) return;
  const uint32_t begin = Load32(base, race + kRaceCars), end = Load32(base, race + kRaceCars + 4);
  if (!Plausible(begin) || end <= begin || (end - begin) / 4 > kMaxCars) return;
  static uint32_t iteration = 0;
  static std::vector<uint32_t> words;
  words.clear();
  const uint32_t front = Load32(base, kFrontEnd);
  const uint32_t cars = (end - begin) / 4;
  words.insert(words.end(), {0x53344D46u /* 'FM4S' */, iteration++, Plausible(front) ? Load32(base, front + kMode) : 0, cars});
  static std::vector<uint64_t> hashes;
  hashes.clear();
  std::vector<uint32_t> heads;
  for (uint32_t i = 0; i < cars; ++i) {
    const uint32_t car = Load32(base, begin + 4 * i);
    const uint32_t dyn = Plausible(car) ? Load32(base, car + kCarDynamics) : 0;
    heads.push_back(car);
    heads.push_back(dyn);
    for (uint32_t o = 0; o < kCarBytes; o += kBlock) hashes.push_back(Plausible(car) ? HashBlock(base + car + o) : 0);
    for (uint32_t o = 0; o < kDynamicsBytes; o += kBlock) hashes.push_back(Plausible(dyn) ? HashBlock(base + dyn + o) : 0);
  }
  std::fwrite(words.data(), 4, words.size(), f);
  const size_t per_car = kCarBytes / kBlock + kDynamicsBytes / kBlock;
  for (uint32_t i = 0; i < cars; ++i) {
    std::fwrite(&heads[2 * i], 4, 2, f);
    std::fwrite(&hashes[i * per_car], 8, per_car, f);
  }
  if (std::FILE* raw = RawFile()) {
    static const std::vector<uint8_t> zero(kCarBytes > kDynamicsBytes ? kCarBytes : kDynamicsBytes);
    for (uint32_t i = 0; i < cars; ++i) {
      const uint32_t car = heads[2 * i], dyn = heads[2 * i + 1];
      std::fwrite(Plausible(car) ? base + car : zero.data(), 1, kCarBytes, raw);
      std::fwrite(Plausible(dyn) ? base + dyn : zero.data(), 1, kDynamicsBytes, raw);
    }
    if (iteration % 120 == 0) std::fflush(raw);
  }
  if (iteration % 120 == 0) std::fflush(f);
}

}  // namespace fm4::state_dump
