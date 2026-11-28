/* xvm - kernel-only VM core: bounds checked loader + interpreter. */

#include "vm.h"
#include "io.h"
#include "std.h"
#include "../compat.h"
#include "../loginct.h"

#define POP()   (vm->sp > 0 ? vm->stack[--vm->sp] : (vm->halted = 1, 0))
#define PUSH(x) do { if (vm->sp >= XVM_STACK_MAX) { vm->halted = 1; break; } vm->stack[vm->sp++] = (s32)(x); } while (0)

/* ---- bounds checked little endian readers ---- */

static int rd_u32(const u8 *buf, u32 sz, u32 *off, u32 *out)
{
	if (*off + 4 > sz)
		return -1;
	*out = (u32)buf[*off] | ((u32)buf[*off + 1] << 8) |
	       ((u32)buf[*off + 2] << 16) | ((u32)buf[*off + 3] << 24);
	*off += 4;
	return 0;
}

static int rd_s32(const u8 *buf, u32 sz, u32 *off, s32 *out)
{
	u32 v;

	if (rd_u32(buf, sz, off, &v) != 0)
		return -1;
	*out = (s32)v;
	return 0;
}

/* read a u16 length prefixed string, NUL terminated in an os.d buffer */
static int rd_str(const u8 *buf, u32 sz, u32 *off, char **out)
{
	u32 len;
	char *s;

	if (*off + 2 > sz)
		return -1;
	len = (u32)buf[*off] | ((u32)buf[*off + 1] << 8);
	*off += 2;
	if (*off + len > sz)
		return -1;
	s = (char *)xvm_malloc(len + 1);
	if (!s)
		return -1;
	if (len)
		memcpy(s, buf + *off, len);
	s[len] = '\0';
	*off += len;
	*out = s;
	return 0;
}

static u32 fetch_u32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

/* String values are s32 handles: >=0 indexes chunk string constants,
 * <0 indexes a runtime string owned by the VM (-handle - 1). */
#define XVM_STR_BAD ((s32)0x80000000u)

static void vm_free_strs(struct xvm_vm *vm)
{
	u32 i;

	for (i = 0; i < vm->nstrs; i++) {
		if (vm->strs[i])
			osd_free(vm->strs[i]);
		vm->strs[i] = 0;
	}
	vm->nstrs = 0;
}

static const char *vm_str(struct xvm_vm *vm, const struct xvm_chunk *c, s32 h)
{
	if (h >= 0)
		return h < (s32)c->nconsts_s ? c->consts_s[h] : 0;
	{
		u32 slot = (u32)(-h - 1);

		return slot < vm->nstrs ? vm->strs[slot] : 0;
	}
}

static s32 vm_intern(struct xvm_vm *vm, const char *s)
{
	char *copy;
	u32 len;

	if (!s)
		return XVM_STR_BAD;
	if (vm->nstrs >= XVM_STR_MAX)
		return XVM_STR_BAD;
	len = (u32)klibc.strlen(s);
	copy = (char *)xvm_malloc(len + 1);
	if (!copy)
		return XVM_STR_BAD;
	klibc.memcpy(copy, s, len + 1);
	vm->strs[vm->nstrs] = copy;
	return (s32)(-(vm->nstrs++) - 1);
}

