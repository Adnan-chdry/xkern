/**
 * cursor_block_console.h - 8x16 blinking block cursor for the LVGL console.
 *
 * The cursor is a single glyph (0x7F -> the solid cell of
 * lv_font_console_8x16) appended to the text just before it is rendered,
 * so LVGL places it on the end of the last line itself: word wrap,
 * scrolling and history eviction keep it in the right cell for free.
 *
 * No heap, no object, no extra frame buffer: the module only owns a few
 * BSS scalars and borrows the caller's text buffer for the single
 * lv_label_set_text() call (which copies the string).
 */
#pragma once
#include "types.h"

/* Blink half-period (on / off) in milliseconds while output is idle. */
#define CURSOR_BLOCK_MS 530

/* Re-arm the cursor: visible, not blinking, output considered fresh. */
void cursor_block_reset(void);

/* Report console output: the block stays solid while characters stream. */
void cursor_block_activity(void);

/* Advance the blink state. Returns 1 when the label must be re-rendered
 * because the block toggled on or off, 0 otherwise. */
int cursor_block_tick(void);

/* Append the block marker to the string about to be rendered.
 * buf holds `cap` bytes, is always NUL-terminated and is never written
 * past cap. Returns the new length (== len when the cursor is off or
 * there is no room for marker + terminator). */
u32 cursor_block_render(char *buf, u32 len, u32 cap);
