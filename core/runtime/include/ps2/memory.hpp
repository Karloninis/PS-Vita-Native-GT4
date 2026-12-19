#pragma once

#include "cpu.hpp"

#include <cstdint>
#include <cstring>
#include <type_traits>

#ifdef PS2_FAST_FLOAT
#include <arm_neon.h>
#endif

namespace ps2 {

inline constexpr std::uint32_t kRamSize = 32u << 20;
inline constexpr std::uint32_t kScratchpadBase = 0x70000000u;
inline constexpr std::uint32_t kScratchpadSize = 16u << 10;

extern std::uint8_t g_ram[];
extern std::uint8_t g_spr[];

inline constexpr std::uint32_t kNoteBits = 8, kNoteSize = 1u << kNoteBits, kNotes = kRamSize >> kNoteBits;
inline constexpr std::uint32_t kNotesBefore = 0x38000;
inline constexpr std::uint32_t kCallsBefore = 0x18000;
inline constexpr std::uint32_t kPadBefore = 0x6000;
inline constexpr std::uint32_t kHead = 0x38000;
static_assert(kNotesBefore == kHead && kNotesBefore - kNotes == kCallsBefore);

inline std::uint8_t *before(std::uint8_t *memory, std::uint32_t bytes) { return reinterpret_cast<std::uint8_t *>(reinterpret_cast<std::uintptr_t>(memory) - bytes); }

inline std::uint32_t note_of(const void *p) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p) >> kNoteBits) & (kNotes - 1); }
void wrote(const void *at, std::uint32_t bytes);
#ifdef __EMSCRIPTEN__
PS2_HOT void note(const void *) {}
#else
extern std::uint8_t g_image[];
PS2_HOT void note(const void *at) { g_image[note_of(at)] = 1; }
#endif

extern bool g_watch_on;
extern std::uint32_t g_watch_base, g_watch_end;
void watch_hit(std::uint32_t a, std::uint32_t v, const char *via);
void watch_span(std::uint32_t a, std::uint32_t n, const char *via);
void init_watch();

template <typename T>
PS2_HOT bool watched([[maybe_unused]] std::uint32_t a, [[maybe_unused]] std::uint32_t v) {
#ifndef PS2_FAST_FLOAT
    if (g_watch_on && a >= g_watch_base && a < g_watch_end) [[unlikely]] watch_hit(a, v, "store");
#endif
    return false;
}

PS2_COLD std::uint8_t slow_ld8(std::uint32_t a);
PS2_COLD std::uint16_t slow_ld16(std::uint32_t a);
PS2_COLD std::uint32_t slow_ld32(std::uint32_t a);
PS2_COLD std::uint64_t slow_ld64(std::uint32_t a);
PS2_COLD void slow_ld128(std::uint32_t a, Reg128 &out);
PS2_COLD void slow_st8(std::uint32_t a, std::uint8_t v);
PS2_COLD void slow_st16(std::uint32_t a, std::uint16_t v);
PS2_COLD void slow_st32(std::uint32_t a, std::uint32_t v);
PS2_COLD void slow_st64(std::uint32_t a, std::uint64_t v);
PS2_COLD void slow_st128(std::uint32_t a, const Reg128 &v);

template <typename T>
PS2_HOT T *fast(std::uint32_t a) {
    if (a < kRamSize) [[likely]] return reinterpret_cast<T *>(g_ram + a);
#ifdef PS2_FAST_FLOAT
    return nullptr;
#endif
    if ((a >> 14) == (kScratchpadBase >> 14)) return reinterpret_cast<T *>(g_spr + (a & (kScratchpadSize - 1)));
    return nullptr;
}

