/*
 * nconsole.c - native framebuffer text console for XKERN.
 *
 * Replaces the old LVGL label-based consoles.  Characters are stored in a
 * bounded per-screen line ring, then rendered with the kernel bitmap font
 * through the graphics dispatcher.  No LVGL object, timer or allocation is
 * involved, and keyboard scroll requests are latched in IRQ context and
 * applied later by nconsole_pump().
 *
 * Normal output is incremental: a newline scrolls the framebuffer by one
 * text row and draws only the new row; a character draws only its glyph and
 * cursor cell.  A full repaint happens only on init, screen switch or scroll.
 */
#include "nconsole.h"
#include "font.h"
#include "graphics.h"
#include "klibc.h"
#include "kernel.config"

#define NCON_MAX_LINES 512u
#define NCON_MAX_COLS  1024u

#define NCON_FG       0x00A0A0A0u
#define NCON_BG       0x00000000u
#define NCON_CURSOR   0x00FFFFFFu

struct ncon_line {
    u8  len;
    char text[NCON_MAX_COLS];
    u8  style[NCON_MAX_COLS];
};

struct ncon_screen {
    struct ncon_line lines[NCON_MAX_LINES];

    u16 head;          /* oldest line slot */
    u16 count;         /* number of live lines (>= 1) */
    u16 view;          /* lines above the newest line */

    u16 cursor_col;

    /* What is currently on the framebuffer for this screen. */
    u16 render_head;
    u16 render_count;
    u16 render_view;
    u16 render_cursor;

    u8 rendered;       /* a full repaint has completed */
    u8 dirty;          /* full repaint needed */
    u8 pad[2];
};

static struct ncon_screen g_screens[NCON_SCREEN_COUNT];

static volatile u32 g_active = NCON_SCREEN_KERNEL;
static int g_ready;
static int g_stopped;

/* Scroll commands latched by IRQ1: 0 none, 1 relative, 2 oldest, 3 newest. */
static volatile s32 g_scroll_delta;
static volatile u8  g_scroll_cmd;

/* -------------------------------------------------------------------- */
/* small helpers                                                         */
/* -------------------------------------------------------------------- */

