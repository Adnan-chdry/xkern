#include "printf.h"
#include "size_fmt.h"
#include "vga.h"
#include "multiboot.h"
#include "serial.h"
#include "IOGraphicsFamily/fb.h"
#include "IOGraphicsFamily/font.h"
#include "IOGraphicsFamily/nconsole.h"
#include "init_ram_getty.h"
#include "float.h"
#include "math.h"
#include "kernel.config"

static void print_char(char **buf, u32 *pos, u32 n, char c);
static void print_str(char **buf, u32 *pos, u32 n, const char *s);
static void print_num64(char **buf, u32 *pos, u32 n, unsigned long long val64, int base, int upper, int sign, int width, int zero);

static void print_float(char **buf, u32 *pos, u32 n, double value, int prec, int width, int zero, int plus, int space);

/* User-facing sizes are shown in KB/MB instead of raw byte counts. */
void size_string(u64 bytes, char *buf, u32 cap)
{
    const u64 kb = 1024ull;
    const u64 mb = 1024ull * 1024ull;

    if (!buf || cap < 2)
        return;
    if (bytes >= mb)
        snprintf(buf, cap, "%u MB", (u32)((bytes + mb - 1) / mb));
    else
        snprintf(buf, cap, "%u KB", (u32)((bytes + kb - 1) / kb));
}

/* Sysrc log styling.  The takeover flag is armed by sysrc itself; the
 * per-call flag is set only around console_log() so unrelated printf() /
 * klog() output keeps its normal colour. */
static int g_sysrc_style_enabled;
static int g_current_style;

void console_enable_sysrc_style(void)
{
    g_sysrc_style_enabled = 1;
}

void console_sysrc_style(int on)
{
    g_current_style = (on && g_sysrc_style_enabled) ? 1 : 0;
}

/*
 * One policy for every console writer: choose the sink, route line endings,
 * and mirror to serial with CRLF.  Keyboard echo, filesystem console writes
 * and printf() all go through here so they cannot disagree.
 */
static void console_target(char c, u32 console, u8 style)
{
    if (nconsole_active()) {
        nconsole_putc(console, c, style);
    } else if (!nconsole_ready() && framebuffer_ready()) {
        /* Only before the native console has been initialised.  Once a GUI
         * calls nconsole_stop() we must not draw text over its widgets. */
        font_putc(c);
    } else if (c == '\b') {
        vga_backspace();
    } else {
        vga_putchar(c);
    }
}

static void console_serial_mirror(char c)
{
#if SERIAL_LOGGING == 1
    if (c == '\n')
        serial_putchar('\r');
    serial_putchar(c);
#endif
}

static void console_sink(char c, u32 console, u8 style)
{
    console_target(c, console, style);
    console_serial_mirror(c);
}

/* Interactive echo / syscall console writes.  These belong to the task's
 * console only; they are not duplicated into the log window. */
void console_putc(char c)
{
    u32 console = (g_cur_task && g_cur_task->console)
                ? g_cur_task->console : 1;

    console_sink(c, console, 0);
}

/* printf()/klog() text is diagnostic output: keep it in the kernel log window
 * and mirror it to the interactive console so debug lines are visible on
 * whichever screen the user is looking at.  Serial still gets one CRLF. */
void console_log_putc(char c)
{
    u8 style = (u8)g_current_style;

    console_target(c, NCON_SCREEN_KERNEL, style);
    if (nconsole_active())
        console_target(c, NCON_SCREEN_APP, style);
    console_serial_mirror(c);
}

/* Keyboard/USB echo must follow the visible login console, not whichever
 * kernel task happened to be scheduled when the IRQ arrived. */
void console_echo_putc(char c)
{
    u32 console = nconsole_active()
                ? NCON_SCREEN_APP
                : ((g_cur_task && g_cur_task->console)
                   ? g_cur_task->console : 1);

    console_sink(c, console, 0);
}

static const double _ftoa_pow10[] = {
    1.0, 10.0, 100.0, 1000.0, 10000.0, 100000.0,
    1000000.0, 10000000.0, 100000000.0, 1000000000.0
};

