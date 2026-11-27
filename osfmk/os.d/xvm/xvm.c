/* xvm exec - kernel entry: static chunk + vm (task stacks are 8 KiB,
 * xvm_vm alone carries a 16 KiB value stack). */

#include "xvm.h"
#include "io.h"
#include "std.h"
#include "../compat.h"
#include "init_ram_getty.h"

/* One VM per task: the shell (PID 2) can spawn app tasks without the child
 * clobbering the parent's interpreter state. */
static struct xvm_vm g_xvm_slots[PROC_MAX_TASKS];

void xvm_init(void)
{
	memset(g_xvm_slots, 0, sizeof(g_xvm_slots));
	xvm_io_init();
	xvm_std_init();
}

s32 xvm_exec(const u8 *buf, u32 sz)
{
	struct xvm_chunk chunk;
	struct xvm_vm *vm;
	u32 pid;
	s32 r;

	if (xvm_load(&chunk, buf, sz) != 0)
		return XVM_ERR;

	pid = g_cur_task ? g_cur_task->pid : 0;
	if (pid >= PROC_MAX_TASKS)
		pid = 0;
	vm = &g_xvm_slots[pid];
	memset(vm, 0, sizeof(*vm));
	vm->c = &chunk;
	vm->ip = chunk.code + chunk.entry;
	vm->sp = 0;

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
				vm->call_depth = 1;
				vm->calls[0].base = 0;
				vm->calls[0].locals = chunk.func_locals[i];
				vm->calls[0].return_ip = 0;
				vm->sp = chunk.func_locals[i];
				break;
			}
		}
		if (i == chunk.nfuncs) {
			xvm_free(&chunk);
			return XVM_ERR;
		}
	}

	r = xvm_run(vm);
	xvm_free(&chunk);
	return r;
}
