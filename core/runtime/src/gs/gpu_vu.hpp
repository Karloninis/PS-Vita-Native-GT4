#pragma once

#include <cstdint>

namespace ps2::gpu_vu {

struct Vertex {
    float x, y, z;
    std::int8_t normal[4];
    std::uint8_t color[4];
};
static_assert(sizeof(Vertex) == 20);

struct Chunk {
    Vertex *vertices = nullptr;
    std::uint16_t *indices = nullptr;
    std::uint32_t vertex_count = 0, index_count = 0;
};
constexpr std::uint32_t kChunkVertices = 65536, kChunkIndices = 196608;
constexpr std::uint32_t kChunkBytes = kChunkVertices * sizeof(Vertex) + kChunkIndices * 2;

struct Shape {
    std::uint64_t key;
    const char *name;
    std::uint32_t constants;
    std::uint32_t prim_at;
    bool (*build)(const std::uint8_t *memory, std::uint32_t top, Chunk &chunk);
    std::uint32_t (*count)(const std::uint8_t *memory, std::uint32_t top);
};

struct Run {
    const Shape *shape;
    std::uint32_t chunk, first_index, indices;
    std::uint32_t changed;
};

struct Stats {
    std::uint32_t packets = 0, built = 0, runs = 0, constants = 0, vertices = 0, missed = 0;
};

using Alloc = void *(*)(std::uint32_t bytes);
using Sink = void (*)(const Run &run, const float *constants);

void enable(Alloc alloc, Sink sink);
void set_active(bool on);
bool active();
const Chunk &chunk(std::uint32_t i);
Stats take_stats();

bool defer(std::uint32_t command, std::uint32_t cycle, std::uint32_t tops, const std::uint32_t *data, std::uint32_t words);
struct Deferred {
    std::uint32_t command, cycle, tops, words;
    const std::uint32_t *data;
};
std::uint32_t take_deferred(const Deferred *&list);
void touch_constants();
bool start_program(std::uint32_t entry, std::uint32_t top, void (*do_unpack)(const Deferred &));
void flush();

void receive(const std::uint8_t *payload);

}
