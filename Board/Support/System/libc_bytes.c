#include <stddef.h>
#include <stdint.h>

/* Used before MPU setup and in interrupts. Only issue naturally aligned
 * accesses, including at the edges of non-cacheable DMA buffers. */
typedef uint32_t word_t __attribute__((may_alias));
typedef uint16_t half_t __attribute__((may_alias));

__attribute__((noinline)) void *memset(void *dst, int value, size_t length)
{
    unsigned char *p = dst;
    const unsigned char byte = (unsigned char)value;
    const uint32_t pattern = byte * UINT32_C(0x01010101);

    while (length && ((uintptr_t)p & 3u)) {
        *p++ = byte;
        --length;
    }
    while (length >= 16u) {
        word_t *words = (word_t *)p;
        words[0] = words[1] = words[2] = words[3] = pattern;
        p += 16;
        length -= 16;
    }
    while (length >= 4u) {
        *(word_t *)p = pattern;
        p += 4;
        length -= 4;
    }
    while (length--) *p++ = byte;
    return dst;
}

void *memcpy(void *restrict dst, const void *restrict src, size_t length)
{
    unsigned char *out = dst;
    const unsigned char *in = src;
    const uintptr_t alignment = (uintptr_t)out ^ (uintptr_t)in;

    if (!(alignment & 1u)) {
        while (length && ((uintptr_t)out & 3u)) {
            *out++ = *in++;
            --length;
        }
        if (!(alignment & 2u)) {
            while (length >= 16u) {
                word_t *d = (word_t *)out;
                const word_t *s = (const word_t *)in;
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
                d[3] = s[3];
                out += 16;
                in += 16;
                length -= 16;
            }
            while (length >= 4u) {
                *(word_t *)out = *(const word_t *)in;
                out += 4;
                in += 4;
                length -= 4;
            }
        }
        while (length >= 2u) {
            *(half_t *)out = *(const half_t *)in;
            out += 2;
            in += 2;
            length -= 2;
        }
    }
    while (length >= 4u) {
        out[0] = in[0];
        out[1] = in[1];
        out[2] = in[2];
        out[3] = in[3];
        out += 4;
        in += 4;
        length -= 4;
    }
    while (length--) *out++ = *in++;
    return dst;
}

void bzero(void *dst, size_t length)
{
    (void)memset(dst, 0, length);
}

/* Picolibc otherwise pulls the size-optimized definitions with these aliases. */
void __aeabi_memcpy(void *dst, const void *src, size_t length)
{
    (void)memcpy(dst, src, length);
}

void __aeabi_memcpy4(void *, const void *, size_t) __attribute__((alias("__aeabi_memcpy")));
void __aeabi_memcpy8(void *, const void *, size_t) __attribute__((alias("__aeabi_memcpy")));
void __aeabi_memclr(void *, size_t) __attribute__((alias("bzero")));
void __aeabi_memclr4(void *, size_t) __attribute__((alias("bzero")));
void __aeabi_memclr8(void *, size_t) __attribute__((alias("bzero")));
