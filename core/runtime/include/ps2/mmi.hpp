#pragma once

#include "cpu.hpp"

#include <bit>
#include <cstdint>
#include <limits>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2::mmi {

template <typename T>
inline T sat_add(T a, T b) {
    using W = std::conditional_t<std::is_signed_v<T>, std::int64_t, std::uint64_t>;
    const W r = static_cast<W>(a) + static_cast<W>(b);
    if (r > static_cast<W>(std::numeric_limits<T>::max())) return std::numeric_limits<T>::max();
    if constexpr (std::is_signed_v<T>)
        if (r < static_cast<W>(std::numeric_limits<T>::min())) return std::numeric_limits<T>::min();
    return static_cast<T>(r);
}

template <typename T>
inline T sat_sub(T a, T b) {
    if constexpr (std::is_signed_v<T>) {
        const std::int64_t r = static_cast<std::int64_t>(a) - static_cast<std::int64_t>(b);
        if (r > std::numeric_limits<T>::max()) return std::numeric_limits<T>::max();
        if (r < std::numeric_limits<T>::min()) return std::numeric_limits<T>::min();
        return static_cast<T>(r);
    } else {
        return a > b ? static_cast<T>(a - b) : T{0};
    }
}

#define PS2_LANES(name, field, count, expr) \
    inline void name(Reg128 &d, const Reg128 &s, const Reg128 &t) { \
        Reg128 r; \
        for (int i = 0; i < count; ++i) r.field[i] = (expr); \
        d = r; \
    }
#define PS2_WHOLE(name, field, expr) \
    inline void name(Reg128 &d, const Reg128 &s, const Reg128 &t) { \
        const auto a = s.field; \
        const auto b = t.field; \
        d.field = (decltype(d.field))(expr); \
    }
#define PS2_MIX(name, field, ...) PS2_WHOLE(name, field, __builtin_shufflevector(b, a, __VA_ARGS__))

