#pragma once

#include "tables.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2::ipu::blocks {

using namespace tables;

struct Bits {
    const std::uint8_t *at = nullptr;
    std::uint32_t bit = 0;
    std::uint32_t window() const {
        std::uint32_t v;
        std::memcpy(&v, at + (bit >> 3), 4);
        return __builtin_bswap32(v) << (bit & 7u);
    }
    std::uint32_t peek(unsigned n) const { return window() >> (32 - n); }
    std::uint32_t get(unsigned n) {
        const std::uint32_t v = peek(n);
        bit += n;
        return v;
    }
};

struct Code {
    std::uint8_t length = 0;
    std::uint8_t run = 0;
    std::int16_t level = 0;
};
constexpr std::uint8_t kEnd = 254;

struct Coefficients {
    Code first[512], rest[1024];
    Code look(std::uint32_t window) const {
        const Code c = first[window >> 23];
        if (c.length) [[likely]] return c;
        return window < 0x04000000u ? rest[window >> 16] : Code{};
    }
};

template <std::size_t N>
constexpr Coefficients coefficients(const Dct (&table)[N], std::uint32_t end_code, unsigned end_length) {
    Coefficients c{};
    const auto put = [&](std::uint32_t code, unsigned length, std::uint8_t run, std::int16_t level) {
        const Code e{static_cast<std::uint8_t>(length), run, level};
        if (length <= 9)
            for (std::uint32_t k = 0; k < (1u << (9 - length)); ++k) c.first[(code << (9 - length)) | k] = e;
        else
            for (std::uint32_t k = 0; k < (1u << (16 - length)); ++k) c.rest[(code << (16 - length)) | k] = e;
    };
    for (const Dct &e : table) put(e.code, e.length, e.run, e.level);
    put(end_code, end_length, kEnd, 0);
    return c;
}
inline constexpr Coefficients kTableZero = coefficients(kDctTable0, 2, 2), kTableOne = coefficients(kDctTable1, 6, 4);

template <unsigned Bits>
struct Short {
    Code entry[1u << Bits];
};
template <unsigned Bits, std::size_t N>
constexpr Short<Bits> shorts(const Vlc (&table)[N]) {
    Short<Bits> s{};
    for (const Vlc &e : table)
        for (std::uint32_t k = 0; k < (1u << (Bits - e.length)); ++k)
            s.entry[(static_cast<std::uint32_t>(e.code) << (Bits - e.length)) | k] = {e.length, 0, static_cast<std::int16_t>(e.value & 0xFFFFu)};
    return s;
}

struct Quantiser {
    std::uint8_t place[64], weight[64];
    void set(const std::uint8_t *scan, const std::uint8_t *matrix) {
        for (int k = 0; k < 64; ++k) {
            place[k] = static_cast<std::uint8_t>((scan[k] >> 3) | ((scan[k] & 7) << 3));
            weight[k] = matrix[scan[k]];
        }
    }
};

struct Block {
    alignas(16) std::int16_t f[64];
    std::uint32_t places = 0;
};

struct Direct {
    Block &b;
    std::uint32_t places = 0;
    void put(std::uint32_t place, std::int32_t value) {
        b.f[place] = static_cast<std::int16_t>(value);
        places |= place;
    }
    void end(bool even) {
        if (even) b.f[63] ^= 1, places |= 63;
        b.places = places;
    }
};
struct Listed {
    std::uint32_t *const head, *to = head + 1;
    void put(std::uint32_t place, std::int32_t value) { *to++ = place | static_cast<std::uint32_t>(value) << 16; }
    void end(bool even) { *head = static_cast<std::uint32_t>(to - head - 1) | (even ? 256u : 0u); }
};
inline const std::uint32_t *unpack(const std::uint32_t *from, Block &b) {
    const std::uint32_t head = *from++;
    Direct to{b};
    for (std::uint32_t n = head & 255u; n; --n, ++from) to.put(*from & 0xFFFFu, static_cast<std::int32_t>(*from) >> 16);
    to.end(head & 256u);
    return from;
}

