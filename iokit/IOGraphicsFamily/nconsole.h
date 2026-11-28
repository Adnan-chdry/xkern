#ifndef IOGRAPHICS_NCONSOLE_H
#define IOGRAPHICS_NCONSOLE_H

#include "types.h"

/*
 * nconsole - native framebuffer text console.
 *
 * This is the kernel/app console backend.  It draws glyphs through the
 * IOGraphicsFamily dispatcher and the compiled-in bitmap font; it does not
 * use LVGL.  All history lives in fixed BSS ring buffers, so neither output
 * nor scrolling allocates memory.
 *
 * Screens:
 *   0 - splash/blank
 *   1 - kernel log
 *   2 - interactive app/shell/login console
 *   3 - spare text console
 *
 * putc/switch are safe to call from IRQ context: they only mutate bounded
 * state under cli/sti.  Rendering happens in task context via pump()/settle().
 */
enum {
    NCON_SCREEN_SPLASH = 0,
    NCON_SCREEN_KERNEL = 1,
    NCON_SCREEN_APP    = 2,
    NCON_SCREEN_SPARE  = 3,
    NCON_SCREEN_COUNT  = 4,
};

/* Initialise the consoles after font_init()/graphics_init_late(). */
int  nconsole_init(u32 width, u32 height);
void nconsole_stop(void);

/* nconsole_ready() stays true after init even once a GUI has stopped us.
 * nconsole_active() is false after stop(), so printf() can avoid drawing
 * text over a desktop. */
int  nconsole_ready(void);
int  nconsole_active(void);

/* Write one character to a specific console.  style 1 is dim sysrc text. */
void nconsole_putc(u32 console, char c, u8 style);

/* Draw the active console immediately (task context only). */
void nconsole_settle(void);

/* Apply queued scroll requests and redraw dirty consoles.  Call from the PIT
 * deferred-work path, never from an IRQ handler. */
void nconsole_pump(void);

u32  nconsole_current_screen(void);
void nconsole_switch(u32 screen);

/* IRQ-safe scroll requests.  Positive lines move toward newer output. */
void nconsole_scroll(s32 lines);
void nconsole_scroll_top(void);
void nconsole_scroll_bottom(void);

#endif /* IOGRAPHICS_NCONSOLE_H */
