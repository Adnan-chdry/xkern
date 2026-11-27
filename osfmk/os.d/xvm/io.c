/* xvm io - kernel: straight to klibc (VGA + serial + LVGL console). */

#include "klibc.h"
#include "io.h"
#include "../compat.h"

void xvm_io_init(void)
{
}

void xvm_io_in_str(const char *input_text)
{
	if (input_text)
		klibc.scanf("%s",input_text);
}

void xvm_io_out_str(const char *s)
{
	if (s)
		klibc.printf("%s", s);
}

void xvm_io_out_int(s32 v)
{
	klibc.printf("%d", v);
}
