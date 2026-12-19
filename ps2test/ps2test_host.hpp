#pragma once
#include "ps2/memory.hpp"
#include <cstdint>
struct Mailbox {
    std::uint32_t mode, cars, view, freeze;
    std::uint32_t frame, vertices, strips, iterations;
    std::uint32_t checksum[5];
    std::uint32_t ready;
    std::uint32_t limit;
    std::uint32_t run, started, wide;
};
inline volatile Mailbox &mailbox() { return *reinterpret_cast<volatile Mailbox *>(ps2::g_ram + 0x000F0000u); }
