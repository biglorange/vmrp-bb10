/*
 * Small QNX compatibility helpers.
 *
 * The QNX 7.1 libc used by the BB10 NDK does not export vasprintf(), but
 * Unicorn's glib compatibility layer calls it.  Provide a minimal
 * implementation for the QNX build.
 */
#ifdef __QNX__

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

int vasprintf(char **strp, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int len = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (len < 0)
        return -1;

    char *buf = malloc((size_t)len + 1);
    if (!buf)
        return -1;

    int n = vsnprintf(buf, (size_t)len + 1, fmt, ap);
    if (n < 0) {
        free(buf);
        return -1;
    }

    *strp = buf;
    return n;
}

#endif /* __QNX__ */
