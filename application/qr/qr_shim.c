/* libc bits qrcodegen uses that this loader does not link.
 *
 * The encoder is compiled freestanding, so `memmove` and `abs` have no
 * implementation: the loader provides `memcpy`/`memset`/`strlen` for its own
 * code but never needed an overlap-safe copy or an integer absolute value.
 * Both are tiny and keep the third-party source unmodified.
 */
#include <lk/types.h>

void *memmove(void *destination, const void *source, __SIZE_TYPE__ size)
{
    unsigned char *to = destination;
    const unsigned char *from = source;
    if (to == from || !size) return destination;
    if (to < from || to >= from + size) {
        for (__SIZE_TYPE__ i = 0; i < size; ++i) to[i] = from[i];
    } else {
        for (__SIZE_TYPE__ i = size; i; --i) to[i - 1] = from[i - 1];
    }
    return destination;
}

int abs(int value)
{
    return value < 0 ? -value : value;
}

long labs(long value)
{
    return value < 0 ? -value : value;
}

/* The loader's own string routines are freestanding declarations, but the
 * encoder also needs strchr for its alphanumeric segment path. */
char *strchr(const char *text, int character)
{
    for (;; ++text) {
        if (*text == (char)character) return (char *)text;
        if (!*text) return 0;
    }
}

__SIZE_TYPE__ strlen(const char *text)
{
    const char *end = text;
    while (*end) ++end;
    return (__SIZE_TYPE__)(end - text);
}