template <bool Intra, typename Sink>
inline bool read_block(Bits &in, Sink &to, const Coefficients &table, const Quantiser &q, int scale, int index, std::uint32_t odd) {
    Bits s = in;
    for (;;) {
        const std::uint32_t w = s.window();
        const Code c = table.look(w);
        std::uint32_t level;
        std::int32_t sign;
        if (c.run < 64) [[likely]] {
            if (!c.length) return false;
            index += c.run;
            level = static_cast<std::uint32_t>(c.level);
            sign = static_cast<std::int32_t>(w << c.length) >> 31;
            s.bit += c.length + 1u;
        } else if (c.run == kEnd) {
            s.bit += c.length;
            break;
        } else {
            index += (w >> 20) & 63u;
            const std::int32_t v = static_cast<std::int32_t>(w << 12) >> 20;
            sign = v >> 31;
            level = static_cast<std::uint32_t>((v ^ sign) - sign);
            s.bit += 24;
            if (!level) {
                if (++index > 64) return false;
                continue;
            }
        }
        if (index >= 64) return false;
        const std::uint32_t by = q.weight[index] * static_cast<std::uint32_t>(scale);
        std::uint32_t x = Intra ? (level * by) >> 4 : ((2 * level + 1) * by) >> 5;
        x = std::min(x, 2047u - static_cast<std::uint32_t>(sign));
        odd ^= x;
        to.put(q.place[index], (static_cast<std::int32_t>(x) ^ sign) - sign);
        ++index;
    }
    to.end(!(odd & 1u));
    in = s;
    return true;
}

constexpr int kW1 = 22725, kW2 = 21407, kW3 = 19266, kW4 = 16383, kW5 = 12873, kW6 = 8867, kW7 = 4520;

#ifdef __ARM_NEON

struct Pass {
    int16x8_t r[8];
};

template <bool Half, bool Last>
inline __attribute__((always_inline)) void transform(int16x8_t *r) {
    const int16x4_t wa = vcreate_s16(static_cast<std::uint64_t>(kW1) | static_cast<std::uint64_t>(kW2) << 16 | static_cast<std::uint64_t>(kW3) << 32 | static_cast<std::uint64_t>(kW4) << 48);
    const int16x4_t wb = vcreate_s16(static_cast<std::uint64_t>(kW5) | static_cast<std::uint64_t>(kW6) << 16 | static_cast<std::uint64_t>(kW7) << 32);
    int16x4_t out[8][2];
    for (int h = 0; h < 2; ++h) {
        const auto half = [h](int16x8_t v) { return h ? vget_high_s16(v) : vget_low_s16(v); };
        const int16x4_t r0 = half(r[0]), r1 = half(r[1]), r2 = half(r[2]), r3 = half(r[3]);
        int32x4_t t0 = vmull_lane_s16(r0, wa, 3);
        t0 = vaddq_s32(t0, vdupq_n_s32(Last ? 1 << 19 : 1 << 10));
        int32x4_t q = vmull_lane_s16(r2, wa, 1), n = vmull_lane_s16(r2, wb, 1);
        int32x4_t b0 = vmull_lane_s16(r1, wa, 0), b1 = vmull_lane_s16(r1, wa, 2), b2 = vmull_lane_s16(r1, wb, 0), b3 = vmull_lane_s16(r1, wb, 2);
        b0 = vmlal_lane_s16(b0, r3, wa, 2), b1 = vmlsl_lane_s16(b1, r3, wb, 2), b2 = vmlsl_lane_s16(b2, r3, wa, 0), b3 = vmlsl_lane_s16(b3, r3, wb, 0);
        int32x4_t p = t0, m = t0;
        if (!Half) {
            const int16x4_t r4 = half(r[4]), r5 = half(r[5]), r6 = half(r[6]), r7 = half(r[7]);
            p = vmlal_lane_s16(p, r4, wa, 3), m = vmlsl_lane_s16(m, r4, wa, 3);
            q = vmlal_lane_s16(q, r6, wb, 1), n = vmlsl_lane_s16(n, r6, wa, 1);
            b0 = vmlal_lane_s16(b0, r5, wb, 0), b1 = vmlsl_lane_s16(b1, r5, wa, 0), b2 = vmlal_lane_s16(b2, r5, wb, 2), b3 = vmlal_lane_s16(b3, r5, wa, 2);
            b0 = vmlal_lane_s16(b0, r7, wb, 2), b1 = vmlsl_lane_s16(b1, r7, wb, 0), b2 = vmlal_lane_s16(b2, r7, wa, 2), b3 = vmlsl_lane_s16(b3, r7, wa, 0);
        }
        const int32x4_t a0 = vaddq_s32(p, q), a3 = vsubq_s32(p, q), a1 = vaddq_s32(m, n), a2 = vsubq_s32(m, n);
        const auto down = [](int32x4_t v) { return Last ? vshrn_n_s32(v, 16) : vshrn_n_s32(v, 11); };
        out[0][h] = down(vaddq_s32(a0, b0)), out[7][h] = down(vsubq_s32(a0, b0));
        out[1][h] = down(vaddq_s32(a1, b1)), out[6][h] = down(vsubq_s32(a1, b1));
        out[2][h] = down(vaddq_s32(a2, b2)), out[5][h] = down(vsubq_s32(a2, b2));
        out[3][h] = down(vaddq_s32(a3, b3)), out[4][h] = down(vsubq_s32(a3, b3));
    }
    for (int k = 0; k < 8; ++k) r[k] = vcombine_s16(out[k][0], out[k][1]);
}

