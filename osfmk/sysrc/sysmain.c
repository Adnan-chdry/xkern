/*
 * sysmain.c - sysrc lifecycle.  sysrc runs as PID 1 and resumes /init once
 * the service graph is up.
 */

#include "sysrc.h"
#include "service.h"
#include "plugin.h"
#include "configfs.h"
#include "init_ram_getty.h"
#include "boot.h"
#include "klibc.h"
#include <kernel.config>

static int g_sysrc_ready;

int sysrc_init(void)
{
    if (g_sysrc_ready)
        return CON_GRANT;

    configfs_set_fs(ramfs_get());
    script_set_fs(ramfs_get());
    if (sysrc_plugin_load_all() != 0) {
        console_log("plugin registry full");
        return CON_FAIL;
    }
    console_log("plugins loaded");
    if (service_load_all() != 0) {
        console_log("no service units found in the initramfs");
        return CON_FAIL;
    }
    console_log("units loaded");
    console_log("running boot hooks");
    {
        /* configfs helper example: check_line("config", "header") */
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
    console_log("starting units");
    failed = service_start_default();
    if (failed)
        klibc.printf("sysrc: %d service(s) failed (rescue target active)\n", failed);
    else
        console_log("service graph complete");
    return CON_GRANT; /* boot continues by resuming the /init task */
}

int sysrc_status(void)
{
    return service_count();
}

/* Task entry point: created as PID 1 by initram_getty_init().  Must never
 * return - the synthetic iretq frame has no caller to return to. */
void sysrc_task_main(void)
{
    console_set_sysrc_theme();
    console_log("process has started <sysrc>");
    if (console_ret(sysrc_init()) != CON_GRANT) {
        console_log("sysrc init failed");
        task_exit(CON_FAIL);
    }
    console_log("starting service graph");
    if (console_ret(sysrc_start()) != CON_GRANT) {
        console_log("sysrc start failed");
        task_exit(CON_FAIL);
    }
    sysrc_plugin_dispatch(SYSRC_HOOK_SHUTDOWN, 0);
    console_log("handing off to /init");
    initram_start_init();
    console_log("sysrc handoff complete");
    task_exit(CON_GRANT);
    for (;;)
        sched_switch(); /* unreachable; no timer IRQ to wake a halted task */
}
