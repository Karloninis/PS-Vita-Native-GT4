#pragma once

#include <cstdint>
#include <cstring>

namespace swizzle {

inline std::uint32_t every_second(std::uint32_t v) {
    v &= 0x55555555u;
    v = (v | v >> 1) & 0x33333333u;
    v = (v | v >> 2) & 0x0F0F0F0Fu;
    v = (v | v >> 4) & 0x00FF00FFu;
    return (v | v >> 8) & 0xFFFFu;
}

inline unsigned power(std::uint32_t v) { return 31u - static_cast<unsigned>(__builtin_clz(v)); }

inline std::uint8_t *blocks(std::uint8_t *to, const std::uint8_t *from, std::uint32_t width, std::uint32_t height, std::uint32_t stride, unsigned bits, std::uint32_t step = 1) {
    const std::uint32_t across = width / 8, down = height / 8, both = power(across < down ? across : down), count = across * down;
    std::uint32_t place[64];
    for (std::uint32_t i = 0; i < 64; ++i) {
        const std::uint32_t x = every_second(i >> 1) * step, y = every_second(i) * step;
        place[i] = bits == 4 ? y * stride * 2 + x : y * stride + x * bits / 8;
    }
    for (std::uint32_t b = 0; b < count; ++b) {
        const std::uint32_t low = b & ((1u << 2 * both) - 1), high = b >> 2 * both;
        std::uint32_t x = every_second(low >> 1), y = every_second(low);
        if (across > down) x |= high << both;
        else y |= high << both;
        x *= 8 * step, y *= 8 * step;
        if (bits == 8) {
            const std::uint8_t *const s = from + y * stride + x;
            std::uint8_t block[64];
            for (unsigned i = 0; i < 64; i += 4) block[i] = s[place[i]], block[i + 1] = s[place[i + 1]], block[i + 2] = s[place[i + 2]], block[i + 3] = s[place[i + 3]];
            std::memcpy(to, block, 64);
            to += 64;
        } else if (bits == 32) {
            const std::uint8_t *const s = from + y * stride + x * 4;
            std::uint32_t block[64];
            for (unsigned i = 0; i < 64; ++i) std::memcpy(block + i, s + place[i], 4);
            std::memcpy(to, block, 256);
            to += 256;
        } else {
            const std::uint32_t s = y * stride * 2 + x;
            std::uint8_t block[32];
            for (unsigned i = 0; i < 64; i += 2) {
                const std::uint32_t a = s + place[i], c = s + place[i + 1];
                block[i / 2] = static_cast<std::uint8_t>((from[a >> 1] >> (a & 1) * 4 & 15) | (from[c >> 1] >> (c & 1) * 4 & 15) << 4);
            }
            std::memcpy(to, block, 32);
            to += 32;
        }
    }
    return to;
}

inline bool fits(std::uint32_t width, std::uint32_t height) { return width >= 8 && height >= 8 && !(width & (width - 1)) && !(height & (height - 1)); }

inline unsigned sizes(std::uint32_t width, std::uint32_t height) { return power(width < height ? width : height) - 2; }

}