static u64 irq_flags_save(void)
{
    u64 flags;

    asm volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void irq_flags_restore(u64 flags)
{
    if (flags & 0x200)
        asm volatile ("sti" ::: "memory");
}

static int in_irq_context(void)
{
    u64 flags;

    asm volatile ("pushfq; popq %0" : "=r"(flags));
    return !(flags & 0x200);
}

static u32 ncon_cols(void)
{
    u32 cols = font_columns();
    u32 cw = font_glyph_width();

    if (!cols && cw)
        cols = graphics_width() / cw;
    if (!cols)
        cols = 1;
    if (cols > NCON_MAX_COLS)
        cols = NCON_MAX_COLS;
    return cols;
}

static u32 ncon_rows(void)
{
    u32 rows = font_rows();
    u32 ch = font_glyph_height();

    if (!rows && ch)
        rows = graphics_height() / ch;
    if (!rows)
        rows = 1;
    if (rows > NCON_MAX_LINES)
        rows = NCON_MAX_LINES;
    return rows;
}

static struct ncon_line *last_line(struct ncon_screen *s)
{
    u32 slot = (u32)(s->head + s->count - 1) % NCON_MAX_LINES;

    return &s->lines[slot];
}

/* Append an empty line.  If the user is scrolled up, advance the view by one
 * so the text they are reading stays put while new output arrives below. */
static void append_line(struct ncon_screen *s)
{
    u32 slot;

    if (s->count < NCON_MAX_LINES) {
        slot = (u32)(s->head + s->count) % NCON_MAX_LINES;
        s->count++;
    } else {
        s->head = (u16)((s->head + 1) % NCON_MAX_LINES);
        slot = (u32)(s->head + s->count - 1) % NCON_MAX_LINES;
    }

    klibc.memset(&s->lines[slot], 0, sizeof(s->lines[slot]));
    s->cursor_col = 0;

    if (s->view && s->view < NCON_MAX_LINES - 1)
        s->view++;
}

/* -------------------------------------------------------------------- */
/* drawing primitives                                                    */
/* -------------------------------------------------------------------- */

static u32 ncon_newest_row(struct ncon_screen *s)
{
    u32 rows = ncon_rows();
    u32 newest = s->count - 1;

    return newest < rows ? newest : rows - 1; //value edited from -1 to -2
}

static void ncon_update_render(struct ncon_screen *s)
{
    s->render_head = s->head;
    s->render_count = s->count;
    s->render_view = s->view;
    s->rendered = 1;
    s->dirty = 0;
}

static void ncon_draw_cursor(struct ncon_screen *s, u32 row,
                             u32 cols, u32 cw, u32 ch)
{
    u32 col = s->cursor_col;

    if (col < cols)
        font_draw_glyph(col * cw, row * ch, '#', 0, NCON_CURSOR);
    s->render_cursor = (u16)col;
}

static void ncon_draw_line(const struct ncon_line *line, u32 row,
                           u32 cols, u32 cw, u32 ch)
{
    u32 len = line->len;
    u32 col;

    if (len > cols)
        len = cols;

    for (col = 0; col < len; col++)
        font_draw_glyph(col * cw, row * ch, line->text[col], NCON_FG, NCON_BG);
}

static void ncon_erase_cursor(struct ncon_screen *s, u32 row,
                              u32 cols, u32 cw, u32 ch)
{
    if (s->render_cursor < cols)
        font_draw_glyph(s->render_cursor * cw, row * ch,
                        '#', NCON_BG, NCON_BG);
}

/* Draw one changed cell, then move the cursor.  `col` is the cell that was
 * just written; cursor_col already points at the next cell. */
static void ncon_fast_cell(struct ncon_screen *s, u32 col)
{
    u32 cw = font_glyph_width();
    u32 ch = font_glyph_height();
    u32 cols = ncon_cols();
    u32 row = ncon_newest_row(s);
    const struct ncon_line *line = last_line(s);

    ncon_erase_cursor(s, row, cols, cw, ch);

    if (col < cols && col < line->len)
        font_draw_glyph(col * cw, row * ch,
                        line->text[col], NCON_FG, NCON_BG);

    ncon_draw_cursor(s, row, cols, cw, ch);
    #if GRAPHICS_FLUSH_EN == 1
    graphics_flush();
    #endif
    ncon_update_render(s);
}

/* Redraw the whole current row.  Used for backspace, tab and carriage
 * return, where several cells can change at once. */
static void ncon_fast_line(struct ncon_screen *s)
{
    u32 cw = font_glyph_width();
    u32 ch = font_glyph_height();
    u32 cols = ncon_cols();
    u32 row = ncon_newest_row(s);

    ncon_erase_cursor(s, row, cols, cw, ch);
    ncon_draw_line(last_line(s), row, cols, cw, ch);
    ncon_draw_cursor(s, row, cols, cw, ch);
    #if GRAPHICS_FLUSH_EN == 1
    graphics_flush();
    #endif
    ncon_update_render(s);
}

/* Finalize the current row, append the next one, scroll the framebuffer by a
 * single text row when full, and draw only the newly exposed row. */
static void ncon_fast_newline(struct ncon_screen *s)
{
    u32 cw = font_glyph_width();
    u32 ch = font_glyph_height();
    u32 cols = ncon_cols();
    u32 rows = ncon_rows();
    u32 row = ncon_newest_row(s);
    u32 full = s->count >= rows;

    ncon_erase_cursor(s, row, cols, cw, ch);
    ncon_draw_line(last_line(s), row, cols, cw, ch);

    append_line(s);

    if (full) {
        graphics_scroll_up(ch);
        row = rows - 1;
    } else {
        row = ncon_newest_row(s);
    }

    graphics_fill_rect(0, row * ch, cols * cw, ch, NCON_BG);
    ncon_draw_cursor(s, row, cols, cw, ch);
    #if GRAPHICS_FLUSH_EN == 1
    graphics_flush();
    #endif
    ncon_update_render(s);
}

/* Full repaint.  Called on init, switch, scroll and after the console was
 * stopped/restarted; never for ordinary character output. */
static void ncon_render(void)
{
    struct ncon_screen *s;
    const struct ncon_line *line;
    u32 cols, rows, cw, ch;
    u32 newest, first, idx, row;

    if (!g_ready || g_stopped)
        return;
    if (!graphics_ready() || !nconsole_active())
        return;

    cols = ncon_cols();
    rows = ncon_rows();
    cw = font_glyph_width();
    ch = font_glyph_height();
    if (!cw || !ch || !cols || !rows)
        return;

    graphics_fill_rect(0, 0, graphics_width(), graphics_height(), NCON_BG);

    /* Screen 0 is the splash/blank screen; native console does not redraw
     * the old LVGL splash object. */
    if (g_active == NCON_SCREEN_SPLASH) {
        graphics_flush();
        return;
    }

    if (g_active >= NCON_SCREEN_COUNT)
        g_active = NCON_SCREEN_KERNEL;

    s = &g_screens[g_active];

    if (s->view >= s->count)
        s->view = (u16)(s->count - 1);

    newest = (u32)(s->count - 1 - s->view);
    first = newest + 1 > rows ? newest + 1 - rows : 0;

    for (row = 0; row < rows; row++) {
        idx = first + row;
        if (idx >= s->count)
            break;

        line = &s->lines[(s->head + idx) % NCON_MAX_LINES];
        ncon_draw_line(line, row, cols, cw, ch);
    }

    if (s->view == 0)
        ncon_draw_cursor(s, ncon_newest_row(s), cols, cw, ch);
    else
        s->render_cursor = 0;

    s->render_head = s->head;
    s->render_count = s->count;
    s->render_view = s->view;
    s->rendered = 1;
    s->dirty = 0;
    #if GRAPHICS_FLUSH_EN == 1
    graphics_flush();
    #endif
}

/* -------------------------------------------------------------------- */
/* public output API                                                     */
/* -------------------------------------------------------------------- */

int nconsole_ready(void)
{
    return g_ready;
}

int nconsole_active(void)
{
    return g_ready && !g_stopped;
}

int nconsole_init(u32 width, u32 height)
{
    u32 i;

    (void)width;
    (void)height;

    if (!graphics_ready())
        return 0;
    if (!ncon_cols() || !ncon_rows())
        return 0;

    for (i = 0; i < NCON_SCREEN_COUNT; i++) {
        klibc.memset(&g_screens[i], 0, sizeof(g_screens[i]));
        g_screens[i].count = 1;
        g_screens[i].dirty = 1;
    }

    g_active = NCON_SCREEN_KERNEL;
    g_scroll_delta = 0;
    g_scroll_cmd = 0;
    g_stopped = 0;
    g_ready = 1;

    ncon_render();
    return 1;
}

void nconsole_stop(void)
{
    u64 flags = irq_flags_save();

    g_stopped = 1;
    g_scroll_delta = 0;
    g_scroll_cmd = 0;
    irq_flags_restore(flags);
}

void nconsole_putc(u32 console, char c, u8 style)
{
    struct ncon_screen *s;
    struct ncon_line *line;
    u32 cols;
    int fast;
    u64 flags;

    (void)style;   /* monochrome font; dim sysrc styling is not useful here */

    if (!nconsole_active())
        return;
    if (console >= NCON_SCREEN_COUNT || console == NCON_SCREEN_SPLASH)
        console = NCON_SCREEN_KERNEL;

    cols = ncon_cols();
    flags = irq_flags_save();

    s = &g_screens[console];
    fast = (console == g_active && s->rendered && s->view == 0);

    if (c == '\r') {
        s->cursor_col = 0;
        if (fast)
            ncon_fast_line(s);
    } else if (c == '\n') {
        if (fast) {
            ncon_fast_newline(s);
        } else {
            append_line(s);
            s->dirty = 1;
        }
    } else if (c == '\b') {
        if (s->cursor_col) {
            s->cursor_col--;
            line = last_line(s);
            line->len = (u8)s->cursor_col;
        }
        if (fast)
            ncon_fast_line(s);
        else
            s->dirty = 1;
    } else if (c == '\t') {
        u32 end = (s->cursor_col + 4u) & ~3u;

        line = last_line(s);
        while (s->cursor_col < end && s->cursor_col < cols) {
            line->text[s->cursor_col] = ' ';
            s->cursor_col++;
        }
        line->len = (u8)s->cursor_col;
        if (fast)
            ncon_fast_line(s);
        else
            s->dirty = 1;
    } else if ((u8)c >= 0x20 && (u8)c <= 0x7E) {
        if (s->cursor_col >= cols) {
            if (fast) {
                ncon_fast_newline(s);
            } else {
                append_line(s);
                s->dirty = 1;
            }
        }

        line = last_line(s);
        if (s->cursor_col < cols) {
            u32 written = s->cursor_col;

            line->text[written] = c;
            s->cursor_col++;
            line->len = (u8)s->cursor_col;
            if (fast)
                ncon_fast_cell(s, written);
            else
                s->dirty = 1;
        }
    }

    irq_flags_restore(flags);

    /* If this screen was never fully rendered (or is scrolled away), draw a
     * full repaint in task context.  IRQ callers leave it dirty for the PIT
     * deferred worker. */
    if (!fast && s->dirty && console == g_active && !in_irq_context())
        ncon_render();
}

void nconsole_settle(void)
{
    if (!nconsole_active())
        return;
    ncon_render();
}

u32 nconsole_current_screen(void)
{
    return g_active;
}

void nconsole_switch(u32 screen)
{
    u64 flags;

    if (screen >= NCON_SCREEN_COUNT)
        return;

    flags = irq_flags_save();
    g_active = screen;
    g_screens[screen].dirty = 1;
    irq_flags_restore(flags);

    if (!in_irq_context())
        ncon_render();
}

/* -------------------------------------------------------------------- */
/* scrolling                                                             */
/* -------------------------------------------------------------------- */

void nconsole_scroll(s32 lines)
{
    s32 next;
    u64 flags;

    if (lines == 0)
        return;
    if (lines > (s32)NCON_MAX_LINES)
        lines = (s32)NCON_MAX_LINES;
    else if (lines < -(s32)NCON_MAX_LINES)
        lines = -(s32)NCON_MAX_LINES;

    flags = irq_flags_save();
    next = g_scroll_delta + lines;
    if ((lines > 0 && next < g_scroll_delta) ||
        (lines < 0 && next > g_scroll_delta))
        next = lines;
    if (next > (s32)NCON_MAX_LINES)
        next = (s32)NCON_MAX_LINES;
    else if (next < -(s32)NCON_MAX_LINES)
        next = -(s32)NCON_MAX_LINES;
    g_scroll_delta = next;
    g_scroll_cmd = 1;
    irq_flags_restore(flags);
}

void nconsole_scroll_top(void)
{
    u64 flags = irq_flags_save();

    g_scroll_delta = 0;
    g_scroll_cmd = 2;
    irq_flags_restore(flags);
}

void nconsole_scroll_bottom(void)
{
    u64 flags = irq_flags_save();

    g_scroll_delta = 0;
    g_scroll_cmd = 3;
    irq_flags_restore(flags);
}

void nconsole_pump(void)
{
    struct ncon_screen *s;
    u8 cmd;
    s32 lines;
    u32 max_view;
    u64 flags;

    if (!nconsole_active())
        return;

    flags = irq_flags_save();
    cmd = g_scroll_cmd;
    lines = g_scroll_delta;
    g_scroll_cmd = 0;
    g_scroll_delta = 0;
    irq_flags_restore(flags);

    if (g_active >= NCON_SCREEN_COUNT)
        return;

    s = &g_screens[g_active];

    if (!cmd) {
        if (s->dirty)
            ncon_render();
        return;
    }

    max_view = s->count ? s->count - 1 : 0;

    if (cmd == 1) {
        s32 view = (s32)s->view - lines;

        if (view < 0)
            view = 0;
        if ((u32)view > max_view)
            view = (s32)max_view;
        s->view = (u16)view;
    } else if (cmd == 2) {
        s->view = (u16)max_view;   /* oldest visible line */
    } else if (cmd == 3) {
        s->view = 0;               /* newest visible line */
    } else {
        return;
    }

    s->dirty = 1;
    ncon_render();
}
