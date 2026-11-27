/*
 * plugin.c - sysrc hook registry.
 *
 * Built-in plugins are registered here; /etc/sysrc/plugins.list decides which
 * of them are enabled for the current boot.  Additional compiled-in plugins
 * can be registered by their subsystem with sysrc_plugin_register().
 */

#include "plugin.h"
#include "sysrc.h"
#include "configfs.h"
#include "init_ram_getty.h"
#include "apprt/apprt.h"
#include "litter.h"
#include "tsc.h"
#include "klibc.h"
#include <kernel.config>

static struct sysrc_plugin g_plugins[SYSRC_MAX_PLUGINS];
static u32 g_plugin_count;
static int g_loaded;

static int always_probe(void) { return 1; }

static int audit_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    char msg[128];

    switch (hook) {
    case SYSRC_HOOK_BOOT:
        console_log("plugin audit: boot");
        break;
    case SYSRC_HOOK_PRE_START:
        klibc.snprintf(msg, sizeof(msg), "starting %s (%s)",
                       svc ? svc->name : "?", svc ? svc->target : "?");
        console_log(msg);
        break;
    case SYSRC_HOOK_POST_START:
        klibc.snprintf(msg, sizeof(msg), "started %s", svc ? svc->name : "?");
        console_log(msg);
        break;
    case SYSRC_HOOK_FAILURE:
        klibc.snprintf(msg, sizeof(msg), "failed %s", svc ? svc->name : "?");
        console_log(msg);
        break;
    case SYSRC_HOOK_SHUTDOWN:
        console_log("plugin audit: shutdown");
        break;
    default:
        break;
    }
    return 0;
}

static int perm_gate_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    u16 id;

    if (hook != SYSRC_HOOK_PRE_START || !svc || !svc->perm[0])
        return 0;
    id = (u16)perm_id_by_name(svc->perm);
    if (!id) {
        console_log("service requests an unknown permission");
        return -1;
    }
    if (perm_check(id, svc->name) != CON_GRANT) {
        console_log("service denied by permission gate");
        return -1;
    }
    return 0;
}

static int recovery_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    char msg[128];

    if (hook != SYSRC_HOOK_FAILURE)
        return 0;
    klibc.snprintf(msg, sizeof(msg), "recovery: %s failed, branching to %s",
                   svc ? svc->name : "?", SYSRC_RESCUE_TARGET);
    console_log(msg);
    return 0;
}

/* Wall-clock timing for the unit graph, using the calibrated TSC. */
static u64 g_trace_boot_ms;
static u64 g_trace_service_ms;

static int trace_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    char msg[128];
    u64 now = tsc_ms();

    switch (hook) {
    case SYSRC_HOOK_BOOT:
        g_trace_boot_ms = now;
        console_log("plugin trace: timing started");
        break;
    case SYSRC_HOOK_PRE_START:
        g_trace_service_ms = now;
        break;
    case SYSRC_HOOK_POST_START:
        klibc.snprintf(msg, sizeof(msg), "trace: %s took %u ms",
                       svc ? svc->name : "?",
                       (u32)(now - g_trace_service_ms));
        console_log(msg);
        break;
    case SYSRC_HOOK_SHUTDOWN:
        klibc.snprintf(msg, sizeof(msg),
                       "trace: service graph brought up in %u ms",
                       (u32)(now - g_trace_boot_ms));
        console_log(msg);
        break;
    default:
        break;
    }
    return 0;
}

/* Check that Type=app units point at a real XA bundle in the initramfs. */
static int xc_validate_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    char cmd[SVC_EXEC_MAX];
    char *argv[INIT_TOKENS_MAX];
    char msg[128];
    int argc;

    if (hook != SYSRC_HOOK_PRE_START || !svc || svc->type != SVC_APP)
        return 0;
    if (!svc->exec[0])
        return 0;

    klibc.strncpy(cmd, svc->exec, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = '\0';
    argc = script_tokenize(cmd, argv);
    if (argc < 2 || klibc.strcmp(argv[0], "app") != 0)
        return 0;

    if (apprt_valid_dir(argv[1]) != 0) {
        klibc.snprintf(msg, sizeof(msg), "invalid XA bundle: %s", argv[1]);
        console_log(msg);
        return -1;
    }
    klibc.snprintf(msg, sizeof(msg), "XA bundle ok: %s", argv[1]);
    console_log(msg);
    return 0;
}