int xvm_load(struct xvm_chunk *c, const u8 *buf, u32 sz)
{
	u32 off = 4; /* skip magic */
	u32 i;

	if (!c || !buf)
		return -1;
	memset(c, 0, sizeof(*c));

	if (sz < 24)
		return -1;
	if (buf[0] != 'X' || buf[1] != 'A' || buf[2] != 2 || buf[3] != 0) {
		klibc.printf("xvm: bad magic %02x%02x%02x%02x\n",
			     buf[0], buf[1], buf[2], buf[3]);
		return -1;
	}

	if (rd_u32(buf, sz, &off, &c->nconsts_i) ||
	    rd_u32(buf, sz, &off, &c->nconsts_s) ||
	    rd_u32(buf, sz, &off, &c->nvars) ||
	    rd_u32(buf, sz, &off, &c->nfuncs) ||
	    rd_u32(buf, sz, &off, &c->entry))
		goto fail;

	if (c->nconsts_i > XVM_MAX_ITEMS || c->nconsts_s > XVM_MAX_ITEMS ||
	    c->nvars > XVM_MAX_ITEMS || c->nfuncs > XVM_MAX_ITEMS) {
		klibc.printf("xvm: table too large\n");
		goto fail;
	}

	if (c->nconsts_i) {
		c->consts_i = (s32 *)xvm_calloc(c->nconsts_i, sizeof(s32));
		if (!c->consts_i)
			goto fail;
		for (i = 0; i < c->nconsts_i; i++)
			if (rd_s32(buf, sz, &off, &c->consts_i[i]))
				goto fail;
	}
	if (c->nconsts_s) {
		c->consts_s = (const char **)xvm_calloc(c->nconsts_s, sizeof(char *));
		if (!c->consts_s)
			goto fail;
		for (i = 0; i < c->nconsts_s; i++)
			if (rd_str(buf, sz, &off, (char **)&c->consts_s[i]))
				goto fail;
	}
	if (c->nvars) {
		c->vars = (char **)xvm_calloc(c->nvars, sizeof(char *));
		c->varvals = (s32 *)xvm_calloc(c->nvars, sizeof(s32));
		if (!c->vars || !c->varvals)
			goto fail;
		for (i = 0; i < c->nvars; i++)
			if (rd_str(buf, sz, &off, &c->vars[i]))
				goto fail;
	}
	if (c->nfuncs) {
		c->funcs = (char **)xvm_calloc(c->nfuncs, sizeof(char *));
		c->func_offsets = (u32 *)xvm_calloc(c->nfuncs, sizeof(u32));
		c->func_argc = (u32 *)xvm_calloc(c->nfuncs, sizeof(u32));
		c->func_locals = (u32 *)xvm_calloc(c->nfuncs, sizeof(u32));
		if (!c->funcs || !c->func_offsets || !c->func_argc ||
		    !c->func_locals)
			goto fail;
		for (i = 0; i < c->nfuncs; i++) {
			if (rd_str(buf, sz, &off, &c->funcs[i]) ||
			    rd_u32(buf, sz, &off, &c->func_offsets[i]) ||
			    rd_u32(buf, sz, &off, &c->func_argc[i]) ||
			    rd_u32(buf, sz, &off, &c->func_locals[i]))
				goto fail;
			if (c->func_argc[i] > c->func_locals[i] ||
			    c->func_locals[i] > XVM_STACK_MAX ||
			    c->func_offsets[i] > sz)
				goto fail;
		}
	}

	/* code = remainder of image */
	if (off > sz)
		goto fail;
	c->code_len = sz - off;
	if (c->entry > c->code_len)
		goto fail;
	for (i = 0; i < c->nfuncs; i++)
		if (c->func_offsets[i] >= c->code_len)
			goto fail;
	c->code = (u8 *)xvm_malloc(c->code_len ? c->code_len : 1);
	if (!c->code)
		goto fail;
	memcpy(c->code, buf + off, c->code_len);
	return 0;

fail:
	xvm_free(c);
	memset(c, 0, sizeof(*c));
	return -1;
}

/* ---- interpreter ---- */

/* true if n bytes remain at the current ip */
static int have(const struct xvm_vm *vm, u32 n)
{
	u32 off = (u32)(vm->ip - vm->c->code);

	return off + n <= vm->c->code_len;
}

/* jump target must land inside the code */
static int jump_ok(const struct xvm_chunk *c, s32 off)
{
	return off >= 0 && (u32)off <= c->code_len;
}

