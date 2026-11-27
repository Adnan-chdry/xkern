#ifndef APPRT_H_
#define APPRT_H_

/*
 * apprt - app bundle runtime, ramfs edition.
 *
 * Bundle layout (flat ramfs, leading '/' stripped on lookup):
 *   <appdir>/config.conf      required
 *   <appdir>/src/main.xa      entry (or bin/main.xa)
 *
 * config.conf keys:  main=<path>   mode=<console|gui>
 */

#include "types.h"
#include "ramfs_compat.h"

#define APPRT_CONFIG  "config.conf"
#define APPRT_MAIN    "src/main.xa"
#define APPRT_MAIN_FB "bin/main.xa"
#define APPRT_PATH_MAX (RAMFS_NAME_MAX + 8)

struct app_config {
	char main_path[APPRT_PATH_MAX]; /* absolute path inside ramfs */
	char mode[16];
};

int apprt_valid_dir(const char *appdir);
int apprt_read_config(const char *appdir, struct app_config *cfg);
int apprt_load_xa(const char *path, const u8 **out, u32 *sz);
int apprt_app_run(const char *appdir);
int apprt_app_spawn(const char *appdir); /* run bundle in a new task, pid or -1 */

#endif
