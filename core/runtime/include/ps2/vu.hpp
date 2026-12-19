#pragma once

#include "cpu.hpp"
#include "fpu.hpp"

#include <cstdint>

#ifdef PS2_FAST_FLOAT
#include <arm_neon.h>
#endif

namespace ps2::vu {

inline bool lane(unsigned dest, int i) { return dest & (8u >> i); }

template <typename F>
PS2_HOT void apply(Vu0Regs &v, unsigned dest, unsigned fd, F f) {
    Reg128 r = v.vf[fd];
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    if (fd) v.vf[fd] = r;
}

inline void macro_flags(Vu0Regs &v, const Reg128 &r, unsigned dest) {
    std::uint32_t mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!lane(dest, i)) continue;
        const std::uint32_t bit = 3u - static_cast<std::uint32_t>(i);
        const std::uint32_t x = r.w[i];
        if (!(x & 0x7F800000u)) mac |= 1u << bit;
        if (x & 0x80000000u) mac |= 1u << (bit + 4);
        if ((x & 0x7FFFFFFFu) == 0x7FFFFFFFu) mac |= 1u << (bit + 12);
    }
    v.mac = mac;
    std::uint32_t status = v.status & 0xFF0u;
    if (mac & 0x000Fu) status |= 0x1u;
    if (mac & 0x00F0u) status |= 0x2u;
    if (mac & 0xF000u) status |= 0x8u;
    status |= (status & 0xFu) << 6;
    v.status = (status & ~0x30u) | (v.status & 0x30u);
}

#ifdef PS2_FAST_FLOAT
PS2_HOT float32x4_t vec(const Reg128 &r) { return (float32x4_t)r.f4; }
PS2_HOT uint32x4_t lanes(unsigned dest) {
    return uint32x4_t{(dest & 8u) ? ~0u : 0u, (dest & 4u) ? ~0u : 0u, (dest & 2u) ? ~0u : 0u, (dest & 1u) ? ~0u : 0u};
}
PS2_HOT float32x4_t merge(const Reg128 &old, float32x4_t now, unsigned dest) { return dest == 15u ? now : vbslq_f32(lanes(dest), now, vec(old)); }
PS2_HOT void put(Vu0Regs &v, Reg128 &r, float32x4_t now, unsigned dest, bool keep) {
    v.flag_value.f4 = (f32x4)now;
    v.flag_dest = dest;
    if (keep) r.f4 = (f32x4)merge(r, now, dest);
}
PS2_HOT float32x4_t splat(std::uint32_t t) { return vdupq_n_f32(std::bit_cast<float>(t)); }
template <int N>
struct Lane {
    const Reg128 &r;
    float32x2_t half() const { return N < 2 ? vget_low_f32(vec(r)) : vget_high_f32(vec(r)); }
};
#define PS2_VU0_LANE(reg, n) vu::Lane<n>{c.vu0.vf[reg]}
template <int N> PS2_HOT float32x4_t splat(Lane<N> t) { return vdupq_lane_f32(t.half(), N & 1); }
PS2_HOT float32x4_t mulx(float32x4_t s, std::uint32_t t) { return vmulq_f32(s, splat(t)); }
PS2_HOT float32x4_t mlax(float32x4_t a, float32x4_t s, std::uint32_t t) { return vmlaq_f32(a, s, splat(t)); }
PS2_HOT float32x4_t mlsx(float32x4_t a, float32x4_t s, std::uint32_t t) { return vmlsq_f32(a, s, splat(t)); }
template <int N> PS2_HOT float32x4_t mulx(float32x4_t s, Lane<N> t) { return vmulq_lane_f32(s, t.half(), N & 1); }
template <int N> PS2_HOT float32x4_t mlax(float32x4_t a, float32x4_t s, Lane<N> t) { return vmlaq_lane_f32(a, s, t.half(), N & 1); }
template <int N> PS2_HOT float32x4_t mlsx(float32x4_t a, float32x4_t s, Lane<N> t) { return vmlsq_lane_f32(a, s, t.half(), N & 1); }
PS2_HOT void update_flags(Vu0Regs &v) {
    if (v.flag_dest) macro_flags(v, v.flag_value, v.flag_dest);
    v.flag_dest = 0;
}

