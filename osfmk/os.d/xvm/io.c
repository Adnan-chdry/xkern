/* xvm io - kernel console + boot-ramfs operations for XC builtins. */

#include "klibc.h"
#include "io.h"
#include "../compat.h"
#include "init_ram_getty.h"
#include "kernel.h"
#include "../apprt/apprt.h"
#include "../loginct.h"

extern const char arch[];

static char g_cwd[XVM_PATH_MAX] = "/";

void xvm_io_init(void)
{
	g_cwd[0] = '/';
	g_cwd[1] = '\0';
}

void xvm_io_out_str(const char *s)
{
	if (s)
		klibc.printf("%s", s);
}

void xvm_io_out_n(const char *s, u32 len)
{
	u32 i;

	if (!s)
		return;
	for (i = 0; i < len; i++)
		klibc.putchar((unsigned char)s[i]);
}

void xvm_io_out_int(s32 v)
{
	klibc.printf("%d", v);
}

/* Real console input: print the prompt, read a line and parse an integer. */
int xvm_io_in_int(const char *prompt)
{
	char line[XVM_LINE_MAX];

	if (prompt)
		klibc.printf("%s", prompt);
	if (xvm_io_in_line(0, line, sizeof(line)) < 0)
		return 0;
	return (int)klibc.atoi(line);
}

int xvm_io_in_line(const char *prompt, char *buf, u32 cap)
{
	if (!buf || cap < 2)
		return -1;
	if (prompt)
		klibc.printf("%s", prompt);
	return klibc.scanf_input(buf, cap);
}

/* Password input: keep the keyboard driver from echoing typed characters. */
int xvm_io_in_pass(const char *prompt, char *buf, u32 cap)
{
	int ret;

	loginct_set_echo(1); //value has changed from 0 to 1 
	ret = xvm_io_in_line(prompt, buf, cap);
	klibc.printf("\n");
	loginct_set_echo(1);
	return ret;
}

/* ---- path handling ---------------------------------------------------- */

static int path_normalize(const char *raw, char *out, u32 cap)
{
	const char *p = raw;
	u32 len = 1;

	if (!out || cap < 2)
		return -1;
	out[0] = '/';
	out[1] = '\0';
	while (*p == '/')
		p++;

	while (*p) {
		const char *start = p;
		u32 clen;

		while (*p && *p != '/')
			p++;
		clen = (u32)(p - start);
		if (clen == 0 || (clen == 1 && start[0] == '.'))
			continue;
		if (clen == 2 && start[0] == '.' && start[1] == '.') {
			while (len > 1 && out[len - 1] != '/')
				len--;
			if (len > 1)
				len--;
			out[len] = '\0';
			continue;
		}
		if (len + clen + 2 >= cap)
			return -1;
		if (len > 1)
			out[len++] = '/';
		klibc.memcpy(out + len, start, clen);
		len += clen;
		out[len] = '\0';
	}
	return 0;
}

static int resolve_path(const char *path, char *out, u32 cap)
{
	char raw[XVM_PATH_MAX * 2];
	int n;

	if (!path || !*path)
		path = g_cwd;
	if (path[0] == '/') {
		n = klibc.snprintf(raw, sizeof(raw), "%s", path);
	} else {
		n = klibc.snprintf(raw, sizeof(raw), "%s/%s", g_cwd, path);
	}
	if (n < 0 || (u32)n >= sizeof(raw))
		return -1;
	return path_normalize(raw, out, cap);
}

/* ---- command-line tokens --------------------------------------------- */

static const char *scan_token(const char *p, char *out, u32 cap, u32 *written)
{
	int quote = 0;
	u32 n = 0;

	while (*p && (quote || !klibc.isspace((unsigned char)*p))) {
		char c = *p++;

		if (c == '"' || c == '\'') {
			if (!quote) {
				quote = c;
				continue;
			}
			if (quote == c) {
				quote = 0;
				continue;
			}
		}
		if (out && n + 1 < cap)
			out[n++] = c;
	}
	if (out) {
		out[n] = '\0';
		if (written)
			*written = n;
	}
	return p;
}

static const char *skip_spaces(const char *p)
{
	while (*p && klibc.isspace((unsigned char)*p))
		p++;
	return p;
}

static int token_bounds(const char *line, u32 want, u32 *start, u32 *end)
{
	const char *p = line ? line : "";
	u32 index = 0;

	p = skip_spaces(p);
	while (*p) {
		const char *tok = p;

		p = scan_token(p, 0, 0, 0);
		if (index == want) {
			if (start)
				*start = (u32)(tok - line);
			if (end)
				*end = (u32)(p - line);
			return 1;
		}
		index++;
		p = skip_spaces(p);
	}
	return 0;
}