static void print_float(char **buf, u32 *pos, u32 n, double value, int prec, int width, int zero, int plus, int space)
{
    char tmp[48];
    int idx = 0;
    int neg = 0;

    if (value != value) {
        print_str(buf, pos, n, "nan");
        return;
    }
    if (value < -DBL_MAX) {
        print_str(buf, pos, n, "-inf");
        return;
    }
    if (value > DBL_MAX) {
        print_str(buf, pos, n, "+inf");
        return;
    }

    if (value < 0.0) {
        neg = 1;
        value = -value;
    }

    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;

    if (prec == 0) {
        double diff = value - (double)(int)(value + 0.5);
        if (!(diff < 0.5) && diff > 0.5) value += 1.0;
        else if (diff == 0.5 && ((int)(value + 0.5) & 1)) value += 1.0;
    } else {
        int whole_part = (int)value;
        double frac = value - (double)whole_part;
        unsigned long frac_part = (unsigned long)(frac * _ftoa_pow10[prec] + 0.5);
        if (frac_part >= (unsigned long)_ftoa_pow10[prec]) {
            frac_part = 0;
            whole_part++;
        }
        int count = prec;
        while (count--) {
            tmp[idx++] = (char)('0' + (frac_part % 10));
            frac_part /= 10;
        }
        tmp[idx++] = '.';
        value = (double)whole_part;
    }

    unsigned long whole = (unsigned long)value;
    if (whole == 0) {
        tmp[idx++] = '0';
    } else {
        while (whole > 0) {
            tmp[idx++] = (char)('0' + (whole % 10));
            whole /= 10;
        }
    }

    int total = idx + neg;
    if (!neg && (plus || space)) total++;
    int pad = width > total ? width - total : 0;

    if (!zero || pad <= 0) {
        while (pad-- > 0) print_char(buf, pos, n, ' ');
    }
    if (neg) print_char(buf, pos, n, '-');
    else if (plus) print_char(buf, pos, n, '+');
    else if (space) print_char(buf, pos, n, ' ');
    if (zero && pad > 0) {
        while (pad-- > 0) print_char(buf, pos, n, '0');
    }

    while (idx-- > 0) print_char(buf, pos, n, tmp[idx]);
}

static void print_scientific(char **buf, u32 *pos, u32 n, double value, int prec, int width, int zero, int plus, int space, int upper)
{
    char tmp[48];
    int idx = 0;
    int neg = 0;
    int exp = 0;

    if (value != value) {
        print_str(buf, pos, n, "nan");
        return;
    }
    if (value < -DBL_MAX) {
        print_str(buf, pos, n, "-inf");
        return;
    }
    if (value > DBL_MAX) {
        print_str(buf, pos, n, "+inf");
        return;
    }

    if (value < 0.0) {
        neg = 1;
        value = -value;
    }

    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;

    while (value >= 10.0) { value /= 10.0; exp++; }
    while (value < 1.0 && value != 0.0) { value *= 10.0; exp--; }

    if (prec == 0) {
        double diff = value - (double)(int)(value + 0.5);
        if (!(diff < 0.5) && diff > 0.5) value += 1.0;
        else if (diff == 0.5 && ((int)(value + 0.5) & 1)) value += 1.0;
    } else {
        int whole_part = (int)value;
        double frac = value - (double)whole_part;
        unsigned long frac_part = (unsigned long)(frac * _ftoa_pow10[prec] + 0.5);
        if (frac_part >= (unsigned long)_ftoa_pow10[prec]) {
            frac_part = 0;
            whole_part++;
        }
        int count = prec;
        while (count--) {
            tmp[idx++] = (char)('0' + (frac_part % 10));
            frac_part /= 10;
        }
        tmp[idx++] = '.';
        value = (double)whole_part;
    }

    unsigned long whole = (unsigned long)value;
    if (whole == 0) {
        tmp[idx++] = '0';
    } else {
        while (whole > 0) {
            tmp[idx++] = (char)('0' + (whole % 10));
            whole /= 10;
        }
    }

    const char *e_char = upper ? "E" : "e";
    int exp_neg = exp < 0;
    if (exp_neg) exp = -exp;
    char exp_buf[8];
    int exp_idx = 0;
    if (exp >= 100) exp_buf[exp_idx++] = (char)('0' + exp / 100);
    if (exp >= 10) exp_buf[exp_idx++] = (char)('0' + (exp / 10) % 10);
    exp_buf[exp_idx++] = (char)('0' + exp % 10);

    int total = idx + neg + 2 + exp_idx;
    if (!neg && (plus || space)) total++;
    int pad = width > total ? width - total : 0;

    if (!zero || pad <= 0) {
        while (pad-- > 0) print_char(buf, pos, n, ' ');
    }
    if (neg) print_char(buf, pos, n, '-');
    else if (plus) print_char(buf, pos, n, '+');
    else if (space) print_char(buf, pos, n, ' ');
    if (zero && pad > 0) {
        while (pad-- > 0) print_char(buf, pos, n, '0');
    }

    while (idx-- > 0) print_char(buf, pos, n, tmp[idx]);
    print_str(buf, pos, n, e_char);
    print_char(buf, pos, n, exp_neg ? '-' : '+');
    exp_idx = 0;
    while (exp_idx-- > 0) print_char(buf, pos, n, exp_buf[exp_idx]);
}

