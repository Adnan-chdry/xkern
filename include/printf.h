#ifndef PRINTF_H
#define PRINTF_H

#include "stdio.h"

/* Sysrc takeover styling: only console_log() lines are grey. */
void console_enable_sysrc_style(void);
void console_sysrc_style(int on);

#endif
