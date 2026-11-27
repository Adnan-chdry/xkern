/* xvm io - kernel: straight to klibc (VGA + serial + LVGL console). */

#include "klibc.h"
#include "io.h"
#include "../compat.h"

void xvm_io_init(void)
{
}

void xvm_io_in_str(const char *input_text)
{
	/* XVM IN/INS opcode: display a prompt/string, it is not a scanf sink.
	 * Use klibc.scanf_input() when actual user input is required. */
	if (input_text)
		klibc.printf("%s", input_text);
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