/*
 * console sink selection (per char):
 *   LVGL console active -> LVGL terminal + serial echo
 *   framebuffer mode    -> bitmap font console + serial echo
 *   vga text mode       -> vga console (mirrors to serial)
 */
static void print_char(char **buf, u32 *pos, u32 n, char c)
{
    if (buf) {
        if (*pos < n) {
            (*buf)[*pos] = c;
            (*pos)++;
        }
    } else {
        /* printf()/klog() are diagnostics: log window + visible app console
         * mirror.  Interactive app output uses console_putc() instead. */
        console_log_putc(c);
        (*pos)++;
    }
}

static void print_str(char **buf, u32 *pos, u32 n, const char *s)
{
    if (!s) s = "(null)";
    while (*s) print_char(buf, pos, n, *s++);
}

/* 64-bit core: uses __udivdi3/__umoddi3 on i386 */
static void print_num64(char **buf, u32 *pos, u32 n, unsigned long long val64, int base, int upper, int sign, int width, int zero)
{
    static const char digits_lower[] = "0123456789abcdef";
    static const char digits_upper[] = "0123456789ABCDEF";
    const char *digits = upper ? digits_upper : digits_lower;
    char tmp[72];
    int idx = 0, neg = 0;

    if (sign && (long long)val64 < 0) {
        neg = 1;
        val64 = (unsigned long long)(-(long long)val64);
    }

    if (val64 == 0) {
        tmp[idx++] = '0';
    } else {
        while (val64 > 0) {
            tmp[idx++] = digits[val64 % base];
            val64 /= base;
        }
    }

    int pad = width > idx ? width - idx - neg : 0;
    if (zero && pad > 0) {
        if (neg) print_char(buf, pos, n, '-');
        while (pad--) print_char(buf, pos, n, '0');
        while (idx--) print_char(buf, pos, n, tmp[idx]);
    } else {
        while (pad--) print_char(buf, pos, n, ' ');
        if (neg) print_char(buf, pos, n, '-');
        while (idx--) print_char(buf, pos, n, tmp[idx]);
    }
}

