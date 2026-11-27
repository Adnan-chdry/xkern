/* xvm std - kernel: io passthrough. */

#include "std.h"
#include "io.h"

void xvm_std_init(void) { }
void xvm_std_out_str(const char *s) { xvm_io_out_str(s); }
void xvm_std_out_int(s32 v) { xvm_io_out_int(v); }
