/**
 * lv_console.c - LVGL-based kernel console for XKERN.
 *
 * A single full-screen lv_label acts as a terminal. printf() feeds
 * characters into a history window; lv_console_pump() pushes the window
 * into the label and scrolls to the bottom.
 *
 * Font: custom 8x16 monospace bitmap font.
 *
 * Cursor: an 8x16 block glyph appended to the rendered text
 * (cursor_block_console.c). It is solid while output streams and
 * blinks at ~2 Hz once idle; it costs no allocation and no object,
 * and LVGL places it on the last cell through the normal wrap and
 * scroll paths.
 *
 * Scrolling: while output is actively streaming the scroll animates
 * (LV_ANIM_ON) for smooth motion. Once output goes idle (>200 ms
 * without a character) the scroll snaps (LV_ANIM_OFF).
 *
 * The PIT tick handler may also call lv_console_pump(). It is
 * throttled and reentrancy-safe.
 *
 * If the framebuffer is missing, lv_console_start() is never called
 * and lv_console_active() stays 0.
 */

#include "lvgl.h"
#include "gpukit/lv_port.h"
#include "gpukit/lv_console.h"
#include "lv_font_console_8x16.h"
#include "cursor_block_console.h"
#include "tsc.h"

//defined colors for console
#define GREY_CON 0xA0A0A0
#define WHITE_CON 0xFFFFFF

/* History window kept in the label (characters). */
#define CON_KEEP       65536// prev val:16384

/* Minimum milliseconds between pumps. */
#define CON_PUMP_MS    30

/* Print silence before snapping instead of animating. */
#define CON_IDLE_MS    0 //200

/* LVGL label recolor span used only for sysrc's own console_log() lines. */
#define SYSRC_STYLE_OPEN "#A0A0A0"
#define SYSRC_STYLE_CLOSE "#"

static char con_buf[CON_KEEP + 1];
static u32  con_len;
static u64  total_chars;
static int  con_active;
static int  con_styled;   /* currently inside a recolor span */

static u64 last_char_ms;
static u64 last_pump_ms;

static volatile int con_pumping;

/* State from the previous render cycle. */
static u64 rendered_total;
static s32 cached_target;
static int anim_pending;

static lv_obj_t *con_label;

static void pump_settle(lv_obj_t *screen, u32 max_ms)
{
    u64 start = tsc_ms();

    /*
     * Advance LVGL timers until the scroll reaches its target,
     * bounded by max_ms.  Use the console's own screen: logs must keep
     * scrolling even while an app screen is visible.
     */
    for (;;) {
        lv_timer_handler();

        if ((s32)lv_obj_get_scroll_y(screen) == cached_target)
            break;

        if ((u64)(tsc_ms() - start) >= max_ms)
            break;
    }
}

int lv_console_active(void)
{
    return con_active;
}

int lv_console_start(u32 width, u32 height)
{
    lv_obj_t *scr;

    if (con_active)
        return 1;

    lv_port_init(width, height);

    scr = lv_scr_act();

    lv_obj_set_style_bg_color(
        scr, lv_color_hex(0x000000), 0);

    lv_obj_set_style_bg_opa(
        scr, LV_OPA_COVER, 0);

    lv_obj_set_scrollbar_mode(
        scr, LV_SCROLLBAR_MODE_OFF);

    con_label = lv_label_create(scr);

    lv_label_set_long_mode(
        con_label, LV_LABEL_LONG_WRAP);

    /* Recolor markers are emitted only for sysrc log lines. */
    lv_label_set_recolor(con_label, true);

    lv_obj_set_pos(con_label, 8, 16);

    lv_obj_set_width(
        con_label, (lv_coord_t)width - 16);

    lv_label_set_text(con_label, "");

    lv_obj_set_style_text_color(
        con_label, lv_color_hex(WHITE_CON), 0); //previously GREY_CON according to new defines

    /*
     * Custom 8x16 monospace bitmap font.
     * Each glyph is 8 pixels wide and 16 pixels tall.
     */
    lv_obj_set_style_text_font(
        con_label, &lv_font_console_8x16, 0);

    con_len = 0;
    total_chars = 0;
    rendered_total = 0;
    cached_target = 0;
    anim_pending = 0;
    last_char_ms = 0;
    last_pump_ms = 0;

    cursor_block_reset();
    con_styled = 0;

    con_active = 1;

    return 1;
}

/*
 * Drop the oldest lines, up to and including the first newline
 * after the midpoint, so the window starts on a clean line boundary.
 */
static void evict_old_lines(void)
{
    u32 i = CON_KEEP / 8; //prev val: 4

    while (i < con_len && con_buf[i] != '\n')
        i++;

    if (i >= con_len)
        return;

    i++;

    for (u32 k = i; k < con_len; k++)
        con_buf[k - i] = con_buf[k];

    con_len -= i;
}

static void con_append(char c)
{
    if (con_len + 2 > CON_KEEP)
        evict_old_lines();

    /* If there is no newline to evict, drop one oldest byte. */
    if (con_len + 2 > CON_KEEP && con_len > 0) {
        for (u32 k = 1; k < con_len; k++)
            con_buf[k - 1] = con_buf[k];
        con_len--;
    }

    con_buf[con_len++] = c;
}

