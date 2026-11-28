#ifndef PRINTF_H
#define PRINTF_H

#include "stdio.h"

/* Sysrc takeover styling: only console_log() lines are grey. */
void console_enable_sysrc_style(void);
void console_sysrc_style(int on);

/* Single console-entry point for keyboard echo and syscall console writes.
 * Honours the current task's console and mirrors CRLF to serial. */
void console_putc(char c);

/* printf()/klog() output: always feeds the kernel log console and is mirrored
 * to the interactive app console when one exists.  Serial is written once. */
void console_log_putc(char c);

/* Keyboard echo always lands on the interactive console (screen 2) when it
 * exists, even if an idle/kernel task happens to be current at the IRQ. */
void console_echo_putc(char c);

#endif
