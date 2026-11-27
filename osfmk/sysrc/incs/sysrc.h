#ifndef SYSRC_H
#define SYSRC_H

/*
 * sysrc - the service manager for xkern.
 *
 * sysrc is created as PID 1 before the scheduler starts.  It resolves the
 * unit graph from the initramfs, runs the plugins, checks permissions and
 * starts the requested target before resuming the /init task.
 */

#include "types.h"
#include "../osperm.table"

/* permission policy */
#define PERM_DENY 0
#define PERM_ALLOW 1
#define PERM_ASK  2

struct perm_t {
    u16         id;
    const char *name;
    const char *title;
    u8          default_policy; /* PERM_ALLOW / PERM_DENY / PERM_ASK */
};

void console_log(const char *log);
int  console_ret(const int num);

/* lifecycle */
int  sysrc_init(void);
int  sysrc_start(void);
int  sysrc_status(void);
void sysrc_task_main(void); /* PID 1 task entry; never returns */

/* permissions */
int         perm_find(u16 id, struct perm_t *out);
int         perm_id_by_name(const char *name);
const char *perm_name(u16 id);
int         perm_check(u16 id, const char *service);
int         ask_perm(const char *service, u16 id);

#endif /* SYSRC_H */