inline void turn_over(int16x8_t *r) {
    const int16x8x2_t a = vtrnq_s16(r[0], r[1]), b = vtrnq_s16(r[2], r[3]), c = vtrnq_s16(r[4], r[5]), d = vtrnq_s16(r[6], r[7]);
    const auto wide = [](int16x8_t x, int16x8_t y) { return vtrnq_s32(vreinterpretq_s32_s16(x), vreinterpretq_s32_s16(y)); };
    const int32x4x2_t e = wide(a.val[0], b.val[0]), f = wide(a.val[1], b.val[1]), g = wide(c.val[0], d.val[0]), h = wide(c.val[1], d.val[1]);
    const auto low = [](int32x4_t x, int32x4_t y) { return vreinterpretq_s16_s32(vcombine_s32(vget_low_s32(x), vget_low_s32(y))); };
    const auto high = [](int32x4_t x, int32x4_t y) { return vreinterpretq_s16_s32(vcombine_s32(vget_high_s32(x), vget_high_s32(y))); };
    r[0] = low(e.val[0], g.val[0]), r[4] = high(e.val[0], g.val[0]);
    r[1] = low(f.val[0], h.val[0]), r[5] = high(f.val[0], h.val[0]);
    r[2] = low(e.val[1], g.val[1]), r[6] = high(e.val[1], g.val[1]);
    r[3] = low(f.val[1], h.val[1]), r[7] = high(f.val[1], h.val[1]);
}

inline void inverse(Block &b, int16x8_t *r) {
    for (int k = 0; k < 8; ++k) r[k] = vld1q_s16(b.f + k * 8);
    const int16x8_t zero = vdupq_n_s16(0);
    for (int k = 0; k < 8; ++k) vst1q_s16(b.f + k * 8, zero);
    if (b.places & 32) transform<false, false>(r); else transform<true, false>(r);
    turn_over(r);
    if (b.places & 4) transform<false, true>(r); else transform<true, true>(r);
}

#else

inline void inverse_plain(Block &b, std::int32_t *out) {
    std::int16_t t[64];
    const auto pass = [](const std::int16_t *in, int step, std::int32_t *a, int round) {
        const int r0 = in[0], r1 = in[step], r2 = in[2 * step], r3 = in[3 * step], r4 = in[4 * step], r5 = in[5 * step], r6 = in[6 * step], r7 = in[7 * step];
        const int p = kW4 * r0 + round + kW4 * r4, m = kW4 * r0 + round - kW4 * r4, q = kW2 * r2 + kW6 * r6, n = kW6 * r2 - kW2 * r6;
        const int b0 = kW1 * r1 + kW3 * r3 + kW5 * r5 + kW7 * r7, b1 = kW3 * r1 - kW7 * r3 - kW1 * r5 - kW5 * r7;
        const int b2 = kW5 * r1 - kW1 * r3 + kW7 * r5 + kW3 * r7, b3 = kW7 * r1 - kW5 * r3 + kW3 * r5 - kW1 * r7;
        a[0] = p + q + b0, a[7] = p + q - b0, a[1] = m + n + b1, a[6] = m + n - b1, a[2] = m - n + b2, a[5] = m - n - b2, a[3] = p - q + b3, a[4] = p - q - b3;
    };
    std::int32_t a[8];
    for (int v = 0; v < 8; ++v) {
        pass(b.f + v, 8, a, 1 << 10);
        for (int x = 0; x < 8; ++x) t[v * 8 + x] = static_cast<std::int16_t>(a[x] >> 11);
    }
    for (int x = 0; x < 8; ++x) {
        pass(t + x, 8, a, 1 << 19);
        for (int y = 0; y < 8; ++y) out[y * 8 + x] = static_cast<std::int16_t>(a[y] >> 16);
    }
    std::memset(b.f, 0, sizeof b.f);
}

#endif