int vsnprintf(char *buf, u32 n, const char *fmt, va_list ap)
{
    u32 pos = 0;

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            print_char(buf ? &buf : 0, &pos, n, *fmt);
            continue;
        }

        fmt++;
        int width = 0;
        int zero = 0;
        int prec = -1;

        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        if (*fmt == '.') {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                prec = prec * 10 + (*fmt - '0');
                fmt++;
            }
        }

        /* length modifiers: 'l', 'll' ('z'/'h' accepted, treated as int) */
        int lng = 0;
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h') {
            if (*fmt == 'l') lng++;
            fmt++;
        }

        if (*fmt == '\0') break;

        unsigned long long val64;
        switch (*fmt) {
            case 'd':
            case 'i':
                val64 = lng >= 2 ? (unsigned long long)va_arg(ap, long long)
                      : lng == 1 ? (unsigned long long)(long)va_arg(ap, long)
                                 : (unsigned long long)(long long)va_arg(ap, int);
                print_num64(buf ? &buf : 0, &pos, n, val64, 10, 0, 1, width, zero);
                break;
            case 'u':
                val64 = lng >= 2 ? va_arg(ap, unsigned long long)
                      : lng == 1 ? (unsigned long)va_arg(ap, unsigned long)
                                 : (u32)va_arg(ap, u32);
                print_num64(buf ? &buf : 0, &pos, n, val64, 10, 0, 0, width, zero);
                break;
            case 'x':
            case 'X':
                val64 = lng >= 2 ? va_arg(ap, unsigned long long)
                      : lng == 1 ? (unsigned long)va_arg(ap, unsigned long)
                                 : (u32)va_arg(ap, u32);
                print_num64(buf ? &buf : 0, &pos, n, val64, 16, *fmt == 'X', 0, width, zero);
                break;
            case 'o':
                val64 = lng >= 2 ? va_arg(ap, unsigned long long)
                      : lng == 1 ? (unsigned long)va_arg(ap, unsigned long)
                                 : (u32)va_arg(ap, u32);
                print_num64(buf ? &buf : 0, &pos, n, val64, 8, 0, 0, width, zero);
                break;
            case 'b':
                val64 = (u32)va_arg(ap, u32);
                print_num64(buf ? &buf : 0, &pos, n, val64, 2, 0, 0, width, zero);
                break;
            case 'p': {
                print_str(buf ? &buf : 0, &pos, n, "0x");
                val64 = va_arg(ap, u32);
                print_num64(buf ? &buf : 0, &pos, n, val64, 16, 0, 0, 8, 1);
                break;
            }
            case 's':
                print_str(buf ? &buf : 0, &pos, n, va_arg(ap, const char *));
                break;
            case 'c':
                val64 = (unsigned char)va_arg(ap, int);
                print_char(buf ? &buf : 0, &pos, n, (char)val64);
                break;
            case 'f':
            case 'F': {
                double val = va_arg(ap, double);
                print_float(buf ? &buf : 0, &pos, n, val, prec < 0 ? 6 : prec, width, zero, 0, 0);
                break;
            }
            case 'e':
            case 'E': {
                double val = va_arg(ap, double);
                print_scientific(buf ? &buf : 0, &pos, n, val, prec < 0 ? 6 : prec, width, zero, 0, 0, *fmt == 'E');
                break;
            }
            case 'g':
            case 'G': {
                double val = va_arg(ap, double);
                int p = prec < 0 ? 6 : prec;
                int exp = 0;
                double tmp = val < 0 ? -val : val;
                if (tmp != 0.0) {
                    while (tmp >= 10.0) { tmp /= 10.0; exp++; }
                    while (tmp < 1.0) { tmp *= 10.0; exp--; }
                }
                if (exp >= -4 && exp < 6) {
                    int fp = p - exp - 1;
                    if (fp < 0) fp = 0;
                    print_float(buf ? &buf : 0, &pos, n, val, fp, width, zero, 0, 0);
                } else {
                    print_scientific(buf ? &buf : 0, &pos, n, val, p > 0 ? p - 1 : 0, width, zero, 0, 0, *fmt == 'G');
                }
                break;
            }
            case '%':
                print_char(buf ? &buf : 0, &pos, n, '%');
                break;
            default:
                print_char(buf ? &buf : 0, &pos, n, '%');
                print_char(buf ? &buf : 0, &pos, n, *fmt);
                break;
        }
    }

    if (buf && pos < n) buf[pos] = '\0';
    else if (buf && n > 0) buf[n - 1] = '\0';

    return pos;
}

int snprintf(char *buf, u32 n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return ret;
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(0, 0, fmt, ap);
    va_end(ap);
    return ret;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, 0xFFFFFFFF, fmt, ap);
    va_end(ap);
    return ret;
}

int putchar(int c)
{
    print_char(0, 0, 0, (char)c);
    return (unsigned char)c;
}

int puts(const char *s)
{
    while (s && *s)
        print_char(0, 0, 0, *s++);
    print_char(0, 0, 0, '\n');
    return 0;
}
