#ifndef OSD_H
#define OSD_H

/*
 * os.d - xvm + app runtime, kernel side.
 *
 * osd_init() must be called from kernel main before anything
 * runs an app (it sets up the os.d heap and the xvm io layer).
 */

#include "xvm/xvm.h"
#include "apprt/apprt.h"

#define OSD_INIT_APP_PATH "/Applications/init.app"

int  osd_init(void);
int  osd_run_app(const char *appdir); /* validate + load + run, -1 on failure */

#endif
