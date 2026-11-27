/*
 * configfs.c - ramfs-backed config file readers.
 *
 * One pass per file, no allocation: suitable for the kernel init path.
 */

#include "configfs.h"
#include "klibc.h"
#include <kernel.config>

static struct ramfs *g_config_fs;
static char g_value[CONFIG_VALUE_MAX];

struct find_ctx {
    const char *key;
    char       *out;
    u32         out_len;
    int         found;
};

void configfs_set_fs(struct ramfs *fs)
{
    g_config_fs = fs;
}

static struct ramfs *fs_now(void)
{
    return g_config_fs ? g_config_fs : ramfs_get();
}

static void trim(char *s)
{
    u32 n = (u32)klibc.strlen(s);
    char *p = s;

    while (*p == ' ' || *p == '\t')
        p++;
    if (p != s)
        klibc.memmove(s, p, n - (u32)(p - s) + 1);
    n = (u32)klibc.strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        s[--n] = '\0';
}

/* sysrc unit keys: "ExecStart", "exec_start" and "exec-start" are equal. */
static int key_equal(const char *a, const char *b)
{
    if (!a || !b)
        return 0;

    for (;;) {
        while (*a == '-' || *a == '_')
            a++;
        while (*b == '-' || *b == '_')
            b++;
        if (klibc.tolower((unsigned char)*a) != klibc.tolower((unsigned char)*b))
            return 0;
        if (!*a)
            return 1;
        a++;
        b++;
    }
}

/* Remove trailing ';' / '#' comments and matching quotes around a value. */
static void clean_value(char *s)
{
    u32 n, i;

    trim(s);
    n = (u32)klibc.strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') ||
                   (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = '\0';
        klibc.memmove(s, s + 1, n - 1);
    }
    /* Inline comments are only recognised after whitespace. */
    for (i = 0; s[i]; i++) {
        if ((s[i] == ';' || s[i] == '#') && (i == 0 || s[i - 1] == ' ')) {
            s[i] = '\0';
            break;
        }
    }
    trim(s);
}

static int try_path(const char *prefix, const char *name,
                    char *buf, u32 len)
{
    u32 prefix_len, name_len;

    if (!buf || !len)
        return 0;
    prefix_len = (u32)klibc.strlen(prefix);
    name_len = (u32)klibc.strlen(name);
    if (prefix_len + name_len + 1 > len)
        return 0;
    klibc.memcpy(buf, prefix, prefix_len);
    klibc.memcpy(buf + prefix_len, name, name_len + 1);
    return ramfs_lookup(fs_now(), buf) != 0;
}

const char *config_path(const char *name, char *buf, u32 len)
{
    char alt[CONFIG_PATH_MAX];
    const char *dot;
    u32 n;

    if (!name || !buf || !len)
        return 0;

    if (name[0] == '/') {
        if (try_path("", name, buf, len))
            return buf;
        return 0;
    }

    /* "config", "/config", "/etc/config", "/etc/sysrc/config". */
    if (try_path("", name, buf, len) ||
        try_path("/", name, buf, len) ||
        try_path("/etc/", name, buf, len) ||
        try_path("/etc/sysrc/", name, buf, len))
        return buf;

    /* Also accept "config" for /etc/config.conf. */
    dot = klibc.strchr(name, '.');
    if (!dot) {
        n = (u32)klibc.strlen(name);
        if (n + 5 < sizeof(alt)) {
            klibc.memcpy(alt, name, n);
            klibc.memcpy(alt + n, ".conf", 6);
            if (try_path("/etc/", alt, buf, len) ||
                try_path("/", alt, buf, len) ||
                try_path("/etc/sysrc/", alt, buf, len) ||
                try_path("", alt, buf, len))
                return buf;
        }
    }
    return 0;
}

struct ramfs_file *configfs_open(const char *path, char *resolved, u32 len)
{
    char fallback[CONFIG_PATH_MAX];

    if (!path)
        return 0;
    if (!resolved || !len) {
        resolved = fallback;
        len = sizeof(fallback);
    }
    if (!config_path(path, resolved, len))
        return 0;
    return ramfs_lookup(fs_now(), resolved);
}

static int find_key_cb(const char *line, void *ctx)
{
    struct find_ctx *f = (struct find_ctx *)ctx;
    char work[CONFIG_LINE_MAX];
    char *eq;
    u32 n;

    if (f->found)
        return 0;

    n = (u32)klibc.strlen(line);
    if (n >= sizeof(work))
        n = sizeof(work) - 1;
    klibc.memcpy(work, line, n);
    work[n] = '\0';

    eq = klibc.strchr(work, '=');
    if (!eq)
        return 0;
    *eq = '\0';
    trim(work);
    if (!key_equal(work, f->key))
        return 0;

    clean_value(eq + 1);
    n = (u32)klibc.strlen(eq + 1);
    if (n >= f->out_len)
        n = f->out_len - 1;
    klibc.memcpy(f->out, eq + 1, n);
    f->out[n] = '\0';
    f->found = 1;
    return 1; /* stop: first definition wins */
}

int check_line_copy(const char *file, const char *key, char *out, u32 out_len)
{
    struct find_ctx ctx;

    if (!out || !out_len || !key)
        return CONFIGFS_ERROR;
    out[0] = '\0';
    ctx.key = key;
    ctx.out = out;
    ctx.out_len = out_len;
    ctx.found = 0;
    if (config_foreach_line(file, find_key_cb, &ctx) < 0)
        return CONFIGFS_ERROR;
    return ctx.found ? CONFIGFS_OK : CONFIGFS_MISS;
}

const char *check_line(const char *file, const char *key)
{
    if (check_line_copy(file, key, g_value, sizeof(g_value)) != CONFIGFS_OK)
        return 0;
    return g_value;
}

static int count_cb(const char *line, void *ctx)
{
    (void)line;
    (*(int *)ctx)++;
    return 0;
}

int check_config(const char *file)
{
    int lines = 0;

    if (config_foreach_line(file, count_cb, &lines) < 0 || lines == 0)
        return CONFIGFS_ERROR;
    return CONFIGFS_OK;
}

int check_specific(const char *file, const char *key, const char *expected)
{
    char value[CONFIG_VALUE_MAX];

    if (!expected)
        return CONFIGFS_ERROR;
    if (check_line_copy(file, key, value, sizeof(value)) != CONFIGFS_OK)
        return CONFIGFS_ERROR;
    return klibc.strcmp(value, expected) == 0 ? 1 : 0;
}

int config_foreach_line(const char *file, config_line_cb cb, void *ctx)
{
    char resolved[CONFIG_PATH_MAX];
    struct ramfs_file *f;
    char line[CONFIG_LINE_MAX];
    u32 pos = 0, len = 0, lines = 0;

    if (!cb)
        return CONFIGFS_ERROR;
    f = configfs_open(file, resolved, sizeof(resolved));
    if (!f || !f->data || !f->size)
        return CONFIGFS_ERROR;

    while (pos <= f->size) {
        char c;

        if (pos == f->size) {
            c = '\n';
            pos++; /* consume the synthetic newline so the loop terminates */
        } else {
            c = (char)f->data[pos++];
        }

        if (c == '\n' || len == sizeof(line) - 1) {
            line[len] = '\0';
            trim(line);
            if (line[0] && line[0] != '#' && line[0] != ';') {
                int ret = cb(line, ctx);

                if (ret != 0)
                    return ret > 0 ? ret : -1;
                lines++;
            }
            len = 0;
        } else if (c != '\r') {
            line[len++] = c;
        }
    }
    return (int)lines;
}
