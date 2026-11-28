#ifndef PIT_H
#define PIT_H

#include <stdint.h>

#define PIT_CH0       0x40
#define PIT_CMD       0x43
#define PIT_BASE_FREQ 1193182

void pit_init(uint32_t hz);
void pit_set_freq(uint32_t hz);
uint32_t pit_get_ticks(void);
uint32_t pit_ms_to_ticks(uint32_t ms);
void pit_sleep(uint32_t ms);
void pit_register_irq(void);
void pit_deferred_work(void);   /* call from task context, not from IRQ0 */

/* Incremented directly by the assembly IRQ0 stub. */
extern volatile uint32_t g_pit_ticks;

#endif
