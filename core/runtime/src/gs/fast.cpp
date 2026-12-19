#include "fast.hpp"

#include "block.hpp"
#include "planner.hpp"
#include "strips.hpp"
#include "models.hpp"
#include "between.hpp"

#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "../spans.hpp"
#include "../ipu/blocks.hpp"
#include "../beside.hpp"
#include "../ipu/film.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2::gs {
void swizzle_tables(std::vector<std::uint32_t> &out);
}

namespace ps2::gs::fast {

namespace {

constexpr std::uint32_t kBlocks = kMemorySize / 256;

Backend *g_gpu = nullptr;
Stats g_stats;
std::uint32_t g_frame = 1;
std::uint32_t g_started = 1;
std::uint32_t g_drawn_frames = 0;

std::uint32_t field(std::uint64_t v, unsigned at, unsigned bits) { return static_cast<std::uint32_t>(v >> at) & ((1u << bits) - 1u); }

void remark(const char *what, std::uint64_t a = 0, std::uint64_t b = 0) {
    static std::unordered_map<std::string, int> said;
#if defined(PS2_VITA) || defined(PS2_PLAIN)
    constexpr int most = 3;
#else
    static const int most = std::getenv("PS2_REMARKS") ? std::atoi(std::getenv("PS2_REMARKS")) : 3;
#endif
    if (++said[what] <= most) std::fprintf(stderr, "[gs] frame %llu: %s %llX %llX\n", static_cast<unsigned long long>(frame_count()), what, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
}

bool is_index8(std::uint32_t psm) { return psm == PSMT8 || psm == PSMT8H; }
bool is_index4(std::uint32_t psm) { return psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH; }
bool is_16(std::uint32_t psm) { return psm == PSMCT16 || psm == PSMCT16S; }
bool is_depth(std::uint32_t psm) { return (psm & 0x30u) == 0x30u; }

struct Grain {
    std::uint32_t block_w, block_h, page_w, page_h;
    std::uint8_t block_x, block_y, page_x, page_y;
};
const Grain &grain(std::uint32_t psm) {
    static constexpr Grain k8{16, 16, 128, 64, 4, 4, 7, 6}, k4{32, 16, 128, 128, 5, 4, 7, 7}, k16{16, 8, 64, 64, 4, 3, 6, 6}, k32{8, 8, 64, 32, 3, 3, 6, 5};
    switch (psm) {
    case PSMT8: return k8;
    case PSMT4: return k4;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return k16;
    default: return k32;
    }
}

std::uint8_t g_order[64][32];
std::uint8_t g_place[64][32];

std::uint8_t g_in32[64], g_in16[128], g_in8[256];
std::uint16_t g_in4[512];

void build_order() {
    static bool built = false;
    if (built) return;
    built = true;
    init();
    std::vector<std::uint32_t> all;
    swizzle_tables(all);
    const std::uint32_t *const o32 = all.data(), *const o16 = o32 + 2 * 32 * 64, *const o8 = o16 + 4 * 64 * 64, *const o4 = o8 + 64 * 128;
    for (std::uint32_t y = 0; y < 8; ++y) {
        for (std::uint32_t x = 0; x < 8; ++x) g_in32[y * 8 + x] = static_cast<std::uint8_t>(o32[y * 64 + x]);
        for (std::uint32_t x = 0; x < 16; ++x) g_in16[y * 16 + x] = static_cast<std::uint8_t>(o16[y * 64 + x]);
    }
    for (std::uint32_t y = 0; y < 16; ++y) {
        for (std::uint32_t x = 0; x < 16; ++x) g_in8[y * 16 + x] = static_cast<std::uint8_t>(o8[y * 128 + x]);
        for (std::uint32_t x = 0; x < 32; ++x) g_in4[y * 32 + x] = static_cast<std::uint16_t>(o4[y * 128 + x]);
    }
    block::learn(g_in32, g_in8, g_in4);
    std::vector<std::uint8_t> kept(8192);
    std::memcpy(kept.data(), memory(), 8192);
    for (const std::uint32_t psm : {0x00u, 0x01u, 0x02u, 0x0Au, 0x13u, 0x14u, 0x1Bu, 0x24u, 0x2Cu, 0x30u, 0x31u, 0x32u, 0x3Au}) {
        const Grain g = grain(psm);
        std::uint32_t n = 0;
        for (std::uint32_t y = 0; y < g.page_h; y += g.block_h)
            for (std::uint32_t x = 0; x < g.page_w; x += g.block_w, ++n) {
                std::memset(memory(), 0, 8192);
                write_pixel(psm, 0, std::max(1u, g.page_w / 64), x, y, 0xFFFFFFFFu);
                for (std::uint32_t b = 0; b < 32; ++b)
                    for (std::uint32_t i = 0; i < 256; ++i)
                        if (memory()[b * 256 + i]) g_order[psm][n] = static_cast<std::uint8_t>(b);
                g_place[psm][g_order[psm][n]] = static_cast<std::uint8_t>(n);
            }
    }
    std::memcpy(memory(), kept.data(), 8192);
}

template <typename F>
void each_block(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1, F f) {
    const Grain &g = grain(psm);
    const std::uint32_t pages_per_row = std::max(1u, bw * 64 >> g.page_x), across = g.page_x - g.block_x, down = g.page_y - g.block_y;
    const std::uint32_t first = x0 >> g.block_x, last = (x1 + g.block_w - 1) >> g.block_x, left = (1u << across) - 1, top = (1u << down) - 1;
    for (std::uint32_t y = y0 >> g.block_y; y << g.block_y < y1; ++y) {
        const std::uint32_t row = bp + (y >> down) * pages_per_row * 32;
        const std::uint8_t *const order = g_order[psm] + ((y & top) << across);
        for (std::uint32_t x = first; x < last; ++x) f((row + (x >> across) * 32 + order[x & left]) & (kBlocks - 1));
    }
}

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
    h ^= v;
    h *= 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

std::uint64_t digest(const std::uint8_t *data, std::size_t bytes) {
    std::uint32_t h[4] = {0x9E3779B1u, 0x85EBCA77u, 0xC2B2AE3Du, 0x27D4EB2Fu};
    std::size_t o = 0;
#ifdef __ARM_NEON
    uint32x4_t v = vld1q_u32(h);
    const uint32x4_t k = vdupq_n_u32(0x9E3779B1u);
    for (; o + 16 <= bytes; o += 16) {
        if (!(o & 31u)) __builtin_prefetch(data + o + 192);
        v = vmlaq_u32(vreinterpretq_u32_u8(vld1q_u8(data + o)), v, k);
    }
    vst1q_u32(h, v);
#else
    for (; o + 16 <= bytes; o += 16) {
        std::uint32_t w[4];
        std::memcpy(w, data + o, 16);
        for (int k = 0; k < 4; ++k) h[k] = h[k] * 0x9E3779B1u + w[k];
    }
#endif
    for (; o + 4 <= bytes; o += 4) {
        std::uint32_t w;
        std::memcpy(&w, data + o, 4);
        h[0] = (h[0] ^ w) * 0x85EBCA77u;
    }
    const std::uint32_t a = (h[0] ^ (h[1] << 7 | h[1] >> 25)) * 0x85EBCA77u, b = (h[2] ^ (h[3] << 13 | h[3] >> 19)) * 0xC2B2AE3Du;
    return mix(static_cast<std::uint64_t>(a) << 32 | b, bytes);
}

std::uint64_t fingerprint(const std::uint8_t *data, std::size_t bytes) {
    if (bytes <= 2048) return digest(data, bytes);
    std::uint64_t h = bytes;
    const std::size_t step = bytes / 8 / 16;
    for (std::size_t i = 0; i < 17; ++i) {
        std::uint64_t v;
        const std::size_t off = i * 7 < step ? i * 7 : (i * 7) % step;
        std::memcpy(&v, data + (i < 16 ? i * step + off : bytes / 8 - 1) * 8, 8);
        h = mix(h, v);
    }
    return h;
}

constexpr std::size_t kPiece = 512;
struct Known {
    std::size_t bytes = 0;
    std::uint64_t places = 0, all = 0;
    std::uint32_t when = 0, next = 0;
    std::vector<std::uint32_t> pieces;
};
std::unordered_map<const std::uint8_t *, Known> g_known;
std::atomic<std::uint32_t> g_look_again{1};

std::uint64_t contents(const std::uint8_t *data, std::size_t bytes, std::uint64_t places, bool lasting, std::uint32_t &share) {
    share = 512;
    if (bytes <= 2048) return places;
    const std::uint32_t now = g_look_again.load(std::memory_order_acquire);
    if (g_known.size() > 4096) g_known.clear();
    Known one, &k = lasting ? g_known[data] : one;
    const std::size_t pieces = (bytes + kPiece - 1) / kPiece;
    const auto piece = [&](std::size_t n) { return static_cast<std::uint32_t>(digest(data + n * kPiece, std::min(kPiece, bytes - n * kPiece)) >> 16); };
    bool same = k.bytes == bytes && k.places == places && k.when == now;
    for (std::size_t n = 0; same && n < (pieces + 63) / 64; ++n) {
        same = piece(k.next) == k.pieces[k.next];
        if (++k.next >= pieces) k.next = 0;
    }
    if (same) {
        share = static_cast<std::uint32_t>((pieces + 63) / 64 * 512 / pieces);
        return k.all;
    }
    k.bytes = bytes, k.places = places, k.when = now;
    k.pieces.resize(pieces);
    std::uint64_t h = bytes;
    for (std::size_t n = 0; n < pieces; ++n) h = mix(h, k.pieces[n] = piece(n));
    return k.all = h;
}

struct Looked {
    const std::uint8_t *data = nullptr;
    std::size_t bytes = 0;
    std::uint64_t print = 0, inside = 0;
    std::uint32_t known = 0;
    std::uint32_t since = 0, share = 0;
} g_looked[1024];
std::uint32_t g_known_number = 0;

std::uint64_t look_at(const std::uint8_t *data, std::size_t bytes, std::uint64_t &print, bool in_place) {
    if (!in_place || !g_known_number || data < g_ram || data + bytes > g_ram + kRamSize) {
        std::uint32_t share;
        print = fingerprint(data, bytes);
        return contents(data, bytes, print, in_place, share);
    }
    const std::uint32_t at = static_cast<std::uint32_t>(data - g_ram);
    Looked &l = g_looked[((at >> 4) * 2654435761u ^ static_cast<std::uint32_t>(bytes) * 0x9E3779B1u) >> 22];
    if (l.data == data && l.bytes == bytes && l.known && beside::untouched(at, static_cast<std::uint32_t>(bytes), l.known)) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        static const bool truth = std::getenv("PS2_KNOWN_TRUTH");
        if (truth) {
            static std::uint64_t right = 0, wrong = 0;
            const std::uint64_t p = fingerprint(data, bytes);
            std::uint32_t share;
            const bool same = p == l.print && contents(data, bytes, p, false, share) == l.inside;
            ++(same ? right : wrong);
            if (!same && wrong < 20) std::fprintf(stderr, "[known] frame %llu: the image at %08X, %zu bytes, is another one now (looked at for %u, this is %u)\n", static_cast<unsigned long long>(frame_count()), at, bytes, l.known, g_known_number);
            if ((right + wrong) % 5000 == 0) std::fprintf(stderr, "[known] images as they were %llu, changed without a word %llu\n", static_cast<unsigned long long>(right), static_cast<unsigned long long>(wrong));
        }
#endif
        print = l.print;
        return l.inside;
    }
    if (l.data != data || l.bytes != bytes || l.known || !beside::untouched(at, static_cast<std::uint32_t>(bytes), l.since)) l = {data, bytes, 0, 0, 0, g_known_number, 0};
    std::uint32_t share;
    print = l.print = fingerprint(data, bytes);
    l.inside = contents(data, bytes, print, true, share);
    if ((l.share += share) >= 512) l.known = l.since;
    return l.inside;
}

struct Upload {
    const std::uint8_t *data = nullptr;
    std::size_t bytes = 0;
    std::uint64_t buf = 0, pos = 0, reg = 0, print = 0, hash = 0;
    std::uint32_t owned = 0;
    std::uint32_t born = 0, looked = 0;
    std::vector<std::uint8_t> copy;
    std::uint32_t film = 0, serial = 0, blocks = 0;
    std::uint32_t used = 0;
    bool lasting() const { return !copy.empty() || film; }
};

std::vector<Upload> g_uploads(1);
std::vector<std::uint32_t> g_free_uploads;
std::vector<std::uint32_t> g_waiting;
std::uint32_t g_tag[kBlocks];
std::uint32_t g_pending[kBlocks];
std::uint8_t g_drawn[kBlocks];
std::uint8_t g_meant[kBlocks];
std::uint32_t g_serial = 1;
std::uint32_t g_memory_serial = 1;
std::uint32_t g_shapes = 1;
std::uint32_t g_page_tag[kBlocks / 32];

constexpr std::uint32_t kTagStep = 0x9E3779B1u;
struct Weights {
    std::uint32_t of[32] = {}, all = 0, steps = 0;
    constexpr Weights() {
        std::uint32_t h = 0x2545F491u;
        for (std::uint32_t k = 0; k < 32; ++k) {
            h ^= h << 13, h ^= h >> 17, h ^= h << 5;
            of[k] = h | 1u;
            all += of[k], steps += of[k] * k;
        }
    }
};
constexpr Weights kWeights;

std::uint32_t g_done_with = 0;
struct Seen {
    std::uint32_t slot, picture;
};
std::vector<Seen> g_seen;
std::uint32_t g_building = 1;

void film_over(Upload &u) {
    if (u.film) g_seen.push_back({u.film - 1, u.used});
    u.film = 0;
}

void release_pending(std::uint32_t b) {
    if (const std::uint32_t u = g_pending[b]) {
        g_pending[b] = 0;
        if (!--g_uploads[u].owned) {
            ++g_done_with;
            film_over(g_uploads[u]);
        }
    }
}

void store_block(const Upload &u, std::uint32_t b) {
    const std::uint32_t dbp = field(u.buf, 32, 14), dbw = field(u.buf, 48, 6), psm = field(u.buf, 56, 6);
    const std::uint32_t x0 = field(u.pos, 32, 11), y0 = field(u.pos, 48, 11), w = field(u.reg, 0, 12), h = field(u.reg, 32, 12);
    const Grain g = grain(psm);
    const std::uint32_t across = g.page_x - g.block_x, pages_per_row = std::max(1u, dbw * 64 >> g.page_x), from_start = (b - dbp) & (kBlocks - 1);
    const std::uint32_t page = from_start / 32, in_page = g_place[psm][from_start % 32], row_of = page < pages_per_row ? 0 : page / pages_per_row;
    const std::uint32_t left = (((page - row_of * pages_per_row) << across) + (in_page & ((1u << across) - 1))) << g.block_x, top = row_of * g.page_h + (in_page >> across << g.block_y);
    g_stats.stored += 256;
    const std::uint8_t *const data = u.data;
    const std::uint32_t bits = psm == PSMCT32 ? 32 : psm == PSMT8 ? 8 : psm == PSMT4 ? 4 : 0, row = w * bits / 8;
    if (bits && left >= x0 && top >= y0 && left + g.block_w <= x0 + w && top + g.block_h <= y0 + h && !(bits == 4 && ((left - x0) | w) & 1)) {
        block::write(bits, memory() + b * 256, data + static_cast<std::size_t>(top - y0) * row + static_cast<std::size_t>(left - x0) * bits / 8, row);
        return;
    }
    const std::uint32_t from_x = std::max(left, x0), to_x = std::min(left + g.block_w, x0 + w), from_y = std::max(top, y0), to_y = std::min(top + g.block_h, y0 + h);
    if (bits && from_x < to_x && from_y < to_y && !(bits == 4 && ((from_x - x0) | w | from_x | to_x) & 1) && static_cast<std::size_t>(to_y - y0) * row <= u.bytes) {
        std::uint8_t *const at = memory() + b * 256;
        alignas(16) std::uint8_t rows[256];
        const std::size_t stride = g.block_w * bits / 8, bytes = (to_x - from_x) * bits / 8;
        block::read(bits, at, rows, stride);
        for (std::uint32_t y = from_y; y < to_y; ++y) {
            std::uint8_t *to = rows + (y - top) * stride + (from_x - left) * bits / 8;
            const std::uint8_t *from = data + static_cast<std::size_t>(y - y0) * row + static_cast<std::size_t>(from_x - x0) * bits / 8;
            for (const std::uint8_t *const end = from + bytes; from != end;) *to++ = *from++;
        }
        block::write(bits, at, rows, stride);
        return;
    }
    const std::size_t size = is_index4(psm) ? 0 : is_index8(psm) ? 1 : is_16(psm) || psm == PSMZ16 || psm == PSMZ16S ? 2 : psm == PSMCT24 || psm == PSMZ24 ? 3 : 4;
    for (std::uint32_t y = std::max(top, y0); y < std::min(top + g.block_h, y0 + h); ++y)
        for (std::uint32_t x = std::max(left, x0); x < std::min(left + g.block_w, x0 + w); ++x) {
            const std::size_t n = static_cast<std::size_t>(y - y0) * w + (x - x0), at = size ? n * size : n / 2;
            if (at + std::max<std::size_t>(size, 1) > u.bytes) return;
            std::uint32_t v = 0;
            std::memcpy(&v, data + at, std::max<std::size_t>(size, 1));
            if (!size) v = (v >> ((n & 1) * 4)) & 15u;
            write_pixel(psm, dbp, dbw, x & 2047u, y & 2047u, v);
        }
}

void drop(std::uint32_t id) {
    film_over(g_uploads[id]);
    g_uploads[id] = Upload{};
    g_free_uploads.push_back(id);
}

void sweep() {
    g_done_with = 0;
    std::erase_if(g_waiting, [](std::uint32_t id) {
        if (g_uploads[id].owned) return false;
        drop(id);
        return true;
    });
}

void settle(std::uint32_t b) {
    const std::uint32_t id = g_pending[b];
    if (!id) return;
    Upload &u = g_uploads[id];
    if (u.looked != g_frame) {
        u.looked = g_frame;
        ++g_stats.uploads_done;
        if (!u.lasting() && fingerprint(u.data, u.bytes) != u.print) remark("an image changed before it was used", u.buf, u.reg);
    }
    store_block(u, b);
    release_pending(b);
}

void settle_area(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1) {
    PS2_SPAN(g_drawing, kCarryOut);
    each_block(psm, bp, bw, x0, y0, x1, y1, settle);
}

struct Incoming {
    bool active = false;
    Upload u;
    std::size_t want = 0;
} g_incoming;

struct Target {
    Handle handle = 0;
    bool depth = false;
    enum { kCurrent, kMeant, kAll } stale = kCurrent;
    std::uint32_t stale_from = 0;
    std::uint32_t bp = 0, bw = 0, psm = 0, width = 0, height = 0, used = 0;
    std::uint32_t lines = 0;
    std::uint32_t shape = 0;
    std::uint32_t changed = 0, seen = 0, displayed = 0;
    std::uint32_t odd = 0;
    std::uint32_t marked_to = 0;
};
std::uint32_t g_changes = 0;
constexpr std::uint32_t kTargets = 48;
Target g_targets[kTargets];
Target *g_color = nullptr, *g_depth = nullptr;
std::uint32_t g_bound_height = 0;
struct Where {
    std::uint32_t frame, zbuf, offset[2];
    bool operator==(const Where &) const = default;
};
Where g_bound{~0u, ~0u, {}};
void lose(const Target *t) {
    if (g_color == t) g_color = nullptr, g_bound.frame = ~0u;
    if (g_depth == t) g_depth = nullptr, g_bound.zbuf = ~0u;
}

std::uint32_t index_of(const Target *t) { return static_cast<std::uint32_t>(t - g_targets); }
std::uint8_t g_colours[kTargets];
std::uint32_t g_colour_count = 0;
void count_colours() {
    g_colour_count = 0;
    for (const Target &t : g_targets)
        if (t.handle && !t.depth) g_colours[g_colour_count++] = static_cast<std::uint8_t>(index_of(&t));
}

void hand(std::uint32_t b, std::uint8_t to) {
    if (g_drawn[b] == to) return;
    if (g_drawn[b]) g_targets[g_drawn[b] - 1].marked_to = 0;
    g_drawn[b] = to;
}

void mark(Target &t, std::uint32_t height) {
    if (height <= t.marked_to) return;
    const std::uint8_t mine = static_cast<std::uint8_t>(index_of(&t) + 1);
    const auto take = [mine](std::uint32_t b) {
        if (g_drawn[b] == mine) return;
        release_pending(b);
        hand(b, mine);
        g_meant[b] = 0;
    };
    const Grain &g = grain(t.psm);
    const std::uint32_t lines = std::min(height, t.height), rows = lines >> g.page_y, across = std::max(1u, t.bw * 64u >> g.page_x);
    std::uint32_t done = 0;
    if (!(t.bp & 31u) && g.page_w == 64 && t.bp + rows * across * 32 <= kBlocks) {
        const std::uint32_t all = mine * 0x01010101u;
        for (std::uint32_t b = t.bp, end = t.bp + rows * across * 32; b < end; b += 32) {
            std::uint32_t is[8];
            std::memcpy(is, g_drawn + b, 32);
            std::uint32_t other = 0;
            for (const std::uint32_t four : is) other |= four ^ all;
            if (!other) continue;
            const std::uint32_t was = is[0];
            other = was ^ (was << 8 | was >> 24);
            for (const std::uint32_t four : is) other |= four ^ was;
            for (std::uint32_t k = 0; k < 32; k += 4) other |= g_pending[b + k] | g_pending[b + k + 1] | g_pending[b + k + 2] | g_pending[b + k + 3];
            if (!other) {
                if (was) g_targets[(was & 255u) - 1].marked_to = 0;
                std::memset(g_drawn + b, mine, 32);
                std::memset(g_meant + b, 0, 32);
                continue;
            }
            for (std::uint32_t k = 0; k < 32; ++k) take(b + k);
        }
        done = rows << g.page_y;
    }
    if (done < lines) each_block(t.psm, t.bp, t.bw, 0, done, t.width, lines, take);
    t.marked_to = height;
}

#if defined(PS2_VITA) || defined(PS2_PLAIN)
constexpr bool told = false;
#else
const bool told = std::getenv("PS2_FAST_TARGETS") != nullptr;
#endif

void forget_rests(std::uint32_t target);
void forget_screen(const Target *t);

void unmark(const Target &t) {
    const std::uint8_t mine = static_cast<std::uint8_t>(index_of(&t) + 1);
    const std::uint32_t all = mine * 0x01010101u;
    for (std::uint8_t *const marks : {g_drawn, g_meant})
        for (std::uint32_t b = 0; b < kBlocks; b += 8) {
            std::uint32_t two[2];
            std::memcpy(two, marks + b, 8);
            two[0] ^= all, two[1] ^= all;
            if (!(((two[0] - 0x01010101u) & ~two[0] & 0x80808080u) | ((two[1] - 0x01010101u) & ~two[1] & 0x80808080u))) continue;
            for (std::uint32_t k = b; k < b + 8; ++k)
                if (marks[k] == mine) marks[k] = 0;
        }
}

void forget(Target &t) {
    if (!t.handle) return;
    forget_rests(index_of(&t));
    if (told) std::fprintf(stderr, "[targets] frame %u: %03X width %u %s given up, used in %u, shown in %u\n", g_frame, t.bp / 32, t.bw * 64, t.depth ? "depth" : "colour", t.used, t.displayed);
    unmark(t);
    g_gpu->free_target(t.handle);
    lose(&t);
    forget_screen(&t);
    t = Target{};
    count_colours();
}

Target *find_target(bool depth, std::uint32_t bp, std::uint32_t bw) {
    for (Target &t : g_targets)
        if (t.handle && t.depth == depth && t.bp == bp && t.bw == bw) return &t;
    return nullptr;
}

void unbind() {
    g_color = g_depth = nullptr;
    g_bound.frame = g_bound.zbuf = ~0u;
}

void flush();
void copy_target(Target &from, Handle to);
void paste(Target &t, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, const std::uint32_t *rgba);
bool tracing();
std::atomic<std::uint32_t> g_eighths_wanted{8};
std::uint32_t g_eighths = 8;
std::uint32_t lines_of(std::uint32_t width, std::uint32_t height) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool half = std::getenv("PS2_HALF_LINES");
#else
    constexpr bool half = false;
#endif
    if (width < 512) return height;
    if (height >= 400) return height * g_eighths / 8;
    return height >= 200 && height <= 256 && !half ? height * 2 : height;
}

void remake(Target &t, std::uint32_t lines) {
    const Handle other = g_gpu->target(t.width, t.height, t.depth, lines);
    if (!other) return;
    ++g_stats.targets;
    t.shape = ++g_shapes;
    if (!t.depth) copy_target(t, other);
    lose(&t);
    g_gpu->free_target(t.handle);
    t.handle = other;
    t.lines = lines;
}

Target *take_target(bool depth, std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, std::uint32_t height, std::uint32_t lines = 0) {
    const auto shape = [psm](Target &t) {
        if (t.stale != Target::kCurrent && grain(t.psm).page_h != grain(psm).page_h) t.stale_from = 0;
        t.psm = psm;
    };
    if (Target *const t = depth ? g_depth : g_color; t && t->bp == bp && t->bw == bw && t->height >= std::min((height + 31u) & ~31u, 1024u) && t->lines >= lines) {
        shape(*t);
        t->used = g_frame;
        return t;
    }
    PS2_SPAN(g_drawing, kTarget);
    Target *t = find_target(depth, bp, bw);
    height = std::min((height + 31u) & ~31u, 1024u);
    if (t && t->height < height) {
        const Handle bigger = g_gpu->target(t->width, height, depth, std::max(lines, lines_of(t->width, height)));
        ++g_stats.targets;
        t->shape = ++g_shapes;
        if (!depth) copy_target(*t, bigger);
        lose(t);
        g_gpu->free_target(t->handle);
        t->handle = bigger;
        t->height = height;
        t->lines = std::max(lines, lines_of(t->width, height));
    }
    if (t && t->lines < lines) remake(*t, lines);
    if (!t && depth) {
        const std::uint32_t rows = std::max(lines, lines_of(bw * 64, height));
        for (Target &c : g_targets)
            if (c.handle && c.depth && c.bw == bw && c.height == height && c.lines == rows && c.used + 2 < g_frame && &c != g_depth && (!t || c.used < t->used)) t = &c;
        if (t) {
            if (told) std::fprintf(stderr, "[targets] frame %u: %03X %ux%u depth moves to %03X\n", g_frame, t->bp / 32, t->width, t->height, bp / 32);
            unmark(*t);
            lose(t);
            t->bp = bp, t->psm = psm;
            t->stale = Target::kCurrent, t->stale_from = t->marked_to = 0;
            t->shape = ++g_shapes;
            g_gpu->anew(t->handle);
            ++g_stats.moved;
        }
    }
    if (!t) {
        for (Target &c : g_targets)
            if (!c.handle) { t = &c; break; }
        if (!t) {
            for (Target &c : g_targets)
                if (&c != g_color && &c != g_depth && (!t || c.used < t->used)) t = &c;
            forget(*t);
        }
        t->depth = depth;
        t->bp = bp;
        t->bw = bw;
        t->width = bw * 64;
        t->height = height;
        t->lines = std::max(lines, lines_of(t->width, height));
        t->handle = g_gpu->target(t->width, t->height, depth, t->lines);
        if (told) std::fprintf(stderr, "[targets] frame %u: %03X %ux%u format %X %s made\n", g_frame, bp / 32, t->width, t->height, psm, depth ? "depth" : "colour");
        ++g_stats.targets;
        t->shape = ++g_shapes;
        count_colours();
        t->stale = !depth && g_frame < g_started + 4 ? Target::kAll : Target::kCurrent;
    }
    shape(*t);
    t->used = g_frame;
    return t;
}

void refresh(Target &t, std::uint32_t height) {
    if (t.stale == Target::kCurrent || height <= t.stale_from) return;
    PS2_SPAN(g_drawing, kRefresh);
    const bool all = t.stale == Target::kAll;
    const std::uint8_t mine = static_cast<std::uint8_t>(index_of(&t) + 1);
    const Grain g = grain(t.psm);
    const std::uint32_t from = t.stale_from / g.block_h * g.block_h;
    height = std::min((height + g.block_h - 1) / g.block_h * g.block_h, t.height);
    t.stale_from = height;
    if (height == t.height) t.stale = Target::kCurrent;
    struct { std::uint32_t x = 0, y = 0, width = 0, height = 0; } piece;
    const auto take_over = [&] {
        if (!piece.width) return;
        static std::vector<std::uint32_t> pixels;
        pixels.resize(static_cast<std::size_t>(piece.width) * piece.height);
        for (std::uint32_t y = 0; y < piece.height; ++y)
            for (std::uint32_t x = 0; x < piece.width; ++x) {
                std::uint32_t c = read_pixel(t.psm, t.bp, t.bw, piece.x + x, piece.y + y);
                if (is_16(t.psm)) c = ((c & 31u) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9) | ((c & 0x8000u) << 16);
                pixels[static_cast<std::size_t>(y) * piece.width + x] = c;
            }
        if (tracing()) std::fprintf(stderr, "[refresh] %llu target %03X width %u format %X: %ux%u at %u,%u\n", static_cast<unsigned long long>(frame_count()), t.bp / 32, t.width, t.psm, piece.width, piece.height, piece.x, piece.y);
        ++g_stats.refreshes;
        g_stats.refreshed += piece.width * piece.height;
        t.changed = ++g_changes;
        paste(t, piece.x, piece.y, piece.width, piece.height, pixels.data());
        piece.width = 0;
    };
    for (std::uint32_t y = from; y < height; y += g.block_h) {
        std::uint32_t x = 0, first = 0, count = 0;
        const auto run = [&] {
            if (!count) return;
            if (piece.width != count || piece.x != first || piece.y + piece.height != y) {
                take_over();
                piece = {first, y, count, 0};
            }
            piece.height += g.block_h;
            count = 0;
        };
        each_block(t.psm, t.bp, t.bw, 0, y, t.width, y + 1, [&](std::uint32_t b) {
            if (g_drawn[b] != mine && (all || g_meant[b] == mine)) {
                settle(b);
                hand(b, mine);
                g_meant[b] = 0;
                if (!count) first = x;
                count += g.block_w;
            } else run();
            x += g.block_w;
        });
        run();
    }
    take_over();
}

struct Numbers {
    std::vector<std::uint32_t> now{0}, used{0}, spare;
    std::vector<std::uint16_t> times{0};
    std::uint32_t take() {
        std::uint32_t place = static_cast<std::uint32_t>(now.size());
        if (spare.empty()) now.push_back(0), used.push_back(0), times.push_back(0);
        else place = spare.back(), spare.pop_back();
        return now[place] = place | static_cast<std::uint32_t>(++times[place]) << 16;
    }
    void give(std::uint32_t number) {
        now[number & 0xFFFFu] = 0;
        spare.push_back(number & 0xFFFFu);
    }
    bool good(std::uint32_t number) const { return number && now[number & 0xFFFFu] == number; }
    void touch(std::uint32_t number) { used[number & 0xFFFFu] = g_frame; }
    std::uint32_t last(std::uint32_t number) const { return used[number & 0xFFFFu]; }
};

struct Texture {
    Handle handle = 0;
    std::uint32_t born = 0;
};
Numbers g_texture_numbers;
std::vector<Texture> g_texture(1);
std::unordered_map<std::uint64_t, std::uint32_t> g_textures;

struct Palette {
    std::uint32_t *gpu = nullptr;
    std::uint32_t colors = 0, number = 0;
    std::uint8_t least[17], most[17];
    std::uint32_t cpu[256] = {};
};
Numbers g_palette_numbers;
std::vector<std::unique_ptr<Palette>> g_palette(1);
std::unordered_map<std::uint64_t, std::uint32_t> g_palettes;
Palette *palette(std::uint32_t number) { return g_palette[number & 0xFFFFu].get(); }

struct Slot {
    std::uint32_t palette = 0;
    std::uint32_t row = 0;
    bool drawn = false;
};
struct Loaded {
    Slot slots[32];
    std::uint32_t whole = 0;
    std::uint32_t over = 0;
    Slot at(std::uint32_t i) const { return i < 16 && whole && !(over >> i & 1u) ? Slot{whole, i, false} : slots[i & 31u]; }
    std::uint32_t all() const { return over ? 0 : whole; }
    void spread() {
        for (std::uint32_t i = 0; i < 16; ++i) slots[i] = at(i);
        if (over) whole = over = 0;
    }
} g_clut;

std::uint32_t expand16(std::uint32_t c, std::uint64_t texa) {
    const std::uint32_t a = (c & 0x8000u) ? field(texa, 32, 8) : (field(texa, 15, 1) && !(c & 0x7FFFu)) ? 0u : field(texa, 0, 8);
    return ((c & 31u) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9) | (a << 24);
}
std::uint32_t expand24(std::uint32_t c, std::uint64_t texa) {
    c &= 0xFFFFFFu;
    return c | ((field(texa, 15, 1) && !c) ? 0u : field(texa, 0, 8)) << 24;
}

Palette *take_palette(std::uint64_t key, std::uint32_t colors, const std::uint32_t *rgba) {
    std::uint32_t &number = g_palettes[key];
    if (!number) {
        number = g_palette_numbers.take();
        const std::uint32_t place = number & 0xFFFFu;
        if (place == g_palette.size()) g_palette.emplace_back();
        if (!g_palette[place]) g_palette[place] = std::make_unique<Palette>();
        Palette *const p = g_palette[place].get();
        p->colors = colors, p->number = number;
        std::memset(p->cpu, 0, sizeof p->cpu);
        std::memcpy(p->cpu, rgba, colors * 4);
        std::memset(p->least, 255, sizeof p->least);
        std::memset(p->most, 0, sizeof p->most);
        for (std::uint32_t i = 0; i < colors; ++i)
            for (const std::uint32_t row : {i >> 4, 16u}) p->least[row] = std::min<std::uint8_t>(p->least[row], rgba[i] >> 24), p->most[row] = std::max<std::uint8_t>(p->most[row], rgba[i] >> 24);
        p->gpu = g_gpu->palette(colors, rgba);
        ++g_stats.palettes_made;
    }
    g_palette_numbers.touch(number);
    return palette(number);
}

struct Source {
    Handle handle = 0;
    const std::uint32_t *palette = nullptr;
    float scale[2] = {1, 1}, offset[2] = {0, 0};
    float width = 1, height = 1;
    std::uint32_t shift_x = 0, shift_y = 0;
    bool target = false;
    Target *from = nullptr;
    std::uint32_t texture = 0;
    std::uint32_t table = 0;
    std::uint64_t pages = 0;
    std::uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0, first = 0;
    std::uint8_t least = 0, most = 255;
};

struct Found {
    std::uint64_t tex0 = 0, clamp = 0, texa = 0, pages = 0;
    std::uint32_t texture = 0;
} g_found[512];

template <typename F>
void each_page(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1, F f) {
    const Grain &g = grain(psm);
    const std::uint32_t pages_per_row = std::max(1u, bw * 64 >> g.page_x), left = x0 >> g.page_x, right = (x1 - 1) >> g.page_x, top = y0 >> g.page_y, bottom = (y1 - 1) >> g.page_y;
    const bool split = bp & 31u;
    for (std::uint32_t y = top; y <= bottom; ++y)
        for (std::uint32_t x = left; x <= right; ++x) {
            const std::uint32_t page = (bp >> 5) + y * pages_per_row + x;
            f(page & (kBlocks / 32 - 1));
            if (split) f((page + 1) & (kBlocks / 32 - 1));
        }
}

std::uint64_t pages_of(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1) {
    const Grain &g = grain(psm);
    if ((((x1 - 1) >> g.page_x) - (x0 >> g.page_x) + 1) * (((y1 - 1) >> g.page_y) - (y0 >> g.page_y) + 1) > 24) return 0;
    std::uint32_t a = 0x9E3779B1u, b = 0x85EBCA77u;
    each_page(psm, bp, bw, x0, y0, x1, y1, [&](std::uint32_t page) {
        const std::uint32_t t = g_page_tag[page];
        a = (a ^ t) * 0x9E3779B1u, b = (b + t ^ b >> 13) * 0x85EBCA77u;
    });
    return (static_cast<std::uint64_t>(a) << 32 | b) | 1u;
}

void forget_texture(std::uint32_t number, bool idle) {
    Texture &t = g_texture[number & 0xFFFFu];
    if (t.handle) g_gpu->free_texture(t.handle, idle);
    t = Texture{};
    g_texture_numbers.give(number);
}

void make_room() {
    std::vector<std::pair<std::uint32_t, std::uint64_t>> old;
    for (const auto &[k, number] : g_textures)
        if (number && g_texture_numbers.last(number) + 6 < g_frame) old.emplace_back(g_texture_numbers.last(number), k);
    std::sort(old.begin(), old.end());
    for (std::size_t i = 0; i < (old.size() + 1) / 2; ++i) {
        forget_texture(g_textures[old[i].second], true);
        g_textures.erase(old[i].second);
    }
}

bool assemble(std::uint32_t psm, std::uint32_t tbp, std::uint32_t tbw, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1, std::uint8_t *out, std::uint32_t stride) {
    if (psm != PSMCT32 && psm != PSMT8 && psm != PSMT4) return false;
    const Grain g = grain(psm);
    static std::vector<std::uint32_t> ids;
    ids.clear();
    bool good = true;
    each_block(psm, tbp, tbw, x0, y0, x1, y1, [&](std::uint32_t b) {
        const std::uint32_t id = g_pending[b];
        if (!id) good = false;
        else if (ids.empty() || ids.back() != id) ids.push_back(id);
    });
    if (!good) return false;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    const std::uint32_t bits = psm == PSMCT32 ? 32 : psm == PSMT8 ? 8 : 4, pages_per_row = std::max(1u, tbw * 64 / g.page_w);
    const auto place = [&](const Upload &u, std::int32_t &ox, std::int32_t &oy) {
        const std::uint32_t dbp = field(u.buf, 32, 14);
        if (field(u.buf, 56, 6) != psm || (dbp - tbp) % 32u) return false;
        const std::uint32_t pages = (dbp - tbp) / 32u;
        const std::uint32_t w = field(u.reg, 0, 12), x = field(u.pos, 32, 11);
        if (field(u.buf, 48, 6) != tbw && x + w > g.page_w) return false;
        if (field(u.buf, 48, 6) != tbw && field(u.pos, 48, 11) + field(u.reg, 32, 12) > g.page_h) return false;
        ox = static_cast<std::int32_t>(pages % pages_per_row * g.page_w + x);
        oy = static_cast<std::int32_t>(pages / pages_per_row * g.page_h + field(u.pos, 48, 11));
        return dbp >= tbp && (bits != 4 || !((ox | w) & 1));
    };
    std::int32_t ox, oy;
    for (const std::uint32_t id : ids)
        if (!place(g_uploads[id], ox, oy) || (!g_uploads[id].lasting() && fingerprint(g_uploads[id].data, g_uploads[id].bytes) != g_uploads[id].print)) return false;
    for (const std::uint32_t id : g_waiting) {
        if (!std::binary_search(ids.begin(), ids.end(), id)) continue;
        const Upload &u = g_uploads[id];
        place(u, ox, oy);
        const std::uint32_t w = field(u.reg, 0, 12), h = field(u.reg, 32, 12), row = w * bits / 8;
        const std::uint8_t *const data = u.data;
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint32_t ty = static_cast<std::uint32_t>(oy) + y;
            if (ty >= y1 || static_cast<std::uint32_t>(ox) * bits / 8 >= stride) continue;
            const std::uint32_t at = static_cast<std::uint32_t>(ox) * bits / 8;
            std::memcpy(out + static_cast<std::size_t>(ty) * stride + at, data + static_cast<std::size_t>(y) * row, std::min(row, stride - at));
        }
    }
    return true;
}