#define PS2_VU0_OP(name, value_vec, value_bc) \
    PS2_HOT void name(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { \
        const float32x4_t s = vec(v.vf[fs]), t = vec(v.vf[ft]); \
        put(v, v.vf[fd], value_vec, dest, fd != 0); \
    } \
    template <typename W> PS2_HOT void name##bc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, W t) { \
        const float32x4_t s = vec(v.vf[fs]); \
        put(v, v.vf[fd], value_bc, dest, fd != 0); \
    } \
    PS2_HOT void name##a(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { \
        const float32x4_t s = vec(v.vf[fs]), t = vec(v.vf[ft]); \
        put(v, v.acc, value_vec, dest, true); \
    } \
    template <typename W> PS2_HOT void name##abc(Vu0Regs &v, unsigned dest, unsigned fs, W t) { \
        const float32x4_t s = vec(v.vf[fs]); \
        put(v, v.acc, value_bc, dest, true); \
    }
PS2_VU0_OP(add, vaddq_f32(s, t), vaddq_f32(s, splat(t)))
PS2_VU0_OP(sub, vsubq_f32(s, t), vsubq_f32(s, splat(t)))
PS2_VU0_OP(mul, vmulq_f32(s, t), mulx(s, t))
PS2_VU0_OP(madd, vmlaq_f32(vec(v.acc), s, t), mlax(vec(v.acc), s, t))
PS2_VU0_OP(msub, vmlsq_f32(vec(v.acc), s, t), mlsx(vec(v.acc), s, t))
#undef PS2_VU0_OP

PS2_HOT float32x4_t real(float32x4_t v) {
    const int32x4_t s = vminq_s32(vreinterpretq_s32_f32(v), vdupq_n_s32(0x7F7FFFFF));
    return vreinterpretq_f32_u32(vminq_u32(vreinterpretq_u32_s32(s), vdupq_n_u32(0xFF7FFFFFu)));
}
#define PS2_VU0_PICK(name, op) \
    PS2_HOT void name(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { \
        if (fd) v.vf[fd].f4 = (f32x4)merge(v.vf[fd], op(real(vec(v.vf[fs])), real(vec(v.vf[ft]))), dest); \
    } \
    template <typename W> PS2_HOT void name##bc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, W w) { \
        if (fd) v.vf[fd].f4 = (f32x4)merge(v.vf[fd], op(real(vec(v.vf[fs])), real(splat(w))), dest); \
    }
PS2_VU0_PICK(max, vmaxq_f32)
PS2_VU0_PICK(mini, vminq_f32)
#undef PS2_VU0_PICK

PS2_HOT float32x4_t yzx(float32x4_t a) { return (float32x4_t)__builtin_shufflevector((u32x4)a, (u32x4)a, 1, 2, 0, 3); }
PS2_HOT float32x4_t zxy(float32x4_t a) { return (float32x4_t)__builtin_shufflevector((u32x4)a, (u32x4)a, 2, 0, 1, 3); }
PS2_HOT void opmula(Vu0Regs &v, unsigned fs, unsigned ft) { put(v, v.acc, vmulq_f32(yzx(vec(v.vf[fs])), zxy(vec(v.vf[ft]))), 14u, true); }
PS2_HOT void opmsub(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    put(v, v.vf[fd], vmlsq_f32(vec(v.acc), yzx(vec(v.vf[fs])), zxy(vec(v.vf[ft]))), 14u, fd != 0);
}

#else
#define PS2_VU0_LANE(reg, n) c.vu0.vf[reg].w[n]
template <typename F>
inline void arith(Vu0Regs &v, unsigned dest, unsigned fd, F f) {
    Reg128 r = v.vf[fd];
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    macro_flags(v, r, dest);
    if (fd) v.vf[fd] = r;
}

template <typename F>
inline void arith_acc(Vu0Regs &v, unsigned dest, F f) {
    Reg128 r = v.acc;
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    macro_flags(v, r, dest);
    v.acc = r;
}

inline void add(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void addbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.vf[fs].w[i], t); });
}
inline void sub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void subbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.vf[fs].w[i], t); });
}
inline void mul(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::mul(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void mulbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::mul(v.vf[fs].w[i], t); });
}
inline void madd(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void maddbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}
inline void msub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void msubbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}
inline void max(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::max(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void maxbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::max(v.vf[fs].w[i], t); });
}
inline void mini(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::min(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void minibc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::min(v.vf[fs].w[i], t); });
}

