// Unit test of the repeated-block counter (game\audio_repeat.h): built only when asked
// for, then run:
//   cmake --build out\fm4 --target fm4_audio_repeat_test
//   out\fm4\fm4_audio_repeat_test.exe          (exit code 0 = every case passed)
//   out\fm4\fm4_audio_repeat_test.exe <dump>   counts the repeated blocks of a frame dump
//       (fm4_debug_audio_dump's format), as the game counts them, for comparison with an offline
//       count of byte-identical frames
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "game/audio_repeat.h"

using namespace fm4::audio_repeat;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

// A distinct, non-silent block per index (a tone whose phase moves on).
std::vector<uint8_t> Block(int index, float level = 0.25f) {
  std::vector<uint8_t> bytes(kFrameBytes);
  for (uint32_t i = 0; i < kFrameBytes / 4; ++i) {
    const float v = level * std::sin(0.01f * float(index * 1536 + int(i)));
    std::memcpy(bytes.data() + i * 4, &v, 4);
  }
  return bytes;
}

bool IsSilent(const uint8_t* bytes, bool big_endian) {
  for (uint32_t i = 0; i < kFrameBytes; i += 4) {
    uint32_t w;
    std::memcpy(&w, bytes + i, 4);
    if (big_endian) w = (w >> 24) | ((w >> 8) & 0xFF00) | ((w << 8) & 0xFF0000) | (w << 24);
    float v;
    std::memcpy(&v, &w, 4);
    if (std::fabs(v) > 1e-5f) return false;
  }
  return true;
}

int CountDump(const char* path) {
  std::FILE* f = std::fopen(path, "rb");
  if (!f) {
    std::printf("cannot open %s\n", path);
    return 2;
  }
  std::vector<uint8_t> frame(kFrameBytes);
  Detector detector;
  long frames = 0, repeats = 0;
  while (std::fread(frame.data(), 1, kFrameBytes, f) == kFrameBytes) {
    ++frames;
    repeats += detector.Add(HashFrame(frame.data()), IsSilent(frame.data(), true));
  }
  std::fclose(f);
  std::printf("%ld frames, %ld repeated\n", frames, repeats);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) return CountDump(argv[1]);

  {  // fresh blocks: no repeats
    Detector d;
    int repeats = 0;
    for (int i = 0; i < 1000; ++i) repeats += d.Add(HashFrame(Block(i).data()), false);
    Check(repeats == 0, "distinct blocks are not repeats");
  }
  {  // the stutter: a block four back, then one back, then five back (out of reach)
    Detector d;
    std::vector<std::vector<uint8_t>> blocks;
    for (int i = 0; i < 8; ++i) blocks.push_back(Block(i));
    for (int i = 0; i < 8; ++i) d.Add(HashFrame(blocks[i].data()), false);
    Check(d.Add(HashFrame(blocks[4].data()), false), "a block four back is a repeat");
    Check(d.Add(HashFrame(blocks[4].data()), false), "the same block again is a repeat");
    Check(!d.Add(HashFrame(blocks[1].data()), false), "a block more than four back is not");
  }
  {  // silence repeats all the time and is never counted
    Detector d;
    const std::vector<uint8_t> zero(kFrameBytes, 0);
    int repeats = 0;
    for (int i = 0; i < 100; ++i) repeats += d.Add(HashFrame(zero.data()), true);
    Check(repeats == 0, "silent blocks are not repeats");
  }
  {  // one changed sample makes a different block
    std::vector<uint8_t> a = Block(7), b = Block(7);
    b[kFrameBytes - 1] ^= 1;
    Check(HashFrame(a.data()) == HashFrame(Block(7).data()), "the hash is deterministic");
    Check(HashFrame(a.data()) != HashFrame(b.data()), "one bit changes the hash");
  }
  std::printf(g_failed ? "%d case(s) FAILED\n" : "all cases passed\n", g_failed);
  return g_failed ? 1 : 0;
}
