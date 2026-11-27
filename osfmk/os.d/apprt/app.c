/* apprt app - validate the bundle, load its entry, run it on the xvm. */

#include "apprt.h"
#include "../compat.h"
#include "../xvm/vm.h"

int apprt_app_run(const char *appdir)
{
	struct app_config cfg;
	const u8 *img;
	u32 sz;
	s32 r;

	if (apprt_valid_dir(appdir) != 0) {
		klibc.printf("apprt: %s: not a valid app bundle\n", appdir);
		return -1;
	}
	if (apprt_read_config(appdir, &cfg) != 0)
		return -1;
	if (apprt_load_xa(cfg.main_path, &img, &sz) != 0)
		return -1;

	klibc.printf("apprt: running %s (%s mode, %u bytes)\n",
		     cfg.main_path, cfg.mode, sz);
	r = xvm_exec(img, sz);
	if (r == XVM_ERR)
		klibc.printf("apprt: %s: bad image\n", appdir);
	return (int)r;
}
