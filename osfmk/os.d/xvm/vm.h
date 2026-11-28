#ifndef XVM_H_
#define XVM_H_

/*
 * XKERN VM (header magic: XA 02 00)
 *
 * File layout (little endian):
 *   [0..3]   magic 'X','A',2,0
 *   [4..7]   u32 nconsts_i
 *   [8..11]  u32 nconsts_s
 *   [12..15] u32 nvars
 *   [16..19] u32 nfuncs
 *   [20..23] u32 entry
 *   s32 consts_i[nconsts_i]
 *   str consts_s[nconsts_s]     (u16 len + bytes, no NUL)
 *   str vars[nvars]             (names)
 *   function[nfuncs]            (u16 name + u32 offset, argc, locals)
 *   u8  code[]                  (to EOF)
 */

#include "types.h"

enum {
	XOP_NOP = 0,
	XOP_PUSHI,   /* 1  push s32 immediate                */
	XOP_PUSHS,   /* 2  push string const idx             */
	XOP_ADD,     /* 3  a=pop b=pop push(a+b)             */
	XOP_SUB,     /* 4  push(a-b)                         */
	XOP_MUL,     /* 5  push(a*b)                         */
	XOP_DIV,     /* 6  push(a/b), div/0 => 0             */
	XOP_OUT,     /* 7  print int                         */
	XOP_HALT,    /* 8                                    */
	XOP_JMP,     /* 9  absolute jump to code offset      */
	XOP_JZ,      /* 10 pop, jump if zero                 */
	XOP_JNZ,     /* 11 pop, jump if nonzero              */
	XOP_CALL,    /* 12 call named func idx (argc popped)  */
	XOP_RET,     /* 13 return                            */
	XOP_STORE,   /* 14 pop -> var[idx]                   */
	XOP_LOAD,    /* 15 push var[idx]                     */
	XOP_OUTS,    /* 16 print string                      */
	XOP_MOD,     /* 17 push(a%b)                         */
	XOP_NEG,     /* 18 negate top of stack               */
	XOP_POP,     /* 19 discard top of stack              */
	XOP_LT,      /* 20 compare signed values             */
	XOP_LE,      /* 21 compare signed values             */
	XOP_GT,      /* 22 compare signed values             */
	XOP_GE,      /* 23 compare signed values             */
	XOP_EQ,      /* 24 compare equality                  */
	XOP_NE,      /* 25 compare inequality                */
	XOP_NOT,     /* 26 logical not*/
	XOP_IN,      /* 27 read s32 from console; prompt string idx on stack */
	XOP_INS,     /* 28 read a line, push runtime string handle          */
	XOP_STREQ,   /* 29 compare two string handles                       */
	XOP_TOKEN,   /* 30 line handle + index -> string handle             */
	XOP_ARGCOUNT,/* 31 line handle -> token count                       */
	XOP_LS,      /* 32 list a directory in the boot ramfs               */
	XOP_CAT,     /* 33 print a file from the boot ramfs                 */
	XOP_CD,      /* 34 change the shell working directory               */
	XOP_PWD,     /* 35 push current working directory as a string       */
	XOP_UNAME,   /* 36 push kernel version string                       */
	XOP_WHOAMI,  /* 37 push current user string                         */
	XOP_TAIL,    /* 38 line handle + index -> remaining tokens          */
	XOP_APP,     /* 39 spawn an XC app bundle, push child pid or -1      */
	XOP_INPASS,  /* 40 read a line with keyboard echo off                */
	XOP_AUTH,    /* 41 user + pass strings -> 1 on match                 */
	XOP_SETUSER, /* 42 set the session user, push 1                      */
};

#define XVM_STACK_MAX 4096
#define XVM_STR_MAX   128
#define XVM_MAX_STEPS 10000000ull /* watchdog: runaway app aborts, not hangs */
#define XVM_MAX_ITEMS 4096u      /* sanity cap per table */

struct xvm_chunk {
	u32  entry;
	u8  *code;
	u32  code_len;
	s32 *consts_i;
	u32  nconsts_i;
	const char **consts_s;
	u32  nconsts_s;
	char **vars;    /* var names (from file) */
	s32 *varvals;   /* runtime values        */
	u32  nvars;
	char **funcs;
	u32 *func_offsets;
	u32 *func_argc;
	u32 *func_locals;
	u32  nfuncs;
};

#define XVM_CALL_MAX 128

struct xvm_frame {
	u8 *return_ip;
	u32 base;
	u32 locals;
};

struct xvm_vm {
	s32 stack[XVM_STACK_MAX];
	u64 sp;
	u8 *ip;
	struct xvm_chunk *c;
	int halted;
	s32 retv;
	struct xvm_frame calls[XVM_CALL_MAX];
	u32 call_depth;
	char *strs[XVM_STR_MAX]; /* runtime strings from ins/token/pwd/... */
	u32  nstrs;
};

/* Load an .xa image from memory. Returns 0 on success, -1 on bad format.
 * Fails cleanly (no partial allocation kept) on malformed input. */
int xvm_load(struct xvm_chunk *c, const u8 *buf, u32 sz);

/* Execute a loaded chunk. Returns the value left by RET (or 0). */
s32 xvm_run(struct xvm_vm *vm);

void xvm_free(struct xvm_chunk *c);

/* One-shot: load + run + free. Returns RET value, or XVM_ERR on failure. */
#define XVM_ERR (-9999)
s32 xvm_exec(const u8 *buf, u32 sz);

#endif
