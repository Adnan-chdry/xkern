/*
 * perm.c - the sysrc permission table and its policy lookups.
 *
 * Policy overrides live in /etc/sysrc/permissions.conf as
 *      <service>.<permission>=allow|deny|ask
 * e.g.  pci.service.con_hw_pci_edit=ask
 */

#include "sysrc.h"
#include "configfs.h"
#include "klibc.h"
#include <kernel.config>

static const struct perm_t perm_table[] = {
    {CON_ROOT,         "CON_ROOT",         "root access",             PERM_DENY},
    {CON_HW_PCI_EDIT,  "CON_HW_PCI_EDIT",  "PCI configuration access", PERM_DENY},
    {CON_GET_HW_MAPS,  "CON_GET_HW_MAPS",  "hardware map access",     PERM_ALLOW},
    {CON_MEM_RLTD,     "CON_MEM_RLTD",     "raw memory access",       PERM_DENY},
    {CON_GET_KEYBOARD, "CON_GET_KEYBOARD", "keyboard access",         PERM_ALLOW},
    {CON_GET_NET,      "CON_GET_NET",      "network access",          PERM_ALLOW},
    {CON_GET_STORAGE,  "CON_GET_STORAGE",  "storage access",          PERM_ALLOW},
    {CON_RUN_APP,      "CON_RUN_APP",      "application execution",   PERM_ALLOW},
    {CON_SERVICE_CTL,  "CON_SERVICE_CTL",  "service control",         PERM_ALLOW},
};

int perm_find(u16 id, struct perm_t *out)
{
    u32 i;

    for (i = 0; i < sizeof(perm_table) / sizeof(perm_table[0]); i++) {
        if (perm_table[i].id == id) {
            if (out)
                *out = perm_table[i];
            return 0;
        }
    }
    return -1;
}

/* Accepts "CON_GET_NET", "con_get_net" or "GET_NET". */
static int perm_name_equal(const char *given, const char *name)
{
    const char *a = given;

    if (!a || !name)
        return 0;
    if ((a[0] == 'C' || a[0] == 'c') &&
        (a[1] == 'O' || a[1] == 'o') &&
        (a[2] == 'N' || a[2] == 'n') && a[3] == '_')
        a += 4; /* skip the CON_ prefix on the caller's spelling */
    name += 4; /* table names always use CON_ */
    while (*a && *name) {
        if (klibc.tolower((unsigned char)*a) !=
            klibc.tolower((unsigned char)*name))
            return 0;
        a++;
        name++;
    }
    return *a == '\0' && *name == '\0';
}

int perm_id_by_name(const char *name)
{
    u32 i;

    if (!name || !name[0])
        return 0;

    for (i = 0; i < sizeof(perm_table) / sizeof(perm_table[0]); i++) {
        if (perm_name_equal(name, perm_table[i].name))
            return perm_table[i].id;
    }
    /* numeric form is accepted too (useful for XC return codes) */
    {
        int id = klibc.atoi(name);

        if (id > 0 && perm_find((u16)id, 0) == 0)
            return id;
    }
    return 0;
}

const char *perm_name(u16 id)
{
    struct perm_t p;

    if (perm_find(id, &p) != 0)
        return "CON_UNKNOWN";
    return p.name;
}

int ask_perm(const char *service, u16 id)
{
    char opt[8];
    int tries;

    if (!SYSRC_ALLOW_INTERACTIVE)
        return CON_DENY;
    console_log("permission prompt: interactive input required");

    for (tries = 0; tries < 3; tries++) {
        klibc.printf("sysrc: grant %s to %s? [y/n]: ",
                     perm_name(id), service ? service : "system");
        if (klibc.scanf_input(opt, sizeof(opt)) < 0)
            return CON_FAIL;
        if (klibc.strcmp(opt, "y") == 0 || klibc.strcmp(opt, "Y") == 0) {
            console_log("permission granted");
            return CON_GRANT;
        }
        if (klibc.strcmp(opt, "n") == 0 || klibc.strcmp(opt, "N") == 0) {
            console_log("permission denied");
            return CON_DENY;
        }
        console_log("enter y or n");
    }
    return CON_FAIL;
}

int perm_check(u16 id, const char *service)
{
    struct perm_t p;
    char key[96];
    char value[16];
    u32 i;

    if (perm_find(id, &p) != 0) {
        console_log("unknown permission requested");
        return CON_FAIL;
    }

    /* <service>.<lowercase permission name>=allow|deny|ask */
    i = 0;
    if (service) {
        for (; service[i] && i + 1 < sizeof(key); i++)
            key[i] = (char)klibc.tolower((unsigned char)service[i]);
    }
    if (i < sizeof(key) - 1)
        key[i++] = '.';
    {
        const char *n = p.name + 4; /* strip CON_ */

        for (; *n && i + 1 < sizeof(key); i++, n++)
            key[i] = (char)klibc.tolower((unsigned char)*n);
    }
    key[i] = '\0';

    if (check_line_copy(SYSRC_POLICY_FILE, key, value, sizeof(value)) ==
        CONFIGFS_OK) {
        if (klibc.strcmp(value, "allow") == 0)
            return CON_GRANT;
        if (klibc.strcmp(value, "deny") == 0)
            return CON_DENY;
        if (klibc.strcmp(value, "ask") == 0)
            return ask_perm(service, id);
    }

    switch (p.default_policy) {
    case PERM_ALLOW:
        return CON_GRANT;
    case PERM_ASK:
        return ask_perm(service, id);
    default:
        return CON_DENY;
    }
}
