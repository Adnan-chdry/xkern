/*
 *  api.c - kernel-facing queries for the litter boot options.
 *
 *  These wrap args.c so call sites read like kernel policy instead of
 *  string scanning, e.g.:
 *
 *      if (litter_serial_enabled())
 *          serial_init();
 */

#include "litter.h"

int litter_serial_enabled(void)
{
    return !litter_has("nostdio");
}

int litter_usb_enabled(void)
{
    return !litter_has("nousb");
}

int litter_minimal(void)
{
    return litter_has("minimal");
}

int litter_clear_nvram(void)
{
    return litter_has("clear_nvram");
}

int litter_clear_cache(void)
{
    return litter_has("clear_cache");
}

/* Case-insensitive comparison of a length-delimited list entry with name. */
static int list_entry_is(const char *entry, u32 len, const char *name)
{
    u32 i;

    for (i = 0; i < len; i++) {
        unsigned char a = (unsigned char)entry[i];
        unsigned char b = (unsigned char)name[i];

        if (a >= 'A' && a <= 'Z')
            a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (unsigned char)(b - 'A' + 'a');
        if (!b || a != b)
            return 0;
    }
    return name[len] == '\0';
}

int litter_fs_allowed(const char *fs)
{
    const char *v = litter_value("nofs");

    if (!fs || !*fs || !*v)
        return 1;

    while (*v) {
        const char *end = v;

        while (*end && *end != ',')
            end++;

        if (list_entry_is(v, (u32)(end - v), fs))
            return 0;

        v = (*end == ',') ? end + 1 : end;
    }
    return 1;
}

const char *litter_boot_arg(void)
{
    return litter_value("boot");
}

/*
 *  -boot=<user>_<permission e.g. 600,129>
 *
 *  The user name itself may contain underscores, so only split on a '_'
 *  whose following character starts the numeric permission field.
 */
static u32 boot_split(const char *v)
{
    u32 len = litter_strlen(v);
    u32 i;

    for (i = len; i > 0; i--) {
        if (v[i - 1] == '_' && v[i] >= '0' && v[i] <= '9')
            return i - 1;
    }
    return len;
}

const char *litter_boot_user(void)
{
    static char user[64];
    const char *v = litter_value("boot");
    u32 split = boot_split(v);
    u32 i;

    if (!*v || split == 0)
        return "root0";

    if (split >= sizeof(user))
        split = sizeof(user) - 1;

    for (i = 0; i < split; i++)
        user[i] = v[i];
    user[i] = '\0';

    return user[0] ? user : "root0";
}

int litter_boot_perms(void)
{
    const char *v = litter_value("boot");
    u32 split = boot_split(v);
    const char *p;
    int perms = 0;
    int digits = 0;

    if (!*v || split >= litter_strlen(v))
        return -1;

    p = v + split + 1;
    while (*p >= '0' && *p <= '9') {
        perms = perms * 10 + (*p - '0');
        digits++;
        p++;
    }

    return digits ? perms : -1;
}
