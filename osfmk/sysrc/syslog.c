#include <xkern/libkern/libkern/klibc.h>
#include "printf.h"

void console_log(const char *log)
{
    /* Only sysrc's own log lines get the grey takeover style. */
    //console_sysrc_style(1);
    klibc.printf("com.sysrc.oarc: %s\n", log ? log : "");
    //console_sysrc_style(1);
}

int console_ret(const int num)
{
    return num;
}
