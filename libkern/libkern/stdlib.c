#include "stdlib.h"
#include "ctype.h"
#include "limits.h"

static int digit_value(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

static unsigned long long parse_magnitude(const char *s, char **end, int base,
                                          int *negative, int *overflow)
{
    const char *start = s;
    unsigned long long result = 0;
    int is_negative = 0;
    int any = 0;
    int did_overflow = 0;

    while (isspace((unsigned char)*s)) ++s;
    if (*s == '+' || *s == '-') {
        is_negative = (*s == '-');
        ++s;
    }
    if (base != 0 && (base < 2 || base > 36)) {
        if (end) *end = (char *)start;
        return 0;
    }
    if ((base == 0 || base == 16) && s[0] == '0' &&
        (s[1] == 'x' || s[1] == 'X') && digit_value(s[2]) >= 0 &&
        digit_value(s[2]) < 16) {
        base = 16;
        s += 2;
    } else if (base == 0) {
        base = (*s == '0') ? 8 : 10;
    }

    while (1) {
        int digit = digit_value((unsigned char)*s);
        if (digit < 0 || digit >= base)
            break;
        if (result > (ULLONG_MAX - (unsigned)digit) / (unsigned)base) {
            result = ULLONG_MAX;
            did_overflow = 1;
        } else {
            result = result * (unsigned)base + (unsigned)digit;
        }
        any = 1;
        ++s;
    }
    if (end) *end = (char *)(any ? s : start);
    if (negative) *negative = is_negative;
    if (overflow) *overflow = did_overflow;
    return result;
}

unsigned long long strtoull(const char *s, char **end, int base)
{
    int negative = 0;
    int overflow = 0;
    unsigned long long magnitude = parse_magnitude(s, end, base, &negative,
                                                   &overflow);
    if (overflow)
        return ULLONG_MAX;
    return negative ? 0ULL - magnitude : magnitude;
}

long long strtoll(const char *s, char **end, int base)
{
    int negative = 0;
    unsigned long long magnitude = parse_magnitude(s, end, base, &negative,
                                                   (int *)0);
    if (negative) {
        if (magnitude >= (unsigned long long)LLONG_MAX + 1ULL)
            return LLONG_MIN;
        return -(long long)magnitude;
    }
    if (magnitude > (unsigned long long)LLONG_MAX)
        return LLONG_MAX;
    return (long long)magnitude;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    return (unsigned long)strtoull(s, end, base);
}

long strtol(const char *s, char **end, int base)
{
    return (long)strtoll(s, end, base);
}

int atoi(const char *s)
{
    return (int)strtol(s, (char **)0, 10);
}

long atol(const char *s)
{
    return strtol(s, (char **)0, 10);
}

int abs(int n)
{
    return n < 0 ? -n : n;
}

long labs(long n)
{
    return n < 0 ? -n : n;
}
