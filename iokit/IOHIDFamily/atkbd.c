#include "atkbd.h"
#include "logger.h"
#include "vga.h"
#include "types.h"
#include "io.h"
#include "pic.h"
#include "idt.h"
#include "klog.h"
#include "klibc.h"
#include "printf.h"
#include "pit.h"
#include "tsc.h"
#include "serial.h"
#include "boot.h"
#include "loginct.h"
#include <kernel.config>
#include <printf.h>

#define ATKBD_TIMEOUT_MS 10000

/* Native console free scroll: arrows move a couple of text lines,
 * PageUp/PageDown a page.  Home/End jump to the oldest/newest line.  These
 * calls only queue a request; nconsole_pump() renders in task context. */
#define CONSOLE_LINE_STEP 2
#define CONSOLE_PAGE_STEP 16

static u8 g_keymap[128];
static u8 g_keymap_shift[128];
static u8 g_key_state[128];
static int g_shift = 0;

static volatile char g_kbd_buf[KBD_BUF_SIZE];
static volatile u32 g_kbd_head;
static volatile u32 g_kbd_tail;

/* IBM set 1, indexed directly by the make code. */
static const u8 scancode_set1[128] = {
    /* 0x00 */ 0,  0,  '1', '2', '3', '4', '5', '6',
    /* 0x08 */ '7', '8', '9', '0', '-', '=', 0,   0,
    /* 0x10 */ 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i',
    /* 0x18 */ 'o', 'p', '[', ']', 0,   0,   'a', 's',
    /* 0x20 */ 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';',
    /* 0x28 */ '\'', '`', 0,  '\\', 'z', 'x', 'c', 'v',
    /* 0x30 */ 'b', 'n', 'm', ',', '.', '/', 0,   0,
    /* 0x38 */ 0,   ' ', 0,  0,   0,   0,   0,   0,
    /* 0x40 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x48 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x50 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x58 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x60 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x68 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x70 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x78 */ 0,   0,  0,  0,   0,   0,   0,   0,
};

static const u8 scancode_set1_shift[128] = {
    /* 0x00 */ 0,   0,  '!', '@', '#', '$', '%', '^',
    /* 0x08 */ '&', '*', '(', ')', '_', '+', 0,   0,
    /* 0x10 */ 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I',
    /* 0x18 */ 'O', 'P', '{', '}', 0,   0,   'A', 'S',
    /* 0x20 */ 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':',
    /* 0x28 */ '"', '~', 0,  '|', 'Z', 'X', 'C', 'V',
    /* 0x30 */ 'B', 'N', 'M', '<', '>', '?', 0,   0,
    /* 0x38 */ 0,   ' ', 0,  0,   0,   0,   0,   0,
    /* 0x40 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x48 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x50 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x58 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x60 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x68 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x70 */ 0,   0,  0,  0,   0,   0,   0,   0,
    /* 0x78 */ 0,   0,  0,  0,   0,   0,   0,   0,
};

/* A machine can have a PS/2 and a USB keyboard at once, so the same
 * physical press can be delivered twice.  Suppress only near-simultaneous
 * exact repeats (4 ms is below any intentional double keypress); held-key
 * auto-repeat is handled separately by the slow typematic rate in
 * atkbd_init(). */
#define KBD_DEDUP_MS 4

int kbd_push(char c)
{
    static char last_c;
    static u64 last_ms;
    u64 now = tsc_ms();
    u32 next = (g_kbd_head + 1) % KBD_BUF_SIZE;

    if (c && c == last_c && (now - last_ms) < KBD_DEDUP_MS)
        return 0;
    last_c = c;
    last_ms = now;

    if (next == g_kbd_tail)
        return 0;
    g_kbd_buf[g_kbd_head] = c;
    g_kbd_head = next;
    return 1;
}

/* Keyboard echo belongs to the interactive app console, never the log
 * screen.  Falls back to printf when no framebuffer console is available. */
static void kbd_echo(char c)
{
    if (!loginct_echo_enabled())
        return;
    /* Shared console policy pins echo to the interactive console, handles
     * backspace erase and mirrors CRLF to serial. */
    console_echo_putc(c);
}

static uint32_t atkbd_timeout_deadline(void) {
    return pit_get_ticks() + pit_ms_to_ticks(ATKBD_TIMEOUT_MS);
}

static int atkbd_expired(uint32_t deadline) {
    return (int32_t)(pit_get_ticks() - deadline) >= 0;
}

static int atkbd_flush(void) {
    uint32_t deadline = atkbd_timeout_deadline();
    while (inb(0x64) & 0x01) {
        inb(0x60);
        if (atkbd_expired(deadline))
            return -1;
    }
    return 0;
}

static int atkbd_wait_input(void) {
    uint32_t deadline = atkbd_timeout_deadline();
    while (!(inb(0x64) & 0x01)) {
        if (atkbd_expired(deadline))
            return -1;
        asm volatile (" pause ");
    }
    return 0;
}

static int atkbd_send_cmd(u8 cmd) {
    if (atkbd_flush() != 0)
        return -1;
    outb(0x64, cmd);
    return 0;
}

static int atkbd_write_data(u8 data) {
    if (atkbd_flush() != 0)
        return -1;
    outb(0x60, data);
    return 0;
}

