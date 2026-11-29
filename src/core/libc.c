/* SPDX-License-Identifier: BSD-3-Clause
 * Small freestanding memory/string routines used only by the isolated shim.
 * Intentionally avoid linking a hosted libc size-optimized and assembly memcpy
 * implementations together under the host's GCC 16 cross toolchain.
 */
#include <stddef.h>
#include <stdint.h>

void *memcpy(void *destination, const void *source, size_t count)
{
    unsigned char *d = destination;
    const unsigned char *s = source;
    for (size_t i = 0; i < count; ++i) d[i] = s[i];
    return destination;
}
void *memmove(void *destination, const void *source, size_t count)
{
    unsigned char *d = destination;
    const unsigned char *s = source;
    if ((uintptr_t)d <= (uintptr_t)s) {
        for (size_t i = 0; i < count; ++i) d[i] = s[i];
    } else {
        while (count) { --count; d[count] = s[count]; }
    }
    return destination;
}
void *memset(void *destination, int value, size_t count)
{
    unsigned char *d = destination;
    for (size_t i = 0; i < count; ++i) d[i] = (unsigned char)value;
    return destination;
}
int memcmp(const void *left, const void *right, size_t count)
{
    const unsigned char *a = left, *b = right;
    for (size_t i = 0; i < count; ++i)
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    return 0;
}
void *memchr(const void *memory, int value, size_t count)
{
    const unsigned char *p = memory;
    for (size_t i = 0; i < count; ++i) if (p[i] == (unsigned char)value) return (void *)(p + i);
    return NULL;
}
size_t strlen(const char *s)
{
    const char *p = s;
    while (*p) ++p;
    return (size_t)(p - s);
}
size_t strnlen(const char *s, size_t limit)
{
    size_t i = 0;
    while (i < limit && s[i]) ++i;
    return i;
}
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x != y || !x || !y) return (int)x - (int)y;
    }
    return 0;
}
char *strchr(const char *s, int value)
{
    unsigned char c = (unsigned char)value;
    do { if ((unsigned char)*s == c) return (char *)s; } while (*s++);
    return NULL;
}
char *strrchr(const char *s, int value)
{
    unsigned char c = (unsigned char)value;
    const char *found = NULL;
    do { if ((unsigned char)*s == c) found = s; } while (*s++);
    return (char *)found;
}
