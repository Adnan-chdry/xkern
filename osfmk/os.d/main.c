#include "osd.h"
#include "heap.h"
#include "klibc.h"
#include "size_fmt.h"

static int g_osd_ready;

int osd_init(void)
{
	if (g_osd_ready)
		return 0;
	osd_heap_init();
	xvm_io_init();
	g_osd_ready = 1;
	{
		char heap[24], free[24];

		size_string(OSD_HEAP_SIZE, heap, sizeof(heap));
		size_string(osd_heap_free(), free, sizeof(free));
		klibc.printf("osd: xvm ready, heap %s (%s free)\n", heap, free);
	}
	return 0;
}

int osd_run_app(const char *appdir)
{
	if (osd_init() != 0)
		return -1;
	return apprt_app_run(appdir);
}
