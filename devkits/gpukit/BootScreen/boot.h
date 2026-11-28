#ifndef BOOT_H
#define BOOT_H

/*
 *  boot.h - boot handler API.
 *  xkern 26.0.8
 */

#include "types.h"

/* Run the full boot sequence (splash → kernel_main). */
void boot_run(u64 mbi_phys);

/* Switch from console0 (splash/blank) to console1 (kernel text). */
void switch_console(void);

/* Return to console0 while the kernel finishes early setup. */
void restore_console0(void);

/* ctrl+<0-3>: 0 splash, 1 kernel logs, 2 apps/shell, 3 spare. */
void console_switch_screen(u32 screen);
u32  console_current_screen(void);

/* Free scrolling on the active native console.  Positive dy scrolls toward
 * newer output.  The first three calls are IRQ-safe: they only queue a
 * request; nconsole_pump() applies it later in task context. */
void console_scroll(s32 dy);
void console_scroll_top(void);
void console_scroll_bottom(void);

/* Grey-on-black theme applied when sysrc starts. */
void console_set_sysrc_theme(void);

/* Current phase: 0 = splash, 1 = running, 2 = done. */
int  boot_phase(void);

#endif /* BOOT_H */
