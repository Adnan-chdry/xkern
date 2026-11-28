/**
 *  MAIN kernel_main background proc system handler called boot but its plymouth handler
 *  Reads config.h it will auto generated in future but for now its 'hard_coded'{12}
 *  uses smp to spawn kernel_main in cpu1 and cpu0 will handle the plymouth
 *  xkern 26.0.8
 */

#include "boot.h"
#include "config.h"
#include "plymouth.h"
#include "background_tasks.h"
#include "klog.h"
#include "smp.h"
#include "types.h"
#include "kernel.h"
#include "multiboot.h"
#include "IOGraphicsFamily/graphics.h"
#include "lvgl.h"
#include "gpukit/lv_port.h"
#include "IOGraphicsFamily/nconsole.h"
#include "printf.h"
#include "litter.h"

/* ===================================================================== */
/*  State                                                                 */
/* ===================================================================== */

static int g_boot_phase;   /* 0 = splash, 1 = running, 2 = done */

extern void multiboot2_parse(u64 mbi_phys, struct multiboot_info *out);
extern const char *multiboot2_cmdline(u64 mbi_phys);
extern void tsc_init(void);

/* ===================================================================== */
/*  Early framebuffer init (before kernel_main)                           */
/* ===================================================================== */

static void early_fb_init(struct multiboot_info *mbi)
{
    if (!graphics_init_early(mbi)) {
        klog("boot", "no framebuffer available, skipping splash");
        return;
    }

    graphics_clear(0x000000);

    klog("boot", "early framebuffer: %ux%u %u bpp @ 0x%llx",
         mbi->framebuffer_width, mbi->framebuffer_height,
         mbi->framebuffer_bpp, (unsigned long long)mbi->framebuffer_addr);
}

/* ===================================================================== */
/*  Console switch                                                        */
/* ===================================================================== */

/*
 * Console 0 – splash/blank.  1 – kernel logs.  2 – app/shell/login.
 * 3 – spare.  The native console owns all four; LVGL is only used by the
 * early plymouth splash and later desktop environments.
 */
void switch_console(void)
{
    nconsole_switch(NCON_SCREEN_KERNEL);
    klog("boot", "console0 shifted to console1 (splash dismissed)");
}

void restore_console0(void)
{
    nconsole_switch(NCON_SCREEN_SPLASH);
}

/* ctrl+<0-3> entry point.  Redraw is immediate in task context and deferred
 * when called from IRQ1. */
void console_switch_screen(u32 screen)
{
    nconsole_switch(screen);
}

u32 console_current_screen(void)
{
    return nconsole_current_screen();
}

/* -------------------------------------------------------------------- */
/* Free scrolling                                                         */
/* -------------------------------------------------------------------- */

void console_scroll(s32 dy)
{
    nconsole_scroll(dy);
}

void console_scroll_top(void)
{
    nconsole_scroll_top();
}

void console_scroll_bottom(void)
{
    nconsole_scroll_bottom();
}

/* Called by sysrc (PID 1) when it takes over boot.  Only console_log()
 * lines are grey from this point on; other logs and the app console keep
 * their normal styling. */
void console_set_sysrc_theme(void)
{
    console_enable_sysrc_style();
}

/* ===================================================================== */
/*  SMP-aware boot entry                                                  */
/* ===================================================================== */

#include "version.h"
#include "klibc.h"

void boot_run(u64 mbi_phys)
{
    struct multiboot_info mbi;

    /* GRUB's cmdline is the kernel's boot-option source.  Latch it before
     * the full MBI parse so -nostdio silences even the parser's own logs. */
    litter_init(multiboot2_cmdline(mbi_phys));
    multiboot2_parse(mbi_phys, &mbi);

    klibc.printf("%s <%s>\n",version,arch);
    klog("boot", "config: logo %dx%d, spinner %dms arc %d deg",
         BOOT_LOGO_DISP_W, BOOT_LOGO_DISP_H,
         BOOT_SPINNER_TIME, BOOT_SPINNER_ARC);

    if (litter_cmdline()[0])
        klog("boot", "boot-args: %s", litter_cmdline());

    g_boot_phase = 0;

    /* TSC must be calibrated first — plymouth_run() and LVGL both need tsc_ms() */
    tsc_init();

    /* early framebuffer init so the splash has something to draw to */
    early_fb_init(&mbi);

    /* kick off background tasks */
    bg_tasks_init();

    /* SMP dispatch placeholder */
    if (smp_get_cpu_count() > 1) {
        struct cpu *ap = smp_get_cpu(1);
        if (ap && ap->online)
            klog("boot", "AP cpu1 online (dispatch not yet active)");
    }

    /* The splash is optional; the native text consoles are initialised in
     * kernel_main() once paging and the late framebuffer backend are ready. */
    if (graphics_ready()) {
        if (BOOT_ENABLE_PLYMOUTH && !litter_minimal()) {
            plymouth_run();
        } else {
            klog("boot", "plymouth disabled — kernel text renders directly");
        }
    } else {
        klog("boot", "no framebuffer — consoles unavailable");
    }

    g_boot_phase = 1;

    kernel_main(mbi_phys);
}

int boot_phase(void)
{
    return g_boot_phase;
}