int xvm_io_token_count(const char *line)
{
	const char *p = skip_spaces(line ? line : "");
	u32 count = 0;

	while (*p) {
		count++;
		p = skip_spaces(scan_token(p, 0, 0, 0));
	}
	return (int)count;
}

int xvm_io_token_at(const char *line, u32 index, char *out, u32 cap)
{
	u32 start, end;

	if (!out || cap < 1)
		return 0;
	if (!token_bounds(line, index, &start, &end))
		return 0;
	(void)end;
	(void)scan_token((line ? line : "") + start, out, cap, 0);
	return 1;
}

int xvm_io_tail(const char *line, u32 index, char *out, u32 cap)
{
	const char *p;
	u32 start, w = 0;

	if (!out || cap < 1)
		return 0;
	if (!token_bounds(line, index, &start, 0)) {
		out[0] = '\0';
		return 0;
	}

	p = skip_spaces((line ? line : "") + start);
	while (*p) {
		char token[XVM_LINE_MAX];

		p = scan_token(p, token, sizeof(token), 0);
		if (w > 0 && w + 1 < cap)
			out[w++] = ' ';
		{
			u32 i;
			for (i = 0; token[i] && w + 1 < cap; i++)
				out[w++] = token[i];
		}
		p = skip_spaces(p);
	}
	out[w] = '\0';
	return 1;
}

/* ---- shell operations on the boot ramfs ------------------------------- */

int xvm_io_ls(const char *path)
{
	char full[XVM_PATH_MAX];
	char name[RAMFS_NAME_MAX];
	u32 i;

	if (resolve_path(path, full, sizeof(full)) != 0)
		return 1;
	if (fs_access(full, 0) != 0) {
		klibc.printf("ls: %s: no such file or directory\n", full);
		return 1;
	}
	for (i = 0; i < RAMFS_MAX_FILES; i++) {
		int type = fs_getdents(full, i, name, sizeof(name));

		if (type <= 0)
			break;
		klibc.printf("%s", name);
		if (type == XKERN_DT_DIR)
			klibc.putchar('/');
		klibc.putchar('\n');
	}
	return 0;
}

int xvm_io_cat(const char *path)
{
	char full[XVM_PATH_MAX];
	struct ramfs_file *f;

	if (resolve_path(path, full, sizeof(full)) != 0)
		return 1;
	f = ramfs_lookup(ramfs_get(), full);
	if (!f) {
		klibc.printf("cat: %s: no such file\n", full);
		return 1;
	}
	xvm_io_out_n((const char *)f->data, f->size);
	return 0;
}

int xvm_io_chdir(const char *path)
{
	char full[XVM_PATH_MAX];

	if (resolve_path(path, full, sizeof(full)) != 0)
		return 1;
	if (fs_access(full, 0) != 0) {
		klibc.printf("cd: %s: no such directory\n", full);
		return 1;
	}
	klibc.strncpy(g_cwd, full, sizeof(g_cwd) - 1);
	g_cwd[sizeof(g_cwd) - 1] = '\0';
	return 0;
}

const char *xvm_io_getcwd(void)
{
	return g_cwd;
}

const char *xvm_io_uname(void)
{
	static char buf[128];

	klibc.snprintf(buf, sizeof(buf), "XKERN %s %s", kernrelease, arch);
	return buf;
}

const char *xvm_io_whoami(void)
{
	return loginct_current_user();
}

/* Find a bundle from an absolute path, a relative path, a bare app name or
 * a name under /Applications.  The shell passes whatever the user typed. */
static int appdir_from_arg(const char *path, char *out, u32 cap)
{
	if (!path || !*path || !out || cap < 2)
		return -1;

	if (path[0] == '/') {
		if ((u32)klibc.snprintf(out, cap, "%s", path) >= cap)
			return -1;
		return apprt_valid_dir(out) == 0 ? 0 : -1;
	}

	if (resolve_path(path, out, cap) == 0 && apprt_valid_dir(out) == 0)
		return 0;
	if ((u32)klibc.snprintf(out, cap, "/Applications/%s.app", path) < cap &&
	    apprt_valid_dir(out) == 0)
		return 0;
	if ((u32)klibc.snprintf(out, cap, "/Applications/%s", path) < cap &&
	    apprt_valid_dir(out) == 0)
		return 0;
	return -1;
}

int xvm_io_run_app(const char *path)
{
	char appdir[XVM_PATH_MAX];

	if (appdir_from_arg(path, appdir, sizeof(appdir)) != 0) {
		klibc.printf("app: %s: not found\n", path ? path : "");
		return -1;
	}
	return apprt_app_spawn(appdir);
}
