/* vorbis_pi_test: M_PI as glibc's <math.h> defines it, a double constant, on whatever system builds the
 * test. Force-included before native/vorbis_float_pi.h, which must replace it. */
#include <math.h>

#undef M_PI
#define M_PI 3.14159265358979323846
