/*
 * sysmain.c - sysrc entry point called by kernel_main() through takeover().
 */

#include "sysrc.h"
#include "service.h"
#include "plugin.h"
#include "configfs.h"
#include "klibc.h"
#include <kernel.config>

static int g_sysrc_ready;

int sysrc_init(void)
{
    if (g_sysrc_ready)
        return CON_GRANT;

    configfs_set_fs(ramfs_get());
    if (sysrc_plugin_load_all() != 0) {
        console_log("plugin registry full");
        return CON_FAIL;
    }
    if (service_load_all() != 0) {
        console_log("no service units found in the initramfs");
        return CON_FAIL;
    }
    {
        /* example of configfs: check_line("config", "header") */
        const char *header = check_line("config", "header");

        if (header) {
            char msg[128];

            klibc.snprintf(msg, sizeof(msg), "config header: %s", header);
            console_log(msg);
        }
    }
    sysrc_plugin_dispatch(SYSRC_HOOK_BOOT, 0);
    g_sysrc_ready = 1;
    return CON_GRANT;
}

int sysrc_start(void)
{
    int failed;

    if (!g_sysrc_ready && sysrc_init() != CON_GRANT)
        return CON_FAIL;
    failed = service_start_default();
    if (failed)
        klibc.printf("sysrc: %d service(s) failed (rescue target active)\n", failed);
    return CON_GRANT; /* boot continues through the initram getty */
}

int sysrc_status(void)
{
    return service_count();
}

int takeover(void)
{
    int rc;

    console_log("process has started <sysrc>");
    rc = console_ret(sysrc_init());
    if (rc != CON_GRANT)
        return rc;
    return console_ret(sysrc_start());
}