/* Boot arguments can toggle verbose sysrc behaviour. */
static int bootargs_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    char msg[128];

    if (hook == SYSRC_HOOK_BOOT) {
        if (litter_has("sysrc-debug"))
            console_log("plugin bootargs: sysrc-debug enabled");
        else
            console_log("plugin bootargs: sysrc-debug off");
        return 0;
    }
    if (hook != SYSRC_HOOK_PRE_START || !litter_has("sysrc-debug"))
        return 0;
    klibc.snprintf(msg, sizeof(msg), "bootargs: entering %s", svc->name);
    console_log(msg);
    return 0;
}

/* Final unit status dump, plus a compact count at boot. */
static int status_hook(enum sysrc_hook hook, struct sysrc_service *svc)
{
    char msg[128];

    (void)svc;
    if (hook == SYSRC_HOOK_BOOT) {
        klibc.snprintf(msg, sizeof(msg), "sysrc status: %d units, %d plugins",
                       service_count(), sysrc_plugin_count());
        console_log(msg);
        return 0;
    }
    if (hook == SYSRC_HOOK_SHUTDOWN) {
        console_log("sysrc status: final unit states");
        service_dump();
    }
    return 0;
}

static const struct sysrc_plugin g_builtin_plugins[] = {
    {"audit",       1, 1, always_probe, audit_hook},
    {"perm_gate",   1, 1, always_probe, perm_gate_hook},
    {"recovery",    1, 1, always_probe, recovery_hook},
    {"trace",       1, 1, always_probe, trace_hook},
    {"xc_validate", 1, 1, always_probe, xc_validate_hook},
    {"bootargs",    1, 1, always_probe, bootargs_hook},
    {"status",      1, 1, always_probe, status_hook},
};

int sysrc_plugin_register(const struct sysrc_plugin *plugin)
{
    u32 i;

    if (!plugin || !plugin->name)
        return -1;
    for (i = 0; i < g_plugin_count; i++) {
        if (klibc.strcmp(g_plugins[i].name, plugin->name) == 0)
            return 0; /* already registered */
    }
    if (g_plugin_count >= SYSRC_MAX_PLUGINS)
        return -1;
    g_plugins[g_plugin_count++] = *plugin;
    return 0;
}

static int load_cb(const char *line, void *ctx)
{
    char name[32];
    char value[16];
    const char *eq;
    u32 len, i;

    (void)ctx;
    eq = klibc.strchr(line, '=');
    if (!eq)
        return 0;
    len = (u32)(eq - line);
    if (len >= sizeof(name))
        len = sizeof(name) - 1;
    klibc.memcpy(name, line, len);
    name[len] = '\0';
    for (i = 0; name[i]; i++)
        name[i] = (char)klibc.tolower((unsigned char)name[i]);

    for (i = 0; i < g_plugin_count; i++) {
        char registered[32];
        u32 j;

        for (j = 0; g_plugins[i].name[j] && j < sizeof(registered) - 1; j++)
            registered[j] = (char)klibc.tolower((unsigned char)g_plugins[i].name[j]);
        registered[j] = '\0';
        if (klibc.strcmp(name, registered) == 0) {
            g_plugins[i].enabled = (u8)(klibc.atoi(eq + 1) != 0);
            break;
        }
    }
    return 0;
}

int sysrc_plugin_load_all(void)
{
    u32 i;

    if (g_loaded)
        return 0;
    for (i = 0; i < sizeof(g_builtin_plugins) / sizeof(g_builtin_plugins[0]); i++)
        sysrc_plugin_register(&g_builtin_plugins[i]);
    for (i = 0; i < g_plugin_count; i++) {
        if (g_plugins[i].probe && g_plugins[i].probe() <= 0)
            g_plugins[i].enabled = 0;
    }
    config_foreach_line(SYSRC_PLUGIN_LIST, load_cb, 0);
    g_loaded = 1;
    return 0;
}

int sysrc_plugin_dispatch(enum sysrc_hook hook, struct sysrc_service *svc)
{
    u32 i;
    int failed = 0;

    if (hook < 0 || hook >= SYSRC_HOOK_COUNT)
        return -1;
    for (i = 0; i < g_plugin_count; i++) {
        if (!g_plugins[i].enabled || !g_plugins[i].hook)
            continue;
        if (g_plugins[i].hook(hook, svc) < 0)
            failed = 1;
    }
    return failed ? -1 : 0;
}

int sysrc_plugin_count(void)
{
    return (int)g_plugin_count;
}
