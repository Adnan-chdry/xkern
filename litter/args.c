/*
 *  args.c - tokeniser and lookup for the kernel boot options.
 *
 *  The raw GRUB command line is copied into a private buffer so the
 *  Multiboot2 structure can be freed/reused by the kernel, then split
 *  in place.  Both "-flag" and "flag" spellings are accepted, and quotes
 *  are stripped so that GRUB lines like
 *
 *      multiboot2 /boot/kernel -nofs="ext3,ramfs"
 *
 *  yield the token -nofs=ext3,ramfs.
 */

#include "litter.h"

static char        g_raw[LITTER_CMDLINE_MAX];
static char        g_tokens[LITTER_CMDLINE_MAX];
static const char *g_argv[MAX_ARG];
static u32         g_argc;
static int         g_ready;

static const char *strip_dashes(const char *s)
{
    while (*s == '-')
        s++;
    return s;
}

static void tokenize(char *s)
{
    g_argc = 0;

    while (*s && g_argc < MAX_ARG) {
        char *start;
        char *out;
        char quote = 0;

        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
            s++;
        if (!*s)
            break;

        start = s;
        out = s;

        while (*s) {
            char c = *s;

            if (quote) {
                if (c == quote) {
                    quote = 0;
                    s++;
                    continue;
                }
            } else {
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                    break;
                if (c == '"' || c == '\'') {
                    quote = c;
                    s++;
                    continue;
                }
            }

            *out++ = c;
            s++;
        }

        /* When no quote was stripped, out == s sits on the delimiter that
         * ended the token; consume it before overwriting it with NUL. */
        if (out == s && *s)
            s++;
        *out = '\0';
        if (out != start)
            g_argv[g_argc++] = start;
    }
}

void litter_reset(void)
{
    g_argc = 0;
    g_ready = 0;
    g_raw[0] = '\0';
    g_tokens[0] = '\0';
}

void litter_init(const char *cmdline)
{
    u32 i;

    litter_reset();
    if (!cmdline) {
        g_ready = 1;
        return;
    }

    for (i = 0; i < LITTER_CMDLINE_MAX - 1 && cmdline[i]; i++) {
        g_raw[i] = cmdline[i];
        g_tokens[i] = cmdline[i];
    }
    g_raw[i] = '\0';
    g_tokens[i] = '\0';

    tokenize(g_tokens);
    g_ready = 1;
}

int litter_ready(void)
{
    return g_ready;
}

const char *litter_cmdline(void)
{
    return g_raw;
}

u32 litter_argc(void)
{
    return g_argc;
}

const char *litter_argv(u32 index)
{
    if (index >= g_argc)
        return "";
    return g_argv[index];
}

int litter_has(const char *name)
{
    u32 len;
    u32 i;

    if (!name)
        return 0;
    name = strip_dashes(name);
    if (!*name)
        return 0;

    len = litter_strlen(name);
    for (i = 0; i < g_argc; i++) {
        const char *t = strip_dashes(g_argv[i]);

        if (!litter_strncmp(t, name, len) && t[len] == '\0')
            return 1;
    }
    return 0;
}

const char *litter_value(const char *key)
{
    u32 len;
    u32 i;

    if (!key)
        return "";
    key = strip_dashes(key);
    if (!*key)
        return "";

    len = litter_strlen(key);
    for (i = 0; i < g_argc; i++) {
        const char *t = strip_dashes(g_argv[i]);

        if (!litter_strncmp(t, key, len) && t[len] == '=')
            return t + len + 1;
    }
    return "";
}