bool g_far = false;

Handle make_texture(const State &s, std::uint32_t psm, std::uint32_t tbp, std::uint32_t tbw, std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1, std::uint32_t w, std::uint32_t h) {
    PS2_SPAN(g_drawing, kTexture);
    const Grain g = grain(psm);
    const bool index8 = is_index8(psm), index4 = is_index4(psm);
    const std::uint32_t bits = index4 ? 4 : index8 ? 8 : 32;
    const std::uint32_t full_w = (std::max(w, x1) + g.block_w - 1) / g.block_w * g.block_w, full_h = (std::max(h, y1) + g.block_h - 1) / g.block_h * g.block_h, stride = full_w * bits / 8;
    static std::vector<std::uint8_t> pixels;
    pixels.assign(static_cast<std::size_t>(stride) * full_h + 16, 0);
    if (!assemble(psm, tbp, tbw, x0, y0, x1, y1, pixels.data(), stride)) {
        settle_area(psm, tbp, tbw, x0, y0, x1, y1);
        if (psm == PSMCT32 || psm == PSMT8 || psm == PSMT4) {
            std::uint32_t bx = x0 / g.block_w, by = y0 / g.block_h;
            const std::uint32_t first = bx;
            each_block(psm, tbp, tbw, x0, y0, x1, y1, [&](std::uint32_t b) {
                block::read(bits, memory() + b * 256, pixels.data() + static_cast<std::size_t>(by) * g.block_h * stride + static_cast<std::size_t>(bx) * g.block_w * bits / 8, stride);
                if (++bx * g.block_w >= x1) bx = first, ++by;
            });
        } else {
            for (std::uint32_t y = y0; y < y1; ++y)
                for (std::uint32_t x = x0; x < x1; ++x) {
                    std::uint32_t v = read_pixel(psm, tbp, tbw, x, y);
                    if (index4) pixels[static_cast<std::size_t>(y) * stride + x / 2] |= static_cast<std::uint8_t>(v << ((x & 1) * 4));
                    else if (index8) pixels[static_cast<std::size_t>(y) * stride + x] = static_cast<std::uint8_t>(v);
                    else {
                        if (psm == PSMCT24 || psm == PSMZ24) v = expand24(v, s.texa);
                        else if (is_16(psm)) v = expand16(v, s.texa);
                        std::memcpy(&pixels[static_cast<std::size_t>(y) * stride + x * 4], &v, 4);
                    }
                }
        }
    }
    const Format format = index4 ? Format::Index4 : index8 ? Format::Index8 : Format::Rgba8;
    Handle made = g_gpu->texture(format, w, h, pixels.data(), stride, g_far);
    if (!made) {
        make_room();
        made = g_gpu->texture(format, w, h, pixels.data(), stride, g_far);
    }
    return made;
}

