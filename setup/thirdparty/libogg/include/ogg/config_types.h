#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__

/* libogg's config_types.h.in as its configure script fills it in on a platform with stdint.h (FM4ever: this one
   file is ours, the rest of setup/thirdparty/libogg is libogg 1.3.5 as released). */
#include <stdint.h>

typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;

#endif
