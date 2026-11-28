#include "serial.h"
#include "io.h"
#include "klog.h"
#include "litter.h"
#include "kernel.config"

/* UART settings come from include/kernel.config, the kernel's single source
 * of truth.  The divisor is 115200 / requested baud (115200 -> 1). */
#define SERIAL_UART  ((u16)SERIAL_PORT)
#define SERIAL_DIV   (115200u / SERIAL_BAUD)

#if SERIAL_BAUD < 50
#error "SERIAL_BAUD in kernel.config must be at least 50"
#endif

/* -nostdio latches serial off.  Multiboot2 parsing logs before litter is
 * initialised, so keep the default on until litter_init() has run, then
 * latch the final option. */
static int g_serial_state = -1;

static int serial_on(void)
{
#if SERIAL_LOGGING != 1
    return 0;                   /* build-time kill switch from kernel.config */
#else
    if (!litter_ready())
        return 1;
    if (g_serial_state < 0)
        g_serial_state = litter_serial_enabled();
    return g_serial_state;
#endif
}

void serial_init(void)
{
    if (!serial_on())
        return;
    outb(SERIAL_UART + 1, 0x00);
    outb(SERIAL_UART + 3, 0x80);
    outb(SERIAL_UART + 0, (u8)(SERIAL_DIV & 0xFF));
    outb(SERIAL_UART + 1, (u8)(SERIAL_DIV >> 8));
    outb(SERIAL_UART + 3, 0x03);
    outb(SERIAL_UART + 2, 0xC7);
    outb(SERIAL_UART + 4, 0x0B);
    outb(SERIAL_UART + 5, 0x01);
    klog("uart","serial_init() done");
}

void serial_putchar(char c)
{
    if (!serial_on())
        return;
    while (!(inb(SERIAL_UART + 5) & 0x20));
    outb(SERIAL_UART, (u8)c);
}

void serial_print(const char *str)
{
    while (*str)
        serial_putchar(*str++);
}

int serial_getchar()
{
    if (!(inb(SERIAL_UART + 5) & 0x01))
        return -1;
    return inb(SERIAL_UART);
}