struct alignas(16) Registers {
    std::uint64_t tex0, clamp, tex1, alpha, test, fba, scissor, frame, zbuf;
    std::uint32_t attributes, modes;
    std::uint64_t texa, fogcol;
};
static_assert(sizeof(Registers) == 96);
void put_registers(Registers &to, const Registers &from) { copy_lines<sizeof(Registers)>(&to, &from); }

struct Batch {
    bool open = false;
    std::uint32_t vertices = 0;
    const Draw *draw = &own, *second = &own_second;
    Each each;
    bool twice = false;
    std::uint32_t covered = 0;
    std::uint32_t alpha_least = 255, alpha_most = 0;
    bool self = false, itself = true, copied = false;
    Handle copy = 0;
    Draw own, own_second;
    void seen(std::uint32_t least, std::uint32_t most) { alpha_least = std::min(alpha_least, least), alpha_most = std::max(alpha_most, most); }
    void begin() {
        open = true;
        vertices = covered = alpha_most = 0;
        alpha_least = 255;
        itself = true;
        each.indices = 0;
    }
} g_batch;

Registers g_now;
Where g_now_where;
std::uint32_t g_now_serial = 0;
bool g_prepared = false, g_skip = false, g_smooth = true;
struct { std::uint32_t to, width, picture; Handle from; } g_depths_copied = {};
bool g_toning = false;
std::uint32_t g_drawn_frame = 0;
std::uint64_t g_shown_frame = 0;
std::uint32_t g_tone_page = 0;
Target *g_on_screen = nullptr;
std::uint32_t g_last_frame = 0;
bool g_trade_due = false;

void trade(std::uint32_t bp, std::uint32_t bw) {
    g_trade_due = false;
    Target *const t = find_target(false, bp, bw);
    if (!t || t != g_on_screen || t->changed != t->seen) return;
    for (Target &o : g_targets) {
        if (&o == t || !o.handle || o.depth || o.bw != bw || o.height != t->height || o.lines != t->lines || o.displayed + 60 < g_frame || o.changed > t->changed) continue;
        flush();
        lose(t), lose(&o);
        std::swap(o.handle, t->handle);
        o.psm = t->psm;
        o.changed = t->changed, o.seen = t->seen;
        o.stale = t->stale, o.stale_from = t->stale_from;
        t->stale = Target::kCurrent;
        o.shape = ++g_shapes, t->shape = ++g_shapes;
        o.used = g_frame;
        o.marked_to = 0;
        mark(o, t->marked_to ? t->marked_to : t->height);
        g_on_screen = &o;
        ++g_stats.trades;
        return;
    }
}

void forget_screen(const Target *t) {
    if (g_on_screen == t) g_on_screen = nullptr;
}

void note_copied(const Target &t, std::uint32_t scenes);

void look_at_itself(Batch &b) {
    PixelKey &k = b.own.pixel;
    k.own = b.itself && !b.each.stream && !b.each.view && !b.copied;
    if (k.own) {
        b.own.texture = 0;
        k.clamp = 0;
    } else if (b.copied || (b.copy = g_gpu->renew(g_color->handle))) {
        if (!b.copied) note_copied(*g_color, 1);
        b.copied = true;
        b.own.texture = b.copy;
    } else {
        static Target copy;
        Target *const color = g_color, *const depth = g_depth;
        if (copy.handle && (copy.width != color->width || copy.height != color->height || copy.lines != color->lines)) {
            g_gpu->free_target(copy.handle);
            copy = Target{};
        }
        if (!copy.handle) {
            copy.width = color->width;
            copy.height = color->height;
            copy.lines = color->lines;
            copy.handle = g_gpu->target(copy.width, copy.height, false, copy.lines);
        }
        copy_target(*color, copy.handle);
        g_gpu->bind(color->handle, depth ? depth->handle : 0);
        g_color = color;
        g_depth = depth;
        b.copied = true;
        note_copied(*color, 2);
        b.own.texture = b.copy = copy.handle;
    }
    b.own_second.texture = b.own.texture;
    b.own_second.pixel.own = k.own;
}