inline void adda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void addabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.vf[fs].w[i], t); });
}
inline void suba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void subabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.vf[fs].w[i], t); });
}
inline void mula(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::mul(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void mulabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::mul(v.vf[fs].w[i], t); });
}
inline void madda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void maddabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}
inline void msuba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void msubabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}

inline void opmula(Vu0Regs &v, unsigned fs, unsigned ft) {
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    v.acc.w[0] = fp::mul(s.w[1], t.w[2]);
    v.acc.w[1] = fp::mul(s.w[2], t.w[0]);
    v.acc.w[2] = fp::mul(s.w[0], t.w[1]);
    macro_flags(v, v.acc, 14u);
}

inline void opmsub(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    Reg128 r = v.vf[fd];
    r.w[0] = fp::sub(v.acc.w[0], fp::mul(s.w[1], t.w[2]));
    r.w[1] = fp::sub(v.acc.w[1], fp::mul(s.w[2], t.w[0]));
    r.w[2] = fp::sub(v.acc.w[2], fp::mul(s.w[0], t.w[1]));
    macro_flags(v, r, 14u);
    if (fd) v.vf[fd] = r;
}

#endif

PS2_HOT void abs(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i] & fp::kAbs; });
}
PS2_HOT void move(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i]; });
}
PS2_HOT void mr32(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    const Reg128 s = v.vf[fs];
    apply(v, dest, ft, [&](int i) { return s.w[(i + 1) & 3]; });
}
#ifdef PS2_FAST_FLOAT
PS2_HOT int32x4_t to_int(float32x4_t x, int fraction) {
    switch (fraction) {
    case 0: return vcvtq_s32_f32(x);
    case 4: return vcvtq_n_s32_f32(x, 4);
    case 12: return vcvtq_n_s32_f32(x, 12);
    default: return vcvtq_n_s32_f32(x, 15);
    }
}
PS2_HOT float32x4_t to_float(int32x4_t x, int fraction) {
    switch (fraction) {
    case 0: return vcvtq_f32_s32(x);
    case 4: return vcvtq_n_f32_s32(x, 4);
    case 12: return vcvtq_n_f32_s32(x, 12);
    default: return vcvtq_n_f32_s32(x, 15);
    }
}
PS2_HOT void ftoi(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    if (ft) v.vf[ft].f4 = (f32x4)merge(v.vf[ft], vreinterpretq_f32_s32(to_int(vec(v.vf[fs]), fraction)), dest);
}
PS2_HOT void itof(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    if (ft) v.vf[ft].f4 = (f32x4)merge(v.vf[ft], to_float(vreinterpretq_s32_f32(vec(v.vf[fs])), fraction), dest);
}
#else
inline void ftoi(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::to_fixed(v.vf[fs].w[i], fraction); });
}
inline void itof(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::from_fixed(v.vf[fs].sw[i], fraction); });
}
#endif

inline void clip(Vu0Regs &v, unsigned fs, unsigned ft) {
    const std::int32_t w = fp::key(v.vf[ft].w[3] & fp::kAbs);
    std::uint32_t flags = 0;
    for (int i = 0; i < 3; ++i) {
        const std::int32_t x = fp::key(v.vf[fs].w[i]);
        if (x > w) flags |= 1u << (i * 2);
        if (x < -w) flags |= 2u << (i * 2);
    }
    v.clip = ((v.clip << 6) | flags) & 0xFFFFFFu;
}

PS2_HOT void div(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::div(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}
PS2_HOT void sqrt(Vu0Regs &v, std::uint32_t t) { v.q = fp::sqrt(t); }
PS2_HOT void rsqrt(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::rsqrt(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}

PS2_HOT void mfir(Vu0Regs &v, unsigned dest, unsigned ft, unsigned is) {
    const std::uint32_t value = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(v.vi[is])));
    apply(v, dest, ft, [&](int) { return value; });
}

PS2_HOT void set_vi(Vu0Regs &v, unsigned index, std::uint32_t value) {
    if (index) v.vi[index] = static_cast<std::uint16_t>(value);
}

inline std::uint32_t rand_next(std::uint32_t r) {
    const std::uint32_t bit = ((r >> 4) ^ (r >> 22)) & 1u;
    return ((r << 1) | bit) & 0x7FFFFFu;
}

}
