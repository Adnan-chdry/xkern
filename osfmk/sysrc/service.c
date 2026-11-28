/*
 * service.c - unit loader, dependency graph and target branching.
 *
 * Unit files are read straight from the initramfs with the configfs helpers:
 *      header=/etc/config.conf
 * becomes check_line("header", ...)-style access from any other unit.
 */

#include "service.h"
#include "plugin.h"
#include "sysrc.h"
#include "configfs.h"
#include "klibc.h"
#include "init_ram_getty.h"
#include "litter.h"
#include <kernel.config>

static struct sysrc_service g_services[SYSRC_MAX_SERVICES];
static int g_service_count;
static char g_target[SVC_NAME_MAX] = SYSRC_DEFAULT_TARGET;
static int g_rescue;

static void copy_field(char *dst, u32 len, const char *file, const char *key)
{
    if (check_line_copy(file, key, dst, len) != CONFIGFS_OK)
        dst[0] = '\0';
}

static void split_list(char dst[SVC_LIST_MAX][SVC_NAME_MAX], u8 *count,
                       const char *value)
{
    u32 i;

    *count = 0;
    if (!value)
        return;
    while (*value && *count < SVC_LIST_MAX) {
        char *out = dst[*count];
        u32 n = 0;

        while (*value == ' ' || *value == '\t' || *value == ',')
            value++;
        if (!*value)
            break;
        while (*value && *value != ' ' && *value != '\t' && *value != ',' &&
               n + 1 < SVC_NAME_MAX)
            out[n++] = *value++;
        out[n] = '\0';
        (*count)++;
    }
}

static int load_unit_cb(const char *name, void *ctx)
{
    struct sysrc_service *s;
    char path[128];
    char value[SVC_TEXT_MAX];
    u32 len;

    (void)ctx;
    if (g_service_count >= SYSRC_MAX_SERVICES)
        return 1;
    len = (u32)klibc.strlen(name);
    if (len < 8 || klibc.strcmp(name + len - 8, ".service") != 0)
        return 0;

    s = &g_services[g_service_count++];
    klibc.memset(s, 0, sizeof(*s));
    klibc.snprintf(path, sizeof(path), "%s/%s", SYSRC_UNIT_DIR, name);
    len = len - 8;
    if (len >= sizeof(s->name))
        len = sizeof(s->name) - 1;
    klibc.memcpy(s->name, name, len);
    s->name[len] = '\0';

    copy_field(s->desc, sizeof(s->desc), path, "Description");
    copy_field(s->exec, sizeof(s->exec), path, "ExecStart");
    copy_field(value, sizeof(value), path, "Type");
    if (klibc.strcmp(value, "app") == 0)
        s->type = SVC_APP;
    else if (klibc.strcmp(value, "fork") == 0)
        s->type = SVC_FORK;
    else
        s->type = SVC_ONESHOT;

    copy_field(value, sizeof(value), path, "After");
    {
        u8 n = 0;
        split_list(s->after, &n, value);
    }
    copy_field(value, sizeof(value), path, "Wants");
    {
        u8 n = 0;
        split_list(s->wants, &n, value);
    }
    copy_field(value, sizeof(value), path, "Requires");
    {
        u8 n = 0;
        split_list(s->requires, &n, value);
    }

    copy_field(s->target, sizeof(s->target), path, "Target");
    if (!s->target[0])
        klibc.strcpy(s->target, "basic");
    copy_field(s->on_failure, sizeof(s->on_failure), path, "OnFailure");
    copy_field(s->condition_hw, sizeof(s->condition_hw), path, "ConditionHardware");
    copy_field(s->condition_arg, sizeof(s->condition_arg), path, "ConditionBootArg");
    copy_field(s->condition_file, sizeof(s->condition_file), path, "ConditionFile");
    copy_field(s->condition_perm, sizeof(s->condition_perm), path, "ConditionPerm");
    copy_field(s->perm, sizeof(s->perm), path, "Perm");
    return 0;
}

int service_load_all(void)
{
    int ret;

    g_service_count = 0;
    ret = config_foreach_line(SYSRC_UNIT_LIST, load_unit_cb, 0);
    if (ret < 0 || g_service_count == 0)
        return -1;
    return 0;
}

struct sysrc_service *service_find(const char *name)
{
    int i;

    if (!name)
        return 0;
    for (i = 0; i < g_service_count; i++) {
        if (klibc.strcmp(g_services[i].name, name) == 0)
            return &g_services[i];
    }
    return 0;
}

int service_count(void)
{
    return g_service_count;
}

