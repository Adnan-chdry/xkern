#ifndef XVM_EXEC_H_
#define XVM_EXEC_H_

#include "vm.h"

/* one-shot: load an .xa image from memory, run it, tear it down.
 * returns the RET value, or XVM_ERR on a bad image. */
s32 xvm_exec(const u8 *buf, u32 sz);

void xvm_init(void);

#endif
