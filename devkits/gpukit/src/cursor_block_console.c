

#include "cursor_block_console.h"
#include "tsc.h"

/* 0x7F: solid 8x16 cell in lv_font_console_8x16 (0x20..0x7E are text,
 * 0x80..0xFF are blank cells). */
#define CURSOR_MARKER    '\x7F'

/* 1: the block is drawn in the current frame. */
static int  cur_on;

/* tsc_ms() of the last blink toggle / last console character. */
static u64  cur_last_ms;
static u64  cur_char_ms;

void cursor_block_reset(void)
{
    u64 now = tsc_ms();

    cur_on = 1;
    cur_last_ms = now;
    cur_char_ms = now;
}

void cursor_block_activity(void)
{
    cur_char_ms = tsc_ms();
}

int cursor_block_tick(void)
{
    u64 now = tsc_ms();

    /*
     * While output is still arriving the block stays solid:
     * it marks where the next character will land.
     */
    if ((u64)(now - cur_char_ms) < CURSOR_BLOCK_MS) {
        cur_last_ms = now;

        if (!cur_on) {
            cur_on = 1;
            return 1;
        }

        return 0;
    }

    /* Idle: blink at half CURSOR_BLOCK_MS per phase. */
    if ((u64)(now - cur_last_ms) < CURSOR_BLOCK_MS)
        return 0;

    cur_last_ms = now;
    cur_on = !cur_on;

    return 1;
}

u32 cursor_block_render(char *buf, u32 len, u32 cap)
{
    if (!buf || cap == 0)
        return len;

    /* Marker + terminator need two bytes past len. */
    if (cur_on && len + 2 <= cap) {
        buf[len] = CURSOR_MARKER;
        buf[len + 1] = '\0';
        return len + 1;
    }

    if (len < cap)
        buf[len] = '\0';

    return len;
}
