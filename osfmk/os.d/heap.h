#ifndef OSD_HEAP_H
#define OSD_HEAP_H

/*
 * os.d kernel heap
 *
 * Shared kernel heap for klibc and os.d. osd_* remain compatibility
 * wrappers for the xvm (chunks, string tables).
 *
 *  - address ordered free list, split on alloc, coalesce on free
 *  - 16 byte aligned payloads
 *  - allocations larger than OSD_HEAP_SIZE fail (return 0)
 *
 * The arena lives in BSS so it costs nothing in the kernel image.
 */

#include "types.h"

#define OSD_HEAP_SIZE (12u << 20)
void  osd_heap_init(void);
void *osd_malloc(u32 size);
void *osd_calloc(u32 n, u32 size);
void  osd_free(void *ptr);
u32   osd_heap_free(void); /* bytes still free (for klog) */

#endif
