#ifndef XVM_IO_H_
#define XVM_IO_H_

#include "types.h"

#define XVM_LINE_MAX 256
#define XVM_PATH_MAX 512

void xvm_io_init(void);
void xvm_io_out_str(const char *s);
void xvm_io_out_n(const char *s, u32 len);
void xvm_io_out_int(s32 v);

int  xvm_io_in_int(const char *prompt);
int  xvm_io_in_line(const char *prompt, char *buf, u32 cap);
int  xvm_io_in_pass(const char *prompt, char *buf, u32 cap);

/* Command-line tokenizer used by std.arg/std.argc/std.tail. */
int  xvm_io_token_at(const char *line, u32 index, char *out, u32 cap);
int  xvm_io_token_count(const char *line);
int  xvm_io_tail(const char *line, u32 index, char *out, u32 cap);

/* Real boot-ramfs operations used by the XC shell builtins. */
int  xvm_io_ls(const char *path);
int  xvm_io_cat(const char *path);
int  xvm_io_chdir(const char *path);
const char *xvm_io_getcwd(void);
const char *xvm_io_uname(void);
const char *xvm_io_whoami(void);
int  xvm_io_run_app(const char *path); /* spawn app task, returns pid or -1 */

#endif
