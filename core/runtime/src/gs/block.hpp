#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2::gs::block {

void learn(const std::uint8_t in32[64], const std::uint8_t in8[256], const std::uint16_t in4[512]);

void read(std::uint32_t bits, const std::uint8_t *block, std::uint8_t *rows, std::size_t stride);
void write(std::uint32_t bits, std::uint8_t *block, const std::uint8_t *rows, std::size_t stride);

}
