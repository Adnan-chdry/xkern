#ifndef CONFIGFS_H
#define CONFIGFS_H

/*
 * configfs - small config-file helpers shared by sysrc, os.d and init.
 *
 * Files live in the boot ramfs.  A bare name such as "config" is resolved as
 * "config", "/config" and then "/etc/config" so that unit files can write
 *      header=/etc/config.conf
 * and read it back with
 *      check_line("config", "header");
 *
 * check_line() returns a pointer to the value (valid until the next configfs
 * call), NULL when the key is absent.  Use check_line_copy() when the value
 * has to be kept.
 */

#include "types.h"
#include "ramfs_compat.h"

#define CONFIGFS_OK     0
#define CONFIGFS_MISS   1
#define CONFIGFS_ERROR -1

typedef int (*config_line_cb)(const char *line, void *ctx);

/* Select the ramfs to read from (defaults to ramfs_get()). */
void configfs_set_fs(struct ramfs *fs);

/* Resolve a short name to an existing ramfs path.  Returns NULL if missing. */
const char *config_path(const char *name, char *buf, u32 len);
struct ramfs_file *configfs_open(const char *path, char *resolved, u32 len);

/* Find "key=value" in a file. Key matching ignores case and '-' / '_'. */
const char *check_line(const char *file, const char *key);
int check_line_copy(const char *file, const char *key, char *out, u32 out_len);

/* 0 = readable config, -1 = missing/empty; 1 = value matches, 0 = differs. */
int check_config(const char *file);
int check_specific(const char *file, const char *key, const char *expected);

/* Visit every non-empty, non-comment line.  A non-zero callback return stops
 * the walk and is returned; otherwise the number of lines is returned. */
int config_foreach_line(const char *file, config_line_cb cb, void *ctx);

#endif /* CONFIGFS_H */