PS2_WHOLE(paddw, uw4, a + b)
PS2_WHOLE(psubw, uw4, a - b)
PS2_WHOLE(paddh, uh8, a + b)
PS2_WHOLE(psubh, uh8, a - b)
PS2_WHOLE(paddb, ub16, a + b)
PS2_WHOLE(psubb, ub16, a - b)
PS2_WHOLE(pcgtw, sw4, a > b)
PS2_WHOLE(pcgth, sh8, a > b)
PS2_WHOLE(pcgtb, sb16, a > b)
PS2_WHOLE(pceqw, uw4, a == b)
PS2_WHOLE(pceqh, uh8, a == b)
PS2_WHOLE(pceqb, ub16, a == b)
PS2_WHOLE(pand, ud2, a & b)
PS2_WHOLE(por, ud2, a | b)
PS2_WHOLE(pxor, ud2, a ^ b)
PS2_WHOLE(pnor, ud2, ~(a | b))
#ifdef __ARM_NEON
PS2_WHOLE(paddsw, sw4, vqaddq_s32((int32x4_t)a, (int32x4_t)b))
PS2_WHOLE(psubsw, sw4, vqsubq_s32((int32x4_t)a, (int32x4_t)b))
PS2_WHOLE(paddsh, sh8, vqaddq_s16((int16x8_t)a, (int16x8_t)b))
PS2_WHOLE(psubsh, sh8, vqsubq_s16((int16x8_t)a, (int16x8_t)b))
PS2_WHOLE(paddsb, sb16, vqaddq_s8((int8x16_t)a, (int8x16_t)b))
PS2_WHOLE(psubsb, sb16, vqsubq_s8((int8x16_t)a, (int8x16_t)b))
PS2_WHOLE(padduw, uw4, vqaddq_u32((uint32x4_t)a, (uint32x4_t)b))
PS2_WHOLE(psubuw, uw4, vqsubq_u32((uint32x4_t)a, (uint32x4_t)b))
PS2_WHOLE(padduh, uh8, vqaddq_u16((uint16x8_t)a, (uint16x8_t)b))
PS2_WHOLE(psubuh, uh8, vqsubq_u16((uint16x8_t)a, (uint16x8_t)b))
PS2_WHOLE(paddub, ub16, vqaddq_u8((uint8x16_t)a, (uint8x16_t)b))
PS2_WHOLE(psubub, ub16, vqsubq_u8((uint8x16_t)a, (uint8x16_t)b))
PS2_WHOLE(pmaxw, sw4, vmaxq_s32((int32x4_t)a, (int32x4_t)b))
PS2_WHOLE(pminw, sw4, vminq_s32((int32x4_t)a, (int32x4_t)b))
PS2_WHOLE(pmaxh, sh8, vmaxq_s16((int16x8_t)a, (int16x8_t)b))
PS2_WHOLE(pminh, sh8, vminq_s16((int16x8_t)a, (int16x8_t)b))
#else
PS2_LANES(paddsw, sw, 4, sat_add(s.sw[i], t.sw[i]))
PS2_LANES(psubsw, sw, 4, sat_sub(s.sw[i], t.sw[i]))
PS2_LANES(paddsh, sh, 8, sat_add(s.sh[i], t.sh[i]))
PS2_LANES(psubsh, sh, 8, sat_sub(s.sh[i], t.sh[i]))
PS2_LANES(paddsb, sb, 16, sat_add(s.sb[i], t.sb[i]))
PS2_LANES(psubsb, sb, 16, sat_sub(s.sb[i], t.sb[i]))
PS2_LANES(padduw, w, 4, sat_add(s.w[i], t.w[i]))
PS2_LANES(psubuw, w, 4, sat_sub(s.w[i], t.w[i]))
PS2_LANES(padduh, h, 8, sat_add(s.h[i], t.h[i]))
PS2_LANES(psubuh, h, 8, sat_sub(s.h[i], t.h[i]))
PS2_LANES(paddub, b, 16, sat_add(s.b[i], t.b[i]))
PS2_LANES(psubub, b, 16, sat_sub(s.b[i], t.b[i]))
PS2_WHOLE(pmaxw, sw4, a > b ? a : b)
PS2_WHOLE(pminw, sw4, a < b ? a : b)
PS2_WHOLE(pmaxh, sh8, a > b ? a : b)
PS2_WHOLE(pminh, sh8, a < b ? a : b)
#endif
PS2_LANES(padsbh, h, 8, static_cast<std::uint16_t>(i < 4 ? s.h[i] - t.h[i] : s.h[i] + t.h[i]))
PS2_MIX(pextlw, uw4, 0, 4, 1, 5)
PS2_MIX(pextuw, uw4, 2, 6, 3, 7)
PS2_MIX(pextlh, uh8, 0, 8, 1, 9, 2, 10, 3, 11)
PS2_MIX(pextuh, uh8, 4, 12, 5, 13, 6, 14, 7, 15)
PS2_MIX(pextlb, ub16, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23)
PS2_MIX(pextub, ub16, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31)
PS2_MIX(ppacw, uw4, 0, 2, 4, 6)
PS2_MIX(ppach, uh8, 0, 2, 4, 6, 8, 10, 12, 14)
PS2_MIX(ppacb, ub16, 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30)
PS2_MIX(pinth, uh8, 0, 12, 1, 13, 2, 14, 3, 15)
PS2_MIX(pinteh, uh8, 0, 8, 2, 10, 4, 12, 6, 14)
PS2_MIX(pcpyld, ud2, 0, 2)
PS2_MIX(pcpyud, ud2, 3, 1)

#undef PS2_LANES
#undef PS2_WHOLE
#undef PS2_MIX

#define PS2_UNARY(name, field, count, expr) \
    inline void name(Reg128 &d, const Reg128 &t) { \
        Reg128 r; \
        for (int i = 0; i < count; ++i) r.field[i] = (expr); \
        d = r; \
    }

PS2_UNARY(pabsw, sw, 4, t.sw[i] == INT32_MIN ? INT32_MAX : (t.sw[i] < 0 ? -t.sw[i] : t.sw[i]))
PS2_UNARY(pabsh, sh, 8, static_cast<std::int16_t>(t.sh[i] == INT16_MIN ? INT16_MAX : (t.sh[i] < 0 ? -t.sh[i] : t.sh[i])))
#define PS2_TURN(name, field, ...) \
    inline void name(Reg128 &d, const Reg128 &t) { d.field = __builtin_shufflevector(t.field, t.field, __VA_ARGS__); }
