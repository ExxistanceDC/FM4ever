/* Force-included into every source of the vendored libvorbis / libogg (setup/CMakeLists.txt, the fm4ever_vorbis
 * target only), so libvorbis's files stay unmodified.
 *
 * libvorbis's lib/os.h defines M_PI as the float (3.1415926536f) only when the system has none. MSVC's <math.h>
 * defines none (without _USE_MATH_DEFINES); glibc's and Apple's define a double one. mdct_init's (M_PI/n)*(...) is
 * then a float product on Windows and a double one elsewhere, and the MDCT tables differ in their last bits (the
 * table hash fm4sound_selftest checks: 677bff156b788bde with the float pi, d8ad005f6e531ebb with glibc's double).
 * Here <math.h> comes first and M_PI is libvorbis's own float on every platform, so os.h's #ifndef keeps it and
 * every system builds the tables of the Windows build. */
#ifndef FM4EVER_VORBIS_FLOAT_PI_H
#define FM4EVER_VORBIS_FLOAT_PI_H

#include <math.h>

#undef M_PI
#define M_PI (3.1415926536f)

#endif