static int atkbd_read_ack(void) {
    if (atkbd_wait_input() != 0)
        return -1;
    (void)inb(0x60); /* ACK (0xFA) or resend (0xFE); consume it either way */
    return 0;
}

void atkbd_init(void) {
    u32 i;

    for (i = 0; i < 128; i++) {
        g_keymap[i] = scancode_set1[i];
        g_keymap_shift[i] = scancode_set1_shift[i];
        g_key_state[i] = 0;
    }

    g_kbd_head = 0;
    g_kbd_tail = 0;
    g_shift = 0;

    if (atkbd_send_cmd(0xAD) != 0) {
        klog("atkbd", "atkbd_init(): controller not responding (timeout)");
        return;
    }

    atkbd_send_cmd(0xA7);
    atkbd_send_cmd(0x20);

    if (atkbd_wait_input() != 0) {
        klog("atkbd", "atkbd_init(): no response to identify (timeout)");
        return;
    }

    u8 status = inb(0x60);

    status |= 0x02; /* enable keyboard IRQ (bit 1) */
    atkbd_send_cmd(0x60);
    atkbd_write_data(status);
    atkbd_send_cmd(0xAE); /* enable keyboard */

    /* Force scancode set 1 so the tables above match the bytes from port 0x60. */
    atkbd_write_data(0xF0);
    atkbd_read_ack();
    atkbd_write_data(0x01);
    atkbd_read_ack();

    /* Longest typematic delay (1 s) and slowest repeat (2 Hz): an ordinary
     * keypress must not auto-repeat into "gg" while it is held. */
    atkbd_write_data(0xF3);
    atkbd_read_ack();
    atkbd_write_data(0x7F);
    atkbd_read_ack();

    atkbd_write_data(0xF4); /* enable scanning */
    atkbd_read_ack();
    atkbd_flush();

    klog("atkbd","atkbd_init() done");
}

void atkbd_handler_irq1(void) {
    atkbd_handler();
    pic_send_eoi(1);
}

void atkbd_register_irq(void) {
    idt_set_gate(0x21, (u64)irq1_handler, 0x08, 0x8E);
}

static void atkbd_process_scancode(u8 scancode) {
    u8 make = scancode & 0x7F;
    u8 pressed = !(scancode & 0x80);

    if (make == 0x2A || make == 0x36) {
        g_shift = pressed;
        return;
    }

    if (make < 128) {
        g_key_state[make] = pressed ? 1 : 0;
        if (pressed) {
            int ctrl = g_key_state[0x1D] || g_key_state[0x38];

            /* ctrl + 0..3 shifts the visible screen.  Set 1 number keys
             * are 0x52..0x55; swallow them so they never reach the shell. */
            if (ctrl && make >= 0x52 && make <= 0x55) {
                console_switch_screen((u32)(make - 0x52));
                return;
            }

            /* Navigation keys never produce text.  Queue a scroll instead:
             * up/PageUp show older output, down/PageDown show newer output. */
            if (!ctrl) {
                if (make == 0x48) { console_scroll(-CONSOLE_LINE_STEP); return; }
                if (make == 0x50) { console_scroll( CONSOLE_LINE_STEP); return; }
                if (make == 0x49) { console_scroll(-CONSOLE_PAGE_STEP); return; }
                if (make == 0x51) { console_scroll( CONSOLE_PAGE_STEP); return; }
                if (make == 0x47) { console_scroll_top();    return; }
                if (make == 0x4F) { console_scroll_bottom(); return; }
            }

            {
                u8 c = g_shift ? g_keymap_shift[make] : g_keymap[make];
                if (c) {
                    if (kbd_push((char)c))
                        kbd_echo((char)c);
                } else if (make == 0x1C) {
                    if (kbd_push('\n'))
                        kbd_echo('\n');
                } else if (make == 0x0E) {
                    if (kbd_push('\b'))
                        kbd_echo('\b');
                }
            }
        }
    }
}

void atkbd_handler(void) {
    /* The LVGL poller may already have drained the port.  Reading 0x60
     * without data pending returns the previous byte and produces a
     * duplicate keystroke, so only consume a byte when one is waiting. */
    if (!(inb(0x64) & 0x01))
        return;
    atkbd_process_scancode(inb(0x60));
}

void atkbd_poll(void) {
    uint32_t deadline = atkbd_timeout_deadline();
    while (inb(0x64) & 0x01) {
        u8 scancode = inb(0x60);
        atkbd_process_scancode(scancode);
        if (atkbd_expired(deadline))
            break;
    }
}

int atkbd_is_key_pressed(u8 scancode) {
    if (scancode < 128) {
        return g_key_state[scancode];
    }
    return 0;
}

u8 atkbd_get_char(u8 scancode) {
    if (scancode < 128) {
        return g_keymap[scancode];
    }
    return 0;
}

int atkbd_getchar(void)
{
    if (g_kbd_tail == g_kbd_head)
        return -1;
    char c = g_kbd_buf[g_kbd_tail];
    g_kbd_tail = (g_kbd_tail + 1) % KBD_BUF_SIZE;
    return c;
}

int atkbd_pollchar(void)
{
    int c;
    while ((c = atkbd_getchar()) == -1) {
        asm volatile ("pause; hlt");
    }
    return c;
}
