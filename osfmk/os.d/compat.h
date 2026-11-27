#ifndef OSD_COMPAT_H
#define OSD_COMPAT_H

/*
 * os.d is built kernel-only (freestanding) with XKERN.
 * Map the xvm helpers onto klibc + the os.d heap.
 */

#include "klibc.h"
#include "types.h"
#include "heap.h"

#define xvm_scanf(...)       klibc.scanf(__VA_ARGS__)
#define xvm_printf(...)      klibc.printf(__VA_ARGS__)
#define xvm_malloc(sz)       osd_malloc((u32)(sz))
#define xvm_calloc(n, sz)    osd_calloc((u32)(n), (u32)(sz))
/* NOTE: no xvm_free macro - xvm_free() is the chunk teardown function */

#endif