PS2_TURN(pcpyh, uh8, 0, 0, 0, 0, 4, 4, 4, 4)
PS2_TURN(pexch, uh8, 0, 2, 1, 3, 4, 6, 5, 7)
PS2_TURN(pexcw, uw4, 0, 2, 1, 3)
PS2_TURN(pexeh, uh8, 2, 1, 0, 3, 6, 5, 4, 7)
PS2_TURN(pexew, uw4, 2, 1, 0, 3)
PS2_TURN(prevh, uh8, 3, 2, 1, 0, 7, 6, 5, 4)
PS2_TURN(prot3w, uw4, 1, 2, 0, 3)
#undef PS2_TURN
PS2_UNARY(pext5, w, 4, ((t.w[i] & 0x1Fu) << 3) | (((t.w[i] >> 5) & 0x1Fu) << 11) |
                           (((t.w[i] >> 10) & 0x1Fu) << 19) | (((t.w[i] >> 15) & 1u) << 31))
PS2_UNARY(ppac5, w, 4, ((t.w[i] >> 3) & 0x1Fu) | (((t.w[i] >> 11) & 0x1Fu) << 5) |
                           (((t.w[i] >> 19) & 0x1Fu) << 10) | (((t.w[i] >> 31) & 1u) << 15))

#undef PS2_UNARY

inline void psllh(Reg128 &d, const Reg128 &t, unsigned sa) { d.uh8 = t.uh8 << static_cast<int>(sa & 15); }
inline void psrlh(Reg128 &d, const Reg128 &t, unsigned sa) { d.uh8 = t.uh8 >> static_cast<int>(sa & 15); }
inline void psrah(Reg128 &d, const Reg128 &t, unsigned sa) { d.sh8 = t.sh8 >> static_cast<int>(sa & 15); }
inline void psllw(Reg128 &d, const Reg128 &t, unsigned sa) { d.uw4 = t.uw4 << static_cast<int>(sa & 31); }
inline void psrlw(Reg128 &d, const Reg128 &t, unsigned sa) { d.uw4 = t.uw4 >> static_cast<int>(sa & 31); }
inline void psraw(Reg128 &d, const Reg128 &t, unsigned sa) { d.sw4 = t.sw4 >> static_cast<int>(sa & 31); }

inline void psllvw(Reg128 &d, const Reg128 &s, const Reg128 &t) {
    const std::int64_t a = static_cast<std::int32_t>(t.w[0] << (s.w[0] & 31)), b = static_cast<std::int32_t>(t.w[2] << (s.w[2] & 31));
    d.sd[0] = a;
    d.sd[1] = b;
}

inline void psrlvw(Reg128 &d, const Reg128 &s, const Reg128 &t) {
    const std::int64_t a = static_cast<std::int32_t>(t.w[0] >> (s.w[0] & 31)), b = static_cast<std::int32_t>(t.w[2] >> (s.w[2] & 31));
    d.sd[0] = a;
    d.sd[1] = b;
}

inline void psravw(Reg128 &d, const Reg128 &s, const Reg128 &t) {
    const std::int64_t a = t.sw[0] >> (s.w[0] & 31), b = t.sw[2] >> (s.w[2] & 31);
    d.sd[0] = a;
    d.sd[1] = b;
}

inline std::uint32_t leading_sign_bits(std::uint32_t x) {
    return static_cast<std::uint32_t>(std::countl_zero(static_cast<std::int32_t>(x) < 0 ? ~x : x)) - 1u;
}

inline void plzcw(Reg128 &d, const Reg128 &s) {
    const std::uint32_t a = leading_sign_bits(s.w[0]), b = leading_sign_bits(s.w[1]);
    d.w[0] = a;
    d.w[1] = b;
}

inline void qfsrv(Reg128 &d, const Reg128 &s, const Reg128 &t, std::uint32_t sa) {
    std::uint8_t bytes[32];
    __builtin_memcpy(bytes, &t, 16);
    __builtin_memcpy(bytes + 16, &s, 16);
    Reg128 r;
    __builtin_memcpy(&r, bytes + (sa & 15), 16);
    d = r;
}

inline std::int64_t sext32(std::uint32_t v) { return static_cast<std::int32_t>(v); }

inline void set_hilo(Cpu &c, int pipe, std::uint64_t value) {
    c.lo.sd[pipe] = sext32(static_cast<std::uint32_t>(value));
    c.hi.sd[pipe] = sext32(static_cast<std::uint32_t>(value >> 32));
}

