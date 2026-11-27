#ifndef SIZE_FMT_H
#define SIZE_FMT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Render a byte count as KB, or MB once it reaches 1 MiB. */
void size_string(u64 bytes, char *buf, u32 cap);

#ifdef __cplusplus
}
#endif

#endif /* SIZE_FMT_H */
