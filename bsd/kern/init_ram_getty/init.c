/*
 * we are ditching ELF binaries properly creating our own custom format called XA
 * XA=xecat (*2026)
 */

#include "init_ram_getty.h"
#include "stdio.h"
#include "string.h"
#include "klog.h"
#include "panic.h"
#include "pmm.h"
#include "paging.h"
#include "elf.h"
#include "klibc.h"
#include "boot.h"
#include "size_fmt.h"
#include <kernel.config>
#include <sysrc.h>
#include "types.h"
#include "pit.h"

static u8 *g_initrd_addr;
static u32 g_initrd_size;
static int g_initrd_present;
static int g_initrd_unpacked;


static const char g_default_init[] =
    "clear\n"
    "echo XKERN builtin init (no initrd)\n"
    "version\n"
    "pid\n"
    "idle\n";

static void idle_main(void)
{
    klog("xkern","running on idle");
    for (;;) {
        /* No timer IRQ: the idle task advances time and scheduling itself.
         * Keep IF set so keyboard/USB interrupts can still arrive. */
        asm volatile ("sti");
        pit_deferred_work();
        pit_sleep(1);
        sched_switch();
    }
}

int initram_collect(struct multiboot_info *mbi, struct ramfs *fs)
{
    struct multiboot_module *mods;

    (void)fs;

    if (!mbi || !(mbi->flags & MULTIBOOT_MODS_REQ) || mbi->mods_count == 0)
        return -1;

    mods = mbi->mods_addr;
    g_initrd_addr = (u8 *)(uintptr_t)mods[0].mod_start;
    g_initrd_size = (u32)(mods[0].mod_end - mods[0].mod_start);
    g_initrd_present = 1;

    {
        char size[24];

        size_string(g_initrd_size, size, sizeof(size));
        klog("initram", "initrd module %s at 0x%llx",
             size, (unsigned long long)(uintptr_t)g_initrd_addr);
    }
    return 0;
}

void initram_reserve(void)
{
    if (!g_initrd_present)
        return;

    paging_map_region((u64)(uintptr_t)g_initrd_addr,
                      (u64)(uintptr_t)g_initrd_addr,
                      g_initrd_size, PAGE_WRITE);
    pmm_reserve((u64)(uintptr_t)g_initrd_addr, g_initrd_size);
}

void list(struct ramfs *fs){
    if (RAMFS_LIST==1){ ramfs_list(fs);}
    else if(RAMFS_LIST==0){ klog("ramfs","bsd/kern/init_ram_getty/init.c + ramfs_list(DISABLED"); }
}

int initram_unpack(struct ramfs *fs)
{
    if (g_initrd_unpacked)
        return 0;

    if (!g_initrd_present || !valid_cpio_magic((char *)g_initrd_addr)) {
        klog("initram", "no initrd,panic()");
        panic("no_init()");
        return -1;
    }
    if (cpio_unpack(g_initrd_addr, g_initrd_size, fs) != 0) {
        klog("initram", "initrd is not a valid cpio archive");
        panic("init use proper build method");
        return -1;
    }
    g_initrd_unpacked = 1;
    list(fs);
    return 0;
}

static struct task *g_init_task;

/* Create (but do not run) the /init task.  sysrc, PID 1, resumes it when the
 * service graph is up, so the very first real process is always sysrc. */
struct task *initram_spawn_init(struct ramfs *fs)
{
    struct task *init_task;
    struct ramfs_file *init_file;

    init_file = ramfs_lookup(fs, "/init");
    if (init_file && elf_valid(init_file->data, init_file->size)) {
        u32 entry;

        init_task = spawn_task("/init", "/init");
        if (!init_task) {
            klog("initram", "init task create failed");
            panic("{init} no_task()");
            return 0;
        }
        if (elf_load_pd(init_task->cr3, init_file->data, init_file->size,
                        &entry, 0, 0) != 0) {
            klog("initram", "failed to load /init ELF");
            init_task->state = TASK_ZOMBIE;
            panic("{init} elf_load_pd() failed");
            return 0;
        }
        {
            u32 argc, argv;

            argv = task_build_argv(init_task, "/init", &argc);
            task_set_entry(init_task, (void (*)(void))entry, argc, argv);
        }
        klog("initram", "/init is ELF, entry 0x%x", entry);
    } else {
        struct script_task_data *init_data = script_task_data_new();

        if (!init_data)
            return 0;
        klibc.strncpy(init_data->path, "/init", RAMFS_NAME_MAX - 1);
        init_data->path[RAMFS_NAME_MAX - 1] = '\0';
        init_task = task_create("init", script_task_main, init_data);
        if (!init_task) {
            klog("initram", "init task create failed");
            panic("{init} task_create(init) failed");
            return 0;
        }
    }

    /* PID 2 is the interactive console: kernel logs stay on screen 1. */
    init_task->console = 2;
    task_pause(init_task);
    g_init_task = init_task;
    return init_task;
}

void initram_start_init(void)
{
    console_switch_screen(2);
    task_resume(g_init_task);
}

int initram_getty_init(struct ramfs *fs)
{
    struct task *idle;
    struct task *sysrc_task;

    script_set_fs(fs);
    if (initram_unpack(fs) != 0)
        return -1;

    /* Slot 0 is the idle task (never picked by the round robin). */
    idle = task_create("idle", idle_main, 0);
    if (!idle) {
        klog("initram", "idle task create failed");
        panic("{init} task_create(idle) failed");
        return -1;
    }

    /* sysrc is the first real process: PID 1. */
    sysrc_task = task_create("sysrc", sysrc_task_main, 0);
    if (!sysrc_task || sysrc_task->pid != 1) {
        klog("initram", "sysrc must be pid 1");
        panic("{init} sysrc task create failed");
        return -1;
    }

    if (!initram_spawn_init(fs))
        return -1;

    klog("initram", "booting scheduler, sysrc pid 1");
    sched_boot(idle); /* never returns */

    for (;;)
        sched_switch();
}
