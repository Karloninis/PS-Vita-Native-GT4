#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::ipu {

void state(ps2::state::Stream &s);

void reset();
std::uint32_t read32(std::uint32_t a);
void write32(std::uint32_t a, std::uint32_t v);
void write_fifo(const std::uint8_t *qword);
void read_fifo(std::uint8_t *qword);
void dma_started(int channel);
void stats();
bool play_macroblocks(std::uint32_t sp, std::uint32_t total);
void skip_filler();
std::uint32_t still(const std::uint8_t *bits, std::uint32_t bytes, std::uint32_t columns, std::uint32_t rows, std::uint8_t *to, std::size_t stride);

}
