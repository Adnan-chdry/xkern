/* xvm exec - kernel entry: static chunk + vm (task stacks are 8 KiB,
 * xvm_vm alone carries a 16 KiB value stack). */

#include "xvm.h"
#include "io.h"
#include "std.h"
#include "../compat.h"

static struct xvm_vm g_xvm;

void xvm_init(void)
{
	memset(&g_xvm, 0, sizeof(g_xvm));
	xvm_io_init();
	xvm_std_init();
}

s32 xvm_exec(const u8 *buf, u32 sz)
{
	struct xvm_chunk chunk;
	s32 r;

	if (xvm_load(&chunk, buf, sz) != 0)
		return XVM_ERR;

	memset(&g_xvm, 0, sizeof(g_xvm));
	g_xvm.c = &chunk;
	g_xvm.ip = chunk.code + chunk.entry;
	g_xvm.sp = 0;

	if (chunk.entry > chunk.code_len) {
		klibc.printf("xvm: entry %u beyond code %u\n",
			     chunk.entry, chunk.code_len);
		xvm_free(&chunk);
		return XVM_ERR;
	}
	{
		u32 i;

		for (i = 0; i < chunk.nfuncs; i++) {
			if (chunk.func_offsets[i] == chunk.entry) {
				if (chunk.func_argc[i] != 0 ||
				    chunk.func_locals[i] > XVM_STACK_MAX) {
					xvm_free(&chunk);
					return XVM_ERR;
				}
				g_xvm.call_depth = 1;
				g_xvm.calls[0].base = 0;
				g_xvm.calls[0].locals = chunk.func_locals[i];
				g_xvm.calls[0].return_ip = 0;
				g_xvm.sp = chunk.func_locals[i];
				break;
			}
		}
		if (i == chunk.nfuncs) {
			xvm_free(&chunk);
			return XVM_ERR;
		}
	}

	r = xvm_run(&g_xvm);
	xvm_free(&chunk);
	return r;
}
