#include "init_ram_getty.h"
#include "kernel.h"
#include "klibc.h"
#include "vga.h"
#include "tsc.h"
#include "osd.h"

#define SCRIPT_DATA_SLOTS PROC_MAX_TASKS

static struct ramfs *g_script_fs;
static struct script_task_data g_script_data[SCRIPT_DATA_SLOTS];
static u32 g_script_data_count;

void script_set_fs(struct ramfs *fs)
{
    g_script_fs = fs;
}

struct script_task_data *script_task_data_new(void)
{
    struct script_task_data *data;

    if (g_script_data_count >= SCRIPT_DATA_SLOTS)
        return 0;
    data = &g_script_data[g_script_data_count++];
    data->path[0] = '\0';
    return data;
}

int script_tokenize(char *line, char *argv[])
{
    int argc = 0;
    char *src = line;
    char *dst = line;

    while (*src) {
        int quote = 0;

        while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n')
            src++;
        if (!*src)
            break;
        if (argc >= INIT_TOKENS_MAX)
            break;
        argv[argc++] = dst;

        while (*src) {
            char c = *src++;

            if (quote) {
                if (c == quote)
                    quote = 0;
                else
                    *dst++ = c;
            } else if (c == '\'' || c == '"') {
                quote = c;
            } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                break;
            } else {
                *dst++ = c;
            }
        }
        *dst++ = '\0';
    }
    return argc;
}

void getty_sleep_ms(u32 ms)
{
    u64 deadline = tsc_ms() + ms;

    while (tsc_ms() < deadline)
        asm volatile ("pause");
}

int script_exec(int argc, char *argv[])
{
    int i;

    if (argc == 0)
        return 0;
    if (klibc.strcmp(argv[0], "clear") == 0) {
        vga_clear();
    } else if (klibc.strcmp(argv[0], "echo") == 0) {
        for (i = 1; i < argc; i++) {
            if (i > 1)
                klibc.printf(" ");
            klibc.printf("%s", argv[i]);
        }
        klibc.printf("\n");
    } else if (klibc.strcmp(argv[0], "version") == 0) {
        klibc.printf("%s\n", version);
    } else if (klibc.strcmp(argv[0], "pid") == 0) {
        klibc.printf("pid %u\n", g_cur_task ? g_cur_task->pid : 0);
    } else if (klibc.strcmp(argv[0], "list") == 0) {
        if (g_script_fs)
            ramfs_list(g_script_fs);
    } else if (klibc.strcmp(argv[0], "read") == 0 && argc > 1) {
        struct ramfs_file *file = ramfs_lookup(g_script_fs, argv[1]);

        if (!file)
            return -1;
        for (i = 0; i < (int)file->size; i++)
            klibc.printf("%c", file->data[i]);
        return 0;
    } else if (klibc.strcmp(argv[0], "sleep") == 0 && argc > 1) {
        u32 ms = 0;
        const char *p = argv[1];

        while (*p >= '0' && *p <= '9')
            ms = ms * 10 + (u32)(*p++ - '0');
        getty_sleep_ms(ms);
    } else if (klibc.strcmp(argv[0], "spawn") == 0 && argc > 1) {
        char args[INIT_LINE_MAX];
        u32 pos = 0;

        args[0] = '\0';
        for (i = 1; i < argc && pos < sizeof(args) - 1; i++) {
            u32 len = (u32)klibc.strlen(argv[i]);

            if (i > 1 && pos < sizeof(args) - 1)
                args[pos++] = ' ';
            if (len > sizeof(args) - 1 - pos)
                len = sizeof(args) - 1 - pos;
            klibc.memcpy(args + pos, argv[i], len);
            pos += len;
        }
        args[pos] = '\0';
        return spawn_task(argv[1], args);
    } else if (klibc.strcmp(argv[0], "app") == 0) {
        return osd_run_app(argc > 1 ? argv[1] : OSD_INIT_APP_PATH);
    } else if (klibc.strcmp(argv[0], "idle") == 0) {
        for (;;)
            sched_switch();
    } else if (klibc.strcmp(argv[0], "exit") == 0) {
        task_exit(argc > 1 ? (u32)argv[1][0] : 0);
    }else if(klibc.strcmp(argv[0], "panic.if.ret")==0) {
        klog("task","task returned unfortunetly");
        panic("init returned");
    }else {
        klibc.printf("unknown init command: %s\n", argv[0]);
        return -1;
    }
    return 0;
}

int script_run(const char *path)
{
    struct ramfs_file *file;
    char line[INIT_LINE_MAX];
    u32 line_len = 0;
    u32 i;

    if (!g_script_fs)
        return -1;
    file = ramfs_lookup(g_script_fs, path);
    if (!file)
        return -1;

    for (i = 0; i < file->size; i++) {
        char c = (char)file->data[i];
        char *argv[INIT_TOKENS_MAX];

        if (c == '\r')
            continue;

        if (c == '\n') {
            if (line_len) {
                line[line_len] = '\0';
                script_exec(script_tokenize(line, argv), argv);
                line_len = 0;
            }
            continue;
        }

        /* Overlong line: execute what we have and carry this character to
         * the next line instead of dropping it. */
        if (line_len == sizeof(line) - 1) {
            line[line_len] = '\0';
            script_exec(script_tokenize(line, argv), argv);
            line_len = 0;
        }
        line[line_len++] = c;
    }

    /* EOF only terminates a command when the file did not end in a newline. */
    if (line_len) {
        char *argv[INIT_TOKENS_MAX];

        line[line_len] = '\0';
        script_exec(script_tokenize(line, argv), argv);
    }
    return 0;
}

void script_shell(void)
{
    char line[INIT_LINE_MAX];
    u32 len = 0;

    for (;;) {
        int c;

        klibc.printf("user0@ ");
        len = 0;
        while ((c = getchar()) != '\n' && c != '\r') {
            if (c == '\b') {
                if (len)
                    len--;
            } else if (len < sizeof(line) - 1) {
                line[len++] = (char)c;
            }
        }
        line[len] = '\0';
        {
            char *argv[INIT_TOKENS_MAX];
            script_exec(script_tokenize(line, argv), argv);
        }
    }
}

void script_task_main(void)
{
    struct script_task_data *data = g_cur_task->arg;

    if (data)
        script_run(data->path);
    task_exit(0);
}
