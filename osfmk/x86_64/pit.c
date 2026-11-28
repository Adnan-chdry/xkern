#include "pit.h"
#include "io.h"
#include "idt.h"
#include "pic.h" //rewritten by me in february of 2026 (26.2.2)
#include "klog.h"
#include "IOUSBFamily/hid/usbhid.h"
#include "IOGraphicsFamily/nconsole.h"
#include "IONetFamily/ionet.h"
#include "tsc.h"

/* IRQ0 assembly increments this directly; keep it global, not static. */
volatile uint32_t g_pit_ticks;
static uint32_t g_pit_hz;
static uint32_t g_last_deferred_tick;

/* ~4 ms between deferred polls at 1000 Hz: enough for input/network/console
 * without doing that work on every hard interrupt. */
#define PIT_DEFERRED_TICKS 4

void pit_set_freq(uint32_t hz) {
    uint32_t divisor = PIT_BASE_FREQ / hz;

    outb(PIT_CMD, 0x36);
    outb(PIT_CH0, divisor & 0xFF);
    outb(PIT_CH0, (divisor >> 8) & 0xFF);

    g_pit_hz = hz;
}

void pit_init(uint32_t hz) {
    g_pit_ticks = 0;
    pit_set_freq(hz);
    klog("pit", "pit_init() %u hz", hz);
}


static u64 pit_tsc_hz(void) {
    u64 mhz = tsc_mhz();

    return mhz ? mhz * 1000000ull : 3000000000ull;
}

static u32 pit_now_ms(void) {
    return (u32)(tsc_rdtsc() / (pit_tsc_hz() / 1000));
}

uint32_t pit_get_ticks(void) {
    return pit_now_ms() * g_pit_hz / 1000;
}

uint32_t pit_ms_to_ticks(uint32_t ms) {
    return (ms * g_pit_hz) / 1000;
}

void pit_sleep(uint32_t ms) {
    uint32_t start = pit_get_ticks();
    uint32_t ticks = pit_ms_to_ticks(ms);

    while ((uint32_t)(pit_get_ticks() - start) < ticks)
        asm volatile ("pause");
}

void pit_register_irq(void) {
    klog("pit", "IRQ0 disabled; timing uses TSC polling");
}

void pit_deferred_work(void) {
    uint32_t now = g_pit_ticks;

    if ((uint32_t)(now - g_last_deferred_tick) < PIT_DEFERRED_TICKS)
        return;
    g_last_deferred_tick = now;

    usb_check_event();
    ionet_poll();

    /* Native console rendering and keyboard scroll requests are applied here
     * in task context; IRQ1 only latches state. */
    nconsole_pump();
}