/* Append an invisible LVGL recolor marker.  It counts for the dirty check
 * but never reaches the serial port and never moves the cursor. */
static void con_marker(const char *s)
{
    while (*s) {
        con_append(*s++);
        total_chars++;
    }
}

void lv_console_putc_styled(char c, u8 style)
{
    if (!con_active)
        return;

    if (style && !con_styled) {
        con_marker(SYSRC_STYLE_OPEN);
        con_styled = 1;
    } else if (!style && con_styled) {
        con_marker(SYSRC_STYLE_CLOSE);
        con_styled = 0;
    }

    /* Keep recolor spans inside a single line. */
    if (c == '\n' && con_styled) {
        con_marker(SYSRC_STYLE_CLOSE);
        con_styled = 0;
    }

    con_append(c);
    total_chars++;
    last_char_ms = tsc_ms();
    cursor_block_activity();

    if ((u64)(last_char_ms - last_pump_ms) >= CON_PUMP_MS)
        lv_console_pump();
}

void lv_console_putc(char c)
{
    lv_console_putc_styled(c, 0);
}

void lv_console_pump(void)
{
    u64 flags;
    int idle;
    s32 cur;
    int dirty;
    lv_obj_t *screen;

    if (!con_active)
        return;

    /*
     * Enter atomically with respect to interrupts.
     * Preserve the caller's interrupt-enable state.
     */
    asm volatile(
        "pushfq; popq %0; cli"
        : "=r"(flags)
        :
        : "memory"
    );

    if (con_pumping) {
        if (flags & 0x200)
            asm volatile("sti" ::: "memory");
        return;
    }

    con_pumping = 1;

    if (flags & 0x200)
        asm volatile("sti" ::: "memory");

    dirty = (total_chars != rendered_total);

    /* Re-render when the block cursor changes phase. */
    if (cursor_block_tick())
        dirty = 1;

    screen = lv_obj_get_screen(con_label);
    if (!screen)
        screen = lv_scr_act();

    if (dirty || anim_pending) {
        if (dirty) {
            /* Re-render the label with the latest history + cursor. */
            con_buf[con_len] = '\0';
            cursor_block_render(con_buf, con_len, CON_KEEP + 1);

            lv_label_set_text(con_label, con_buf);
            con_buf[con_len] = '\0';  /* set_text() copied: keep history clean */
            lv_obj_update_layout(con_label);

            cached_target =
                (s32)lv_obj_get_height(con_label)
                + 16
                - (s32)LV_VER_RES;

            if (cached_target < 0)
                cached_target = 0;
        }

        cur = (s32)lv_obj_get_scroll_y(screen);

        idle = ((u64)(tsc_ms() - last_char_ms)
                >= CON_IDLE_MS) ? 1 : 0;

        /*
         * Animate while output streams.
         * Snap to the bottom when output becomes idle.
         */
        lv_obj_scroll_to_y(
            screen,
            cached_target,
            (idle || cur == cached_target)
                ? LV_ANIM_OFF
                : LV_ANIM_ON
        );

        anim_pending = (cur != cached_target);

        if (anim_pending)
            pump_settle(screen, 120*2);
        else
            lv_timer_handler();

        rendered_total = total_chars;
        last_pump_ms = tsc_ms();
    }

    asm volatile("cli" ::: "memory");

    con_pumping = 0;

    if (flags & 0x200)
        asm volatile("sti" ::: "memory");
}

/*
 * Stop the console and remove its label.
 */
void lv_console_stop(void)
{
    if (!con_active)
        return;

    if (con_label) {
        lv_obj_del(con_label);
        con_label = NULL;
    }

    con_active = 0;
}

/*
 * Force the console to the bottom synchronously.
 * Call before a panic or halt when the log must be fully visible.
 */
void lv_console_settle(void)
{
    u64 flags;
    lv_obj_t *screen;

    if (!con_active || con_len == 0)
        return;

    asm volatile(
        "pushfq; popq %0; cli"
        : "=r"(flags)
        :
        : "memory"
    );

    if (con_pumping) {
        if (flags & 0x200)
            asm volatile("sti" ::: "memory");
        return;
    }

    con_pumping = 1;

    if (flags & 0x200)
        asm volatile("sti" ::: "memory");

    /* Re-render in case new bytes arrived after the last pump. */
    con_buf[con_len] = '\0';
    cursor_block_render(con_buf, con_len, CON_KEEP + 1);

    lv_label_set_text(con_label, con_buf);
    con_buf[con_len] = '\0';  /* set_text() copied: keep history clean */
    lv_obj_update_layout(con_label);

    cached_target =
        (s32)lv_obj_get_height(con_label)
        + 16
        - (s32)LV_VER_RES;

    if (cached_target < 0)
        cached_target = 0;

    screen = lv_obj_get_screen(con_label);
    if (!screen)
        screen = lv_scr_act();
    lv_obj_scroll_to_y(
        screen,
        cached_target,
        LV_ANIM_OFF
    );

    pump_settle(screen, 600); //200

    rendered_total = total_chars;
    anim_pending = 0;
    last_pump_ms = tsc_ms();

    asm volatile("cli" ::: "memory");

    con_pumping = 0;

    if (flags & 0x200)
        asm volatile("sti" ::: "memory");
}