inline std::uint8_t pixel(int v) { return static_cast<std::uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

template <bool Add>
inline void show(Block &b, std::uint8_t *to, std::size_t stride) {
#ifdef __ARM_NEON
    int16x8_t r[8];
    inverse(b, r);
    for (int y = 0; y < 8; ++y, to += stride) {
        if (Add) vst1_u8(to, vqmovun_s16(vreinterpretq_s16_u16(vaddw_u8(vreinterpretq_u16_s16(vshrq_n_s16(r[y], 4)), vld1_u8(to)))));
        else vst1_u8(to, vqshrun_n_s16(r[y], 4));
    }
#else
    std::int32_t r[64];
    inverse_plain(b, r);
    for (int y = 0; y < 8; ++y, to += stride)
        for (int x = 0; x < 8; ++x) to[x] = pixel((r[y * 8 + x] >> 4) + (Add ? to[x] : 0));
#endif
}

inline void raw(Block &b, std::int16_t *to) {
#ifdef __ARM_NEON
    int16x8_t r[8];
    inverse(b, r);
    for (int y = 0; y < 8; ++y) vst1q_s16(to + y * 8, vminq_s16(vmaxq_s16(vshrq_n_s16(r[y], 4), vdupq_n_s16(-256)), vdupq_n_s16(255)));
#else
    std::int32_t r[64];
    inverse_plain(b, r);
    for (int k = 0; k < 64; ++k) to[k] = static_cast<std::int16_t>(std::clamp(r[k] >> 4, -256, 255));
#endif
}

template <int W>
inline void move(std::uint8_t *to, const std::uint8_t *from, bool half_x, bool half_y, bool avg) {
    constexpr int line = 2 * W;
#ifdef __ARM_NEON
    const auto load = [](const std::uint8_t *p) { return W == 16 ? vld1q_u8(p) : vcombine_u8(vld1_u8(p), vld1_u8(p + line)); };
    const auto finish = [&](uint8x16_t v) {
        if (avg) v = vrhaddq_u8(v, vld1q_u8(to));
        vst1q_u8(to, v);
        to += 16;
    };
    const int rounds = W == 16 ? 16 : 4;
    const int step = W == 16 ? line : 2 * line;
    if (half_x && half_y) {
        for (int k = 0; k < rounds; ++k, from += step) {
            const uint8x16_t a = load(from), b = load(from + 1), c = load(from + line), d = load(from + line + 1);
            const uint16x8_t low = vaddq_u16(vaddl_u8(vget_low_u8(a), vget_low_u8(b)), vaddl_u8(vget_low_u8(c), vget_low_u8(d)));
            const uint16x8_t high = vaddq_u16(vaddl_u8(vget_high_u8(a), vget_high_u8(b)), vaddl_u8(vget_high_u8(c), vget_high_u8(d)));
            finish(vcombine_u8(vrshrn_n_u16(low, 2), vrshrn_n_u16(high, 2)));
        }
    } else if (half_x || half_y) {
        const int other = half_x ? 1 : line;
        for (int k = 0; k < rounds; ++k, from += step) finish(vrhaddq_u8(load(from), load(from + other)));
    } else {
        for (int k = 0; k < rounds; ++k, from += step) finish(load(from));
    }
#else
    for (int y = 0; y < W; ++y, from += line, to += W)
        for (int x = 0; x < W; ++x) {
            int v = from[x];
            if (half_x && half_y) v = (from[x] + from[x + 1] + from[x + line] + from[x + line + 1] + 2) >> 2;
            else if (half_x) v = (from[x] + from[x + 1] + 1) >> 1;
            else if (half_y) v = (from[x] + from[x + line] + 1) >> 1;
            to[x] = static_cast<std::uint8_t>(avg ? (v + to[x] + 1) >> 1 : v);
        }
#endif
}

inline void colour32(const std::uint8_t *in, std::uint8_t *out, std::size_t stride, unsigned low, unsigned mid) {
#ifdef __ARM_NEON
    const uint8x8_t sixteen = vdup_n_u8(16), by = vdup_n_u8(149);
    for (int y = 0; y < 16; y += 2) {
        const int16x8_t cb = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(in + 256 + y * 4), vdup_n_u8(128))), cr = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(in + 320 + y * 4), vdup_n_u8(128)));
        const int16x8_t round = vdupq_n_s16(32);
        const int16x8x2_t r = [&] { const int16x8_t v = vmlaq_n_s16(round, cr, 102); return vzipq_s16(v, v); }();
        const int16x8x2_t g = [&] { const int16x8_t v = vmlsq_n_s16(vmlsq_n_s16(round, cb, 25), cr, 52); return vzipq_s16(v, v); }();
        const int16x8x2_t b = [&] { const int16x8_t v = vmlaq_n_s16(round, cb, 129); return vzipq_s16(v, v); }();
        for (int k = 0; k < 2; ++k, out += stride) {
            const uint8x16_t l = vld1q_u8(in + (y + k) * 16);
            const int16x8_t l0 = vreinterpretq_s16_u16(vshrq_n_u16(vmull_u8(vqsub_u8(vget_low_u8(l), sixteen), by), 1));
            const int16x8_t l1 = vreinterpretq_s16_u16(vshrq_n_u16(vmull_u8(vqsub_u8(vget_high_u8(l), sixteen), by), 1));
            uint8x16x4_t p;
            p.val[0] = vcombine_u8(vqshrun_n_s16(vaddq_s16(l0, r.val[0]), 6), vqshrun_n_s16(vaddq_s16(l1, r.val[1]), 6));
            p.val[1] = vcombine_u8(vqshrun_n_s16(vaddq_s16(l0, g.val[0]), 6), vqshrun_n_s16(vaddq_s16(l1, g.val[1]), 6));
            p.val[2] = vcombine_u8(vqshrun_n_s16(vqaddq_s16(l0, b.val[0]), 6), vqshrun_n_s16(vqaddq_s16(l1, b.val[1]), 6));
            p.val[3] = vdupq_n_u8(0x80);
            if (low | mid) {
                const uint8x16_t top = vmaxq_u8(vmaxq_u8(p.val[0], p.val[1]), p.val[2]);
                const auto below = [&](unsigned limit) { return limit > 255 ? vdupq_n_u8(255) : vcltq_u8(top, vdupq_n_u8(static_cast<std::uint8_t>(limit))); };
                p.val[3] = vbslq_u8(below(mid), vdupq_n_u8(0x40), p.val[3]);
                p.val[3] = vbicq_u8(p.val[3], below(low));
            }
            vst4q_u8(out, p);
        }
    }
