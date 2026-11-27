#ifndef SCANF_H
#define SCANF_H

#include <stdarg.h>

int getchar(void);
int scanf_input(char *buf, unsigned int cap);
int scanf(const char *fmt, ...);
int sscanf(const char *buf, const char *fmt, ...);
int vsscanf(const char *buf, const char *fmt, va_list ap);

#endif /* SCANF_H */