template <typename T>
inline T load(const void *p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

template <typename T>
inline void store(void *p, T v) { std::memcpy(p, &v, sizeof v); }

#ifdef PS2_FAST_FLOAT
enum class Ram16 : std::uint16_t {};
enum class Ram32 : std::uint32_t {};
enum class Ram64 : std::uint64_t {};
template <typename T> using RamType = std::conditional_t<sizeof(T) == 2, Ram16, std::conditional_t<sizeof(T) == 4, Ram32, Ram64>>;
template <typename T>
PS2_HOT T ram_load(const void *p) { return static_cast<T>(*static_cast<const RamType<T> *>(p)); }
template <typename T>
PS2_HOT void ram_store(void *p, T v) { *static_cast<RamType<T> *>(p) = static_cast<RamType<T>>(v); }
#else
template <typename T>
PS2_HOT T ram_load(const void *p) { return load<T>(p); }
template <typename T>
PS2_HOT void ram_store(void *p, T v) { store<T>(p, v); }
#endif

#ifdef PS2_FAST_FLOAT
struct RamImage {
    Ram64 words[kRamSize / 8];
};
#define PS2_OUTSIDE(name) "bl ps2_thunk_" name
#define PS2_OUTSIDE_STATE "+m"(g_cpu.budget), "+m"(*reinterpret_cast<RamImage *>(g_ram))
#define PS2_OUTSIDE_CLOBBERS "ip", "lr", "cc"
extern Cpu g_cpu;

#define PS2_LOAD(bits, host) \
    PS2_HOT std::uint##bits##_t ld##bits(std::uint32_t a) { \
        if (a < kRamSize) [[likely]] return host; \
        register std::uint32_t r __asm__("r0") = a; \
        __asm__ volatile(PS2_OUTSIDE("ld" #bits) : "+r"(r), PS2_OUTSIDE_STATE :: PS2_OUTSIDE_CLOBBERS); \
        return static_cast<std::uint##bits##_t>(r); \
    }
PS2_LOAD(8, g_ram[a])
PS2_LOAD(16, ram_load<std::uint16_t>(g_ram + a))
PS2_LOAD(32, ram_load<std::uint32_t>(g_ram + a))
#undef PS2_LOAD
#define PS2_STORE(bits, host) \
    PS2_HOT void st##bits(std::uint32_t a, std::uint##bits##_t v) { \
        if (a < kRamSize) [[likely]] { host; note(g_ram + a); return; } \
        register std::uint32_t r __asm__("r0") = a; \
        register std::uint32_t w __asm__("r1") = v; \
        __asm__ volatile(PS2_OUTSIDE("st" #bits) : "+r"(r), PS2_OUTSIDE_STATE : "r"(w) : PS2_OUTSIDE_CLOBBERS); \
    }
PS2_STORE(8, g_ram[a] = v)
PS2_STORE(16, ram_store(g_ram + a, v))
PS2_STORE(32, ram_store(g_ram + a, v))
#undef PS2_STORE
PS2_HOT std::uint64_t ld64(std::uint32_t a) {
    if (a < kRamSize) [[likely]] return ram_load<std::uint64_t>(g_ram + a);
    register std::uint32_t lo __asm__("r0") = a;
    register std::uint32_t hi __asm__("r1");
    __asm__ volatile(PS2_OUTSIDE("ld64") : "+r"(lo), "=r"(hi), PS2_OUTSIDE_STATE :: PS2_OUTSIDE_CLOBBERS);
    return lo | static_cast<std::uint64_t>(hi) << 32;
}
PS2_HOT void st64(std::uint32_t a, std::uint64_t v) {
    if (a < kRamSize) [[likely]] { ram_store(g_ram + a, v); note(g_ram + a); return; }
    register std::uint32_t r __asm__("r0") = a;
    register std::uint32_t lo __asm__("r2") = static_cast<std::uint32_t>(v);
    register std::uint32_t hi __asm__("r3") = static_cast<std::uint32_t>(v >> 32);
    __asm__ volatile(PS2_OUTSIDE("st64") : "+r"(r), PS2_OUTSIDE_STATE : "r"(lo), "r"(hi) : PS2_OUTSIDE_CLOBBERS);
}
PS2_HOT void ld128(std::uint32_t a, Reg128 &out) {
    if (a < kRamSize) [[likely]] { out.ub16 = (u8x16)vld1q_u64(reinterpret_cast<const std::uint64_t *>(g_ram + a)); return; }
    Reg128 value;
    register std::uint32_t r __asm__("r0") = a;
    register Reg128 *at __asm__("r1") = &value;
    __asm__ volatile(PS2_OUTSIDE("ld128") : "+r"(r), "=m"(value), PS2_OUTSIDE_STATE : "r"(at) : PS2_OUTSIDE_CLOBBERS);
    out.ub16 = value.ub16;
}
PS2_HOT void st128(std::uint32_t a, const Reg128 &v) {
    if (a < kRamSize) [[likely]] { vst1q_u64(reinterpret_cast<std::uint64_t *>(g_ram + a), (uint64x2_t)v.ud2); note(g_ram + a); return; }
    const Reg128 value = v;
    register std::uint32_t r __asm__("r0") = a;
    register const Reg128 *at __asm__("r1") = &value;
    __asm__ volatile(PS2_OUTSIDE("st128") : "+r"(r), PS2_OUTSIDE_STATE : "r"(at), "m"(value) : PS2_OUTSIDE_CLOBBERS);
}
#else
PS2_HOT std::uint8_t ld8(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return *p;
    return slow_ld8(a);
}

PS2_HOT std::uint16_t ld16(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return ram_load<std::uint16_t>(p);
    return slow_ld16(a);
}

PS2_HOT std::uint32_t ld32(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return ram_load<std::uint32_t>(p);
    return slow_ld32(a);
}

PS2_HOT std::uint64_t ld64(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return ram_load<std::uint64_t>(p);
    return slow_ld64(a);
}

PS2_HOT void ld128(std::uint32_t a, Reg128 &out) {
#ifdef PS2_FAST_FLOAT
    if (auto *p = fast<std::uint8_t>(a)) { out.ub16 = (u8x16)vld1q_u64(reinterpret_cast<const std::uint64_t *>(p)); return; }
#else
    if (auto *p = fast<std::uint8_t>(a)) { std::memcpy(&out, p, 16); return; }
#endif
    slow_ld128(a, out);
}

PS2_HOT void st8(std::uint32_t a, std::uint8_t v) {
    watched<std::uint8_t>(a, v);
    if (auto *p = fast<std::uint8_t>(a)) { *p = v; note(p); return; }
    slow_st8(a, v);
}

PS2_HOT void st16(std::uint32_t a, std::uint16_t v) {
    watched<std::uint16_t>(a, v);
    if (auto *p = fast<std::uint8_t>(a)) { ram_store(p, v); note(p); return; }
    slow_st16(a, v);
}

PS2_HOT void st32(std::uint32_t a, std::uint32_t v) {
    watched<std::uint32_t>(a, v);
    if (auto *p = fast<std::uint8_t>(a)) { ram_store(p, v); note(p); return; }
    slow_st32(a, v);
}

PS2_HOT void st64(std::uint32_t a, std::uint64_t v) {
    watched<std::uint32_t>(a, static_cast<std::uint32_t>(v));
    if (auto *p = fast<std::uint8_t>(a)) { ram_store(p, v); note(p); return; }
    slow_st64(a, v);
}

PS2_HOT void st128(std::uint32_t a, const Reg128 &v) {
    watched<std::uint32_t>(a, v.w[0]);
#ifdef PS2_FAST_FLOAT
    if (auto *p = fast<std::uint8_t>(a)) { vst1q_u64(reinterpret_cast<std::uint64_t *>(p), (uint64x2_t)v.ud2); note(p); return; }
#else
    if (auto *p = fast<std::uint8_t>(a)) { std::memcpy(p, &v, 16); note(p); return; }
#endif
    slow_st128(a, v);
}

#endif

inline std::uint64_t mask_below(std::uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

inline void lwl(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    const std::uint32_t v = (mem << shift) | (rt.w[0] & static_cast<std::uint32_t>(mask_below(shift)));
    rt.sd[0] = static_cast<std::int32_t>(v);
}

inline void lwr(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 3u) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    const std::uint32_t v = (mem >> shift) | (rt.w[0] & ~static_cast<std::uint32_t>(mask_below(32 - shift)));
    if (shift == 0) rt.sd[0] = static_cast<std::int32_t>(v);
    else rt.w[0] = v;
}

inline void ldl(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (7u - (a & 7u)) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    rt.d[0] = (mem << shift) | (rt.d[0] & mask_below(shift));
}

inline void ldr(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 7u) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    rt.d[0] = (mem >> shift) | (rt.d[0] & ~mask_below(64 - shift));
}

inline void swl(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    st32(a & ~3u, (rt.w[0] >> shift) | (mem & ~static_cast<std::uint32_t>(mask_below(32 - shift))));
}

inline void swr(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 3u) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    st32(a & ~3u, (rt.w[0] << shift) | (mem & static_cast<std::uint32_t>(mask_below(shift))));
}

inline void sdl(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (7u - (a & 7u)) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    st64(a & ~7u, (rt.d[0] >> shift) | (mem & ~mask_below(64 - shift)));
}

inline void sdr(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 7u) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    st64(a & ~7u, (rt.d[0] << shift) | (mem & mask_below(shift)));
}

}
