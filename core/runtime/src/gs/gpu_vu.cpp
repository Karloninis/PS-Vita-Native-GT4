#ifdef PS2_GPU_VU

#include "gpu_vu.hpp"

#include "gs.hpp"
#include "queue.hpp"

#include "ps2/memory.hpp"
#include "ps2/vu_ops.hpp"
#include "../hw.hpp"
#include "../vu_micro.hpp"

#include <array>
#include <atomic>
#include <cstring>
#include <memory>

namespace ps2::gpu_vu {

namespace {

Alloc g_alloc = nullptr;
Sink g_sink = nullptr;
std::atomic<bool> g_active{false};

constexpr std::uint32_t kChunks = 24;
Chunk g_chunks[kChunks];
std::uint32_t g_chunk_count = 0;

struct Known {
    std::uint32_t h1 = 0, h2 = 0, first_index = 0, indices = 0, vertices = 0, chunk = ~0u;
};
constexpr std::uint32_t kTable = 32768;
std::unique_ptr<Known[]> g_known;
std::uint32_t g_known_count = 0;

constexpr std::uint32_t kMaxDeferred = 32;
Deferred g_deferred[kMaxDeferred];
std::uint32_t g_deferred_count = 0;

bool g_constants_changed = true;
struct {
    bool any = false, changed = false;
    Run run{};
} g_last;
Stats g_stats;
std::atomic<std::uint32_t> g_published[6];

template <class T> T at(const std::uint8_t *memory, std::uint32_t qword, std::uint32_t lane) {
    T v;
    std::memcpy(&v, memory + ((qword & 1023u) * 16u + lane * 4u), 4);
    return v;
}

std::uint32_t car_count(const std::uint8_t *memory, std::uint32_t top) { return at<std::uint32_t>(memory, top, 0) & 0xFFFFu; }

void put_strip(Chunk &c, std::uint32_t base, std::uint32_t n) {
    std::uint16_t *to = c.indices + c.index_count;
    for (std::uint32_t i = 2; i < n; ++i) {
        *to++ = static_cast<std::uint16_t>(base + i - 2 + (i & 1u));
        *to++ = static_cast<std::uint16_t>(base + i - 1 - (i & 1u));
        *to++ = static_cast<std::uint16_t>(base + i);
    }
    c.index_count += (n - 2) * 3;
}

bool car_build(const std::uint8_t *memory, std::uint32_t top, Chunk &c) {
    const std::uint32_t n = car_count(memory, top);
    if (n < 3 || n > 340) return false;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t q = top + 1 + i * 3;
        Vertex v;
        v.x = at<float>(memory, q, 0);
        v.y = at<float>(memory, q, 1);
        v.z = at<float>(memory, q, 2);
        for (std::uint32_t k = 0; k < 3; ++k) {
            v.normal[k] = static_cast<std::int8_t>(at<std::int32_t>(memory, q + 1, k));
            v.color[k] = static_cast<std::uint8_t>(at<std::uint32_t>(memory, q + 2, k));
        }
        v.normal[3] = 0;
        v.color[3] = 255;
        std::memcpy(&c.vertices[c.vertex_count + i], &v, sizeof v);
    }
    put_strip(c, c.vertex_count, n);
    c.vertex_count += n;
    return true;
}

constexpr Shape kShapes[] = {
    {0x4E646203BAA7FAE2ull, "car", 18, 13, car_build, car_count},
};

struct EntryShape {
    std::uint32_t generation = 0;
    const Shape *shape = nullptr;
};
EntryShape g_entry_shapes[2048];

const Shape *shape_at(std::uint32_t entry) {
    EntryShape &e = g_entry_shapes[(entry & 16383u) >> 3];
    const std::uint32_t generation = vu::code_generation();
    if (e.generation == generation) return e.shape;
    e.generation = generation;
    e.shape = nullptr;
    const std::uint64_t key = vu::key_at(entry);
    for (const Shape &s : kShapes)
        if (s.key == key) e.shape = &s;
    return e.shape;
}

struct Signature {
    std::uint32_t h1 = 0x811C9DC5u, h2 = 0x9747B28Cu;
    void mix(std::uint32_t v) {
        h1 = (h1 ^ v) * 0x9E3779B1u;
        h1 ^= h1 >> 15;
        h2 = ((h2 + v) << 13 | (h2 + v) >> 19) * 5u + 0xE6546B64u;
    }
};

Known *find(const Signature &s) {
    for (std::uint32_t i = s.h1 & (kTable - 1);; i = (i + 1) & (kTable - 1)) {
        Known &k = g_known[i];
        if (k.chunk == ~0u || (k.h1 == s.h1 && k.h2 == s.h2)) return &k;
    }
}

Chunk *room(std::uint32_t vertices) {
    if (g_chunk_count) {
        Chunk &c = g_chunks[g_chunk_count - 1];
        if (c.vertex_count + vertices <= kChunkVertices && c.index_count + vertices * 3 <= kChunkIndices) return &c;
    }
    if (g_chunk_count == kChunks) return nullptr;
    auto *memory = static_cast<std::uint8_t *>(g_alloc(kChunkBytes));
    if (!memory) return nullptr;
    Chunk &c = g_chunks[g_chunk_count++];
    c.vertices = reinterpret_cast<Vertex *>(memory);
    c.indices = reinterpret_cast<std::uint16_t *>(memory + kChunkVertices * sizeof(Vertex));
    return &c;
}

}