inline std::uint64_t hilo(const Cpu &c, int pipe) {
    return (static_cast<std::uint64_t>(c.hi.w[pipe * 2]) << 32) | c.lo.w[pipe * 2];
}

inline void mult(Cpu &c, int pipe, std::uint32_t s, std::uint32_t t) {
    set_hilo(c, pipe, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(s)) * static_cast<std::int32_t>(t)));
}

inline void multu(Cpu &c, int pipe, std::uint32_t s, std::uint32_t t) {
    set_hilo(c, pipe, static_cast<std::uint64_t>(s) * t);
}

inline void madd(Cpu &c, int pipe, std::uint32_t s, std::uint32_t t) {
    set_hilo(c, pipe, hilo(c, pipe) + static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(s)) * static_cast<std::int32_t>(t)));
}

inline void maddu(Cpu &c, int pipe, std::uint32_t s, std::uint32_t t) {
    set_hilo(c, pipe, hilo(c, pipe) + static_cast<std::uint64_t>(s) * t);
}

inline void div(Cpu &c, int pipe, std::uint32_t s, std::uint32_t t) {
    const auto n = static_cast<std::int32_t>(s), m = static_cast<std::int32_t>(t);
    if (m == 0) {
        c.lo.sd[pipe] = n < 0 ? 1 : -1;
        c.hi.sd[pipe] = n;
    } else if (n == INT32_MIN && m == -1) {
        c.lo.sd[pipe] = INT32_MIN;
        c.hi.sd[pipe] = 0;
    } else {
        c.lo.sd[pipe] = n / m;
        c.hi.sd[pipe] = n % m;
    }
}

inline void divu(Cpu &c, int pipe, std::uint32_t s, std::uint32_t t) {
    if (t == 0) {
        c.lo.sd[pipe] = -1;
        c.hi.sd[pipe] = sext32(s);
    } else {
        c.lo.sd[pipe] = sext32(s / t);
        c.hi.sd[pipe] = sext32(s % t);
    }
}

inline void pmultw(Cpu &c, Reg128 &d, const Reg128 &s, const Reg128 &t) {
    Reg128 r;
    for (int i = 0; i < 2; ++i) {
        const std::int64_t p = static_cast<std::int64_t>(s.sw[i * 2]) * t.sw[i * 2];
        r.sd[i] = p;
        set_hilo(c, i, static_cast<std::uint64_t>(p));
    }
    d = r;
}

inline void pmultuw(Cpu &c, Reg128 &d, const Reg128 &s, const Reg128 &t) {
    Reg128 r;
    for (int i = 0; i < 2; ++i) {
        const std::uint64_t p = static_cast<std::uint64_t>(s.w[i * 2]) * t.w[i * 2];
        r.d[i] = p;
        set_hilo(c, i, p);
    }
    d = r;
}

inline void pmaddw(Cpu &c, Reg128 &d, const Reg128 &s, const Reg128 &t, bool subtract) {
    Reg128 r;
    for (int i = 0; i < 2; ++i) {
        const std::int64_t p = static_cast<std::int64_t>(s.sw[i * 2]) * t.sw[i * 2];
        const std::uint64_t acc = hilo(c, i) + static_cast<std::uint64_t>(subtract ? -p : p);
        r.d[i] = acc;
        set_hilo(c, i, acc);
    }
    d = r;
}

inline void pmadduw(Cpu &c, Reg128 &d, const Reg128 &s, const Reg128 &t) {
    Reg128 r;
    for (int i = 0; i < 2; ++i) {
        const std::uint64_t acc = hilo(c, i) + static_cast<std::uint64_t>(s.w[i * 2]) * t.w[i * 2];
        r.d[i] = acc;
        set_hilo(c, i, acc);
    }
    d = r;
}

inline void pdivw(Cpu &c, const Reg128 &s, const Reg128 &t) {
    for (int i = 0; i < 2; ++i) div(c, i, s.w[i * 2], t.w[i * 2]);
}

inline void pdivuw(Cpu &c, const Reg128 &s, const Reg128 &t) {
    for (int i = 0; i < 2; ++i) divu(c, i, s.w[i * 2], t.w[i * 2]);
}

