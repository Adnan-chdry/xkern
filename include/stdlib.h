#ifndef STDLIB_H
#define STDLIB_H

#include "types.h"

void *malloc(usize size);
void free(void *ptr);
void *calloc(usize count, usize size);

int atoi(const char *s);
long atol(const char *s);
long strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
int abs(int n);
long labs(long n);

double atof(const char *s);
double strtod(const char *s, char **end);
float strtof(const char *s, char **end);

#endif