static int condition_met(struct sysrc_service *s)
{
    const char *hw = s->condition_hw;

    if (hw[0]) {
        if (klibc.strcmp(hw, "always") == 0) {
            /* no condition */
        } else if (klibc.strcmp(hw, "never") == 0) {
            return 0;
        } else if (klibc.strcmp(hw, "usb") == 0) {
            if (!USB_HW)
                return 0;
        } else if (klibc.strcmp(hw, "ps2") == 0) {
            if (!PS2_HW)
                return 0;
        } else if (klibc.strcmp(hw, "serial") == 0) {
            if (!SERIAL_LOGGING)
                return 0;
        } else if (klibc.strcmp(hw, "gui") == 0) {
            if (!BOOT_ENABLE_PLYMOUTH && !litter_has("gui"))
                return 0;
        } else {
            return 0; /* unknown condition: fail closed */
        }
    }
    if (s->condition_arg[0] && !litter_has(s->condition_arg))
        return 0;
    if (s->condition_file[0] && !ramfs_lookup(ramfs_get(), s->condition_file))
        return 0;
    if (s->condition_perm[0]) {
        u16 id = (u16)perm_id_by_name(s->condition_perm);

        if (!id || perm_check(id, s->name) != CON_GRANT)
            return 0;
    }
    return 1;
}

static int target_active(const char *target)
{
    if (!target || !target[0])
        return 1;
    if (klibc.strcmp(target, "sysinit") == 0 ||
        klibc.strcmp(target, "basic") == 0)
        return 1; /* always part of the boot graph */
    if (klibc.strcmp(target, g_target) == 0)
        return 1;
    if (klibc.strcmp(target, "graphical") == 0)
        return BOOT_ENABLE_PLYMOUTH || litter_has("gui");
    if (klibc.strcmp(target, "rescue") == 0)
        return g_rescue;
    return 0;
}

static int run_exec(struct sysrc_service *s)
{
    char cmd[SVC_EXEC_MAX];
    char *argv[INIT_TOKENS_MAX];
    int argc;

    if (!s->exec[0])
        return 0;
    klibc.strncpy(cmd, s->exec, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = '\0';
    argc = script_tokenize(cmd, argv);
    if (argc <= 0)
        return -1;
    if (klibc.strcmp(argv[0], "true") == 0)
        return 0;
    if (klibc.strcmp(argv[0], "false") == 0)
        return -1;
    return script_exec(argc, argv);
}

static int start_dependency(const char *name, int required)
{
    struct sysrc_service *dep = service_find(name);

    if (!dep) {
        if (required) {
            char msg[96];

            klibc.snprintf(msg, sizeof(msg), "missing dependency %s", name);
            console_log(msg);
            return -1;
        }
        return 0;
    }
    return service_start(name);
}

int service_start(const char *name)
{
    struct sysrc_service *s = service_find(name);
    int i;

    if (!s)
        return -1;
    if (s->state == SVC_ACTIVE || s->state == SVC_SKIPPED)
        return 0;
    if (s->state == SVC_FAILED)
        return -1;
    if (s->visit == 1) {
        console_log("dependency cycle detected");
        s->state = SVC_FAILED;
        s->visit = 2;
        return -1;
    }
    s->visit = 1;

    for (i = 0; i < SVC_LIST_MAX && s->requires[i][0]; i++) {
        if (start_dependency(s->requires[i], 1) < 0)
            goto fail;
    }
    for (i = 0; i < SVC_LIST_MAX && s->wants[i][0]; i++)
        start_dependency(s->wants[i], 0);
    for (i = 0; i < SVC_LIST_MAX && s->after[i][0]; i++)
        start_dependency(s->after[i], 0);

    if (!condition_met(s)) {
        s->state = SVC_SKIPPED;
        s->visit = 2;
        return 0;
    }
    if (sysrc_plugin_dispatch(SYSRC_HOOK_PRE_START, s) < 0)
        goto fail;
    if (run_exec(s) < 0)
        goto fail;
    sysrc_plugin_dispatch(SYSRC_HOOK_POST_START, s);
    s->state = SVC_ACTIVE;
    s->visit = 2;
    return 0;

fail:
    s->state = SVC_FAILED;
    s->visit = 2;
    g_rescue = 1;
    sysrc_plugin_dispatch(SYSRC_HOOK_FAILURE, s);
    if (s->on_failure[0] && service_find(s->on_failure))
        service_start(s->on_failure);
    return -1;
}

int service_start_target(const char *target)
{
    int i, failed = 0;

    if (target && target[0]) {
        u32 n = (u32)klibc.strlen(target);

        if (n >= sizeof(g_target))
            n = sizeof(g_target) - 1;
        klibc.memcpy(g_target, target, n);
        g_target[n] = '\0';
    }
    for (i = 0; i < g_service_count; i++) {
        if (!target_active(g_services[i].target))
            continue;
        if (service_start(g_services[i].name) < 0)
            failed++;
    }
    return failed;
}

int service_start_default(void)
{
    const char *def = check_line(SYSRC_SYSTEM_CONF, "Default");

    if (def && def[0])
        return service_start_target(def);
    return service_start_target(SYSRC_DEFAULT_TARGET);
}

void service_dump(void)
{
    int i;

    for (i = 0; i < g_service_count; i++) {
        struct sysrc_service *s = &g_services[i];

        klibc.printf("com.sysrc.oarc: [%s] <%s> +%s\n", s->name, s->target,
                     s->state == SVC_ACTIVE ? "active" :
                     s->state == SVC_FAILED ? "failed" :
                     s->state == SVC_SKIPPED ? "skipped" : "inactive");
    }
}