#else
    for (int y = 0; y < 16; ++y, out += stride - 64)
        for (int x = 0; x < 16; ++x, out += 4) {
            const int lum = 149 * std::max(0, in[y * 16 + x] - 16), cb = in[256 + (y / 2) * 8 + x / 2] - 128, cr = in[320 + (y / 2) * 8 + x / 2] - 128;
            const int r = pixel((lum + 204 * cr + 64) >> 7), g = pixel((lum - 50 * cb - 104 * cr + 64) >> 7), b = pixel((lum + 258 * cb + 64) >> 7);
            const unsigned top = static_cast<unsigned>(std::max({r, g, b}));
            out[0] = static_cast<std::uint8_t>(r), out[1] = static_cast<std::uint8_t>(g), out[2] = static_cast<std::uint8_t>(b);
            out[3] = top < low ? 0 : top < mid ? 0x40 : 0x80;
        }
#endif
}

inline void colour16(const std::uint8_t *in, std::uint8_t *out, unsigned low, unsigned mid) {
    alignas(16) std::uint8_t wide[1024];
    colour32(in, wide, 64, low, mid);
#ifdef __ARM_NEON
    for (int k = 0; k < 256; k += 16) {
        const uint8x16x4_t p = vld4q_u8(wide + k * 4);
        const auto pack = [](uint8x8_t r, uint8x8_t g, uint8x8_t b, uint8x8_t a) {
            uint16x8_t v = vshll_n_u8(vand_u8(a, vdup_n_u8(0x80)), 7);
            v = vshlq_n_u16(v, 1);
            v = vorrq_u16(v, vshlq_n_u16(vmovl_u8(vshr_n_u8(b, 3)), 10));
            v = vorrq_u16(v, vshlq_n_u16(vmovl_u8(vshr_n_u8(g, 3)), 5));
            return vorrq_u16(v, vmovl_u8(vshr_n_u8(r, 3)));
        };
        vst1q_u16(reinterpret_cast<std::uint16_t *>(out + k * 2), pack(vget_low_u8(p.val[0]), vget_low_u8(p.val[1]), vget_low_u8(p.val[2]), vget_low_u8(p.val[3])));
        vst1q_u16(reinterpret_cast<std::uint16_t *>(out + k * 2 + 16), pack(vget_high_u8(p.val[0]), vget_high_u8(p.val[1]), vget_high_u8(p.val[2]), vget_high_u8(p.val[3])));
    }
#else
    for (int k = 0; k < 256; ++k) {
        const std::uint8_t *const p = wide + k * 4;
        const std::uint16_t v = static_cast<std::uint16_t>((p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10) | (p[3] & 0x80 ? 0x8000 : 0));
        std::memcpy(out + k * 2, &v, 2);
    }
#endif
}

}
