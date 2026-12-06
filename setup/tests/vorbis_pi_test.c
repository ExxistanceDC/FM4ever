/* vorbis_pi_test: libvorbis's mdct_init built as fm4ever_vorbis builds it on a system whose <math.h> has a
 * double M_PI (glibc's, Apple's): tests/vorbis_double_pi.h, then native/vorbis_float_pi.h, both force-included
 * (setup/CMakeLists.txt). The MDCT tables' hash must be fm4sound.c's FM4SOUND_TABLE_HASH, the float pi's; the double
 * pi gives d8ad005f6e531ebb. The hash is fm4sound.c's table_hash. Exit 0 when it matches. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mdct.h"

#define EXPECTED 0x677bff156b788bdeull

static uint64_t fnv32(uint64_t h, uint32_t v) {
  for (int i = 0; i < 4; ++i) h = (h ^ ((v >> (8 * i)) & 255u)) * 0x100000001b3ull;
  return h;
}

int main(void) {
  uint64_t h = 0xcbf29ce484222325ull;
  const int sizes[2] = {256, 2048};
  for (int k = 0; k < 2; ++k) {
    const int n = sizes[k];
    mdct_lookup m;
    memset(&m, 0, sizeof m);
    mdct_init(&m, n);
    for (int i = 0; i < n + n / 4; ++i) {
      uint32_t u;
      memcpy(&u, &m.trig[i], 4);
      h = fnv32(h, u);
    }
    for (int i = 0; i < n / 4; ++i) h = fnv32(h, (uint32_t)m.bitrev[i]);
    uint32_t s;
    memcpy(&s, &m.scale, 4);
    h = fnv32(h, s);
    mdct_clear(&m);
  }
  printf("vorbis_pi_test: MDCT table hash %016llx, expected %016llx: %s\n", (unsigned long long)h,
         (unsigned long long)EXPECTED, h == EXPECTED ? "the same" : "DIFFERENT");
  return h == EXPECTED ? 0 : 1;
}
