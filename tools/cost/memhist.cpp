#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
struct E { std::uint32_t lr; std::uint32_t what; std::uint64_t calls, bytes; std::uint32_t tid; std::uint32_t small[8]; };
static E table[8][4096];
static int threads = 0;
static __thread int mine = -1;
static bool on = false;
static __thread bool in;
static void note(void *lr, int what, std::size_t n) {
    if (!on) return;
    if (mine < 0) mine = __atomic_fetch_add(&threads, 1, __ATOMIC_RELAXED);
    if (mine >= 8) return;
    std::uint32_t h = ((std::uint32_t)(std::uintptr_t)lr * 2654435761u >> 20) ^ what;
    for (int k = 0; k < 64; ++k) {
        E &e = table[mine][(h + k) & 4095];
        if (e.calls && (e.lr != (std::uint32_t)(std::uintptr_t)lr || e.what != what)) continue;
        e.lr = (std::uint32_t)(std::uintptr_t)lr, e.what = what, ++e.calls, e.bytes += n;
        ++e.small[n <= 8 ? 0 : n <= 16 ? 1 : n <= 32 ? 2 : n <= 64 ? 3 : n <= 128 ? 4 : n <= 256 ? 5 : n <= 1024 ? 6 : 7];
        return;
    }
}
extern "C" void memhist_on() { on = true; }
extern "C" void memhist_off() {
    on = false;
    FILE *f = std::fopen("/tmp/memhist.txt", "w");
    for (int t = 0; t < 8; ++t)
        for (const E &e : table[t])
            if (e.calls) std::fprintf(f, "%d %x %d %llu %llu %u %u %u %u %u %u %u %u\n", t, e.lr & ~1u, e.what, (unsigned long long)e.calls, (unsigned long long)e.bytes, e.small[0], e.small[1], e.small[2], e.small[3], e.small[4], e.small[5], e.small[6], e.small[7]);
    std::fclose(f);
}
#define NT __attribute__((optimize("no-tree-loop-distribute-patterns"), noinline))
extern "C" {
NT void *memcpy(void *d, const void *s, std::size_t n) { note(__builtin_return_address(0), 0, n); auto *a = (char *)d; auto *b = (const char *)s; while (n >= 4 && !(((std::uintptr_t)a | (std::uintptr_t)b) & 3)) *(std::uint32_t *)a = *(const std::uint32_t *)b, a += 4, b += 4, n -= 4; while (n--) *a++ = *b++; return d; }
NT void *memmove(void *d, const void *s, std::size_t n) { note(__builtin_return_address(0), 1, n); auto *a = (char *)d; auto *b = (const char *)s; if (a <= b || a >= b + n) { while (n--) *a++ = *b++; } else { while (n--) a[n] = b[n]; } return d; }
NT void *memset(void *d, int v, std::size_t n) { note(__builtin_return_address(0), 2, n); auto *a = (char *)d; while (n--) *a++ = (char)v; return d; }
NT int memcmp(const void *d, const void *s, std::size_t n) { note(__builtin_return_address(0), 3, n); auto *a = (const unsigned char *)d; auto *b = (const unsigned char *)s; for (; n--; ++a, ++b) if (*a != *b) return *a - *b; return 0; }
}
