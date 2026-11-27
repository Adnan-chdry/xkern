#include "serial.h"
#include "io.h"
#include "klog.h"
#include "litter.h"

#define COM1 0x3F8

/* -nostdio latches serial off.  Multiboot2 parsing logs before litter is
 * initialised, so keep the default on until litter_init() has run, then
 * latch the final option. */
static int g_serial_state = -1;

static int serial_on(void)
{
    if (!litter_ready())
        return 1;
    if (g_serial_state < 0)
        g_serial_state = litter_serial_enabled();
    return g_serial_state;
}

void serial_init(void)
{
    if (!serial_on())
        return;
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
    outb(COM1 + 5, 0x01);
    klog("uart","serial_init() done");
}

void serial_putchar(char c)
{
    if (!serial_on())
        return;
    while (!(inb(COM1 + 5) & 0x20));
    outb(COM1, (u8)c);
}

void serial_print(const char *str)
{
    while (*str)
        serial_putchar(*str++);
}

int serial_getchar(void)
{
    if (!(inb(COM1 + 5) & 0x01))
        return -1;
    return inb(COM1);
}