void flush_now() {
    Batch &b = g_batch;
    b.open = false;
    Each &r = b.each;
    if (!r.indices) return;
    r.covers = g_color && b.covered > (g_color->width - 1) * 16u && !b.draw->pixel.scissor;
    r.across = static_cast<std::uint16_t>((b.covered + 15u) / 16u);
    r.alpha_least = static_cast<std::uint8_t>(std::min(b.alpha_least, b.alpha_most)), r.alpha_most = static_cast<std::uint8_t>(b.alpha_most);
    if (b.self) look_at_itself(b);
    if (g_color) g_color->changed = ++g_changes;
    const Draw &d = *b.draw;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (tracing() && r.view && r.view->look == Look::Lamps) {
        const auto &l = r.view->light;
        std::fprintf(stderr, "[lamps] alpha: %.2f, with the lamps %.2f %.2f %.2f %.2f, gleam %.2f %.2f %.2f %.2f, at most %.2f; colour %.1f %.1f %.1f at most %.1f\n", static_cast<double>(l[3][3]), static_cast<double>(l[4][3]), static_cast<double>(l[5][3]), static_cast<double>(l[6][3]), static_cast<double>(l[7][3]),
                     static_cast<double>(l[11][3]), static_cast<double>(l[12][3]), static_cast<double>(l[13][3]), static_cast<double>(l[14][3]), static_cast<double>(l[15][3]), static_cast<double>(l[3][0]), static_cast<double>(l[3][1]), static_cast<double>(l[3][2]), static_cast<double>(l[15][0]));
    }
#endif
    if (tracing()) std::fprintf(stderr, "[batch] %u triangles%s texture %u target %03X; alpha %u..%u, of the texture %u..%u, wanted %.1f..%.1f%s\n", r.indices / 3, r.stream ? " of strips" : r.view ? " of models" : "", d.texture, g_color ? g_color->bp / 32 : 0,
                                r.alpha_least, r.alpha_most, d.texture_least, d.texture_most, static_cast<double>(d.alpha_low) * 255, static_cast<double>(d.alpha_high) * 255, d.pixel.alpha_test ? "" : " (no test)");
    g_gpu->draw(d, r);
    ++g_stats.batches;
    if (b.twice) {
        g_gpu->draw(*b.second, r);
        ++g_stats.batches;
    }
}
void flush() {
    if (g_batch.open) flush_now();
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
void dump(Target *t) {
    static const char *const prefix = std::getenv("PS2_FAST_DUMP");
    static int count = 0;
    if (!prefix || !t || t->depth || count >= 400) return;
    std::vector<std::uint32_t> p(static_cast<std::size_t>(t->width) * t->height);
    g_gpu->read(t->handle, 0, 0, t->width, t->height, p.data());
    char name[256];
    std::snprintf(name, sizeof name, "%s%03d_%03X_%u.ppm", prefix, count++, t->bp / 32, t->bw);
    if (std::FILE *f = std::fopen(name, "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", t->width, t->height);
        for (const std::uint32_t c : p) std::fwrite(&c, 1, 3, f);
        std::fclose(f);
    }
}
#else
void dump(Target *) {}
#endif

bool tracing() {
#if defined(PS2_VITA) || defined(PS2_PLAIN)
    return false;
#else
    static const char *const at = std::getenv("PS2_FAST_TRACE");
    static const std::uint64_t frame = at ? std::strtoull(at, nullptr, 10) : 0;
    return at && frame_count() - frame < (std::getenv("PS2_FAST_FRAMES") ? std::strtoull(std::getenv("PS2_FAST_FRAMES"), nullptr, 10) : 2);
#endif
}

void bind(Target *color, Target *depth) {
    if (color == g_color && (depth == g_depth || !depth)) return;
    flush();
    dump(g_color);
    g_gpu->bind(color ? color->handle : 0, depth ? depth->handle : 0);
    ++g_stats.binds;
    g_color = color;
    g_depth = depth;
    g_bound.frame = g_bound.zbuf = ~0u;
}

void quad(std::uint32_t width, std::uint32_t height, Draw &d) {
    std::uint32_t first_vertex = 0, first_index = 0;
    GpuVertex *v = g_gpu->vertices(4, first_vertex);
    std::uint16_t *i = g_gpu->indices(6, first_index);
    if (!v || !i) return;
    for (int k = 0; k < 4; ++k) {
        v[k] = GpuVertex{static_cast<std::uint16_t>((k & 1) ? width * 16 : 0), static_cast<std::uint16_t>((k & 2) ? height * 16 : 0), 0.0f, 128, 128, 128, 128, (k & 1) ? 1.0f : 0.0f, (k & 2) ? 1.0f : 0.0f, 1.0f, 0, {}};
    }
    static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
    std::memcpy(i, order, sizeof order);
    d.scale[0] = d.scale[1] = 1.0f / 16.0f;
    d.texture_scale[0] = d.texture_scale[1] = 1.0f;
    d.first_vertex = first_vertex;
    d.first_index = first_index;
    d.indices = 6;
    g_gpu->draw(d);
    ++g_stats.batches;
}

void copy_target(Target &from, Handle to) {
    flush();
    g_gpu->bind(to, 0);
    unbind();
    Draw d;
    d.pixel.texture = 1;
    d.pixel.function = 1;
    d.pixel.texture_alpha = 1;
    d.pixel.write_rgb = d.pixel.write_a = 1;
    d.texture = from.handle;
    d.from_target = d.covers = d.pixel.straight = d.edge[0] = d.edge[1] = true;
    quad(from.width, from.height, d);
}

void paste(Target &t, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, const std::uint32_t *rgba) {
    flush();
    const Handle image = g_gpu->texture(Format::Rgba8, width, height, rgba, width * 4);
    if (!image) return;
    g_gpu->bind(t.handle, 0);
    unbind();
    Draw d;
    d.pixel.texture = 1;
    d.pixel.function = 1;
    d.pixel.texture_alpha = 1;
    d.pixel.write_rgb = d.pixel.write_a = 1;
    d.texture = image;
    d.offset[0] = static_cast<float>(x);
    d.offset[1] = static_cast<float>(y);
    d.pixel.straight = d.edge[0] = d.edge[1] = true;
    if (t.width == 64 && t.height == 32) d.scissor[0] = 1;
    quad(width, height, d);
    g_gpu->free_texture(image, false);
}

std::uint32_t spare_lines(const Target &t) { return t.width < 512 ? 0 : t.height <= 256 ? 1 : 2; }

bool find_source(const State &s, const Context &c, Source &out, int wms, int wmt) {
    PS2_SPAN(g_drawing, kSource);
    const std::uint64_t tex0 = c.tex0;
    const std::uint32_t tbp = field(tex0, 0, 14), tbw = field(tex0, 14, 6), psm = field(tex0, 20, 6);
    const std::uint32_t tw = std::min(field(tex0, 26, 4), 10u), th = std::min(field(tex0, 30, 4), 10u), w = 1u << tw, h = 1u << th;
    const std::uint32_t csa = field(tex0, 56, 5);
    std::uint32_t x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (wms == 2) {
        x0 = std::min(field(c.clamp, 4, 10), w - 1);
        x1 = std::min(field(c.clamp, 14, 10) + 1, w);
        if (x1 <= x0) x0 = 0, x1 = w;
    }
    if (wmt == 2) {
        y0 = std::min(field(c.clamp, 24, 10), h - 1);
        y1 = std::min(field(c.clamp, 34, 10) + 1, h);
        if (y1 <= y0) y0 = 0, y1 = h;
    }
    const bool index8 = is_index8(psm), index4 = is_index4(psm);

    std::uint32_t first = ~0u;
    each_block(psm, tbp, tbw, x0, y0, x0 + 1, y0 + 1, [&](std::uint32_t b) { first = b; });
    if (g_drawn[first]) {
        Target &t = g_targets[g_drawn[first] - 1];
        if (!index8 && !index4 && t.bw == tbw && grain(t.psm).page_h == grain(psm).page_h) {
            const std::uint32_t pages = (tbp - t.bp) / 32u;
            out.shift_x = pages % std::max(1u, tbw) * 64u;
            out.shift_y = pages / std::max(1u, tbw) * grain(psm).page_h;
            flush();
            refresh(t, out.shift_y + y1);
            t.used = g_frame;
            out.handle = t.handle;
            out.width = static_cast<float>(t.width);
            out.height = static_cast<float>(t.height);
            out.scale[0] = static_cast<float>(w) / out.width;
            out.scale[1] = static_cast<float>(h) / out.height;
            out.offset[0] = static_cast<float>(out.shift_x) / out.width;
            out.offset[1] = static_cast<float>(out.shift_y) / out.height;
            if (t.depth) remark("depth used as a texture", tex0, t.bp);
            out.target = true;
            out.from = &t;
            return true;
        }
        remark("a drawn picture used in another format", tex0, (static_cast<std::uint64_t>(t.bp) << 32) | (t.bw << 8) | t.psm);
    }

    if (index8 || index4) {
        if (index4) {
            const Slot slot = g_clut.at(csa);
            const Palette *const p = palette(slot.palette);
            if (!p) return false;
            g_palette_numbers.touch(slot.palette);
            out.table = slot.palette;
            out.palette = p->gpu + slot.row * 16;
            out.least = p->least[slot.row], out.most = p->most[slot.row];
        } else if (const Palette *const p = palette(g_clut.all())) {
            g_palette_numbers.touch(p->number);
            out.table = p->number;
            out.palette = p->gpu;
            out.least = p->least[16], out.most = p->most[16];
        } else {
            g_clut.spread();
            const Slot &head = g_clut.slots[0];
            const Palette *const first = palette(head.palette);
            if (!first) return false;
            bool whole = first->colors == 256 && head.row == 0;
            for (std::uint32_t i = 1; i < 16 && whole; ++i) whole = g_clut.slots[i].palette == head.palette && g_clut.slots[i].row == i;
            if (whole) {
                g_palette_numbers.touch(head.palette);
                out.palette = first->gpu;
                out.least = first->least[16], out.most = first->most[16];
            } else {
                std::uint32_t merged[256] = {};
                for (std::uint32_t i = 0; i < 16; ++i)
                    if (const Slot &s = g_clut.slots[i]; s.palette) std::memcpy(merged + i * 16, palette(s.palette)->cpu + s.row * 16, 64);
                const Palette &all = *take_palette(fingerprint(reinterpret_cast<const std::uint8_t *>(merged), sizeof merged) ^ 0x55u, 256, merged);
                out.palette = all.gpu;
                out.least = all.least[16], out.most = all.most[16];
            }
        }
    }

    if (const std::uint32_t id = g_pending[first]; id && g_uploads[id].film && !x0 && !y0 && (psm == PSMCT32 || psm == PSMCT24)) {
        Upload &u = g_uploads[id];
        if (u.owned == u.blocks && field(u.buf, 32, 14) == tbp && field(u.buf, 48, 6) == tbw && !u.pos) {
            const std::uint32_t width = field(u.reg, 0, 12), height = field(u.reg, 32, 12);
            out.handle = g_gpu->film(u.data, u.serial, width, height);
            if (out.handle) {
                u.used = g_building;
                out.width = static_cast<float>(width);
                out.height = static_cast<float>(height);
                out.scale[0] = static_cast<float>(w) / out.width;
                out.scale[1] = static_cast<float>(h) / out.height;
                return true;
            }
        }
    }

    const std::uint32_t tex_w = wms == 0 || wms == 3 ? w : (x1 + 7u) & ~7u, tex_h = wmt == 0 || wmt == 3 ? h : y1;
    const bool uses_texa = psm == PSMCT24 || is_16(psm);
    const std::uint64_t wanted = tex0 & 0x3FFFFFFFFull, pages = pages_of(psm, tbp, tbw, x0, y0, x1, y1);
    Found &found = g_found[static_cast<std::uint32_t>((wanted ^ wanted >> 14 ^ c.clamp * 0x9E3779B1u) * 0x9E3779B97F4A7C15ull >> 55)];
    out.pages = pages;
    out.x0 = x0, out.y0 = y0, out.x1 = x1, out.y1 = y1, out.first = first;
    const auto give = [&](std::uint32_t number) {
        out.texture = number;
        g_texture_numbers.touch(number);
        out.handle = g_texture[number & 0xFFFFu].handle;
        out.width = static_cast<float>(tex_w);
        out.height = static_cast<float>(tex_h);
        out.scale[0] = static_cast<float>(w) / out.width;
        out.scale[1] = static_cast<float>(h) / out.height;
        return true;
    };
    if (pages && found.pages == pages && found.tex0 == wanted && found.clamp == c.clamp && (!uses_texa || found.texa == s.texa) && g_texture_numbers.good(found.texture)) return give(found.texture);
    std::uint64_t key = mix(tex0 & 0x3FFFFC000ull & ~0x3FFFull, (static_cast<std::uint64_t>(x0) << 48) | (static_cast<std::uint64_t>(x1) << 32) | (y0 << 16) | y1);
    key = mix(key, (static_cast<std::uint64_t>(tex_w) << 16) | tex_h);
    if (psm == PSMCT24 || is_16(psm)) key = mix(key, s.texa);
    each_block(psm, tbp, tbw, x0, y0, x1, y1, [&](std::uint32_t b) { key = mix(key, g_tag[b]); });
    std::uint32_t &number = g_textures[key];
    if (!number) {
        ++g_stats.textures_made;
        const Handle made = make_texture(s, psm, tbp, tbw, x0, y0, x1, y1, tex_w, tex_h);
        std::uint32_t &mine = g_textures[key];
        if (!made) {
            g_textures.erase(key);
            return false;
        }
        mine = g_texture_numbers.take();
        const std::uint32_t place = mine & 0xFFFFu;
        if (place >= g_texture.size()) g_texture.resize(place + 1);
        g_texture[place] = Texture{made, g_frame};
        if (pages) found = Found{wanted, c.clamp, s.texa, pages, mine};
        return give(mine);
    }
    if (pages) found = Found{wanted, c.clamp, s.texa, pages, number};
    return give(number);
}

std::uint32_t attributes_of(const State &s) { return static_cast<std::uint32_t>((s.prmodecont & 1u) ? s.prim : s.prmode) & 0x7F8u; }

bool toning(const Context &c, std::uint32_t attributes, std::uint32_t prim) {
    if (!(attributes & 0x10u) || prim != 6 || field(c.tex0, 20, 6) != PSMT8) return false;
    const std::uint32_t tbp = field(c.tex0, 0, 14), tbw = field(c.tex0, 14, 6);
    if (g_drawn[tbp]) {
        Target &t = g_targets[g_drawn[tbp] - 1];
        if (t.depth || (tbw != 2 && tbw != t.bw * 2) || !g_clut.at(0).palette || palette(g_clut.at(0).palette)->colors != 256) return false;
        if (static_cast<std::uint32_t>(c.frame >> 32) == 0x00FFFFFFu) {
            remark("colours kept as alpha", c.frame, c.tex0);
            return true;
        }
        g_tone_page = field(c.frame, 0, 9) * 32;
        if (g_toning) return true;
        g_toning = true;
        flush();
        g_gpu->tone(palette(g_clut.at(0).palette)->cpu);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool tell = std::getenv("PS2_TONE_TELL"); tell) {
            const std::uint32_t *const t = palette(g_clut.at(0).palette)->cpu;
            std::fprintf(stderr, "[tone] frame %llu: %06X %06X %06X %06X %06X, palette %u, tex0 %016llX\n", static_cast<unsigned long long>(frame_count()), t[16] & 0xFFFFFFu, t[64] & 0xFFFFFFu, t[128] & 0xFFFFFFu, t[192] & 0xFFFFFFu, t[255] & 0xFFFFFFu, g_clut.at(0).palette, static_cast<unsigned long long>(c.tex0));
        }
#endif
        g_palette_numbers.touch(g_clut.at(0).palette);
        bind(&t, nullptr);
        Draw d;
        d.pixel.tone = 1;
        d.pixel.write_rgb = 1;
        d.pixel.write_a = 1;
        d.covers = true;
        quad(t.width, t.height, d);
        ++g_stats.tone_passes;
        return true;
    }
    return g_toning && g_clut.at(0).drawn;
}

struct Rest {
    std::uint32_t drawn_in = 0, scenes = 0, bottom = 0, kept_in = 0;
    std::uint64_t lookers = 0, again = 0;
    std::uint8_t streak = 0, again_by_now = 0;
    bool rests = false;
} g_rest[kTargets];
std::atomic<std::uint32_t> g_rest_wanted{0};
bool g_any_rest = false;

void forget_rests(std::uint32_t target) {
    g_rest[target] = Rest{};
    for (Rest &r : g_rest) r.lookers &= ~(1ull << target), r.again &= ~(1ull << target);
}

void note_drawn(Target &t, Target *from, bool moved, std::uint32_t bottom) {
    Rest &r = g_rest[index_of(&t)];
    if (from && from != &t) g_rest[index_of(from)].lookers |= 1ull << index_of(&t);
    if (r.drawn_in != g_drawn_frames + 1) r.drawn_in = g_drawn_frames + 1, r.scenes = r.bottom = 0, r.again = 0;
    r.scenes += moved;
    r.bottom = std::max(r.bottom, bottom);
    r.again |= r.lookers;
    r.lookers = 0;
}

void note_copied(const Target &t, std::uint32_t scenes) { g_rest[index_of(&t)].scenes += scenes; }

bool rests(std::uint32_t bp, std::uint32_t bw, std::uint32_t looked) {
    Target *const t = find_target(false, bp, bw);
    if (!t) return false;
    Rest &r = g_rest[index_of(t)];
    if (!r.rests) return false;
    if (r.kept_in != g_drawn_frames + 1) {
        r.kept_in = g_drawn_frames + 1;
        r.again_by_now = 0, r.lookers = 0;
        flush();
        t->stale = Target::kCurrent;
        t->marked_to = 0;
        mark(*t, r.bottom);
        t->used = g_frame;
        g_gpu->as_before(t->handle, 0);
    } else if (r.lookers) {
        r.lookers = 0;
        flush();
        g_gpu->as_before(t->handle, ++r.again_by_now);
    }
    if (looked < kBlocks && g_drawn[looked] && g_drawn[looked] != index_of(t) + 1) {
        g_rest[g_drawn[looked] - 1].lookers |= 1ull << index_of(t);
        g_gpu->unwanted(g_targets[g_drawn[looked] - 1].handle);
    }
    ++g_stats.rested;
    return true;
}

void plan_rests() {
    std::uint64_t set = 0;
    for (std::uint32_t i = 0; i < kTargets; ++i) {
        const Target &t = g_targets[i];
        Rest &r = g_rest[i];
        r.lookers = 0;
        if (!t.handle || t.depth || t.width > 256 || t.height > 256 || t.height == t.width * 3) continue;
        if (!r.rests) r.streak = r.drawn_in == g_drawn_frames + 1 ? std::min(r.streak + 1, 100) : 0;
        if (r.streak >= 12) set |= 1ull << i;
        r.rests = false;
    }
    if (told)
        for (std::uint32_t i = 0; i < kTargets; ++i)
            if (const Target &t = g_targets[i]; t.handle && !t.depth && g_rest[i].drawn_in + 4 > g_drawn_frames) std::fprintf(stderr, "[rest] picture %u: %u at %03X %ux%u, %u scenes, %u times in a row, again after %llX\n", g_drawn_frames, i, t.bp / 32, t.width, t.height, g_rest[i].scenes, g_rest[i].streak, static_cast<unsigned long long>(g_rest[i].again));
    for (bool more = true; more;) {
        more = false;
        for (std::uint32_t i = 0; i < kTargets; ++i)
            if ((set >> i & 1u) && (g_rest[i].again & ~set)) set &= ~(1ull << i), more = true;
    }
    g_any_rest = false;
    const std::uint32_t level = g_rest_wanted.load(std::memory_order_relaxed);
    if (!level) return;
    std::uint32_t parts = 0;
    for (std::uint64_t left = set; left;) {
        std::uint64_t part = left & (0 - left), all = 0;
        while (part != all) {
            all = part;
            for (std::uint32_t i = 0; i < kTargets; ++i) {
                const std::uint64_t own = 1ull << i;
                if (!(set & own)) continue;
                if (part & own) part |= g_rest[i].again;
                else if (g_rest[i].again & part) part |= own;
            }
        }
        std::uint32_t scenes = 0;
        for (std::uint32_t i = 0; i < kTargets; ++i)
            if (part >> i & 1u) scenes += g_rest[i].scenes;
        const std::uint32_t every = scenes >= 8 ? level * 2 : level;
        if (scenes >= 3 && (g_drawn_frames + 1 + parts) % every)
            for (std::uint32_t i = 0; i < kTargets; ++i)
                if (part >> i & 1u) g_rest[i].rests = g_any_rest = true;
        ++parts;
        left &= ~part;
    }
}

std::uint64_t g_now_prim = 0;

struct Made {
    Registers now;
    std::uint32_t texture = 0, table = 0;
    std::uint32_t memory = 0;
    std::uint32_t tags[4] = {};
    std::uint16_t page[4] = {};
    std::uint16_t width = 0, height = 0, bottom = 0, first = 0;
    std::uint8_t count = 0;
    bool deep = false, twice = false;
    std::uint16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::uint64_t pages = 0;
    Draw draw;
};
static_assert(sizeof(Made) == 160 + sizeof(Draw));
constexpr std::uint32_t kMadeSets = 1024, kMadeWays = 4;
struct alignas(32) MadeSet {
    std::uint32_t hash[kMadeWays] = {}, used[kMadeWays] = {};
} g_made_sets[kMadeSets];
std::uint32_t g_turn = 0;
std::unique_ptr<Made[]> g_made;
std::unique_ptr<Draw[]> g_made_second;

void forget_made() {
    for (MadeSet &s : g_made_sets) s = MadeSet{};
}

std::uint32_t hash_of(const Registers &n, std::uint32_t colors) {
    const auto low = [](std::uint64_t v) { return static_cast<std::uint32_t>(v); };
    const auto high = [](std::uint64_t v) { return static_cast<std::uint32_t>(v >> 32); };
    std::uint32_t h = low(n.tex0) * 0x9E3779B1u + high(n.tex0) * 0x85EBCA77u + low(n.clamp) * 0xC2B2AE3Du + high(n.clamp) * 0x27D4EB2Fu + low(n.tex1) * 0x165667B1u + low(n.alpha) * 0x9E3779F9u + high(n.alpha) * 0x7F4A7C15u +
                      low(n.test) * 0x94D049BBu + high(n.frame) * 0xBF58476Du + high(n.zbuf) * 0x1CE4E5B9u + n.attributes * 0x133111EBu + low(n.scissor) * 0xD6E8FEB9u + high(n.scissor) * 0xA5A3564Du + low(n.fogcol) * 0x3C6EF372u + colors * 0x2545F491u;
    h = (h ^ h >> 15) * 0x9E3779B1u;
    return (h ^ h >> 13) | 1u;
}

