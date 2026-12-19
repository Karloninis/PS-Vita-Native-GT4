#pragma once

#include "ps2/film.hpp"

#include <cstddef>
#include <cstdint>

namespace ps2::ipu::film {

struct Pictures {
    std::uint32_t current, newer, older, height, size;
};
constexpr std::uint32_t kOwn = 1u << 16, kForward = 1u << 17, kBackward = 1u << 18;
constexpr std::uint32_t kMost = 3 + 6 * 65;
void begin(const Pictures &p, std::uint32_t first, std::uint32_t type);
std::uint32_t *room();
void add(const std::uint32_t *end);
void end();
void hand_back(const Pictures &p, std::uint32_t first, std::uint32_t type);

inline bool inside(const Pictures &p, int hx, int hy) {
    const int x = hx >> 1, y = hy >> 1, height = static_cast<int>(p.height);
    const int from = ((x >> 4) * height + (y >> 4)) * 384;
    const int last = from + ((x & 15) + (hx & 1) ? height * 384 : 0) + ((y & 15) + (hy & 1) ? 384 : 0);
    return from >= 0 && last + 384 <= static_cast<int>(p.size);
}

bool has(const std::uint8_t *yuv);
void restore(const std::uint8_t *yuv);
bool keep(const std::uint8_t *yuv, std::uint8_t *to, std::uint32_t n, std::uint32_t columns, std::uint32_t rows, std::uint32_t low, std::uint32_t mid);

bool still(std::uint32_t about, std::uint32_t to);

extern bool g_any;
extern std::uint32_t g_quiet;
inline bool playing() { return g_any && g_quiet < 60; }
inline void frame_over() { ++g_quiet; }
void fill_in(const std::uint8_t *data, std::uint32_t bytes);

struct Shown {
    const std::uint8_t *pixels;
    std::uint32_t slot, serial, width, height;
};
bool shown(const std::uint8_t *note, Shown &s);
void give_back(std::uint32_t slot);
bool places_wanted();

}
