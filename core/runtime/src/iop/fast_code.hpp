#pragma once

#include "fast.hpp"
#include "iop.hpp"
#include "kernel.hpp"

#include <cstdint>
#include <cstring>

using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

namespace ps2::iop::fast {

[[gnu::cold, gnu::noinline]] bool outside_load(unsigned kind, unsigned reg, u32 a, u32 next);
[[gnu::cold, gnu::noinline]] bool outside_store(unsigned kind, u32 value, u32 a, u32 next);
bool outside_call(u32 next, u32 id);
bool call(u32 to);

inline bool go(u32 pc) {
    g_cpu.pc = pc;
    g_cpu.npc = pc + 4;
    return false;
}
inline bool late(u32 pc) {
    go(pc);
    return true;
}
template <typename T> inline T get(u32 a) {
    T v;
    std::memcpy(&v, g_ram + (a & (kRamSize - 1)), sizeof v);
    return v;
}
template <typename T> inline void set(u32 a, T v) { std::memcpy(g_ram + (a & (kRamSize - 1)), &v, sizeof v); }
inline bool in_ram(u32 a) { return !(a & 0x1F800000u); }

inline u32 left_part(u32 a, u32 old) {
    const u32 shift = (3u - (a & 3u)) * 8u;
    return get<u32>(a & ~3u) << shift | (old & ((1u << shift) - 1u));
}
inline u32 right_part(u32 a, u32 old) {
    const u32 shift = (a & 3u) * 8u;
    return get<u32>(a & ~3u) >> shift | (old & ~(0xFFFFFFFFu >> shift));
}
inline void put_left(u32 a, u32 v) {
    const u32 shift = (3u - (a & 3u)) * 8u;
    set<u32>(a & ~3u, v >> shift | (get<u32>(a & ~3u) & ~(0xFFFFFFFFu >> shift)));
}
inline void put_right(u32 a, u32 v) {
    const u32 shift = (a & 3u) * 8u;
    set<u32>(a & ~3u, v << shift | (get<u32>(a & ~3u) & ((1u << shift) - 1u)));
}

inline void divide(u32 a, u32 b) {
    const s32 n = static_cast<s32>(a), d = static_cast<s32>(b);
    if (d == 0) g_cpu.lo = n < 0 ? 1u : 0xFFFFFFFFu, g_cpu.hi = a;
    else if (n == INT32_MIN && d == -1) g_cpu.lo = a, g_cpu.hi = 0;
    else g_cpu.lo = static_cast<u32>(n / d), g_cpu.hi = static_cast<u32>(n - n / d * d);
}
inline void divide_unsigned(u32 n, u32 d) {
    if (d == 0) g_cpu.lo = 0xFFFFFFFFu, g_cpu.hi = n;
    else g_cpu.lo = n / d, g_cpu.hi = n - n / d * d;
}

}

#define R(n) ps2::iop::g_cpu.r[n]
#define HI ps2::iop::g_cpu.hi
#define LO ps2::iop::g_cpu.lo
#define PC ps2::iop::g_cpu.pc
#define LEFT ps2::iop::fast::g_left
#define GO(a) ps2::iop::fast::go(a)
#define LATE(a) ps2::iop::fast::late(a)
#define CALL(a) ps2::iop::fast::call(a)
#define OUTSIDE(next, id) ps2::iop::fast::outside_call(next, id)

#define LOAD_(kind, rt, address, next, count, value) \
    do { \
        const u32 a_ = (address); \
        if (in_ram(a_)) [[likely]] { if (rt) R(rt) = (value); } \
        else if (outside_load(kind, rt, a_, next)) { LEFT -= (count); return true; } \
    } while (0)
#define STORE_(kind, v, address, next, count, how) \
    do { \
        const u32 a_ = (address); \
        if (in_ram(a_)) [[likely]] { how; } \
        else if (outside_store(kind, v, a_, next)) { LEFT -= (count); return true; } \
    } while (0)
#define LB(rt, a, here, next, count) LOAD_(0x20, rt, a, next, count, (u32)(s32)get<std::int8_t>(a_))
#define LH(rt, a, here, next, count) LOAD_(0x21, rt, a, next, count, (u32)(s32)get<std::int16_t>(a_))
#define LWL(rt, a, here, next, count) LOAD_(0x22, rt, a, next, count, left_part(a_, R(rt)))
#define LW(rt, a, here, next, count) LOAD_(0x23, rt, a, next, count, get<u32>(a_))
#define LBU(rt, a, here, next, count) LOAD_(0x24, rt, a, next, count, get<std::uint8_t>(a_))
#define LHU(rt, a, here, next, count) LOAD_(0x25, rt, a, next, count, get<std::uint16_t>(a_))
#define LWR(rt, a, here, next, count) LOAD_(0x26, rt, a, next, count, right_part(a_, R(rt)))
#define SB(v, a, here, next, count) STORE_(0x28, v, a, next, count, set<std::uint8_t>(a_, (std::uint8_t)(v)))
#define SH(v, a, here, next, count) STORE_(0x29, v, a, next, count, set<std::uint16_t>(a_, (std::uint16_t)(v)))
#define SWL(v, a, here, next, count) STORE_(0x2A, v, a, next, count, put_left(a_, v))
#define SW(v, a, here, next, count) STORE_(0x2B, v, a, next, count, set<u32>(a_, v))
#define SWR(v, a, here, next, count) STORE_(0x2E, v, a, next, count, put_right(a_, v))

#define STACK_(o) (ps2::iop::g_ram + (R(29) & (ps2::iop::kRamSize - 1)) + (o))
template <typename T> inline T stack_get(const std::uint8_t *p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <typename T> inline void stack_set(std::uint8_t *p, T v) { std::memcpy(p, &v, sizeof v); }
#define LB_STACK(rt, o) R(rt) = (u32)(s32)stack_get<std::int8_t>(STACK_(o))
#define LH_STACK(rt, o) R(rt) = (u32)(s32)stack_get<std::int16_t>(STACK_(o))
#define LW_STACK(rt, o) R(rt) = stack_get<u32>(STACK_(o))
#define LBU_STACK(rt, o) R(rt) = stack_get<std::uint8_t>(STACK_(o))
#define LHU_STACK(rt, o) R(rt) = stack_get<std::uint16_t>(STACK_(o))
#define LWL_STACK(rt, o) R(rt) = left_part(R(29) + (u32)(o), R(rt))
#define LWR_STACK(rt, o) R(rt) = right_part(R(29) + (u32)(o), R(rt))
#define SB_STACK(v, o) stack_set<std::uint8_t>(STACK_(o), (std::uint8_t)(v))
#define SH_STACK(v, o) stack_set<std::uint16_t>(STACK_(o), (std::uint16_t)(v))
#define SW_STACK(v, o) stack_set<u32>(STACK_(o), v)
#define SWL_STACK(v, o) put_left(R(29) + (u32)(o), v)
#define SWR_STACK(v, o) put_right(R(29) + (u32)(o), v)