s32 xvm_run(struct xvm_vm *vm)
{
	struct xvm_chunk *c;
	u64 steps = 0;

	if (!vm)
		return 0;
	c = vm->c;
	if (!c || !c->code) {
		vm->halted = 1;
		return 0;
	}
	vm_free_strs(vm);

	while (!vm->halted) {
		u8 op;

		if (!have(vm, 1)) {
			klibc.printf("xvm: fell off end of code\n");
			break;
		}
		if (++steps > XVM_MAX_STEPS) {
			klibc.printf("xvm: step limit hit, aborting app\n");
			break;
		}

		op = *vm->ip++;
		switch (op) {
		case XOP_NOP:
			break;

		case XOP_PUSHI: {
			if (!have(vm, 4)) { vm->halted = 1; break; }
			PUSH((s32)fetch_u32(vm->ip));
			vm->ip += 4;
			break;
		}

		case XOP_PUSHS: {
			u32 idx;
			if (!have(vm, 4)) { vm->halted = 1; break; }
			idx = fetch_u32(vm->ip);
			vm->ip += 4;
			PUSH(idx < c->nconsts_s ? (s32)idx : -1);
			break;
		}

		case XOP_ADD: { s32 right = POP(), left = POP(); PUSH(left + right); break; }
		case XOP_SUB: { s32 right = POP(), left = POP(); PUSH(left - right); break; }
		case XOP_MUL: { s32 right = POP(), left = POP(); PUSH(left * right); break; }
		case XOP_DIV: { s32 right = POP(), left = POP(); PUSH(right ? left / right : 0); break; }
		case XOP_MOD: { s32 right = POP(), left = POP(); PUSH(right ? left % right : 0); break; }
		case XOP_NEG:
			if (!vm->sp) { vm->halted = 1; break; }
			vm->stack[vm->sp - 1] = -vm->stack[vm->sp - 1];
			break;
		case XOP_LT: { s32 right = POP(), left = POP(); PUSH(left < right); break; }
		case XOP_LE: { s32 right = POP(), left = POP(); PUSH(left <= right); break; }
		case XOP_GT: { s32 right = POP(), left = POP(); PUSH(left > right); break; }
		case XOP_GE: { s32 right = POP(), left = POP(); PUSH(left >= right); break; }
		case XOP_EQ: { s32 right = POP(), left = POP(); PUSH(left == right); break; }
		case XOP_NE: { s32 right = POP(), left = POP(); PUSH(left != right); break; }
		case XOP_NOT:
			if (!vm->sp) { vm->halted = 1; break; }
			vm->stack[vm->sp - 1] = !vm->stack[vm->sp - 1];
			break;
		case XOP_POP:
			if (!vm->sp) vm->halted = 1;
			else vm->sp--;
			break;

		case XOP_OUT: {
			s32 v = vm->sp ? POP() : 0;
			xvm_io_out_int(v);
			xvm_io_out_str("\n");
			break;
		}

		case XOP_OUTS: {
			s32 handle = vm->sp ? POP() : -1;
			const char *s = vm_str(vm, c, handle);

			xvm_io_out_str(s ? s : "");
			xvm_io_out_str("\n");
			break;
		}

		/* Real console input: std.in() / std.in("prompt"). */
		case XOP_IN: {
			s32 handle = vm->sp ? POP() : -1;
			const char *prompt = vm_str(vm, c, handle);

			PUSH((s32)xvm_io_in_int(prompt ? prompt : ""));
			break;
		}

		/* std.ins(): read a line from the keyboard into a runtime string. */
		case XOP_INS: {
			char line[XVM_LINE_MAX];
			s32 handle = vm->sp ? POP() : -1;
			const char *prompt = vm_str(vm, c, handle);

			xvm_io_in_line(prompt ? prompt : "", line, sizeof(line));
			PUSH(vm_intern(vm, line));
			break;
		}

		/* std.inpass(): password line, no keyboard echo. */
		case XOP_INPASS: {
			char line[XVM_LINE_MAX];
			s32 handle = vm->sp ? POP() : -1;
			const char *prompt = vm_str(vm, c, handle);

			xvm_io_in_pass(prompt ? prompt : "", line, sizeof(line));
			PUSH(vm_intern(vm, line));
			break;
		}

		/* std.auth(): check a user/password pair against loginct users. */
		case XOP_AUTH: {
			s32 pass_h = POP(), user_h = POP();
			const char *user = vm_str(vm, c, user_h);
			const char *pass = vm_str(vm, c, pass_h);

			PUSH(user && pass && loginct_auth(user, pass));
			break;
		}

		/* std.setuser(): record the authenticated session user. */
		case XOP_SETUSER: {
			s32 handle = POP();
			const char *user = vm_str(vm, c, handle);

			if (user && *user) {
				loginct_set_user(user);
				PUSH(1);
			} else {
				PUSH(0);
			}
			break;
		}

		case XOP_STREQ: {
			s32 b = POP(), a = POP();
			const char *sa = vm_str(vm, c, a);
			const char *sb = vm_str(vm, c, b);

			PUSH(sa && sb && klibc.strcmp(sa, sb) == 0);
			break;
		}

		case XOP_TOKEN: {
			char token[XVM_LINE_MAX];
			s32 index = POP();
			s32 handle = POP();
			const char *line = vm_str(vm, c, handle);

			if (line && xvm_io_token_at(line, (u32)index, token, sizeof(token)))
				PUSH(vm_intern(vm, token));
			else
				PUSH(vm_intern(vm, ""));
			break;
		}

		case XOP_ARGCOUNT: {
			s32 handle = POP();
			const char *line = vm_str(vm, c, handle);

			PUSH(line ? xvm_io_token_count(line) : 0);
			break;
		}

		case XOP_TAIL: {
			char tail[XVM_LINE_MAX];
			s32 index = POP();
			s32 handle = POP();
			const char *line = vm_str(vm, c, handle);

			if (line && xvm_io_tail(line, (u32)index, tail, sizeof(tail)))
				PUSH(vm_intern(vm, tail));
			else
				PUSH(vm_intern(vm, ""));
			break;
		}

		case XOP_LS: {
			s32 handle = POP();
			const char *path = vm_str(vm, c, handle);

			xvm_io_ls(path ? path : "");
			PUSH(0);
			break;
		}

		case XOP_CAT: {
			s32 handle = POP();
			const char *path = vm_str(vm, c, handle);

			xvm_io_cat(path ? path : "");
			PUSH(0);
			break;
		}

		case XOP_CD: {
			s32 handle = POP();
			const char *path = vm_str(vm, c, handle);

			PUSH(xvm_io_chdir(path ? path : "") == 0);
			break;
		}

		case XOP_PWD:
			PUSH(vm_intern(vm, xvm_io_getcwd()));
			break;

		case XOP_UNAME:
			PUSH(vm_intern(vm, xvm_io_uname()));
			break;

		case XOP_WHOAMI:
			PUSH(vm_intern(vm, xvm_io_whoami()));
			break;

		/* std.app()/std.run(): start a bundle in a new task. */
		case XOP_APP: {
			s32 handle = vm->sp ? POP() : -1;
			const char *path = vm_str(vm, c, handle);

			PUSH(path ? xvm_io_run_app(path) : -1);
			break;
		}

		case XOP_HALT:
			vm->halted = 1;
			break;

		case XOP_JMP: {
			s32 off;
			if (!have(vm, 4)) { vm->halted = 1; break; }
			off = (s32)fetch_u32(vm->ip);
			vm->ip += 4;
			if (!jump_ok(c, off)) { klibc.printf("xvm: bad jump\n"); vm->halted = 1; }
			else vm->ip = c->code + off;
			break;
		}

		case XOP_JZ:
		case XOP_JNZ: {
			s32 off, v;
			if (!have(vm, 4)) { vm->halted = 1; break; }
			off = (s32)fetch_u32(vm->ip);
			vm->ip += 4;
			v = vm->sp ? POP() : 0;
			if ((op == XOP_JZ && v == 0) || (op == XOP_JNZ && v != 0)) {
				if (!jump_ok(c, off)) { klibc.printf("xvm: bad jump\n"); vm->halted = 1; }
				else vm->ip = c->code + off;
			}
			break;
		}

		case XOP_CALL: {
			u32 fidx, argc;
			if (!have(vm, 8)) { vm->halted = 1; break; }
			fidx = fetch_u32(vm->ip);
			argc = fetch_u32(vm->ip + 4);
			vm->ip += 8;
			if (fidx >= c->nfuncs || vm->sp < argc ||
			    c->func_argc[fidx] != argc) {
				vm->halted = 1;
				break;
			}
			if (vm->call_depth >= XVM_CALL_MAX ||
			    vm->sp - argc + c->func_locals[fidx] > XVM_STACK_MAX) {
				vm->halted = 1;
				break;
			}
			vm->calls[vm->call_depth].return_ip = vm->ip;
			vm->calls[vm->call_depth].base = (u32)(vm->sp - argc);
			vm->calls[vm->call_depth].locals = c->func_locals[fidx];
			vm->call_depth++;
			while (vm->sp < vm->calls[vm->call_depth - 1].base +
			       vm->calls[vm->call_depth - 1].locals)
				PUSH(0);
			vm->ip = c->code + c->func_offsets[fidx];
			break;
		}

		case XOP_RET: {
			s32 value = vm->sp ? POP() : 0;
			struct xvm_frame frame;

			if (!vm->call_depth) { vm->halted = 1; break; }
			frame = vm->calls[--vm->call_depth];
			vm->sp = frame.base;
			if (!vm->call_depth) {
				vm->retv = value;
				vm->halted = 1;
			} else {
				vm->ip = frame.return_ip;
				PUSH(value);
			}
			break;
		}

		case XOP_STORE: {
			u32 idx;
			if (!have(vm, 4)) { vm->halted = 1; break; }
			idx = fetch_u32(vm->ip);
			vm->ip += 4;
			if (!vm->call_depth || idx >= vm->calls[vm->call_depth - 1].locals ||
			    !vm->sp) { vm->halted = 1; break; }
			vm->stack[vm->calls[vm->call_depth - 1].base + idx] = POP();
			break;
		}

		case XOP_LOAD: {
			u32 idx;
			if (!have(vm, 4)) { vm->halted = 1; break; }
			idx = fetch_u32(vm->ip);
			vm->ip += 4;
			if (!vm->call_depth || idx >= vm->calls[vm->call_depth - 1].locals) {
				vm->halted = 1;
				break;
			}
			PUSH(vm->stack[vm->calls[vm->call_depth - 1].base + idx]);
			break;
		}

		default:
			klibc.printf("xvm: unknown opcode %u\n", op);
			vm->halted = 1;
			break;
		}
	}

	vm_free_strs(vm);
	return vm->retv;
}

void xvm_free(struct xvm_chunk *c)
{
	u32 i;

	if (!c)
		return;
	if (c->code)
		osd_free(c->code);
	if (c->consts_i)
		osd_free(c->consts_i);
	for (i = 0; i < c->nconsts_s; i++)
		if (c->consts_s && c->consts_s[i])
			osd_free((void *)c->consts_s[i]);
	if (c->consts_s)
		osd_free(c->consts_s);
	for (i = 0; i < c->nvars; i++)
		if (c->vars && c->vars[i])
			osd_free(c->vars[i]);
	if (c->vars)
		osd_free(c->vars);
	if (c->varvals)
		osd_free(c->varvals);
	for (i = 0; i < c->nfuncs; i++)
		if (c->funcs && c->funcs[i])
			osd_free(c->funcs[i]);
	if (c->funcs)
		osd_free(c->funcs);
	if (c->func_offsets)
		osd_free(c->func_offsets);
	if (c->func_argc)
		osd_free(c->func_argc);
	if (c->func_locals)
		osd_free(c->func_locals);
	memset(c, 0, sizeof(*c));
}
