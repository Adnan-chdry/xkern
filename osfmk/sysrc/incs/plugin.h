#ifndef SYSRC_PLUGIN_H
#define SYSRC_PLUGIN_H

#include "types.h"
#include "service.h"

enum sysrc_hook {
    SYSRC_HOOK_BOOT = 0,
    SYSRC_HOOK_PRE_START,
    SYSRC_HOOK_POST_START,
    SYSRC_HOOK_FAILURE,
    SYSRC_HOOK_SHUTDOWN,
    SYSRC_HOOK_COUNT,
};

/*
 * Plugins are compiled into the kernel but enabled/disabled at boot from
 * /etc/sysrc/plugins.list.  A hook may veto a transition by returning < 0.
 */
struct sysrc_plugin {
    const char *name;
    u32         version;
    u8          enabled;
    int       (*probe)(void);
    int       (*hook)(enum sysrc_hook hook, struct sysrc_service *svc);
};

int sysrc_plugin_register(const struct sysrc_plugin *plugin);
int sysrc_plugin_load_all(void); /* idempotent */
int sysrc_plugin_dispatch(enum sysrc_hook hook, struct sysrc_service *svc);
int sysrc_plugin_count(void);

#endif /* SYSRC_PLUGIN_H */