bool alike(const Registers &a, const Registers &b) {
#ifdef __ARM_NEON
    const auto *x = reinterpret_cast<const std::uint32_t *>(&a), *y = reinterpret_cast<const std::uint32_t *>(&b);
    uint32x4_t other = veorq_u32(vld1q_u32(x), vld1q_u32(y));
    other = vorrq_u32(other, veorq_u32(vld1q_u32(x + 4), vld1q_u32(y + 4)));
    other = vorrq_u32(other, veorq_u32(vld1q_u32(x + 8), vld1q_u32(y + 8)));
    other = vorrq_u32(other, veorq_u32(vld1q_u32(x + 12), vld1q_u32(y + 12)));
    other = vorrq_u32(other, veorq_u32(vld1q_u32(x + 16), vld1q_u32(y + 16)));
    other = vorrq_u32(other, veorq_u32(vld1q_u32(x + 20), vld1q_u32(y + 20)));
    const uint32x2_t half = vorr_u32(vget_low_u32(other), vget_high_u32(other));
    return !vget_lane_u32(vpmax_u32(half, half), 0);
#else
    return !std::memcmp(&a, &b, sizeof a);
#endif
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
struct {
    bool on = false, twice = false;
    Draw draw, second;
    std::uint64_t good = 0, bad = 0;
} g_check;
bool as_one(const Draw &a, const Draw &b) {
    return a.pixel.bits == b.pixel.bits && a.depth == b.depth && a.depth_write == b.depth_write && a.linear == b.linear && a.texture == b.texture && a.palette == b.palette && !std::memcmp(a.scale, b.scale, sizeof a.scale) &&
           !std::memcmp(a.texture_scale, b.texture_scale, sizeof a.texture_scale) && !std::memcmp(a.texture_offset, b.texture_offset, sizeof a.texture_offset) && !std::memcmp(a.clamp, b.clamp, sizeof a.clamp) && a.alpha_low == b.alpha_low && a.alpha_high == b.alpha_high && a.fix == b.fix &&
           !std::memcmp(a.bits, b.bits, sizeof a.bits) && !std::memcmp(a.fog, b.fog, sizeof a.fog) && !std::memcmp(a.scissor, b.scissor, sizeof a.scissor) && a.from_target == b.from_target && a.edge[0] == b.edge[0] && a.edge[1] == b.edge[1] && a.texture_least == b.texture_least && a.texture_most == b.texture_most;
}
void compare_again() {
    if (!g_check.on) return;
    g_check.on = false;
    const bool good = !g_skip && g_batch.twice == g_check.twice && as_one(*g_batch.draw, g_check.draw) && (!g_batch.twice || as_one(*g_batch.second, g_check.second));
    ++(good ? g_check.good : g_check.bad);
    if (!good && g_check.bad < 20) std::fprintf(stderr, "[again] frame %llu: tex0 %llX differs: key %08X %08X texture %u %u palette %p %p skip %d\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(g_now.tex0), g_check.draw.pixel.bits, g_batch.draw->pixel.bits, g_check.draw.texture, g_batch.draw->texture, static_cast<const void *>(g_check.draw.palette), static_cast<const void *>(g_batch.draw->palette), g_skip);
    if ((g_check.good + g_check.bad) % 20000 == 0) std::fprintf(stderr, "[again] %llu the same, %llu not\n", static_cast<unsigned long long>(g_check.good), static_cast<unsigned long long>(g_check.bad));
}
#endif

std::uint32_t colors_for(std::uint64_t tex0, std::uint32_t &row) {
    const std::uint32_t psm = field(tex0, 20, 6);
    row = 0;
    if (is_index8(psm)) {
        const std::uint32_t all = g_clut.all();
        return all ? all : ~0u;
    }
    if (!is_index4(psm)) return 0;
    const Slot slot = g_clut.at(field(tex0, 56, 5));
    row = slot.row;
    return slot.palette ? slot.palette : ~0u;
}

void set_offset(Each &r, const Where &where) {
    r.offset[0] = -static_cast<float>(where.offset[0] & 0xFFFFu) * (1.0f / 16.0f);
    r.offset[1] = -static_cast<float>(where.offset[1] & 0xFFFFu) * (1.0f / 16.0f);
}

bool again(const Registers &now, const Where &where, std::uint32_t hash, std::uint32_t colors) {
    MadeSet &set = g_made_sets[hash >> 22];
    std::uint32_t way = 0;
    while (set.hash[way] != hash)
        if (++way == kMadeWays) return false;
    const std::uint32_t at = (hash >> 22) * kMadeWays + way;
    Made &m = g_made[at];
    if (!alike(m.now, now) || where.frame != g_bound.frame || (m.deep && where.zbuf != g_bound.zbuf) || m.table != colors) return false;
    const Target &color = *g_color;
    if (m.width != color.width || m.height != color.height || color.stale != Target::kCurrent || (m.deep && g_depth->stale != Target::kCurrent) || m.bottom > g_bound_height || (g_any_rest && g_rest[index_of(g_color)].rests)) return false;
    if (m.texture) {
        if (g_drawn[m.first] || !g_texture_numbers.good(m.texture)) return false;
        if (m.memory != g_memory_serial) {
            if (m.count <= 4) {
                for (std::uint32_t k = 0; k < m.count; ++k)
                    if (g_page_tag[m.page[k]] != m.tags[k]) return false;
            } else if (pages_of(field(now.tex0, 20, 6), field(now.tex0, 0, 14), field(now.tex0, 14, 6), m.x0, m.y0, m.x1, m.y1) != m.pages) return false;
            m.memory = g_memory_serial;
        }
        g_texture_numbers.touch(m.texture);
        if (colors) g_palette_numbers.touch(colors);
    }
    flush();
    set.used[way] = ++g_turn;
    put_registers(g_now, now);
    g_now_where = where, g_now_serial = g_serial;
    g_prepared = true;
    g_toning = g_skip = false;
    g_smooth = now.attributes & 8u;
    Batch &b = g_batch;
    b.self = b.copied = false;
    b.twice = m.twice;
    b.draw = &m.draw;
    b.second = &g_made_second[at];
    set_offset(b.each, where);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool check = std::getenv("PS2_CHECK_AGAIN");
    if (check) {
        g_check.on = true, g_check.twice = b.twice, g_check.draw = *b.draw;
        if (b.twice) g_check.second = *b.second;
        return false;
    }
#endif
    return true;
}

void keep(const Registers &now, std::uint32_t hash, std::uint32_t colors, const Source &source, bool textured, bool deep, std::uint32_t bottom) {
    if (textured && (!source.texture || !source.pages || source.table != colors)) return;
    if (!g_made) g_made = std::make_unique<Made[]>(kMadeSets * kMadeWays), g_made_second = std::make_unique<Draw[]>(kMadeSets * kMadeWays);
    MadeSet &set = g_made_sets[hash >> 22];
    std::uint32_t way = 0;
    const auto mine = [&] { return set.hash[way] == hash && alike(g_made[(hash >> 22) * kMadeWays + way].now, now); };
    while (way < kMadeWays && !mine()) ++way;
    if (way == kMadeWays)
        for (std::uint32_t k = way = 0; k < kMadeWays; ++k)
            if (!set.hash[k] || g_turn - set.used[k] > g_turn - set.used[way]) {
                way = k;
                if (!set.hash[k]) break;
            }
    set.hash[way] = hash, set.used[way] = ++g_turn;
    const std::uint32_t at = (hash >> 22) * kMadeWays + way;
    Made &m = g_made[at];
    m.now = now;
    m.texture = textured ? source.texture : 0, m.table = colors;
    m.memory = g_memory_serial, m.first = static_cast<std::uint16_t>(source.first), m.bottom = static_cast<std::uint16_t>(bottom);
    m.x0 = static_cast<std::uint16_t>(source.x0), m.y0 = static_cast<std::uint16_t>(source.y0), m.x1 = static_cast<std::uint16_t>(source.x1), m.y1 = static_cast<std::uint16_t>(source.y1);
    m.pages = source.pages;
    m.count = 0;
    if (textured)
        each_page(field(now.tex0, 20, 6), field(now.tex0, 0, 14), field(now.tex0, 14, 6), m.x0, m.y0, m.x1, m.y1, [&](std::uint32_t page) {
            if (m.count < 4) m.page[m.count] = static_cast<std::uint16_t>(page), m.tags[m.count] = g_page_tag[page];
            m.count = m.count < 4 ? m.count + 1 : 255;
        });
    m.width = static_cast<std::uint16_t>(g_color->width), m.height = static_cast<std::uint16_t>(g_color->height);
    m.deep = deep, m.twice = g_batch.twice;
    m.draw = *g_batch.draw;
    if (m.twice) g_made_second[at] = *g_batch.second;
}

void work_out(const State &s, const Context &c, const Registers &now, const Where &where, std::uint32_t hash, std::uint32_t colors, std::uint32_t prim);

void prepare(const State &s) {
    if (g_prepared && !g_touched && s.prim == g_now_prim && g_serial == g_now_serial) return;
    g_touched = false;
    g_now_prim = s.prim;
    PS2_SPAN(g_drawing, kPrepare);
    const std::uint32_t attributes = attributes_of(s), prim = static_cast<std::uint32_t>(s.prim) & 7u;
    const Context &c = s.ctx[(attributes >> 9) & 1u];
    static_assert(offsetof(Context, zbuf) == 64 && offsetof(Registers, zbuf) == 64);
    Registers now;
    copy_words(&now, &c, 72);
    const Where where{static_cast<std::uint32_t>(now.frame), static_cast<std::uint32_t>(now.zbuf), {static_cast<std::uint32_t>(c.xyoffset), static_cast<std::uint32_t>(c.xyoffset >> 32)}};
    now.frame &= ~0x1FFull, now.zbuf &= ~0x1FFull;
    now.attributes = attributes | (prim == 6 ? 1u : 0u);
    now.modes = (static_cast<std::uint32_t>(s.scanmsk) & 3u) | (static_cast<std::uint32_t>(s.pabe) & 1u) << 2 | (static_cast<std::uint32_t>(s.colclamp) & 1u) << 3;
    now.texa = s.texa, now.fogcol = s.fogcol;
    std::uint32_t row = 0;
    const std::uint32_t colors = attributes & 0x10u ? colors_for(now.tex0, row) : 0;
    now.modes |= row << 8;
    if (g_prepared && g_serial == g_now_serial && where == g_now_where && alike(now, g_now)) return;
    const std::uint32_t hash = hash_of(now, colors);
    if (g_made && again(now, where, hash, colors)) return;
    work_out(s, c, now, where, hash, colors, prim);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    compare_again();
#endif
}

void work_out(const State &s, const Context &c, const Registers &now, const Where &where, std::uint32_t hash, std::uint32_t colors, std::uint32_t prim) {
    flush();
    g_now = now, g_now_where = where, g_now_serial = g_serial;
    g_prepared = true;
    g_skip = true;
    const std::uint32_t attributes = now.attributes & ~1u;
    g_smooth = attributes & 8u;

    const std::uint32_t fbp = field(c.frame, 0, 9) * 32, fbw = field(c.frame, 16, 6), fpsm = field(c.frame, 24, 6), mask = static_cast<std::uint32_t>(c.frame >> 32);
    const std::uint32_t zbp = field(c.zbuf, 0, 9) * 32, zpsm = 0x30u | field(c.zbuf, 24, 4);
    const bool ate = c.test & 1u, zte = field(c.test, 16, 1), zmsk = field(c.zbuf, 32, 1);
    const std::uint32_t atst = field(c.test, 1, 3), aref = field(c.test, 4, 8), afail = field(c.test, 12, 2), ztst = field(c.test, 17, 2);
    if (!fbw || (zte && ztst == 0)) return;
    if (toning(c, attributes, prim)) {
        ++g_stats.skipped;
        return;
    }
    g_toning = false;
    if (is_depth(fpsm)) {
        const std::uint32_t from = field(c.tex0, 0, 14), width = field(c.tex0, 14, 6);
        if (const Target *const t = (attributes & 0x10u) && is_depth(field(c.tex0, 20, 6)) ? find_target(true, from, width) : nullptr) g_depths_copied = {fbp, fbw, g_drawn_frames + 1, t->handle};
        remark("drawing into a depth format", c.frame, c.tex0);
        return;
    }
    if (g_any_rest && rests(fbp, fbw, (attributes & 0x10u) ? field(c.tex0, 0, 14) : ~0u)) return;

    Draw d;
    const std::uint32_t left = field(c.scissor, 0, 11), right = field(c.scissor, 16, 11) + 1, top = field(c.scissor, 32, 11), bottom = field(c.scissor, 48, 11) + 1;
    if (right <= left || bottom <= top) return;
    const bool needs_depth = zte && !(ztst == 1 && zmsk);

    d.pixel.write_rgb = (mask & 0x00FFFFFFu) != 0x00FFFFFFu;
    d.pixel.write_a = fpsm != PSMCT24 && (mask >> 24) != 0xFFu;
    if ((mask & 0x00FFFFFFu) && (mask & 0x00FFFFFFu) != 0x00FFFFFFu) remark("part of a colour masked", c.frame);
    if (d.pixel.write_a && (mask >> 24)) {
        const std::uint32_t open = ~mask >> 24;
        const std::uint32_t low = open & (0u - open);
        d.pixel.alpha_bits = 1;
        d.bits[0] = static_cast<float>(low);
        d.bits[1] = static_cast<float>(open / low + 1);
        if ((open / low + 1) & (open / low)) remark("scattered alpha bits masked", c.frame);
    }
    d.depth_write = zte && !zmsk;
    d.depth = !zte || ztst == 1 ? Depth::Always : ztst == 2 ? Depth::GreaterEqual : Depth::Greater;

    if (g_trade_due && g_on_screen && g_on_screen->bp == fbp && g_on_screen->bw == fbw) trade(fbp, fbw);

    Source source;
    const bool textured = attributes & 0x10u;
    if (textured) {
        const int wms = static_cast<int>(field(c.clamp, 0, 2)), wmt = static_cast<int>(field(c.clamp, 2, 2));
        if (!find_source(s, c, source, wms, wmt)) return;
        const std::uint32_t tw = std::min(field(c.tex0, 26, 4), 10u), th = std::min(field(c.tex0, 30, 4), 10u);
        d.pixel.texture = 1;
        d.pixel.function = field(c.tex0, 35, 2);
        d.pixel.texture_alpha = field(c.tex0, 34, 1);
        d.linear = field(c.tex1, 5, 1);
        d.texture = source.handle;
        d.palette = source.palette;
        d.from_target = source.target;
        d.texture_least = source.least, d.texture_most = source.most;
        const bool uv = attributes & 0x100u;
        d.pixel.straight = uv;
        d.texture_scale[0] = source.scale[0] * (uv ? 1.0f / static_cast<float>(16u << tw) : 1.0f);
        d.texture_scale[1] = source.scale[1] * (uv ? 1.0f / static_cast<float>(16u << th) : 1.0f);
        d.texture_offset[0] = source.offset[0];
        d.texture_offset[1] = source.offset[1];
        const auto limits = [&](int mode, std::uint32_t low, std::uint32_t high, std::uint32_t size, float shift, float whole, float &a, float &b) {
            const float first = mode == 2 ? static_cast<float>(std::min(low, size - 1)) : 0.0f;
            const float last = mode == 2 ? static_cast<float>(std::min(high, size - 1)) : static_cast<float>(size - 1);
            if (mode == 0) {
                a = -1e6f;
                b = 1e6f;
                return false;
            }
            a = (shift + first + 0.5f) / whole;
            b = (shift + std::max(first, last) + 0.5f) / whole;
            return true;
        };
        const bool cu = limits(wms, field(c.clamp, 4, 10), field(c.clamp, 14, 10), 1u << tw, static_cast<float>(source.shift_x), source.width, d.clamp[0], d.clamp[2]);
        const bool cv = limits(wmt, field(c.clamp, 24, 10), field(c.clamp, 34, 10), 1u << th, static_cast<float>(source.shift_y), source.height, d.clamp[1], d.clamp[3]);
        d.edge[0] = cu && d.clamp[0] * source.width <= 0.6f && d.clamp[2] * source.width >= source.width - 0.6f;
        d.edge[1] = cv && d.clamp[1] * source.height <= 0.6f && d.clamp[3] * source.height >= source.height - 0.6f;
        d.pixel.clamp = (cu && !d.edge[0]) || (cv && !d.edge[1]);
        if (wms == 3 || wmt == 3) remark("a texture that repeats part of itself", c.tex0, c.clamp);
    }

    Target *const color = take_target(false, fbp, fbw, fpsm, bottom);
    g_batch.self = textured && source.handle == color->handle;
    g_batch.copied = false;
    if (g_batch.self) remark("a picture drawn with itself", c.frame, c.tex0);
    Target *const depth = needs_depth ? take_target(true, zbp, fbw, zpsm, std::max(bottom, color->height), color->lines) : nullptr;
    const bool moved = color != g_color || (depth && depth != g_depth);
    note_drawn(*color, source.from, color != g_color, bottom);
    refresh(*color, bottom);
    bind(color, depth ? depth : (color == g_color ? g_depth : nullptr));
    g_bound.frame = where.frame;
    if (depth) g_bound.zbuf = where.zbuf;
    if (depth && g_depths_copied.picture == g_drawn_frames + 1 && g_depths_copied.to == zbp && g_depths_copied.width == fbw) g_gpu->like(depth->handle, g_depths_copied.from);
    if (moved || bottom > g_bound_height) {
        mark(*color, bottom);
        if (depth) mark(*depth, bottom);
        g_bound_height = moved ? bottom : std::max(g_bound_height, bottom);
    }

    d.pixel.opaque_target = fpsm == PSMCT24;
    d.pixel.lines = (now.modes & 3u) > 1 ? now.modes & 3u : 0;
    d.pixel.fog = (attributes >> 5) & 1u;
    for (int i = 0; i < 3; ++i) d.fog[i] = static_cast<float>(field(s.fogcol, static_cast<unsigned>(i) * 8, 8)) / 255.0f;
    d.pixel.set_alpha = c.fba & 1u;
    if (attributes & 0x40u) {
        const std::uint32_t a = field(c.alpha, 0, 2), b = field(c.alpha, 2, 2), cc = field(c.alpha, 4, 2), dd = field(c.alpha, 6, 2);
        const bool nothing = a == b && dd == 0;
        if (!nothing && d.pixel.write_rgb) {
            d.pixel.blend = 1;
            d.pixel.a = a == 3 ? 2 : a;
            d.pixel.b = b == 3 ? 2 : b;
            d.pixel.c = cc == 3 ? 2 : cc;
            d.pixel.d = dd == 3 ? 2 : dd;
            d.fix = static_cast<float>(field(c.alpha, 32, 8)) / 128.0f;
        }
        if (s.pabe & 1u) remark("blending chosen per pixel", c.alpha);
    }
    if (field(c.test, 14, 1)) d.pixel.date = field(c.test, 15, 1) ? 2 : 1;

    d.scale[0] = d.scale[1] = 1.0f / 16.0f;
    d.scale[2] = zpsm == PSMZ32 ? 1.0f / 4294967296.0f : zpsm == PSMZ24 ? 1.0f / 16777216.0f : 1.0f / 65536.0f;
    d.scissor[0] = static_cast<std::uint16_t>(left);
    d.scissor[1] = static_cast<std::uint16_t>(top);
    d.scissor[2] = static_cast<std::uint16_t>(std::min(right, color->width));
    d.scissor[3] = static_cast<std::uint16_t>(bottom);
    d.pixel.scissor = left > 0 || top > 0 || right < color->width || bottom + spare_lines(*color) < color->height;

    g_batch.twice = false;
    if (ate && atst != 1) {
        float low = 0, high = 255;
        bool outside = false, none = false;
        switch (atst) {
        case 0: none = true; break;
        case 2: high = static_cast<float>(aref) - 1; none = aref == 0; break;
        case 3: high = static_cast<float>(aref); break;
        case 4: low = high = static_cast<float>(aref); break;
        case 5: low = static_cast<float>(aref); break;
        case 6: low = static_cast<float>(aref) + 1; none = aref == 255; break;
        default: low = high = static_cast<float>(aref); outside = true; break;
        }
        d.alpha_low = (low - 0.5f) / 255.0f;
        d.alpha_high = (high + 0.5f) / 255.0f;
        Draw failing = d;
        if (afail == 1) failing.depth_write = false;
        if (afail == 2) failing.pixel.write_rgb = failing.pixel.write_a = failing.pixel.blend = failing.pixel.alpha_bits = 0;
        if (afail == 3) failing.depth_write = false, failing.pixel.write_a = failing.pixel.alpha_bits = 0;
        const bool writes = failing.depth_write || failing.pixel.write_rgb || failing.pixel.write_a;
        const bool same = afail != 0 && failing.depth_write == d.depth_write && failing.pixel.bits == d.pixel.bits;
        if (none) {
            if (afail == 0 || !writes) return;
            d = failing;
        } else if (!same) {
            d.pixel.alpha_test = outside ? 2 : 1;
            if (afail != 0 && writes) {
                failing.pixel.alpha_test = outside ? 1 : 2;
                g_batch.own_second = failing;
                g_batch.twice = true;
            }
        }
    }
    if (!d.depth_write && !d.pixel.write_rgb && !d.pixel.write_a && !g_batch.twice) return;
    g_batch.own = d;
    g_batch.draw = &g_batch.own, g_batch.second = &g_batch.own_second;
    set_offset(g_batch.each, where);
    g_skip = false;
    if (!source.from && !g_batch.self && color == g_color && (!depth || depth == g_depth) && !(prim == 6 && textured && is_index8(field(c.tex0, 20, 6)))) keep(now, hash, colors, source, textured, depth, bottom);
    if (tracing()) std::fprintf(stderr, "[draw] %llu frame %llX tex0 %llX alpha %llX test %llX attributes %X texture %u palette %p key %08X\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(c.frame), static_cast<unsigned long long>(c.tex0),
                                static_cast<unsigned long long>(c.alpha), static_cast<unsigned long long>(c.test), attributes, d.texture, static_cast<const void *>(d.palette), d.pixel.bits);
}

bool room(std::uint32_t vertices, std::uint32_t indices, GpuVertex *&v, std::uint16_t *&i, std::uint32_t &base) {
    std::uint32_t first_vertex = 0, first_index = 0;
    v = g_gpu->vertices(vertices, first_vertex);
    i = g_gpu->indices(indices, first_index);
    if (!v || !i) {
        remark("a frame too large for its buffers");
        return false;
    }
    Batch &b = g_batch;
    Each &r = b.each;
    if (b.open && (r.stream || r.view || r.first_vertex + b.vertices != first_vertex || r.first_index + r.indices != first_index || b.vertices + vertices > 65535u)) flush();
    if (!b.open) {
        b.begin();
        r.stream = false;
        r.view = nullptr;
        r.offset[2] = 0;
        r.first_vertex = first_vertex;
        r.first_index = first_index;
    }
    base = b.vertices;
    b.vertices += vertices;
    r.indices += indices;
    g_stats.vertices += vertices;
    g_stats.indices += indices;
    return true;
}

GpuVertex convert(const gs::Vertex &q, bool uv, const gs::Vertex &color) {
    GpuVertex v;
    v.x = static_cast<std::uint16_t>(q.x);
    v.y = static_cast<std::uint16_t>(q.y);
    v.z = static_cast<float>(q.z);
    v.r = color.r;
    v.g = color.g;
    v.b = color.b;
    v.a = color.a;
    if (uv) {
        v.s = static_cast<float>(q.u);
        v.t = static_cast<float>(q.v);
        v.q = 1.0f;
    } else {
        v.s = q.s;
        v.t = q.t;
        v.q = q.q;
    }
    v.fog = q.f;
    v.unused[0] = v.unused[1] = v.unused[2] = 0;
    return v;
}

}

bool on() { return g_gpu; }
Backend *backend() { return g_gpu; }

void reset() {
    flush();
    for (Target &t : g_targets) forget(t);
    for (const auto &[k, number] : g_textures)
        if (number) forget_texture(number, false);
    g_textures.clear();
    for (const auto &[k, number] : g_palettes)
        if (number) g_gpu->free_palette(palette(number)->gpu, palette(number)->colors), g_palette_numbers.give(number);
    g_palettes.clear();
    forget_made();
    g_clut = Loaded{};
    std::memset(g_pending, 0, sizeof g_pending);
    std::memset(g_drawn, 0, sizeof g_drawn);
    std::memset(g_meant, 0, sizeof g_meant);
    std::memset(g_page_tag, 0, sizeof g_page_tag);
    for (std::uint32_t b = 0; b < kBlocks; ++b) {
        g_tag[b] = static_cast<std::uint32_t>(fingerprint(memory() + b * 256, 256));
        g_page_tag[b / 32] += g_tag[b] * kWeights.of[b % 32];
    }
    for (Upload &u : g_uploads) film_over(u);
    g_uploads.assign(1, Upload{});
    g_free_uploads.clear();
    g_waiting.clear();
    g_incoming = Incoming{};
    g_prepared = false;
    g_toning = false;
    ++g_serial, ++g_memory_serial;
}

void start(Backend *backend) {
    static std::unique_ptr<Backend> planner;
    if (backend && backend != planner.get() && !std::getenv("PS2_NO_PLAN")) {
        planner = make_planner(backend);
        backend = planner.get();
    }
    if (g_gpu) reset();
    g_gpu = backend;
    if (!g_gpu) return;
    build_order();
    reset();
    g_started = g_frame;
    std::uint32_t now[256];
    for (std::uint32_t i = 0; i < 256; ++i) now[i] = g_state.clut[i];
    g_clut.whole = take_palette(1, 256, now)->number;
    strips::start(g_gpu->stream());
    models::start(g_gpu->models());
}

void rest_small(std::uint32_t level) { g_rest_wanted.store(std::min(level, 2u), std::memory_order_relaxed); }
std::atomic<bool> g_keep_wanted{false};
void keep_pictures(bool yes) { g_keep_wanted.store(yes, std::memory_order_relaxed); }
bool once_more(unsigned later, bool in_any_case) {
    if (!g_gpu) return false;
    const bool own = !in_any_case && g_shown_frame && between::has_own(g_shown_frame + later);
    return g_gpu->once_more(static_cast<std::uint32_t>(g_shown_frame), own ? 0 : later);
}
void draw_lines(std::uint32_t eighths) { g_eighths_wanted.store(std::clamp(eighths, 4u, 8u), std::memory_order_relaxed); }

Stats take_stats() {
    const Stats s = g_stats;
    g_stats = Stats{};
    return s;
}

void draw(const State &s, const gs::Vertex *q, int count) {
    PS2_SPAN(g_drawing, kGeneral);
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 7u;
    prepare(s);
    if (g_skip) return;
    ++g_stats.draws;
    const bool uv = g_now.attributes & 0x100u;
    GpuVertex *v;
    std::uint16_t *i;
    std::uint32_t base;
    static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool corners = std::getenv("PS2_FAST_CORNERS"); corners && tracing()) {
        std::fprintf(stderr, "[shape] prim %X:", static_cast<unsigned>(s.prim));
        for (int n = 0; n < count; ++n) std::fprintf(stderr, " (%.2f %.2f %X; %.4f %.4f %.3f; %u %u; %u %u %u %u)", q[n].x / 16.0, q[n].y / 16.0, static_cast<unsigned>(q[n].z), static_cast<double>(q[n].s), static_cast<double>(q[n].t), static_cast<double>(q[n].q), q[n].u, q[n].v, q[n].r, q[n].g, q[n].b, q[n].a);
        std::fprintf(stderr, "\n");
    }
#endif
    if (prim == 6 && count >= 2) {
        if (!room(4, 6, v, i, base)) return;
        const GpuVertex a = convert(q[0], uv, q[1]), b = convert(q[1], uv, q[1]);
        Batch &all = g_batch;
        all.seen(b.a, b.a);
        const Draw &how = *all.draw;
        const int ox = static_cast<int>(-all.each.offset[0] * 16.0f), oy = static_cast<int>(-all.each.offset[1] * 16.0f), x0 = a.x - ox, y0 = a.y - oy, x1 = b.x - ox, y1 = b.y - oy;
        if (g_color && y0 <= 0 && y1 > static_cast<int>((g_color->height - 1 - spare_lines(*g_color)) * 16u) && x0 <= static_cast<int>(all.covered) && x1 > static_cast<int>(all.covered)) all.covered = static_cast<std::uint32_t>(x1);
        if (all.self) {
            const float ds = a.s - static_cast<float>(x0), dt = a.t - static_cast<float>(y0), most = how.linear ? 8.0f : 15.0f, least = how.linear ? 8.0f : 0.0f;
            all.itself &= uv && ds == b.s - static_cast<float>(x1) && dt == b.t - static_cast<float>(y1) && ds >= least && ds <= most && dt >= least && dt <= most && how.texture_offset[0] == 0 && how.texture_offset[1] == 0 &&
                          (!how.pixel.clamp || (how.clamp[0] <= 0 && how.clamp[1] <= 0));
        }
        v[0] = v[1] = v[2] = v[3] = b;
        v[0].x = v[2].x = a.x;
        v[0].y = v[1].y = a.y;
        v[0].s = v[2].s = a.s;
        v[0].t = v[1].t = a.t;
        for (int n = 0; n < 6; ++n) i[n] = static_cast<std::uint16_t>(base + order[n]);
        return;
    }
    if (prim >= 3 && prim <= 5 && count >= 3) {
        if (!room(3, 3, v, i, base)) return;
        g_batch.itself = false;
        for (int n = 0; n < 3; ++n) {
            v[n] = convert(q[n], uv, g_smooth ? q[n] : q[2]);
            g_batch.seen(v[n].a, v[n].a);
            i[n] = static_cast<std::uint16_t>(base + static_cast<std::uint32_t>(n));
        }
        return;
    }
    if ((prim == 1 || prim == 2) && count >= 2) {
        if (!room(4, 6, v, i, base)) return;
        const GpuVertex a = convert(q[0], uv, g_smooth ? q[0] : q[1]), b = convert(q[1], uv, q[1]);
        g_batch.seen(a.a, a.a), g_batch.seen(b.a, b.a), g_batch.itself = false;
        const int dx = std::abs(static_cast<int>(a.x) - static_cast<int>(b.x)), dy = std::abs(static_cast<int>(a.y) - static_cast<int>(b.y));
        v[0] = v[1] = a;
        v[2] = v[3] = b;
        const auto widen = [&](GpuVertex &p, int by) {
            if (dx >= dy) p.y = static_cast<std::uint16_t>(p.y + by);
            else p.x = static_cast<std::uint16_t>(p.x + by);
        };
        widen(v[0], -8), widen(v[1], 8), widen(v[2], -8), widen(v[3], 8);
        for (int n = 0; n < 6; ++n) i[n] = static_cast<std::uint16_t>(base + order[n]);
        return;
    }
    if (prim == 0) {
        if (!room(4, 6, v, i, base)) return;
        const GpuVertex a = convert(q[0], uv, q[0]);
        g_batch.seen(a.a, a.a), g_batch.itself = false;
        for (int n = 0; n < 4; ++n) {
            v[n] = a;
            v[n].x = static_cast<std::uint16_t>(a.x + ((n & 1) ? 8 : -8));
            v[n].y = static_cast<std::uint16_t>(a.y + ((n & 2) ? 8 : -8));
        }
        for (int n = 0; n < 6; ++n) i[n] = static_cast<std::uint16_t>(base + order[n]);
    }
}

