#include "ps2test.h"

float f_sin(float a) {
    const float k = 0.15915494f;
    float n = a * k;
    n = n - (float)(s32)(n + (n < 0.0f ? -0.5f : 0.5f));
    float y = 8.0f * n - 16.0f * n * f_abs(n);
    return 0.225f * (y * f_abs(y) - y) + y;
}
float f_cos(float a) { return f_sin(a + 1.5707963f); }

void *memcpy(void *d, const void *s, unsigned long n) {
    u8 *a = d; const u8 *b = s;
    if (!(((u32)a | (u32)b) & 15))
        for (; n >= 16; n -= 16, a += 16, b += 16) __asm__ volatile("lq $8,0(%1)\n\tsq $8,0(%0)" :: "r"(a), "r"(b) : "$8", "memory");
    while (n--) { *a++ = *b++; __asm__ volatile("" ::: "memory"); }
    return d;
}
void *memset(void *d, int v, unsigned long n) {
    u8 *a = d;
    if (!v && !((u32)a & 15))
        for (; n >= 16; n -= 16, a += 16) __asm__ volatile("sq $0,0(%0)" :: "r"(a) : "memory");
    while (n--) { *a++ = (u8)v; __asm__ volatile("" ::: "memory"); }
    return d;
}
