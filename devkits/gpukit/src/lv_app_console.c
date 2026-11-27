/**
 * lv_app_console.c - app/interactive console rendered on console 2.
 *
 * Mirrors the simple history-window design of lv_console.c, but keeps a
 * separate buffer and label so kernel logs and shell/app output never mix.
 * The label lives on a screen supplied by the boot screen manager; pumping
 * scrolls that screen even while another screen is visible.
 */

#include "lvgl.h"
#include "gpukit/lv_port.h"
#include "gpukit/lv_app_console.h"
#include "lv_font_console_8x16.h"
#include "tsc.h"

#define APP_KEEP     16384
#define APP_PUMP_MS  30

static char app_buf[APP_KEEP + 1];
static u32 app_len;
static u64 total_chars;
static u64 rendered_total;
static u64 last_char_ms;
static u64 last_pump_ms;
static int app_active;
static volatile int app_pumping;
static lv_obj_t *app_label;
static lv_obj_t *app_screen;

static void app_evict(void)
{
	u32 i = APP_KEEP / 4;

	while (i < app_len && app_buf[i] != '\n')
		i++;
	if (i >= app_len)
		return;
	i++;
	for (u32 k = i; k < app_len; k++)
		app_buf[k - i] = app_buf[k];
	app_len -= i;
}

int lv_app_console_start(lv_obj_t *screen, u32 width, u32 height)
{
	if (app_active)
		return 1;
	if (!screen)
		return 0;

	app_screen = screen;
	lv_obj_set_style_bg_color(app_screen, lv_color_hex(0x000000), 0);
	lv_obj_set_style_bg_opa(app_screen, LV_OPA_COVER, 0);
	lv_obj_set_scrollbar_mode(app_screen, LV_SCROLLBAR_MODE_OFF);

	app_label = lv_label_create(app_screen);
	lv_label_set_long_mode(app_label, LV_LABEL_LONG_WRAP);
	lv_obj_set_pos(app_label, 8, 16);
	lv_obj_set_width(app_label, (lv_coord_t)(width ? width - 16 : 624));
	lv_label_set_text(app_label, "");
	lv_obj_set_style_text_color(app_label, lv_color_hex(0xFFFFFF), 0);
	lv_obj_set_style_text_font(app_label, &lv_font_console_8x16, 0);

	app_len = 0;
	total_chars = 0;
	rendered_total = 0;
	last_char_ms = 0;
	last_pump_ms = 0;
	app_active = 1;
	return 1;
}

void lv_app_console_putc(char c)
{
	if (!app_active)
		return;

	if (app_len + 2 > APP_KEEP)
		app_evict();
	if (app_len + 2 > APP_KEEP && app_len > 0) {
		for (u32 k = 1; k < app_len; k++)
			app_buf[k - 1] = app_buf[k];
		app_len--;
	}

	app_buf[app_len++] = c;
	total_chars++;
	last_char_ms = tsc_ms();

	if ((u64)(last_char_ms - last_pump_ms) >= APP_PUMP_MS)
		lv_app_console_pump();
}

static void app_render(void)
{
	lv_obj_t *screen;
	s32 target;

	if (!app_active || !app_label)
		return;

	app_buf[app_len] = '\0';
	lv_label_set_text(app_label, app_buf);
	app_buf[app_len] = '\0'; /* lv_label_set_text copies its input */
	lv_obj_update_layout(app_label);

	screen = lv_obj_get_screen(app_label);
	if (!screen)
		screen = app_screen;
	target = (s32)lv_obj_get_height(app_label) + 16 - (s32)LV_VER_RES;
	if (target < 0)
		target = 0;
	lv_obj_scroll_to_y(screen, (lv_coord_t)target, LV_ANIM_OFF);
}

void lv_app_console_pump(void)
{
	u64 flags;

	if (!app_active)
		return;

	asm volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
	if (app_pumping) {
		if (flags & 0x200)
			asm volatile("sti" ::: "memory");
		return;
	}
	app_pumping = 1;
	if (flags & 0x200)
		asm volatile("sti" ::: "memory");

	if (total_chars != rendered_total) {
		app_render();
		lv_timer_handler();
		rendered_total = total_chars;
		last_pump_ms = tsc_ms();
	}

	asm volatile("cli" ::: "memory");
	app_pumping = 0;
	if (flags & 0x200)
		asm volatile("sti" ::: "memory");
}

void lv_app_console_settle(void)
{
	u64 flags;

	if (!app_active || app_len == 0)
		return;

	asm volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
	if (app_pumping) {
		if (flags & 0x200)
			asm volatile("sti" ::: "memory");
		return;
	}
	app_pumping = 1;
	if (flags & 0x200)
		asm volatile("sti" ::: "memory");

	app_render();
	lv_timer_handler();
	rendered_total = total_chars;
	last_pump_ms = tsc_ms();

	asm volatile("cli" ::: "memory");
	app_pumping = 0;
	if (flags & 0x200)
		asm volatile("sti" ::: "memory");
}

int lv_app_console_active(void)
{
	return app_active;
}

lv_obj_t *lv_app_console_screen(void)
{
	return app_screen;
}