std::uint32_t packet(const std::uint8_t *data, std::uint32_t qwc) {
    std::uint64_t tag, regs;
    std::memcpy(&tag, data, 8);
    std::memcpy(&regs, data + 8, 8);
    const std::uint32_t nloop = static_cast<std::uint32_t>(tag) & 0x7FFFu, prim = field(tag, 47, 11);
    if (field(tag, 58, 2) != 0 || !field(tag, 46, 1) || (prim & 7u) != 4u || field(tag, 60, 4) != 3 || (regs & 0xFFFu) != 0x412u || nloop < 3) return 0;
    const std::uint32_t length = 1 + nloop * 3;
    if (length > qwc || !(prim & 8u)) return 0;
    PS2_SPAN(g_drawing, kPacket);
    State &s = g_state;
    s.prim = prim;
    s.count = 0;
    prepare(s);
    std::uint32_t last[12];
    std::memcpy(last, data + 16 + static_cast<std::size_t>(nloop - 1) * 48, 48);
    std::memcpy(&s.q, last + 2, 4);
    if (g_skip) return length;
    std::uint32_t made = 0;
    const std::uint8_t *at = data + 16;
    for (std::uint32_t n = 2; n < nloop; ++n) {
        std::uint32_t w;
        std::memcpy(&w, at + n * 48 + 44, 4);
        made += !(w & 0x8000u);
    }
    if (!made) return length;
    g_stats.draws += made;
    GpuVertex *v;
    std::uint16_t *i;
    std::uint32_t base;
    if (!room(nloop, made * 3, v, i, base)) return length;
    g_batch.seen(0, 255), g_batch.itself = false;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool corners = std::getenv("PS2_FAST_CORNERS"); corners && tracing()) {
        std::fprintf(stderr, "[strip] prim %X, %u corners at %X:", prim, nloop, static_cast<unsigned>(data - g_ram));
        for (std::uint32_t n = 0; n < nloop; ++n) {
            std::uint32_t w[12];
            std::memcpy(w, at + n * 48, 48);
            float st[3];
            std::memcpy(st, w, 12);
            std::fprintf(stderr, " (%.2f %.2f%s; %.4f %.4f %.3f; %u %u %u %u)", w[8] / 16.0, w[9] / 16.0, w[11] & 0x8000u ? " no" : "", static_cast<double>(st[0]), static_cast<double>(st[1]), static_cast<double>(st[2]), w[4], w[5], w[6], w[7]);
        }
        std::fprintf(stderr, "\n");
    }
#endif
    for (std::uint32_t n = 0; n < nloop; ++n, ++v, at += 48) {
        std::uint32_t w[12];
        std::memcpy(w, at, 48);
        v->x = static_cast<std::uint16_t>(w[8]);
        v->y = static_cast<std::uint16_t>(w[9]);
        v->z = static_cast<float>((w[10] >> 4) & 0xFFFFFFu);
        v->r = static_cast<std::uint8_t>(w[4]);
        v->g = static_cast<std::uint8_t>(w[5]);
        v->b = static_cast<std::uint8_t>(w[6]);
        v->a = static_cast<std::uint8_t>(w[7]);
        std::memcpy(&v->s, w, 12);
        v->fog = static_cast<std::uint8_t>(w[11] >> 4);
        if (n >= 2 && !(w[11] & 0x8000u)) {
            i[0] = static_cast<std::uint16_t>(base + n - 2);
            i[1] = static_cast<std::uint16_t>(base + n - 1);
            i[2] = static_cast<std::uint16_t>(base + n);
            i += 3;
        }
    }
    return length;
}

namespace {

std::uint32_t g_strip_vertex = 0, g_strip_index = 0;
struct { std::uint32_t vertex, index; } g_ends[8];
View g_view;
std::uint32_t g_view_serial = 0;

std::uint32_t lit_alpha(const View &v, std::uint32_t least, std::uint32_t most) {
    const auto whole = [](float f) { return static_cast<std::uint32_t>(std::clamp(f, 0.0f, 255.0f) + 0.01f); };
    const auto &l = v.light;
    switch (v.look) {
    case Look::Paint:
    case Look::Morph:
        if (l[0][3] < 0) break;
        return whole(std::min(static_cast<float>(least) * l[0][3] + l[1][3], l[2][3])) | whole(std::min(static_cast<float>(most) * l[0][3] + l[1][3], l[2][3])) << 8;
    case Look::Lamps: {
        float more = 0;
        for (const int n : {4, 5, 6, 7, 11, 12, 13, 14}) {
            if (l[n][3] < 0) return 0 | 255 << 8;
            more += l[n][3];
        }
        return whole(std::min(l[3][3], l[15][3])) | whole(more > 0 ? l[15][3] : std::min(l[3][3], l[15][3])) << 8;
    }
    case Look::Mirror:
    case Look::Around:
        if (l[5][3] != 0 || l[4][3] < 0) break;
        return whole(static_cast<float>(least) * l[4][3]) | whole(static_cast<float>(most) * l[4][3]) << 8;
    case Look::Gleam: return 128 * 0x101u;
    }
    return 0 | 255 << 8;
}
std::uint32_t g_released = 0;

}

void view(const void *payload) {
    if (g_batch.open && g_batch.each.view) flush();
    ++g_view_serial;
    copy_words(&g_view, payload, offsetof(View, light));
    copy_words(g_view.light, static_cast<const std::uint8_t *>(payload) + offsetof(View, light), static_cast<std::uint32_t>(g_view.bytes() - offsetof(View, light)));
}

static void strip(const strips::Strip &t) {
    g_strip_vertex = t.vertex_end;
    g_strip_index = t.index_end;
    if (!g_gpu) return;
    PS2_SPAN(g_drawing, kPacket);
    State &s = g_state;
    s.prim = t.prim;
    s.count = 0;
    s.q = t.q;
    g_far = t.model & 1u;
    prepare(s);
    g_far = false;
    if (g_skip || !t.indices) return;
    Batch &b = g_batch;
    const View *const view = t.model & 1u ? &g_view : nullptr;
    Each &r = b.each;
    if (b.open && (r.stream == static_cast<bool>(view) || r.view != view || r.first_vertex != t.segment || r.first_index + r.indices != t.first_index)) flush();
    if (!b.open) {
        b.begin();
        r.stream = !view;
        r.view = view;
        r.view_serial = g_view_serial;
        r.offset[2] = b.draw->depth == Depth::GreaterEqual && !b.draw->depth_write ? 2 * b.draw->scale[2] : 0;
        r.first_vertex = t.segment;
        r.first_index = t.first_index;
    }
    if (view) {
        static std::uint32_t known = 0, of = 0, result = 0;
        const std::uint32_t range = t.model >> 8 & 0xFFFFu;
        if (known != g_view_serial || of != range) result = lit_alpha(g_view, range & 255u, range >> 8), known = g_view_serial, of = range;
        const std::uint32_t a = result;
        b.seen(a & 255u, a >> 8);
    } else b.seen(t.model >> 8 & 255u, t.model >> 16 & 255u);
    r.indices += t.indices;
    g_stats.draws += t.indices / 3;
    g_stats.vertices += t.vertices;
    g_stats.indices += t.indices;
}

