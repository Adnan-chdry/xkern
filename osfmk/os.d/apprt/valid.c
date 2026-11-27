/* apprt valid - the bundle exists if config.conf and an entry xa do. */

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

int apprt_valid_dir(const char *appdir)
{
	struct ramfs *fs = ramfs_get();
	char path[APPRT_PATH_MAX];

	if (!appdir || !fs)
		return -1;

	if (join(path, appdir, APPRT_CONFIG) != 0)
		return -1;
	if (!ramfs_lookup(fs, path))
		return -1;

	if (join(path, appdir, APPRT_MAIN) == 0 && ramfs_lookup(fs, path))
		return 0;
	if (join(path, appdir, APPRT_MAIN_FB) == 0 && ramfs_lookup(fs, path))
		return 0;

	return -1;
}
