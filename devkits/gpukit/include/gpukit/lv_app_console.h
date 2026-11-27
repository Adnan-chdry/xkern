/**
 * lv_app_console.h - LVGL text console for app tasks (console 2).
 *
 * Kernel logs stay in the existing lv_console (screen 1).  XC apps and the
 * interactive shell write here so screen 1 remains logs-only.
 */
#pragma once
#include "types.h"
#include "lvgl.h"

int  lv_app_console_start(lv_obj_t *screen, u32 width, u32 height);
void lv_app_console_putc(char c);
void lv_app_console_pump(void);
void lv_app_console_settle(void);
int  lv_app_console_active(void);
lv_obj_t *lv_app_console_screen(void);