void strips(const void *payload, std::uint32_t bytes) {
    const auto *t = static_cast<const strips::Strip *>(payload), *const end = t + bytes / sizeof *t;
    while (t != end) {
        strips::Strip all = *t;
        for (++t; t != end && t->prim == all.prim && !((t->model ^ all.model) & 1u) && t->segment == all.segment && t->first_index == all.first_index + all.indices; ++t) {
            all.model = (all.model & 1u) | std::min(all.model & 0xFF00u, t->model & 0xFF00u) | std::max(all.model & 0xFF0000u, t->model & 0xFF0000u);
            all.indices += t->indices;
            all.vertices += t->vertices;
            all.q = t->q;
            all.vertex_end = t->vertex_end;
            all.index_end = t->index_end;
        }
        strip(all);
    }
}

static void carry_out(std::uint32_t id) {
    const Upload &u = g_uploads[id];
    const std::uint32_t x = field(u.pos, 32, 11), y = field(u.pos, 48, 11);
    each_block(field(u.buf, 56, 6), field(u.buf, 32, 14), field(u.buf, 48, 6), x, y, x + field(u.reg, 0, 12), y + field(u.reg, 32, 12), [&](std::uint32_t b) { if (g_pending[b] == id) settle(b); });
}

void poll() {
    if (!g_gpu) return;
    const std::uint32_t done = g_gpu->finished();
    if (ipu::film::places_wanted() && g_seen.empty())
        for (const std::uint32_t id : g_waiting)
            if (g_uploads[id].film && g_uploads[id].owned && g_uploads[id].used < g_building) {
                carry_out(id);
                ++g_serial, ++g_memory_serial;
                break;
            }
    if (!g_seen.empty())
        std::erase_if(g_seen, [&](const Seen &s) {
            if (s.picture > done) return false;
            ipu::film::give_back(s.slot);
            return true;
        });
    if (done == g_released) return;
    g_released = done;
    if (strips::on()) strips::release(g_ends[done % 8].vertex, g_ends[done % 8].index);
}

void image_begin(const State &s) {
    const std::uint32_t psm = field(s.bitbltbuf, 56, 6), w = field(s.trxreg, 0, 12), h = field(s.trxreg, 32, 12);
    const std::uint32_t bits = is_index8(psm) ? 8 : is_index4(psm) ? 4 : is_16(psm) || psm == PSMZ16 || psm == PSMZ16S ? 16 : psm == PSMCT24 || psm == PSMZ24 ? 24 : 32;
    g_incoming = Incoming{};
    g_incoming.active = w && h;
    g_incoming.u.buf = s.bitbltbuf;
    g_incoming.u.pos = s.trxpos;
    g_incoming.u.reg = s.trxreg;
    g_incoming.want = (static_cast<std::size_t>(w) * h * bits + 7) / 8;
}

static void no_longer(std::uint32_t before, std::uint32_t blocks) {
    if (!before) return;
    Upload &o = g_uploads[before];
    if (o.owned -= blocks) return;
    ++g_done_with;
    film_over(o);
}

static void take_page(std::uint32_t b, std::uint32_t id, std::uint8_t mark, std::uint32_t tag) {
#ifdef __ARM_NEON
    std::uint32_t *const pending = g_pending + b, *const tags = g_tag + b;
    const std::uint32_t before = pending[0];
    const uint32x4_t is = vdupq_n_u32(before);
    uint32x4_t other = vdupq_n_u32(0);
    for (std::uint32_t k = 0; k < 32; k += 8) other = vorrq_u32(other, vorrq_u32(veorq_u32(vld1q_u32(pending + k), is), veorq_u32(vld1q_u32(pending + k + 4), is)));
    const uint8x16_t drawn = vorrq_u8(vld1q_u8(g_drawn + b), vld1q_u8(g_drawn + b + 16));
    std::uint32_t found[2];
    {
        const uint32x2_t a = vorr_u32(vget_low_u32(other), vget_high_u32(other)), d = vreinterpret_u32_u8(vorr_u8(vget_low_u8(drawn), vget_high_u8(drawn)));
        vst1_u32(found, vpmax_u32(a, d));
    }
    if (found[1])
        for (std::uint32_t k = 0; k < 32; ++k) hand(b + k, 0);
    if (!found[0]) no_longer(before, 32);
    else
        for (std::uint32_t k = 0; k < 32;) {
            const std::uint32_t one = pending[k];
            std::uint32_t n = 1;
            while (k + n < 32 && pending[k + n] == one) ++n;
            no_longer(one, n);
            k += n;
        }
    const uint32x4_t now = vdupq_n_u32(id), step = vdupq_n_u32(kTagStep * 4);
    static const std::uint32_t kFirst[4] = {0, kTagStep, kTagStep * 2, kTagStep * 3};
    uint32x4_t t = vaddq_u32(vdupq_n_u32(tag), vld1q_u32(kFirst));
    for (std::uint32_t k = 0; k < 32; k += 4) vst1q_u32(pending + k, now), vst1q_u32(tags + k, t), t = vaddq_u32(t, step);
    const uint8x16_t m = vdupq_n_u8(mark);
    vst1q_u8(g_meant + b, m), vst1q_u8(g_meant + b + 16, m);
#else
    for (std::uint32_t k = 0; k < 32; ++k) {
        hand(b + k, 0);
        g_meant[b + k] = mark;
        no_longer(g_pending[b + k], 1);
        g_pending[b + k] = id;
        g_tag[b + k] = tag + k * kTagStep;
    }
#endif
    g_page_tag[b / 32] = tag * kWeights.all + kTagStep * kWeights.steps;
}

static std::uint32_t take_blocks(const Grain &g, std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t columns, std::uint32_t rows, std::uint32_t id, std::uint8_t mark, std::uint32_t seed) {
    const std::uint32_t pages_per_row = std::max(1u, bw * 64 >> g.page_x), across = g.page_x - g.block_x, down = g.page_y - g.block_y, left = (1u << across) - 1, top = (1u << down) - 1;
    std::uint32_t *const pending = g_pending, *const tags = g_tag;
    std::uint32_t before = 0, run = 0, taken = 0;
    for (std::uint32_t y = y0; y < y0 + rows; ++y) {
        const std::uint32_t row = bp + (y >> down) * pages_per_row * 32;
        const std::uint8_t *const order = g_order[psm] + ((y & top) << across);
        for (std::uint32_t x = x0; x < x0 + columns; ++x) {
            const std::uint32_t b = (row + (x >> across) * 32 + order[x & left]) & (kBlocks - 1), was = pending[b];
            if (g_drawn[b]) hand(b, 0);
            g_meant[b] = mark;
            if (was == id) continue;
            if (was != before) {
                if (run) no_longer(before, run);
                before = was, run = 0;
            }
            ++run, ++taken;
            pending[b] = id;
            const std::uint32_t tag = seed + ((b - bp) & (kBlocks - 1)) * kTagStep;
            g_page_tag[b / 32] += (tag - tags[b]) * kWeights.of[b % 32];
            tags[b] = tag;
        }
    }
    if (run) no_longer(before, run);
    return taken;
}

void image_data(const std::uint8_t *data, std::size_t bytes) {
    Incoming &in = g_incoming;
    if (!in.active) return;
    PS2_SPAN(g_drawing, kUpload);
    Upload &u = in.u;
    const bool lasting = data >= g_ram && data < g_ram + kRamSize;
    if (ipu::film::Shown film; bytes == 16 && !u.bytes && in.want > 16 && ipu::film::shown(data, film)) {
        u.film = film.slot + 1;
        u.serial = film.serial;
        if (field(u.reg, 0, 12) != film.width || field(u.reg, 32, 12) > film.height || field(u.buf, 56, 6) != PSMCT32) return film_over(u);
        u.data = film.pixels;
        u.bytes = in.want;
    } else if (!u.bytes && lasting) {
        u.data = data;
        u.bytes = bytes;
    } else if (u.copy.empty() && lasting && u.data + u.bytes == data) {
        u.bytes += bytes;
    } else {
        if (u.copy.empty() && u.bytes) u.copy.assign(u.data, u.data + u.bytes);
        u.copy.insert(u.copy.end(), data, data + bytes);
        u.data = u.copy.data();
        u.bytes = u.copy.size();
    }
    if (u.bytes < in.want) return;
    in.active = false;
    u.bytes = in.want;
    if (u.film) u.print = mix(u.serial, 0xF11Du);
    const std::uint64_t inside = u.film ? u.print : look_at(u.data, u.bytes, u.print, u.copy.empty());
    if (tracing()) std::fprintf(stderr, "[image] %llu buf %llX pos %llX size %llX %s\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(u.buf), static_cast<unsigned long long>(u.pos), static_cast<unsigned long long>(u.reg), u.copy.empty() ? "in place" : "copied");
    u.hash = mix(inside, (u.buf >> 48) ^ (u.reg << 20) ^ u.pos);
    ++g_stats.uploads;
    ++g_serial, ++g_memory_serial;
    std::uint32_t id;
    if (g_free_uploads.empty()) {
        id = static_cast<std::uint32_t>(g_uploads.size());
        g_uploads.emplace_back();
    } else {
        id = g_free_uploads.back();
        g_free_uploads.pop_back();
    }
    const std::uint32_t dbp = field(u.buf, 32, 14), dbw = field(u.buf, 48, 6), psm = field(u.buf, 56, 6);
    const std::uint32_t x0 = field(u.pos, 32, 11), y0 = field(u.pos, 48, 11), w = field(u.reg, 0, 12), h = field(u.reg, 32, 12);
    const std::uint32_t seed = static_cast<std::uint32_t>(u.hash ^ (u.hash >> 32));
    const Grain g = grain(psm);
    Target *meant = nullptr;
    std::uint32_t meant_from = 0;
    if (!is_index8(psm) && !is_index4(psm) && !(dbw == 1 && w <= 16 && h <= 16))
        for (std::uint32_t n = 0; n < g_colour_count; ++n) {
            Target &t = g_targets[g_colours[n]];
            if (t.bw != dbw || grain(t.psm).page_h != g.page_h || dbp < t.bp || (dbp - t.bp) % 32u) continue;
            const std::uint32_t pages = (dbp - t.bp) / 32u, dx = pages % std::max(1u, dbw) * 64u + x0, dy = pages / std::max(1u, dbw) * g.page_h + y0;
            if (dx + w <= t.width && dy + h <= t.height && (!meant || t.used >= meant->used)) meant = &t, meant_from = dy;
        }
    if (meant) {
        meant->stale_from = meant->stale == Target::kCurrent ? meant_from : std::min(meant->stale_from, meant_from);
        if (meant->stale == Target::kCurrent) meant->stale = Target::kMeant;
    }
    const std::uint8_t mark = meant ? static_cast<std::uint8_t>(index_of(meant) + 1) : 0;
    const bool thin = psm == PSMCT24 || psm == PSMZ24 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH;
    const std::uint32_t columns = ((x0 + w - 1) >> g.block_x) - (x0 >> g.block_x) + 1, rows = ((y0 + h - 1) >> g.block_y) - (y0 >> g.block_y) + 1;
    const bool cut[4] = {(x0 & (g.block_w - 1)) != 0, ((x0 + w) & (g.block_w - 1)) != 0, (y0 & (g.block_h - 1)) != 0, ((y0 + h) & (g.block_h - 1)) != 0};
    std::uint32_t taken = 0, column = 0, row = 0;
    if (!thin && !x0 && w == std::max(dbw * 64, g.page_w) && !((y0 | h) & (g.page_h - 1)) && !(dbp & 31u) && dbp + (y0 >> g.page_y) * (w >> g.page_x) * 32 + rows * columns <= kBlocks) {
        const std::uint32_t from = dbp + (y0 >> g.page_y) * (w >> g.page_x) * 32, to = from + rows * columns;
        for (std::uint32_t b = from; b < to; b += 32) take_page(b, id, mark, seed + (b - dbp) * kTagStep);
        taken = to - from;
    } else if (!thin && !(cut[0] | cut[1] | cut[2] | cut[3])) {
        taken = take_blocks(g, psm, dbp, dbw, x0 >> g.block_x, y0 >> g.block_y, columns, rows, id, mark, seed);
    } else
    each_block(psm, dbp, dbw, x0, y0, x0 + w, y0 + h, [&](std::uint32_t b) {
        const bool whole = !thin && !(column == 0 && cut[0]) && !(column + 1 == columns && cut[1]) && !(row == 0 && cut[2]) && !(row + 1 == rows && cut[3]);
        if (++column == columns) column = 0, ++row;
        hand(b, 0);
        g_meant[b] = mark;
        if (g_pending[b] == id) return;
        if (!whole) settle(b);
        release_pending(b);
        g_pending[b] = id;
        const std::uint32_t tag = seed + ((b - dbp) & (kBlocks - 1)) * kTagStep;
        g_page_tag[b / 32] += (tag - g_tag[b]) * kWeights.of[b % 32];
        g_tag[b] = tag;
        ++taken;
    });
    u.owned = u.blocks = taken;
    u.born = g_drawn_frames;
    if (!taken) film_over(u);
    g_uploads[id] = std::move(u);
    if (!g_uploads[id].copy.empty()) g_uploads[id].data = g_uploads[id].copy.data();
    g_waiting.push_back(id);
    if (!taken) ++g_done_with;
    if (g_done_with > 512) sweep();
    u = Upload{};
}

void known(std::uint32_t number, std::uint32_t frame) {
    g_known_number = number;
    if (!frame) return;
    g_drawn_frame = frame;
    if (g_last_frame && frame - g_last_frame - 1 < 12)
        for (std::uint32_t f = g_last_frame + 1; f != frame && !g_trade_due; ++f) g_trade_due = between::left_out(f);
}

void look_again() { g_look_again.fetch_add(1, std::memory_order_release); }

void secure(const std::uint8_t *data, std::size_t bytes) {
    const auto keep = [&](Upload &u) {
        if (u.lasting() || !u.bytes || u.data >= data + bytes || u.data + u.bytes <= data) return;
        u.copy.assign(u.data, u.data + u.bytes);
        u.data = u.copy.data();
    };
    if (g_incoming.active) keep(g_incoming.u);
    for (const std::uint32_t id : g_waiting)
        if (g_uploads[id].owned) keep(g_uploads[id]);
}

void images_came(std::uint32_t sent) {
    constexpr std::uint32_t kPictures = 256;
    static std::uint32_t first[kPictures] = {}, picture = 0;
    if (picture != g_drawn_frames) first[(picture = g_drawn_frames) % kPictures] = sent;
    std::uint32_t done = sent;
    if (g_incoming.active && !g_incoming.u.lasting()) return;
    for (const std::uint32_t id : g_waiting) {
        const Upload &u = g_uploads[id];
        if (!u.owned || u.lasting()) continue;
        if (g_drawn_frames - u.born >= kPictures) return;
        done = first[u.born % kPictures];
        break;
    }
    if (static_cast<std::int32_t>(done - g_images_done.load(std::memory_order_relaxed)) > 0) g_images_done.store(done, std::memory_order_release);
}

struct KnownClut {
    std::uint32_t tags[4] = {}, format = 0, palette = 0, unused[2] = {};
} g_known_clut[2048];

void load_clut(const State &s, std::uint64_t tex0) {
    const std::uint32_t low = static_cast<std::uint32_t>(tex0), high = static_cast<std::uint32_t>(tex0 >> 32), psm = low >> 20 & 63u;
    constexpr std::uint64_t kEight = 1ull << PSMT8 | 1ull << PSMT8H, kIndexed = kEight | 1ull << PSMT4 | 1ull << PSMT4HL | 1ull << PSMT4HH;
    if (!(kIndexed >> psm & 1u)) return;
    PS2_SPAN(g_drawing, kPalette);
    const bool eight = kEight >> psm & 1u;
    const std::uint32_t cbp = high >> 5 & 0x3FFFu, cpsm = high >> 19 & 15u, csm = high >> 23 & 1u, csa = high >> 24 & 31u;
    const std::uint32_t entries = eight ? 256 : 16, rows = entries / 16, format = cpsm == 0 ? static_cast<std::uint32_t>(PSMCT32) : cpsm;
    const std::uint32_t texclut = static_cast<std::uint32_t>(s.texclut);
    const std::uint32_t first_row = is_16(format) ? csa : csm ? csa : eight ? 0 : csa & 15u;
    const auto settle_into = [&](std::uint32_t p) __attribute__((always_inline)) {
        if (rows == 16 && !first_row) {
            if (g_clut.all() == p) return;
            g_clut.whole = p, g_clut.over = 0;
            ++g_serial;
            return;
        }
        if (rows == 1) {
            const Slot is = g_clut.at(first_row);
            if (is.palette == p && !is.row && !is.drawn) return;
            g_clut.slots[first_row] = Slot{p, 0, false};
            if (first_row < 16 && g_clut.whole) g_clut.over |= 1u << first_row;
            ++g_serial;
            return;
        }
        g_clut.spread();
        for (std::uint32_t i = 0; i < rows; ++i) g_clut.slots[(first_row + i) & 31u] = Slot{p, i, false};
        g_clut.whole = 0;
        ++g_serial;
    };
    const std::uint32_t blocks = eight ? 4 : 1;
    KnownClut *known = nullptr;
    if (format == PSMCT32 && !csm && cbp + blocks <= kBlocks && !g_toning) {
        std::uint32_t drawn = g_drawn[cbp];
        if (eight) std::memcpy(&drawn, g_drawn + cbp, 4);
        if (!drawn) {
            const std::uint32_t *const tag = g_tag + cbp;
            known = &g_known_clut[((tag[0] + eight) * 0x9E3779B1u) >> 21];
            if (known->tags[0] == tag[0] && known->format == 1u + eight && (!eight || (known->tags[1] == tag[1] && known->tags[2] == tag[2] && known->tags[3] == tag[3])) && g_palette_numbers.good(known->palette)) return settle_into(known->palette);
        }
    }
    std::uint64_t key = mix(format | entries << 8 | csm << 20, csm ? texclut : 0);
    if (format != PSMCT32) key = mix(key, s.texa);
    bool drawn = false;
    const std::uint32_t w = csm ? entries : eight ? 16 : 8, h = csm ? 1 : eight ? 16 : 2, bw = csm ? field(texclut, 0, 6) : 1;
    const std::uint32_t x0 = csm ? field(texclut, 6, 6) * 16 : 0, y0 = csm ? field(texclut, 12, 10) : 0;
    bool sent = false;
    each_block(format, cbp, bw, x0, y0, x0 + w, y0 + h, [&](std::uint32_t b) {
        const bool theirs = g_drawn[b] != 0;
        key = mix(key, theirs ? 0x7468656Du : g_tag[b]);
        drawn |= theirs, sent |= !theirs;
    });
    if (drawn && sent && !g_toning) drawn = false, ++g_stats.half_drawn;
    if (g_toning && cbp - g_tone_page < 32) drawn = true;
    if (drawn) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        static const char *const at = std::getenv("PS2_CLUT_TRACE");
        static const std::uint64_t when = at ? std::strtoull(at, nullptr, 10) : 0;
        if (at && frame_count() - when < 3)
            each_block(format, cbp, bw, x0, y0, x0 + w, y0 + h, [&](std::uint32_t b) {
                const Target *const t = g_drawn[b] ? &g_targets[g_drawn[b] - 1] : nullptr;
                std::fprintf(stderr, "[clut] tex0 %016llX block %04X is drawn: target %u at %04X, %u wide, %ux%u, format %02X, waits for upload %u, meant %u, toning %d\n", static_cast<unsigned long long>(tex0), b, g_drawn[b], t ? t->bp : 0, t ? t->bw : 0, t ? t->width : 0, t ? t->height : 0, t ? t->psm : 0, g_pending[b], g_meant[b], g_toning);
            });
#endif
        ++g_serial;
        g_clut.spread();
        for (std::uint32_t i = 0; i < rows; ++i) g_clut.slots[(first_row + i) & 31u].drawn = true;
        g_clut.whole = 0;
        if (!g_toning) remark("a palette taken from a drawn picture", tex0);
        return;
    }
    const auto it = g_palettes.find(key);
    const Palette *p = it == g_palettes.end() ? nullptr : palette(it->second);
    if (!p) {
        settle_area(format, cbp, bw, x0, y0, x0 + w, y0 + h);
        std::uint32_t rgba[256];
        for (std::uint32_t i = 0; i < entries; ++i) {
            std::uint32_t x = x0 + i, y = y0;
            if (!csm && eight) {
                const std::uint32_t j = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
                x = j & 15u;
                y = j >> 4;
            } else if (!csm) {
                x = i & 7u;
                y = i >> 3;
            }
            std::uint32_t c = read_pixel(format, cbp, bw, x, y);
            if (is_16(format)) c = expand16(c, s.texa);
            else if (format == PSMCT24) c = expand24(c, s.texa);
            rgba[i] = c;
        }
        p = take_palette(key, entries, rgba);
    }
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const char *const at = std::getenv("PS2_CLUT_TRACE");
    static const std::uint64_t when = at ? std::strtoull(at, nullptr, 10) : 0;
    if (at && frame_count() - when < 3) {
        std::uint32_t block = 0;
        each_block(format, cbp, bw, x0, y0, x0 + 1, y0 + 1, [&](std::uint32_t b) { block = b; });
        const std::uint32_t id = g_pending[block];
        settle_area(format, cbp, bw, x0, y0, x0 + w, y0 + h);
        std::uint32_t other = 0;
        for (std::uint32_t i = 0; i < 16; ++i) {
            std::uint32_t c = read_pixel(format, cbp, bw, x0 + (csm ? i : i & 7u), y0 + (csm ? 0 : i >> 3));
            if (is_16(format)) c = expand16(c, s.texa);
            else if (format == PSMCT24) c = expand24(c, s.texa);
            if (!eight) other += c != p->cpu[i];
        }
        std::fprintf(stderr, "[clut] tex0 %016llX block %04X tag %08X key %016llX %s%s; waits for upload %u (%zu bytes at %08X, print %016llX, hash %016llX, born %u); %08X %08X %08X %08X\n", static_cast<unsigned long long>(tex0), block, g_tag[block], static_cast<unsigned long long>(key), it == g_palettes.end() ? "made" : "known", other ? " BUT OTHERS ARE THERE" : "",
                     id, id ? g_uploads[id].bytes : 0, id && g_uploads[id].data >= g_ram && g_uploads[id].data < g_ram + kRamSize ? static_cast<unsigned>(g_uploads[id].data - g_ram) : 0u, id ? static_cast<unsigned long long>(g_uploads[id].print) : 0ull, id ? static_cast<unsigned long long>(g_uploads[id].hash) : 0ull, id ? g_uploads[id].born : 0u, p->cpu[0], p->cpu[1], p->cpu[2], p->cpu[3]);
    }
#endif
    if (known) {
        known->format = 1u + eight, known->palette = p->number;
        for (std::uint32_t k = 0; k < blocks; ++k) known->tags[k] = g_tag[cbp + k];
    }
    g_palette_numbers.touch(p->number);
    settle_into(p->number);
}

