#ifndef LITTER_H
#define LITTER_H

/*
 *  litter - the kernel boot-option getty.
 *
 *  GRUB hands the kernel a Multiboot2 command line:
 *
 *      multiboot2 /boot/kernel -nostdio -nousb -minimal
 *
 *  boot_run() (devkits/gpukit/BootScreen/boot.c) parses the Multiboot2
 *  information structure and passes mbi.cmdline to litter_init() before
 *  anything else runs.  Every part of the kernel can then query the
 *  options through the accessors below instead of scanning the string.
 *
 *  Options live in args.c, the public queries in api.c, the freestanding
 *  string helpers in support.c.
 */

#include "types.h"
#include "config.h"

/* ---- lifecycle ------------------------------------------------------- */

/* Tokenise and store the GRUB Multiboot2 command line.  Safe with NULL/"".
 * May be called again to replace the current options. */
void litter_init(const char *cmdline);

/* Forget all options. */
void litter_reset(void);

/* 1 once litter_init() has run (even with an empty command line). */
int litter_ready(void);

/* Raw (untokenised) command line, "" when none was supplied. */
const char *litter_cmdline(void);

/* Token table: litter_argc() entries, each optionally prefixed with '-'. */
u32 litter_argc(void);
const char *litter_argv(u32 index);

/* ---- generic lookup -------------------------------------------------- */

/* 1 when "-name" (or "name") is present. */
int litter_has(const char *name);

/* Value part of "key=value" / "-key=value", "" when absent. */
const char *litter_value(const char *key);

/* ---- boot-option queries --------------------------------------------- */

/* -nostdio: serial console disabled. */
int litter_serial_enabled(void);

/* -nousb: skip USB bring-up. */
int litter_usb_enabled(void);

/* -minimal: skip the graphical boot splash. */
int litter_minimal(void);

/* -clear_nvram / -clear_cache. */
int litter_clear_nvram(void);
int litter_clear_cache(void);

/* -nofs="ext3,ramfs": 0 when the named filesystem is disabled. */
int litter_fs_allowed(const char *fs);

/* -boot=<user>_<permission e.g. 600,129> */
const char *litter_boot_arg(void);
const char *litter_boot_user(void);   /* "root0" when unset/malformed  */
int litter_boot_perms(void);          /* -1 when unset/malformed       */

/* ---- internal freestanding helpers (support.c) ----------------------- */

u32 litter_strlen(const char *s);
int litter_strcmp(const char *a, const char *b);
int litter_strncmp(const char *a, const char *b, u32 n);
int litter_strcasecmp(const char *a, const char *b);

#endif /* LITTER_H */
