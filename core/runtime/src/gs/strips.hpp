#pragma once

#include "fast.hpp"

#include <cstdint>

namespace ps2::gs::strips {

struct Strip {
    std::uint32_t prim;
    float q;
    std::uint32_t segment;
    std::uint32_t first_index, indices, vertices;
    std::uint32_t vertex_end, index_end;
    std::uint32_t model;
};

void start(const fast::Stream &room);
bool on();

void send(const std::uint8_t *data, std::uint32_t qwc);
void log_packet(const void *packet, std::uint32_t qwc);
void picture_over();

struct Batch {
    fast::GpuVertex *to = nullptr;
    std::uint32_t segment = 0, base = 0;
};
bool begin(std::uint32_t vertices, Batch &batch);
void end(const Batch &batch, std::uint32_t prim, float q, std::uint32_t vertices, const std::uint16_t *indices, std::uint32_t count);

void model(std::uint32_t prim, float q, std::uint32_t alpha, std::uint32_t first, std::uint32_t vertices, std::uint64_t ends, std::uint64_t odd);
inline constexpr std::uint32_t kQuads = 255;
void model(std::uint32_t prim, float q, std::uint32_t alpha, std::uint32_t first, std::uint32_t vertices, const std::uint8_t *runs, std::uint32_t strips, std::uint32_t triangles);
std::uint32_t position();
std::uint32_t free_before();

void release(std::uint32_t vertex_end, std::uint32_t index_end);

}