namespace {

struct Wanted {
    Target *target = nullptr;
    Handle handle = 0;
    std::uint32_t psm = 0, x = 0, y = 0, width = 0, height = 0, due = 0;
    std::uint32_t picture = 0;
    void (*take)(const std::uint8_t *, std::size_t) = nullptr;
};
std::vector<Wanted> g_wanted;

bool find_wanted(const State &s, Wanted &w) {
    const std::uint32_t sbp = field(s.bitbltbuf, 0, 14), sbw = field(s.bitbltbuf, 16, 6);
    w.psm = field(s.bitbltbuf, 24, 6);
    w.x = field(s.trxpos, 0, 11);
    w.y = field(s.trxpos, 16, 11);
    w.width = field(s.trxreg, 0, 12);
    w.height = field(s.trxreg, 32, 12);
    Target *t = nullptr;
    each_block(w.psm, sbp, sbw, w.x, w.y, w.x + w.width, w.y + w.height, [&](std::uint32_t b) {
        if (g_drawn[b]) t = &g_targets[g_drawn[b] - 1];
        else settle(b);
    });
    if (!t) return false;
    const std::uint32_t pages = (sbp - t->bp) / 32u, dx = pages % std::max(1u, t->bw) * 64u, dy = pages / std::max(1u, t->bw) * grain(t->psm).page_h;
    if (t->bw != sbw || grain(t->psm).page_h != grain(w.psm).page_h || t->depth || (sbp - t->bp) % 32u || w.x + dx + w.width > t->width || w.y + dy + w.height > t->height) {
        remark("a drawn picture read back in another format", s.bitbltbuf, t->bp);
        return false;
    }
    w.target = t;
    w.handle = t->handle;
    w.x += dx;
    w.y += dy;
    return true;
}

std::uint32_t in_format(std::uint32_t psm, std::uint32_t c) {
    return is_16(psm) ? ((c >> 3) & 31u) | ((c >> 6) & 0x3E0u) | ((c >> 9) & 0x7C00u) | ((c >> 16) & 0x8000u) : c;
}

void hand_out() {
    PS2_SPAN(g_drawing, kReadBack);
    std::size_t kept = 0;
    const std::uint32_t done = g_wanted.empty() ? 0 : g_gpu->finished();
    for (std::size_t n = 0; n < g_wanted.size(); ++n) {
        const Wanted w = g_wanted[n];
        if (std::any_of(g_wanted.begin() + static_cast<std::ptrdiff_t>(n) + 1, g_wanted.end(), [&](const Wanted &o) { return o.take == w.take && (o.handle != w.handle || o.x != w.x || o.y != w.y); })) continue;
        if (w.due > g_drawn_frames || (static_cast<std::int32_t>(done - w.picture) < 0 && w.due + 4 > g_drawn_frames)) {
            g_wanted[kept++] = w;
            continue;
        }
        if (w.target->handle != w.handle) continue;
        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(w.width) * w.height);
        g_stats.read_back += static_cast<std::uint32_t>(pixels.size());
        g_gpu->read(w.handle, w.x, w.y, w.width, w.height, pixels.data(), false);
        if (is_16(w.psm)) {
            std::vector<std::uint16_t> small(pixels.size());
            for (std::size_t i = 0; i < pixels.size(); ++i) small[i] = static_cast<std::uint16_t>(in_format(w.psm, pixels[i]));
            w.take(reinterpret_cast<const std::uint8_t *>(small.data()), small.size() * 2);
        } else {
            w.take(reinterpret_cast<const std::uint8_t *>(pixels.data()), pixels.size() * 4);
        }
    }
    g_wanted.resize(kept);
}

}

void download(const State &s) {
    Wanted w;
    if (!find_wanted(s, w)) return;
    flush();
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(w.width) * w.height);
    g_gpu->read(w.handle, w.x, w.y, w.width, w.height, pixels.data());
    unbind();
    const std::uint32_t sbp = field(s.bitbltbuf, 0, 14), sbw = field(s.bitbltbuf, 16, 6), x0 = field(s.trxpos, 0, 11), y0 = field(s.trxpos, 16, 11);
    const bool whole = w.psm == PSMCT32 || w.psm == PSMCT24;
    for (std::uint32_t y = 0; y < w.height; ++y) {
        const std::uint32_t *const row = pixels.data() + static_cast<std::size_t>(y) * w.width;
        if (whole) write_row(sbp, sbw, x0, y0 + y, w.width, row, w.psm == PSMCT24 ? 0xFFFFFFu : ~0u);
        else
            for (std::uint32_t x = 0; x < w.width; ++x) write_pixel(w.psm, sbp, sbw, x0 + x, y0 + y, in_format(w.psm, row[x]));
    }
}

void download_later(const State &s, void (*take)(const std::uint8_t *, std::size_t)) {
    Wanted w;
    if (grain(field(s.bitbltbuf, 24, 6)).page_w != 64 || field(s.bitbltbuf, 24, 6) == PSMCT24 || !find_wanted(s, w) || g_wanted.size() > 16) return;
    w.due = g_drawn_frames + 2, w.picture = g_building;
    w.take = take;
    g_wanted.push_back(w);
}

void local_copy(const State &s) {
    remark("a copy within GS memory", s.bitbltbuf, s.trxreg);
    State from = s;
    download(from);
    const std::uint32_t sbp = field(s.bitbltbuf, 0, 14), sbw = field(s.bitbltbuf, 16, 6), spsm = field(s.bitbltbuf, 24, 6), dpsm = field(s.bitbltbuf, 56, 6);
    const std::uint32_t sx = field(s.trxpos, 0, 11), sy = field(s.trxpos, 16, 11), dir = field(s.trxpos, 59, 2), w = field(s.trxreg, 0, 12), h = field(s.trxreg, 32, 12);
    const std::uint32_t bits = is_index8(dpsm) ? 8 : is_index4(dpsm) ? 4 : is_16(dpsm) ? 16 : dpsm == PSMCT24 ? 24 : 32;
    std::vector<std::uint8_t> bytes((static_cast<std::size_t>(w) * h * bits + 7) / 8);
    std::size_t bit = 0;
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x, bit += bits) {
            const std::uint32_t c = read_pixel(spsm, sbp, sbw, (sx + ((dir & 1u) ? w - 1 - x : x)) & 2047u, (sy + ((dir & 2u) ? h - 1 - y : y)) & 2047u);
            if (bits == 4) bytes[bit / 8] |= static_cast<std::uint8_t>((c & 15u) << (bit & 4));
            else std::memcpy(bytes.data() + bit / 8, &c, bits / 8);
        }
    image_begin(s);
    image_data(bytes.data(), bytes.size());
}

bool present(DisplayRegs &r, bool drawn, bool latest) {
    const std::uint32_t of = std::exchange(g_drawn_frame, 0), age = static_cast<std::uint32_t>(r.frame) - of;
    g_shown_frame = drawn && of && age >= 1 && age <= 4 ? r.frame - age : 0;
    if (g_shown_frame) latest = true;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool tell = std::getenv("PS2_PRESENTS"); tell) std::fprintf(stderr, "[present] %llu odd %llu drawn %d, lists of %u, shows %05llX", static_cast<unsigned long long>(r.frame), static_cast<unsigned long long>(r.odd), drawn, of, static_cast<unsigned long long>(r.dispfb[1] & 511u));
#endif
    PS2_SPAN(g_drawing, kPresent);
    flush();
    bool news = false;
    const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
    if (tracing()) std::fprintf(stderr, "[show] %llu pmode %llX smode2 %llX dispfb %llX %llX display %llX %llX, %u drawn\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(r.pmode), static_cast<unsigned long long>(r.smode2),
                                static_cast<unsigned long long>(r.dispfb[0]), static_cast<unsigned long long>(r.dispfb[1]), static_cast<unsigned long long>(r.display[0]), static_cast<unsigned long long>(r.display[1]), g_stats.batches);
    if (circuit >= 0) {
        const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
        const std::uint32_t bp = field(fb, 0, 9) * 32, bw = field(fb, 9, 6), psm = field(fb, 15, 5), dbx = field(fb, 32, 11), dby = field(fb, 43, 11);
        const std::uint32_t width = (field(disp, 32, 12) + 1) / (field(disp, 23, 4) + 1);
        std::uint32_t height = (field(disp, 44, 11) + 1) / (field(disp, 27, 2) + 1);
        if ((r.smode2 & 3u) == 3u) height = (height + 1) / 2;
        if (bw && width && height && width <= 1024 && height <= 1024) {
            Target *t = find_target(false, bp, bw);
            bool there = t && dby + height <= t->height + 32;
            if (!there) {
                t = take_target(false, bp, bw, psm, dby + height);
                t->stale = Target::kAll;
                t->stale_from = 0;
            }
            t->displayed = g_frame, t->odd = r.odd & 1u;
            if (latest) {
                for (Target &c : g_targets)
                    if (c.handle && !c.depth && c.bw == bw && c.displayed + 60 > g_frame && c.changed > t->changed && dby + height <= c.height + 32) t = &c;
                r.odd = t->odd;
            }
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
            if (static const bool tell = std::getenv("PS2_PRESENTS"); tell) {
                std::fprintf(stderr, ", target %u, changed %u, seen %u;", t->handle, t->changed, t->seen);
                for (const Target &c : g_targets)
                    if (c.handle && !c.depth && c.bw == bw && c.changed > t->changed) std::fprintf(stderr, " later: %u at %X %ux%u (%u)", c.handle, c.bp, c.width, c.height, c.changed);
                std::fprintf(stderr, "\n");
            }
#endif
            refresh(*t, dby + height);
            t->used = g_frame;
            if (t->changed != t->seen) {
                t->seen = t->changed;
                news = true;
                g_gpu->present(t->handle, static_cast<float>(dbx), static_cast<float>(dby), static_cast<float>(width), static_cast<float>(height));
                g_on_screen = t;
            }
        }
    }
    if (drawn) {
        if (of) g_last_frame = of;
        g_trade_due = false;
        unbind();
        g_gpu->keep(g_keep_wanted.load(std::memory_order_relaxed));
        const std::uint32_t number = g_gpu->next_frame();
        g_building = number + 1;
        g_ends[number % 8] = {g_strip_vertex, g_strip_index};
        poll();
        plan_rests();
        ++g_drawn_frames;
        hand_out();
        PS2_SPAN_NEXT(g_drawing, 31);
    }
    g_prepared = false;
    g_toning = false;
    ++g_frame;
    sweep();
    if (const std::uint32_t wanted = g_eighths_wanted.load(std::memory_order_relaxed); wanted != g_eighths && drawn) {
        g_eighths = wanted;
        for (Target &t : g_targets)
            if (t.handle && t.lines != lines_of(t.width, t.height)) remake(t, lines_of(t.width, t.height));
        unbind();
    }
    if (drawn)
        for (std::size_t done = 0, k = 0; done < 64 * 1024 && k < g_waiting.size();) {
            const std::uint32_t id = g_waiting[k];
            const Upload &u = g_uploads[id];
            if (u.born + 3 > g_drawn_frames) break;
            if (u.film && u.born + 10 > g_drawn_frames) {
                ++k;
                continue;
            }
            done += u.bytes;
            carry_out(id);
            g_waiting.erase(g_waiting.begin() + static_cast<std::ptrdiff_t>(k));
            drop(id);
        }
    if (g_frame % 8 == 0) {
        std::erase_if(g_textures, [](const auto &e) {
            const std::uint32_t number = e.second, used = g_texture_numbers.last(number);
            if (used + (used <= g_texture[number & 0xFFFFu].born + 1 ? 8 : 600) > g_frame) return false;
            forget_texture(number, true);
            return true;
        });
    }
    if (g_frame % 64 == 0) {
        std::erase_if(g_palettes, [](const auto &e) {
            const std::uint32_t number = e.second;
            if (g_palette_numbers.last(number) + 300 > g_frame || number == g_clut.whole) return false;
            for (const Slot &s : g_clut.slots)
                if (s.palette == number) return false;
            g_gpu->free_palette(palette(number)->gpu, palette(number)->colors);
            g_palette_numbers.give(number);
            return true;
        });
        for (Target &t : g_targets)
            if (t.handle && t.used + 300 < g_frame) forget(t);
    }
    return news;
}

}