void enable(Alloc alloc, Sink sink) {
    g_alloc = alloc;
    g_sink = sink;
    g_known = std::make_unique<Known[]>(kTable);
}

void set_active(bool on) { g_active.store(on && g_alloc); }
bool active() { return g_active.load(std::memory_order_relaxed); }
const Chunk &chunk(std::uint32_t i) { return g_chunks[i]; }

Stats take_stats() {
    Stats s;
    std::uint32_t *const to[6] = {&s.packets, &s.built, &s.runs, &s.constants, &s.vertices, &s.missed};
    for (int i = 0; i < 6; ++i) *to[i] = g_published[i].exchange(0);
    return s;
}

bool defer(std::uint32_t command, std::uint32_t cycle, std::uint32_t tops, const std::uint32_t *data, std::uint32_t words) {
    if (g_deferred_count == kMaxDeferred) return false;
    g_deferred[g_deferred_count++] = Deferred{command, cycle, tops, words, data};
    return true;
}

std::uint32_t take_deferred(const Deferred *&list) {
    list = g_deferred;
    const std::uint32_t n = g_deferred_count;
    g_deferred_count = 0;
    return n;
}

void flush() {
    if (!g_last.any) return;
    g_last.any = false;
    g_last.run.changed = g_last.changed;
    struct {
        Run run;
        float constants[64][4];
    } message;
    message.run = g_last.run;
    std::uint32_t bytes = sizeof(Run);
    if (g_last.changed) {
        std::memcpy(message.constants, g_vu1_mem, g_last.run.shape->constants * 16u);
        bytes += g_last.run.shape->constants * 16u;
        ++g_stats.constants;
    }
    ++g_stats.runs;
    gs::queue::render().post(gs::queue::kGpuRun, 0, 0, &message, bytes);
    const std::uint32_t values[6] = {g_stats.packets, g_stats.built, g_stats.runs, g_stats.constants, g_stats.vertices, g_stats.missed};
    for (int i = 0; i < 6; ++i)
        if (values[i]) g_published[i].fetch_add(values[i], std::memory_order_relaxed);
    g_stats = Stats{};
}

void touch_constants() {
    flush();
    g_constants_changed = true;
}

bool start_program(std::uint32_t entry, std::uint32_t top, void (*do_unpack)(const Deferred &)) {
    const Shape *shape = shape_at(entry);
    const Deferred *list;
    if (!shape || !g_deferred_count) {
        const std::uint32_t n = take_deferred(list);
        for (std::uint32_t i = 0; i < n; ++i) do_unpack(list[i]);
        ++g_stats.missed;
        return false;
    }
    Signature s;
    s.mix(static_cast<std::uint32_t>(shape->key));
    for (std::uint32_t i = 0; i < g_deferred_count; ++i) {
        const Deferred &d = g_deferred[i];
        s.mix(d.command);
        s.mix(d.cycle);
        s.mix(static_cast<std::uint32_t>(reinterpret_cast<const std::uint8_t *>(d.data) - g_ram));
        s.mix(d.data[0]);
        s.mix(d.data[d.words - 1]);
        if (d.words > 2) s.mix(d.data[1]), s.mix(d.data[d.words - 2]);
    }
    Known *k = find(s);
    if (k->chunk == ~0u) {
        const std::uint32_t n = take_deferred(list);
        for (std::uint32_t i = 0; i < n; ++i) do_unpack(list[i]);
        Chunk *c = g_known_count < kTable / 2 ? room(shape->count(g_vu1_mem, top)) : nullptr;
        if (!c) {
            ++g_stats.missed;
            return false;
        }
        const std::uint32_t first_index = c->index_count, first_vertex = c->vertex_count;
        if (!shape->build(g_vu1_mem, top, *c)) {
            ++g_stats.missed;
            return false;
        }
        *k = Known{s.h1, s.h2, first_index, c->index_count - first_index, c->vertex_count - first_vertex, static_cast<std::uint32_t>(c - g_chunks)};
        ++g_known_count;
        ++g_stats.built;
    }
    g_deferred_count = 0;
    ++g_stats.packets;
    g_stats.vertices += k->vertices;
    if (g_last.any && !g_constants_changed && g_last.run.shape == shape && g_last.run.chunk == k->chunk && g_last.run.first_index + g_last.run.indices == k->first_index) {
        g_last.run.indices += k->indices;
        return true;
    }
    flush();
    g_last.any = true;
    g_last.changed = g_constants_changed;
    g_last.run = Run{shape, k->chunk, k->first_index, k->indices, 0};
    g_constants_changed = false;
    return true;
}

void receive(const std::uint8_t *payload) {
    Run run;
    std::memcpy(&run, payload, sizeof run);
    g_sink(run, reinterpret_cast<const float *>(payload + sizeof run));
}

}

#endif
