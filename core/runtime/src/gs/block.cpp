#include "block.hpp"

#include <cstring>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2::gs::block {

namespace {

struct Eight {
    alignas(8) std::uint8_t at[8];
    alignas(8) std::uint8_t high[8];
    alignas(8) std::int8_t shift[8], high_shift[8];
};
Eight g_read8[32], g_write8[32], g_read4[32], g_write4[32];
std::uint8_t g_in32[64];

void one(Eight &e, int k, std::uint32_t low, std::uint32_t high) {
    e.at[k] = static_cast<std::uint8_t>(low >> 1), e.shift[k] = low & 1 ? -4 : 0;
    e.high[k] = static_cast<std::uint8_t>(high >> 1), e.high_shift[k] = high & 1 ? 0 : 4;
}

#ifdef __ARM_NEON
struct Quarter {
    uint8x8x4_t a, b;
};
uint8x8_t find(const Quarter &q, uint8x8_t at) { return vtbx4_u8(vtbl4_u8(q.a, at), q.b, vsub_u8(at, vdup_n_u8(32))); }
uint8x8_t both(const Quarter &q, const Eight &e) {
    const uint8x8_t low = vshl_u8(find(q, vld1_u8(e.at)), vld1_s8(e.shift)), high = vshl_u8(find(q, vld1_u8(e.high)), vld1_s8(e.high_shift));
    return vbsl_u8(vdup_n_u8(15), low, high);
}
#else
std::uint8_t moved(std::uint8_t v, int by) { return static_cast<std::uint8_t>(by < 0 ? v >> -by : v << by); }
#endif

template <bool Four>
void read(const std::uint8_t *block, std::uint8_t *rows, std::size_t stride) {
    const Eight *e = Four ? g_read4 : g_read8;
    for (int quarter = 0; quarter < 4; ++quarter, block += 64) {
#ifdef __ARM_NEON
        const Quarter q{{{vld1_u8(block), vld1_u8(block + 8), vld1_u8(block + 16), vld1_u8(block + 24)}}, {{vld1_u8(block + 32), vld1_u8(block + 40), vld1_u8(block + 48), vld1_u8(block + 56)}}};
#endif
        for (int y = 0; y < 4; ++y, rows += stride)
            for (int half = 0; half < 16; half += 8, ++e) {
#ifdef __ARM_NEON
                vst1_u8(rows + half, Four ? both(q, *e) : find(q, vld1_u8(e->at)));
#else
                for (int k = 0; k < 8; ++k)
                    rows[half + k] = Four ? static_cast<std::uint8_t>((moved(block[e->at[k]], e->shift[k]) & 15) | (moved(block[e->high[k]], e->high_shift[k]) & 0xF0)) : block[e->at[k]];
#endif
            }
    }
}

template <bool Four>
void write(std::uint8_t *block, const std::uint8_t *rows, std::size_t stride) {
    const Eight *e = Four ? g_write4 : g_write8;
    for (int quarter = 0; quarter < 4; ++quarter, rows += 4 * stride) {
#ifdef __ARM_NEON
        const std::uint8_t *const r1 = rows + stride, *const r2 = r1 + stride, *const r3 = r2 + stride;
        const Quarter q{{{vld1_u8(rows), vld1_u8(rows + 8), vld1_u8(r1), vld1_u8(r1 + 8)}}, {{vld1_u8(r2), vld1_u8(r2 + 8), vld1_u8(r3), vld1_u8(r3 + 8)}}};
#else
        std::uint8_t all[64];
        for (int y = 0; y < 4; ++y) std::memcpy(all + y * 16, rows + y * stride, 16);
#endif
        for (int half = 0; half < 8; ++half, ++e, block += 8) {
#ifdef __ARM_NEON
            vst1_u8(block, Four ? both(q, *e) : find(q, vld1_u8(e->at)));
#else
            for (int k = 0; k < 8; ++k)
                block[k] = Four ? static_cast<std::uint8_t>((moved(all[e->at[k]], e->shift[k]) & 15) | (moved(all[e->high[k]], e->high_shift[k]) & 0xF0)) : all[e->at[k]];
#endif
        }
    }
}

}

void learn(const std::uint8_t in32[64], const std::uint8_t in8[256], const std::uint16_t in4[512]) {
    std::memcpy(g_in32, in32, 64);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const std::uint32_t b = in8[y * 16 + x];
            g_read8[y * 2 + x / 8].at[x % 8] = static_cast<std::uint8_t>(b % 64);
            g_write8[b / 8].at[b % 8] = static_cast<std::uint8_t>(y % 4 * 16 + x);
        }
    std::uint32_t from[512];
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 0; x < 32; ++x) from[in4[y * 32 + x]] = y % 4 * 32 + x;
    for (int k = 0; k < 256; ++k) {
        one(g_read4[k / 8], k % 8, in4[k * 2] % 128u, in4[k * 2 + 1] % 128u);
        one(g_write4[k / 8], k % 8, from[k * 2], from[k * 2 + 1]);
    }
}

void read(std::uint32_t bits, const std::uint8_t *block, std::uint8_t *rows, std::size_t stride) {
    if (bits == 8) return read<false>(block, rows, stride);
    if (bits == 4) return read<true>(block, rows, stride);
#ifdef __ARM_NEON
    for (int two = 0; two < 4; ++two, block += 64, rows += 2 * stride) {
        const uint8x8x4_t a{{vld1_u8(block), vld1_u8(block + 8), vld1_u8(block + 16), vld1_u8(block + 24)}}, b{{vld1_u8(block + 32), vld1_u8(block + 40), vld1_u8(block + 48), vld1_u8(block + 56)}};
        vst1q_u8(rows, vcombine_u8(a.val[0], a.val[2])), vst1q_u8(rows + 16, vcombine_u8(b.val[0], b.val[2]));
        vst1q_u8(rows + stride, vcombine_u8(a.val[1], a.val[3])), vst1q_u8(rows + stride + 16, vcombine_u8(b.val[1], b.val[3]));
    }
    return;
#endif
    for (int y = 0; y < 8; ++y, rows += stride)
        for (int x = 0; x < 8; x += 2) {
            std::uint32_t two[2];
            std::memcpy(two, block + g_in32[y * 8 + x], 8);
            std::memcpy(rows + x * 4, two, 8);
        }
}

void write(std::uint32_t bits, std::uint8_t *block, const std::uint8_t *rows, std::size_t stride) {
    if (bits == 8) return write<false>(block, rows, stride);
    if (bits == 4) return write<true>(block, rows, stride);
#ifdef __ARM_NEON
    for (int two = 0; two < 4; ++two, block += 64, rows += 2 * stride) {
        const uint8x16_t a = vld1q_u8(rows), b = vld1q_u8(rows + 16), c = vld1q_u8(rows + stride), d = vld1q_u8(rows + stride + 16);
        vst1q_u8(block, vcombine_u8(vget_low_u8(a), vget_low_u8(c))), vst1q_u8(block + 16, vcombine_u8(vget_high_u8(a), vget_high_u8(c)));
        vst1q_u8(block + 32, vcombine_u8(vget_low_u8(b), vget_low_u8(d))), vst1q_u8(block + 48, vcombine_u8(vget_high_u8(b), vget_high_u8(d)));
    }
    return;
#endif
    for (int y = 0; y < 8; ++y, rows += stride)
        for (int x = 0; x < 8; x += 2) {
            std::uint32_t two[2];
            std::memcpy(two, rows + x * 4, 8);
            std::memcpy(block + g_in32[y * 8 + x], two, 8);
        }
}

}
