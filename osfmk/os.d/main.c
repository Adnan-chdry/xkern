#include "osd.h"
#include "heap.h"
#include "klibc.h"

static int g_osd_ready;

int osd_init(void)
{
	if (g_osd_ready)
		return 0;
	osd_heap_init();
	xvm_io_init();
	g_osd_ready = 1;
	klibc.printf("osd: xvm ready, heap %u KiB (%u free)\n",
		     OSD_HEAP_SIZE / 1024u, osd_heap_free());
	return 0;
}

int osd_run_app(const char *appdir)
{
	if (osd_init() != 0)
		return -1;
	return apprt_app_run(appdir);
}
