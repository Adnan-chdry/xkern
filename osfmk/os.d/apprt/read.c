/* apprt read - parse config.conf straight out of ramfs (no stdio). */

#include "apprt.h"
#include "../compat.h"

static int join(char *dst, const char *dir, const char *leaf)
{
	u32 dlen = (u32)strlen(dir);
	u32 llen = (u32)strlen(leaf);

	while (dlen && dir[dlen - 1] == '/')
		dlen--;
	if (dlen + 1 + llen + 1 > APPRT_PATH_MAX)
		return -1;
	memcpy(dst, dir, dlen);
	dst[dlen] = '/';
	memcpy(dst + dlen + 1, leaf, llen + 1);
	return 0;
}

static void trim(char *s)
{
	u32 n = (u32)strlen(s);
	char *p = s;

	while (*p == ' ' || *p == '\t')
		p++;
	if (p != s)
		memmove(s, p, n - (u32)(p - s) + 1);
	n = (u32)strlen(s);
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
		s[--n] = '\0';
}

int apprt_read_config(const char *appdir, struct app_config *cfg)
{
	struct ramfs *fs = ramfs_get();
	struct ramfs_file *f;
	char path[APPRT_PATH_MAX];
	char line[96];
	char *data;
	u32 pos = 0, llen;

	if (!fs || !cfg)
		return -1;

	memset(cfg, 0, sizeof(*cfg));

	if (join(path, appdir, APPRT_CONFIG) != 0)
		return -1;
	f = ramfs_lookup(fs, path);
	if (!f || !f->size)
		return -1;

	data = (char *)f->data;
	while (pos < f->size) {
		/* pull one line */
		llen = 0;
		while (pos < f->size && data[pos] != '\n' && llen < sizeof(line) - 1)
			line[llen++] = data[pos++];
		while (pos < f->size && data[pos] != '\n')
			pos++; /* skip overlong remainder */
		pos++; /* consume '\n' */
		line[llen] = '\0';

		trim(line);
		if (!line[0] || line[0] == '#')
			continue;

		char *eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq = '\0';
		char *key = line;
		char *val = eq + 1;
		trim(key);
		trim(val);

		if (!strcmp(key, "main")) {
			if (val[0] == '/') {
				strncpy(cfg->main_path, val, sizeof(cfg->main_path) - 1);
			} else {
				if (join(cfg->main_path, appdir, val) != 0)
					return -1;
			}
		} else if (!strcmp(key, "mode")) {
			strncpy(cfg->mode, val, sizeof(cfg->mode) - 1);
		}
	}

	/* defaults */
	if (!cfg->mode[0])
		strncpy(cfg->mode, "console", sizeof(cfg->mode) - 1);
	if (!cfg->main_path[0]) {
		if (join(cfg->main_path, appdir, APPRT_MAIN) != 0)
			return -1;
		if (!ramfs_lookup(fs, cfg->main_path)) {
			if (join(cfg->main_path, appdir, APPRT_MAIN_FB) != 0)
				return -1;
		}
	}
	if (!ramfs_lookup(fs, cfg->main_path)) {
		klibc.printf("apprt: %s: entry xa missing (%s)\n",
			     appdir, cfg->main_path);
		return -1;
	}
	return 0;
}