inline void pdivbw(Cpu &c, const Reg128 &s, const Reg128 &t) {
    const std::int32_t m = t.sh[0];
    for (int i = 0; i < 4; ++i) {
        const std::int32_t n = s.sw[i];
        if (m == 0) {
            c.lo.sw[i] = n < 0 ? 1 : -1;
            c.hi.sw[i] = n;
        } else if (n == INT32_MIN && m == -1) {
            c.lo.sw[i] = INT32_MIN;
            c.hi.sw[i] = 0;
        } else {
            c.lo.sw[i] = n / m;
            c.hi.sw[i] = static_cast<std::int16_t>(n % m);
        }
    }
}

inline void pmulth(Cpu &c, Reg128 &d, const Reg128 &s, const Reg128 &t, int mode) {
    std::int32_t p[8];
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::int32_t>(s.sh[i]) * t.sh[i];
    constexpr int kLo[4] = {0, 1, 4, 5}, kHi[4] = {2, 3, 6, 7};
    for (int k = 0; k < 4; ++k) {
        if (mode == 0) {
            c.lo.sw[k] = p[kLo[k]];
            c.hi.sw[k] = p[kHi[k]];
        } else if (mode == 1) {
            c.lo.sw[k] += p[kLo[k]];
            c.hi.sw[k] += p[kHi[k]];
        } else {
            c.lo.sw[k] -= p[kLo[k]];
            c.hi.sw[k] -= p[kHi[k]];
        }
    }
    Reg128 r;
    r.w[0] = c.lo.w[0];
    r.w[1] = c.hi.w[0];
    r.w[2] = c.lo.w[2];
    r.w[3] = c.hi.w[2];
    d = r;
}

inline void phmadh(Cpu &c, Reg128 &d, const Reg128 &s, const Reg128 &t, bool subtract) {
    std::int32_t p[8];
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::int32_t>(s.sh[i]) * t.sh[i];
    const auto pair = [&](int k) { return subtract ? p[k + 1] - p[k] : p[k + 1] + p[k]; };
    c.lo.sw[0] = pair(0);
    c.hi.sw[0] = pair(2);
    c.lo.sw[2] = pair(4);
    c.hi.sw[2] = pair(6);
    Reg128 r;
    r.w[0] = c.lo.w[0];
    r.w[1] = c.hi.w[0];
    r.w[2] = c.lo.w[2];
    r.w[3] = c.hi.w[2];
    d = r;
}

inline std::int32_t sat32(std::int64_t v) {
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : static_cast<std::int32_t>(v);
}

inline std::int16_t sat16(std::int32_t v) {
    return v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : static_cast<std::int16_t>(v);
}

inline void pmfhl(const Cpu &c, Reg128 &d, unsigned mode) {
    Reg128 r = d;
    const Reg128 &lo = c.lo, &hi = c.hi;
    switch (mode) {
    case 0:
        r.w[0] = lo.w[0]; r.w[1] = hi.w[0]; r.w[2] = lo.w[2]; r.w[3] = hi.w[2];
        break;
    case 1:
        r.w[0] = lo.w[1]; r.w[1] = hi.w[1]; r.w[2] = lo.w[3]; r.w[3] = hi.w[3];
        break;
    case 2:
        for (int i = 0; i < 2; ++i)
            r.sd[i] = sat32(static_cast<std::int64_t>((static_cast<std::uint64_t>(hi.w[i * 2]) << 32) | lo.w[i * 2]));
        break;
    case 3:
        r.h[0] = lo.h[0]; r.h[1] = lo.h[2]; r.h[2] = hi.h[0]; r.h[3] = hi.h[2];
        r.h[4] = lo.h[4]; r.h[5] = lo.h[6]; r.h[6] = hi.h[4]; r.h[7] = hi.h[6];
        break;
    default:
        r.sh[0] = sat16(lo.sw[0]); r.sh[1] = sat16(lo.sw[1]); r.sh[2] = sat16(hi.sw[0]); r.sh[3] = sat16(hi.sw[1]);
        r.sh[4] = sat16(lo.sw[2]); r.sh[5] = sat16(lo.sw[3]); r.sh[6] = sat16(hi.sw[2]); r.sh[7] = sat16(hi.sw[3]);
        break;
    }
    d = r;
}

inline void pmthl(Cpu &c, const Reg128 &s) {
    c.lo.w[0] = s.w[0];
    c.hi.w[0] = s.w[1];
    c.lo.w[2] = s.w[2];
    c.hi.w[2] = s.w[3];
}

}
