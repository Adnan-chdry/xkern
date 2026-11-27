#ifndef KERNEL_H
#define KERNEL_H
#include "multiboot.h"
#include "types.h"
void kernel_main(u64 mbi_phys);

/* kernel version globals (osfmk/kern/version.c) */
extern const char version[];
extern const char ostype[];
extern const char kernrelease[];
extern const int  kernrelease_major;
extern const int  kernrelease_minor;
extern const int  kernrelease_rev;

#endif
