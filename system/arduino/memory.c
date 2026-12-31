/* SPDX-License-Identifier: MPL-2.0 */
#include <stddef.h>

/* GCC can emit memory function calls in freestanding Arduino sketches. */
void *memcpy(void *restrict destination, const void *restrict source, size_t size)
{
    unsigned char *out = destination;
    const unsigned char *in = source;

    for (size_t i = 0; i < size; ++i) {
        out[i] = in[i];
    }

    return destination;
}

void *memset(void *destination, int value, size_t size)
{
    /* Keep the compiler from folding this loop into a call to memset. */
    volatile unsigned char *out = destination;

    for (size_t i = 0; i < size; ++i) {
        out[i] = (unsigned char)value;
    }

    return destination;
}
