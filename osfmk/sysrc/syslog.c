#include <xkern/libkern/libkern/klibc.h>

void console_log(const char *log)
{
    klibc.printf("sysrc: %s\n",log);
}

int console_ret(const int num)
{
    return num;
}
