#pragma once

#include "ps2/cpu.hpp"

#include <cstdint>

namespace ps2::vu::kernels {

bool transform(Vu0Regs &r, std::uint8_t *mem);

bool program(Vu0Regs &r, std::uint8_t *mem, std::uint32_t address, std::uint32_t top, std::uint32_t itop);

struct Bench { float matrix, division, writing; };
Bench bench(std::uint32_t *to, std::uint64_t (*clock)());

}
