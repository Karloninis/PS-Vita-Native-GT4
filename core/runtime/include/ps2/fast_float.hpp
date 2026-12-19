#pragma once

#include <cstdint>
#include <cstdlib>

namespace ps2 {

inline void fast_float_mode() {
#if defined(__arm__)
    std::uint32_t v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    v = (v | 3u << 22 | 1u << 24) & ~(1u << 25);
    __asm__ volatile("vmsr fpscr, %0" :: "r"(v));
#elif defined(__SSE2__)
    static const bool like = std::getenv("PS2_LIKE_VFP");
    if (like) {
        std::uint32_t v;
        __asm__ volatile("stmxcsr %0" : "=m"(v));
        v |= 0x8040u | (std::atoi(std::getenv("PS2_LIKE_VFP")) == 2 ? 0 : 0x6000u);
        __asm__ volatile("ldmxcsr %0" :: "m"(v));
    }
#endif
}

inline void usual_float_mode() {
#if defined(__arm__)
    std::uint32_t v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    v = (v & ~(3u << 22)) | (1u << 24) | (1u << 25);
    __asm__ volatile("vmsr fpscr, %0" :: "r"(v));
#endif
}

}
