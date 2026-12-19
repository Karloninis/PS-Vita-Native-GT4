#pragma once

#include "ps2/memory.hpp"

#include <cstdint>
#include <cstring>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2 {

PS2_HOT void copy_words(void *to, const void *data, std::uint32_t bytes) {
#ifdef __ARM_NEON
    if (bytes <= 1024) {
        const auto *from = static_cast<const std::uint32_t *>(data);
        auto *out = static_cast<std::uint32_t *>(to);
        std::uint32_t left = bytes / 16;
        for (; left >= 2; left -= 2, from += 8, out += 8) {
            const uint32x4_t a = vld1q_u32(from), b = vld1q_u32(from + 4);
            vst1q_u32(out, a), vst1q_u32(out + 4, b);
        }
        if (left) vst1q_u32(out, vld1q_u32(from)), from += 4, out += 4;
        for (std::uint32_t k = 0; k < (bytes & 15u); k += 4) *out++ = *from++;
        return;
    }
#endif
    std::memcpy(to, data, bytes);
}

template <std::uint32_t kBytes>
PS2_HOT void copy_lines(void *to, const void *from) {
    static_assert(kBytes && !(kBytes % 32));
#ifdef __ARM_NEON
    for (std::uint32_t left = kBytes / 64; left; --left) __asm__ volatile("vldmia %0!, {d16-d23}\n\tvstmia %1!, {d16-d23}" : "+r"(from), "+r"(to) : : "memory", "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23");
    if (kBytes % 64) __asm__ volatile("vldmia %0, {d16-d19}\n\tvstmia %1, {d16-d19}" : : "r"(from), "r"(to) : "memory", "d16", "d17", "d18", "d19");
#else
    std::memcpy(to, from, kBytes);
#endif
}

}
