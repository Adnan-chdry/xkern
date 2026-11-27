/* apprt open - pull an .xa image out of ramfs. */

#include "apprt.h"
#include "../compat.h"

int apprt_load_xa(const char *path, const u8 **out, u32 *sz)
{
	struct ramfs *fs = ramfs_get();
	struct ramfs_file *f;

	if (!fs || !path || !out || !sz)
		return -1;

	f = ramfs_lookup(fs, path);
	if (!f || !f->data || !f->size) {
		klibc.printf("apprt: %s: not in ramfs\n", path);
		return -1;
	}
	*out = f->data; /* ramfs owns the buffer; xvm copies what it needs */
	*sz = f->size;
	return 0;
}
