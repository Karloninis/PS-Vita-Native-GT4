#include "strips.hpp"

#include "queue.hpp"
#include "../spans.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2::gs::strips {

namespace {

fast::Stream g_room;
constexpr std::uint32_t kTogether = 32;

std::uint32_t g_vertex = 0, g_index = 0;
std::uint32_t g_picture_vertex = 0, g_picture_index = 0;

std::atomic<std::uint32_t> g_free_vertex{0}, g_free_index{0};
std::atomic<std::uint32_t> g_freed{0}, g_waiting{0};

bool fits(std::uint32_t vertex_end, std::uint32_t index_end) {
    return vertex_end - g_free_vertex.load(std::memory_order_acquire) <= g_room.vertex_room && index_end - g_free_index.load(std::memory_order_acquire) <= g_room.index_room;
}

bool take(std::uint32_t vertices, std::uint32_t indices) {
    const std::uint32_t v = g_vertex & (g_room.vertex_room - 1), i = g_index & (g_room.index_room - 1);
    if (v + vertices > g_room.vertex_room) g_vertex += g_room.vertex_room - v;
    if (i + indices > g_room.index_room) g_index += g_room.index_room - i;
    if (fits(g_vertex + vertices, g_index + indices)) return true;
    if (g_vertex + vertices - g_picture_vertex > g_room.vertex_room || g_index + indices - g_picture_index > g_room.index_room) return false;
    for (;;) {
        const std::uint32_t seen = g_freed.load();
        g_waiting.store(1);
        if (fits(g_vertex + vertices, g_index + indices)) return true;
        queue::render().announce();
        queue::wait(g_freed, seen);
    }
}

std::uint32_t convert(const std::uint8_t *at, std::uint32_t count, fast::GpuVertex *to, std::uint16_t *index, std::uint32_t base, std::uint32_t &alpha) {
    std::uint16_t *const first = index;
#ifdef __ARM_NEON
    std::uint32_t *out = reinterpret_cast<std::uint32_t *>(to);
    const uint32x2_t bits = vcreate_u32(0x000000FF00FFFFFFull);
    uint32x2_t least = vdup_n_u32(255), most = vdup_n_u32(0);
    const auto vertex = [&] {
        const std::uint32_t *const w = reinterpret_cast<const std::uint32_t *>(at);
        const uint32x4_t st = vld1q_u32(w), color = vld1q_u32(w + 4), place = vld1q_u32(w + 8);
        const uint16x8_t small = vcombine_u16(vmovn_u32(color), vmovn_u32(place));
        least = vmin_u32(least, vget_high_u32(color)), most = vmax_u32(most, vget_high_u32(color));
        const uint32x2_t zf = vand_u32(vshr_n_u32(vget_high_u32(place), 4), bits);
        const uint32x2_t paint = vreinterpret_u32_u8(vmovn_u16(small)), xy = vreinterpret_u32_u16(vget_high_u16(small));
        const uint32x2_t z = vreinterpret_u32_f32(vcvt_f32_u32(zf));
        vst1q_u32(out, vcombine_u32(vtrn_u32(xy, z).val[0], vtrn_u32(paint, vget_low_u32(st)).val[0]));
        vst1_u32(out + 4, vext_u32(vget_low_u32(st), vget_high_u32(st), 1));
        vst1_lane_u32(out + 6, zf, 1);
        out += 7;
    };
    vertex(), at += 48;
    vertex(), at += 48;
    std::uint32_t two = base | (base + 1) << 16;
    for (std::uint32_t n = 2; n < count; ++n, at += 48, two += 0x00010001u) {
        vertex();
        if (at[45] & 0x80u) continue;
        std::memcpy(index, &two, 4);
        index[2] = static_cast<std::uint16_t>(base + n);
        index += 3;
    }
    alpha = vget_lane_u32(most, 1) > 255 ? 255u << 16 : vget_lane_u32(least, 1) << 8 | vget_lane_u32(most, 1) << 16;
#else
    std::uint32_t least = 255, most = 0;
    for (std::uint32_t n = 0; n < count; ++n, at += 48) {
        std::uint32_t w[12];
        std::memcpy(w, at, 48);
        fast::GpuVertex &v = to[n];
        v.x = static_cast<std::uint16_t>(w[8]);
        v.y = static_cast<std::uint16_t>(w[9]);
        v.z = static_cast<float>((w[10] >> 4) & 0xFFFFFFu);
        v.r = static_cast<std::uint8_t>(w[4]);
        v.g = static_cast<std::uint8_t>(w[5]);
        v.b = static_cast<std::uint8_t>(w[6]);
        v.a = static_cast<std::uint8_t>(w[7]);
        least = std::min<std::uint32_t>(least, v.a), most = std::max<std::uint32_t>(most, v.a);
        std::memcpy(&v.s, w, 12);
        v.fog = static_cast<std::uint8_t>(w[11] >> 4);
        v.unused[0] = v.unused[1] = v.unused[2] = 0;
        if (n < 2 || (w[11] & 0x8000u)) continue;
        *index++ = static_cast<std::uint16_t>(base + n - 2);
        *index++ = static_cast<std::uint16_t>(base + n - 1);
        *index++ = static_cast<std::uint16_t>(base + n);
    }
    alpha = least << 8 | most << 16;
#endif
    return static_cast<std::uint32_t>(index - first);
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
std::FILE *log_file() {
    static std::FILE *const f = std::getenv("PS2_STRIPS_LOG") ? std::fopen(std::getenv("PS2_STRIPS_LOG"), "wb") : nullptr;
    return f;
}
void log(const void *packet, std::uint32_t qwc) {
    std::FILE *const f = log_file();
    if (!f) return;
    const std::uint32_t head[5] = {~0u, qwc, 0, 0, 0};
    std::fwrite(head, 4, 5, f);
    std::fwrite(packet, 16, qwc, f);
}
void log(const Strip &s, const fast::GpuVertex *v) {
    std::FILE *const f = log_file();
    if (!f) return;
    const std::uint32_t head[4] = {s.prim, s.vertices, s.indices, static_cast<std::uint32_t>(v - (g_room.vertices + s.segment))};
    std::fwrite(head, 4, 4, f);
    std::fwrite(&s.q, 4, 1, f);
    std::fwrite(v, sizeof *v, s.vertices, f);
    std::fwrite(g_room.indices + s.first_index, 2, s.indices, f);
}
#else
void log(const void *, std::uint32_t) {}
void log(const Strip &, const fast::GpuVertex *) {}
#endif

void send_strip(const std::uint8_t *data, std::uint32_t prim, std::uint32_t count) {
    Strip s{prim, 0, 0, 0, 0, count, 0, 0, 0};
    std::memcpy(&s.q, data + static_cast<std::size_t>(count - 1) * 48 + 8, 4);
    if (take(count, count * 3)) {
        const std::uint32_t v = g_vertex & (g_room.vertex_room - 1), i = g_index & (g_room.index_room - 1);
        s.segment = v & ~0x7FFFu;
        s.first_index = i;
        s.indices = convert(data, count, g_room.vertices + v, g_room.indices + i, v - s.segment, s.model);
        log(s, g_room.vertices + v);
        g_vertex += count;
        g_index += s.indices;
    }
    s.vertex_end = g_vertex;
    s.index_end = g_index;
    queue::render().append(queue::kStrip, &s, sizeof s, kTogether * sizeof s);
}

}

void start(const fast::Stream &room) {
    g_room = room;
    while (g_room.vertex_room & (g_room.vertex_room - 1)) g_room.vertex_room &= g_room.vertex_room - 1;
    while (g_room.index_room & (g_room.index_room - 1)) g_room.index_room &= g_room.index_room - 1;
}
bool on() { return g_room.vertices; }

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
void log_packet(const void *packet, std::uint32_t qwc) { log(packet, qwc); }
#endif

void send(const std::uint8_t *data, std::uint32_t qwc) {
    std::uint32_t other = 0;
    const auto rest = [&] {
        if (other) {
            log(data - static_cast<std::size_t>(other) * 16, other);
            queue::render().post(queue::kGif, 1, other, data - static_cast<std::size_t>(other) * 16, other * 16);
        }
        other = 0;
    };
    while (qwc) {
        std::uint64_t tag, regs;
        std::memcpy(&tag, data, 8);
        std::memcpy(&regs, data + 8, 8);
        const std::uint32_t nloop = static_cast<std::uint32_t>(tag) & 0x7FFFu, high = static_cast<std::uint32_t>(tag >> 32), prim = (high >> 15) & 0x7FFu, flg = (high >> 26) & 3u, nreg = high >> 28 ? high >> 28 : 16;
        const std::uint32_t length = std::min(qwc, 1 + (flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop));
        if (flg == 0 && nreg == 3 && ((high >> 14) & 1u) && (prim & 15u) == 12u && (regs & 0xFFFu) == 0x412u && nloop >= 3 && length == 1 + nloop * 3) {
            rest();
            send_strip(data + 16, prim, nloop);
        } else {
            other += length;
        }
        data += static_cast<std::size_t>(length) * 16;
        qwc -= length;
    }
    rest();
}

bool begin(std::uint32_t vertices, Batch &batch) {
    if (!take(vertices + 3, 0)) return false;
    const std::uint32_t v = g_vertex & (g_room.vertex_room - 1);
    batch.to = g_room.vertices + v;
    batch.segment = v & ~0x7FFFu;
    batch.base = v - batch.segment;
    g_vertex += vertices;
    return true;
}

void end(const Batch &batch, std::uint32_t prim, float q, std::uint32_t vertices, const std::uint16_t *indices, std::uint32_t count) {
    Strip s{prim, q, batch.segment, 0, 0, vertices, 0, 0, 0};
    if (count && take(0, count)) {
        const std::uint32_t i = g_index & (g_room.index_room - 1);
        std::memcpy(g_room.indices + i, indices, static_cast<std::size_t>(count) * 2);
        s.first_index = i;
        s.indices = count;
        g_index += count;
        std::uint32_t least = 255, most = 0;
        for (std::uint32_t n = 0; n < vertices; ++n) least = std::min<std::uint32_t>(least, batch.to[n].a), most = std::max<std::uint32_t>(most, batch.to[n].a);
        s.model = least << 8 | most << 16;
    }
    log(s, batch.to);
    s.vertex_end = g_vertex;
    s.index_end = g_index;
    queue::render().append(queue::kStrip, &s, sizeof s, kTogether * sizeof s);
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
std::uint32_t *g_owner = nullptr;
static void owned(std::uint32_t at, std::uint32_t indices, std::uint32_t first) {
    static std::uint32_t serial = 0;
    ++serial;
    if (!g_owner) return;
    for (std::uint32_t k = at; k < at + indices; ++k) g_owner[2 * k] = first, g_owner[2 * k + 1] = serial;
}
#else
static inline void owned(std::uint32_t, std::uint32_t, std::uint32_t) {}
#endif

void model(std::uint32_t prim, float q, std::uint32_t alpha, std::uint32_t first, std::uint32_t vertices, std::uint64_t ends, std::uint64_t odd) {
    Strip s{prim, q, first & ~0x7FFFu, 0, 0, vertices, 0, 0, 1 | alpha << 8};
    const std::uint32_t count = static_cast<std::uint32_t>(__builtin_popcountll(ends)) * 3;
    if (!count || !take(0, count)) return;
    const std::uint32_t at = g_index & (g_room.index_room - 1), base = first - s.segment - 2;
    std::uint16_t *i = g_room.indices + at;
    for (std::uint32_t half = 0; half < 64; half += 32) {
        std::uint32_t left = static_cast<std::uint32_t>(ends >> half);
        const std::uint32_t other = static_cast<std::uint32_t>(odd >> half);
        while (left) {
            const std::uint32_t k = static_cast<std::uint32_t>(__builtin_ctz(left)), c = base + half + k, turn = other >> k & 1u;
            left &= left - 1;
            const std::uint32_t two = turn ? (c + 1) | c << 16 : c | (c + 1) << 16;
            std::memcpy(i, &two, 4);
            i[2] = static_cast<std::uint16_t>(c + 2);
            i += 3;
        }
    }
    s.first_index = at;
    s.indices = count;
    owned(at, count, first);
    g_index += count;
    s.vertex_end = g_vertex;
    s.index_end = g_index;
    queue::render().append(queue::kStrip, &s, sizeof s, kTogether * sizeof s);
}

namespace {
template <unsigned Each>
struct Pattern {
    std::uint16_t at[3 * 64];
    constexpr Pattern() : at{} {
        for (unsigned k = 0; k < 64; ++k) {
            const unsigned strip = k / Each, n = k % Each, from = strip * (Each + 2) + n, turn = n & 1u;
            at[k * 3] = static_cast<std::uint16_t>(from + turn), at[k * 3 + 1] = static_cast<std::uint16_t>(from + !turn), at[k * 3 + 2] = static_cast<std::uint16_t>(from + 2);
        }
    }
};
alignas(16) constexpr Pattern<64> kLong;
alignas(16) constexpr Pattern<2> kShort;

inline void corners(std::uint16_t *to, const std::uint16_t *pattern, std::uint32_t n, std::uint32_t base) {
#ifdef __ARM_NEON
    const uint16x8_t add = vdupq_n_u16(static_cast<std::uint16_t>(base));
    std::uint16_t *const end = to + n;
    do vst1q_u16(to, vaddq_u16(vld1q_u16(pattern), add)), pattern += 8, to += 8;
    while (to < end);
#else
    for (std::uint32_t i = 0; i < n; ++i) to[i] = static_cast<std::uint16_t>(pattern[i] + base);
#endif
}
}

void model(std::uint32_t prim, float q, std::uint32_t alpha, std::uint32_t first, std::uint32_t vertices, const std::uint8_t *runs, std::uint32_t strips, std::uint32_t triangles) {
    const std::uint32_t indices = triangles * 3;
    if (!take(0, indices + 8)) return;
    const std::uint32_t at = g_index & (g_room.index_room - 1), segment = first & ~0x7FFFu;
    std::uint16_t *to = g_room.indices + at;
    std::uint32_t base = first - segment;
    if (strips == kQuads) corners(to, kShort.at, indices, base);
    else
        for (std::uint32_t k = 0; k < strips; ++k) {
            const std::uint32_t n = runs[k];
            corners(to, kLong.at, n * 3, base);
            to += n * 3;
            base += n + 2;
        }
    g_index += indices;
    owned(at, indices, first);
    queue::Ring &ring = queue::render();
    if (auto *const l = static_cast<Strip *>(ring.last(queue::kStrip, sizeof(Strip))); l && l->prim == prim && l->model & 1u && l->segment == segment && l->first_index + l->indices == at) {
        l->q = q;
        l->indices += indices, l->vertices += vertices;
        l->vertex_end = g_vertex, l->index_end = g_index;
        l->model = 1 | std::min(l->model & 0xFF00u, alpha << 8 & 0xFF00u) | std::max(l->model & 0xFF0000u, alpha << 8 & 0xFF0000u);
        return;
    }
    const Strip s{prim, q, segment, at, indices, vertices, g_vertex, g_index, 1 | alpha << 8};
    ring.append(queue::kStrip, &s, sizeof s, kTogether * sizeof s);
}

std::uint32_t position() { return g_index; }
std::uint32_t free_before() { return g_free_index.load(std::memory_order_acquire); }

void picture_over() {
    g_picture_vertex = g_vertex;
    g_picture_index = g_index;
}

void release(std::uint32_t vertex_end, std::uint32_t index_end) {
    g_free_vertex.store(vertex_end, std::memory_order_release);
    g_free_index.store(index_end, std::memory_order_release);
    g_freed.fetch_add(1);
    if (g_waiting.exchange(0)) queue::notify(g_freed);
}

}
