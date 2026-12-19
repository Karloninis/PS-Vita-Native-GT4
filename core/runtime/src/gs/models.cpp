#include "models.hpp"

#include "queue.hpp"
#include "strips.hpp"
#include "../beside.hpp"
#include "../copy.hpp"
#include "../hw.hpp"
#include "../vif.hpp"
#include "../vu_micro.hpp"

#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2/vu_ops.hpp"

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <vector>

namespace ps2::models {

bool g_learning = false, g_waiting = false, g_ready = false;

namespace {

constexpr std::uint32_t kMost = 64;
constexpr std::uint32_t kChunk = 49152;
constexpr std::uint32_t kEntries = 16384, kRows = 8192;
constexpr std::uint32_t kLines = 36;

constexpr float kOne = 32256.0f;

using gs::fast::Form;
using gs::fast::Look;

struct Reading {
    bool whole = false;
    std::uint8_t normal = 0;
    bool pair = false;
    std::uint8_t bits() const { return static_cast<std::uint8_t>(whole | normal << 1 | pair << 3); }
};

constexpr std::uint8_t kUnknown = 255;
constexpr std::uint32_t kRuns = 18;

struct alignas(32) Entry {
    std::uint32_t address = 0;
    std::uint16_t next = 0, words = 0;
    std::uint32_t sum = 0;
    std::uint32_t uses = 0;
    std::uint32_t first = 0;
    std::uint16_t prim = 0;
    std::uint8_t count = 0, lines = 0, turn = 0;
    std::uint8_t reading = 0;
    Form form = Form::Large;
    std::uint8_t sets = 0;
    float middle[3], reach[3], last[3];
    std::uint32_t mask_before = 0, mask_after = 0;
    std::uint16_t cycle = 0, chunk = 0;
    std::uint8_t strips = 0, triangles = 0;
    std::uint8_t run[kRuns] = {};
    float apex[3] = {};
    std::int8_t axis[3] = {};
    std::uint8_t cone = kUnknown;
    std::uint32_t mode_after = 0;
    std::uint8_t alpha_least = 0, alpha_most = 255;
    std::uint16_t after = 0;
    std::uint32_t known = 0;
};
static_assert(sizeof(Entry) == 128 && sizeof(Form) == 1);
using gs::strips::kQuads;

struct Rest {
    std::uint64_t ends = 0, odd = 0;
    std::uint32_t sums[kLines];
    std::uint16_t mate = 0;
    std::uint16_t near = 0;
    std::uint32_t row_after[4] = {};
    float other[3] = {};
};

struct Chunk {
    std::uint32_t last = 0;
    std::uint16_t entries = 0;
    bool used = false;
};

gs::fast::Models g_room;
struct Freed {
    void operator()(Entry *e) const { ::operator delete[](e, std::align_val_t{32}); }
};
std::unique_ptr<Entry[], Freed> g_entries;
std::unique_ptr<Rest[]> g_rest;
std::vector<std::uint16_t> g_free;
std::uint16_t g_rows[kRows];
std::vector<Chunk> g_chunks;
struct { std::uint32_t chunk = ~0u, used = kChunk; } g_filling[4];
Counts g_counts;
std::atomic<bool> g_less{false};

struct Restless {
    std::uint32_t address = 0, until = 0;
} g_restless[1024];
std::uint32_t g_meetings = 0;

Waiting g_passed;
Entry *g_entry = nullptr;

constexpr std::uint32_t kPage = 12, kPages = kRamSize >> kPage;
std::uint16_t g_begin[kPages];
std::atomic<std::uint16_t> g_pages[kPages];
std::uint32_t g_met = 0;
std::uint32_t g_cones = 0;

#ifndef PS2_VITA
const bool g_as_before = std::getenv("PS2_MODELS_BEFORE");
std::atomic<std::uint8_t> g_marks[kPages];
#else
constexpr bool g_as_before = false;
#endif

#if defined(PS2_VITA) || defined(PS2_PLAIN)
void refuse(int, std::uint32_t, std::uint32_t) {}
#else
std::map<std::uint64_t, std::uint32_t> g_refusals;
void refuse(int why, std::uint32_t address, std::uint32_t itop) {
    static const bool wanted = std::getenv("PS2_MODELS_LOG");
    if (wanted) ++g_refusals[static_cast<std::uint64_t>(why) << 32 | itop << 16 | address];
}
#endif

struct Lesson {
    const std::uint32_t *at = nullptr;
    std::size_t words = 0;
    std::uint32_t top = 0;
    bool masked = false;
    std::uint8_t sets = 0;
    Settings before, after;
} g_lesson;

std::uint32_t row_of(std::uint32_t address) { return (address >> 4) * 0x9E3779B1u >> 19; }
std::uint32_t where(const std::uint32_t *at) { return static_cast<std::uint32_t>(reinterpret_cast<const std::uint8_t *>(at) - g_ram); }

std::uint32_t sum(const std::uint32_t *from, const std::uint32_t *to) {
    std::uint32_t a = 0x9E3779B1u, b = 0x85EBCA77u;
    for (; from + 2 <= to; from += 2) a = (a ^ from[0]) * 0x9E3779B1u, b = (b ^ from[1]) * 0x85EBCA77u;
    if (from < to) a = (a ^ *from) * 0x9E3779B1u;
    return a ^ (b >> 15) ^ (b << 17);
}

PS2_HOT std::uint32_t sum16(const std::uint32_t *from) {
#ifdef __ARM_NEON
    const uint32x4_t a = vld1q_u32(from), b = vld1q_u32(from + 4), c = vld1q_u32(from + 8), d = vld1q_u32(from + 12);
    const uint32x2_t k = {0x9E3779B1u, 0x85EBCA77u};
    uint32x4_t x = vmlaq_lane_u32(b, a, k, 0), y = vmlaq_lane_u32(d, c, k, 1);
    x = veorq_u32(x, vshrq_n_u32(x, 15));
    x = vmlaq_lane_u32(y, x, k, 1);
    x = veorq_u32(x, vshrq_n_u32(x, 13));
    const uint32x2_t z = vmla_lane_u32(vget_high_u32(x), vget_low_u32(x), k, 0);
    return vget_lane_u32(vmla_lane_u32(vrev64_u32(z), z, k, 1), 0);
#else
    return sum(from, from + 16);
#endif
}

PS2_HOT std::uint32_t line(const std::uint32_t *at, std::uint32_t words, std::uint32_t n) {
    const std::uint32_t skew = where(at) >> 2 & 15u, end = n * 16 + 16 - skew;
    if ((n || !skew) && end <= words) return sum16(at + end - 16);
    return sum(at + (n ? end - 16 : 0), at + std::min(words, end));
}

template <typename F>
void each_page(const Entry &e, F f) {
    for (std::uint32_t p = e.address >> kPage; p <= (e.address + e.words * 4u - 1) >> kPage; ++p) f(g_pages[p % kPages]);
}

void enter(std::uint16_t k) {
    Entry &e = g_entries[k];
    std::uint16_t &row = g_rows[row_of(e.address)], &near = g_begin[e.address >> kPage], &mate = g_chunks[e.chunk].entries;
    e.next = std::exchange(row, k);
    g_rest[k].near = std::exchange(near, k);
    g_rest[k].mate = std::exchange(mate, k);
    each_page(e, [](auto &many) { many.store(static_cast<std::uint16_t>(many.load(std::memory_order_relaxed) + 1), std::memory_order_relaxed); });
#ifndef PS2_VITA
    if (g_as_before) each_page(e, [](auto &many) { g_marks[&many - g_pages].store(1, std::memory_order_relaxed); });
#endif
}

void forget(std::uint16_t k) {
    Entry &e = g_entries[k];
    if (!e.address) return;
    for (std::uint16_t *p = &g_rows[row_of(e.address)]; *p; p = &g_entries[*p].next)
        if (*p == k) {
            *p = e.next;
            break;
        }
    for (std::uint16_t *p = &g_begin[e.address >> kPage]; *p; p = &g_rest[*p].near)
        if (*p == k) {
            *p = g_rest[k].near;
            break;
        }
    each_page(e, [](auto &many) { many.store(static_cast<std::uint16_t>(many.load(std::memory_order_relaxed) - 1), std::memory_order_relaxed); });
    e.address = 0;
}

std::int32_t make_way(bool only_full = false) {
    const std::uint32_t now = gs::strips::position();
    std::uint32_t best = ~0u;
    for (std::uint32_t k = 0; k < g_chunks.size(); ++k) {
        if (k == g_filling[0].chunk || k == g_filling[1].chunk || k == g_filling[2].chunk || (only_full && !g_chunks[k].entries)) continue;
        if (best == ~0u || (!g_chunks[k].used && g_chunks[best].used) || (g_chunks[k].used == g_chunks[best].used && now - g_chunks[k].last > now - g_chunks[best].last)) best = k;
    }
    if (best == ~0u) return -1;
    Chunk &c = g_chunks[best];
    if (c.used && (g_as_before ? static_cast<std::int32_t>(gs::strips::free_before() - c.last) < 0 : now - c.last < now - gs::strips::free_before())) return -1;
    for (std::uint16_t k = c.entries; k; k = g_rest[k].mate) {
        forget(k);
        g_free.push_back(k);
    }
    c = Chunk{now, 0, false};
    return static_cast<std::int32_t>(best);
}

std::uint8_t *room(Form form, std::uint32_t bytes) {
    auto &f = g_filling[static_cast<int>(form)];
    if (f.used + bytes > kChunk) {
        const std::int32_t to = make_way();
        if (to < 0) return nullptr;
        g_chunks[static_cast<std::uint32_t>(to)].used = true;
        f.chunk = static_cast<std::uint32_t>(to);
        f.used = 0;
    }
    std::uint8_t *const at = g_room.memory + static_cast<std::size_t>(f.chunk) * kChunk + f.used;
    f.used += bytes;
    return at;
}

bool same(Entry &e, const std::uint32_t *at) {
    const std::uint32_t usual = e.lines > 1;
    if (line(at, e.words, usual) != e.sum) return false;
    const std::uint32_t *const sums = g_rest[&e - g_entries.get()].sums;
    if (e.uses < 3) {
        for (std::uint32_t n = 0; n < e.lines; ++n)
            if (line(at, e.words, n) != sums[n]) return false;
        return true;
    }
    if (e.uses >= 32 && e.uses & 3u) return true;
    const std::uint32_t n = e.turn;
    e.turn = static_cast<std::uint8_t>(n + 1 < e.lines ? n + 1 : 0);
    return n == usual || line(at, e.words, n) == sums[n];
}

struct Kind {
    bool good = false, loads = false, packet = false;
    bool cuts = false;
    std::uint8_t turn = 0;
    Reading reading;
    Look look = Look::Paint;
    enum Light : std::uint8_t { None, Scaled, Switched, Four, TwoAndTwo, Eight, Reflected } light = None;
    std::uint8_t power = 0;
    std::uint8_t constants = 0;
    std::uint32_t says = 0;
};

Kind kind_of(std::uint32_t address, std::uint32_t itop) {
    Kind k;
    const std::uint32_t n = (address - 0x1B08u) / 0x50u, part = (address - 0x1B08u) % 0x50u;
    if (address < 0x1B08u || n >= 12 || (part != 0x00 && part != 0x08 && part != 0x28 && part != 0x30)) return k;
    k.loads = part == 0x00 || part == 0x28;
    k.packet = part < 0x28;
    k.cuts = n % 6 >= 3;
    k.turn = static_cast<std::uint8_t>(n % 3);
    if (n < 6) {
        k.good = true;
        return k;
    }
    struct Routine { std::uint16_t at; Look look; Kind::Light light; std::uint8_t power, normal; };
    static const Routine routines[] = {
        {0x016, Look::Paint, Kind::None, 0, 0}, {0x2A1, Look::Paint, Kind::Scaled, 0, 0}, {0x2DF, Look::Paint, Kind::Switched, 0, 0},
        {0x169, Look::Lamps, Kind::Four, 0, 1}, {0x023, Look::Lamps, Kind::TwoAndTwo, 0, 1}, {0x052, Look::Lamps, Kind::TwoAndTwo, 1, 1}, {0x083, Look::Lamps, Kind::TwoAndTwo, 2, 1},
        {0x0B6, Look::Lamps, Kind::Eight, 0, 1}, {0x0F1, Look::Lamps, Kind::Eight, 1, 1}, {0x12C, Look::Lamps, Kind::Eight, 2, 1},
        {0x215, Look::Mirror, Kind::Reflected, 0, 2}, {0x259, Look::Around, Kind::Reflected, 0, 2}, {0x195, Look::Gleam, Kind::Reflected, 1, 1}, {0x1D4, Look::Gleam, Kind::Reflected, 2, 1},
    };
    for (const Routine &r : routines) {
        const bool whole = itop == r.at - (r.normal == 0 ? 6u : r.normal == 1 ? 8u : 10u), pair = !r.normal && itop == r.at - 2u;
        if (itop != r.at && !whole && !pair) continue;
        k.good = true;
        k.reading = {whole, r.normal, pair};
        k.look = pair ? Look::Morph : r.look;
        k.light = r.light;
        k.power = r.power;
        break;
    }
    return k;
}

constexpr std::uint32_t kConstants = 201, kMostConstants = 16, kMatrix = 193;
constexpr std::uint32_t kShare = 242;

const Kind &kind_at(std::uint32_t address, std::uint32_t itop) {
    static struct { std::uint32_t key = ~0u; Kind kind; } known[64];
    const std::uint32_t key = address << 10 | itop;
    auto &k = known[(address >> 3 ^ itop * 5u) & 63u];
    if (k.key == key) [[likely]] return k.kind;
    k.key = key;
    k.kind = kind_of(address, itop);
    k.kind.good = k.kind.good && g_room.looks >> static_cast<int>(k.kind.look) & 1u;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const char *const not_these = std::getenv("PS2_MODELS_NOT");
    if (not_these) {
        char routine[8], part[8];
        std::snprintf(routine, sizeof routine, "%03X", itop), std::snprintf(part, sizeof part, "%04X", address);
        if (std::strstr(not_these, routine) || std::strstr(not_these, part)) k.kind.good = false;
    }
#endif
    static const std::uint8_t most[7] = {0, 3, 2, 9, 9, 16, 6};
    k.kind.constants = most[k.kind.light];
    k.kind.says = static_cast<std::uint32_t>(k.kind.look) | static_cast<std::uint32_t>(k.kind.light) << 4 | static_cast<std::uint32_t>(k.kind.turn) << 8 | static_cast<std::uint32_t>(k.kind.power) << 12;
    return k.kind;
}

std::uint32_t word(const std::uint8_t *mem, std::uint32_t q, unsigned lane) {
    std::uint32_t v;
    std::memcpy(&v, mem + q * 16u + lane * 4u, 4);
    return v;
}

float real(float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    if ((v & 0x7FFFFFFFu) > 0x7F7FFFFFu) v = (v & 0x80000000u) | 0x7F7FFFFFu;
    std::memcpy(&f, &v, 4);
    return f;
}

}

namespace { bool look_at_code(); }
std::uint32_t g_code_seen = ~0u;
bool g_code_known = false;
bool known_code() { return g_code_seen == vu::code_generation() ? g_code_known : look_at_code(); }
namespace {
bool look_at_code() {
    g_code_seen = vu::code_generation();
    bool &same = g_code_known;
    std::uint64_t h = 1469598103934665603ull;
    const auto add = [&](std::uint32_t from, std::uint32_t to) {
        for (std::uint32_t a = from; a < to; a += 8) {
            std::uint64_t v;
            std::memcpy(&v, g_vu1_code + a, 8);
            h = (h ^ v) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
        }
    };
    add(0x0000, 0x3D50);
    same = h == 0xDFD1E655672FAE23ull;
    if (!same) std::fprintf(stderr, "[vu1] another set of programs: %016llX\n", static_cast<unsigned long long>(h));
    return same;
}
void forget_view();
}

void start(const gs::fast::Models &room) {
    g_learning = g_waiting = g_ready = false;
    g_room = room;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (std::getenv("PS2_NO_MODELS")) g_room = {};
#endif
    if (!g_room.memory || g_room.bytes < 8 * kChunk) {
        g_room = {};
        return;
    }
    g_entries.reset(new (std::align_val_t{32}) Entry[kEntries]);
    g_rest = std::make_unique<Rest[]>(kEntries);
    g_free.clear();
    std::uint32_t places = kEntries;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (const char *const few = std::getenv("PS2_MODELS_PLACES")) places = std::min(places, static_cast<std::uint32_t>(std::atoi(few)));
#endif
    for (std::uint32_t k = places; --k;) g_free.push_back(static_cast<std::uint16_t>(k));
    std::memset(g_rows, 0, sizeof g_rows);
    std::memset(g_begin, 0, sizeof g_begin);
    for (auto &many : g_pages) many.store(0, std::memory_order_relaxed);
    g_chunks.assign(g_room.bytes / kChunk, {});
    for (auto &f : g_filling) f = {};
    forget_view();
#ifndef PS2_VITA
    if (const char *const left = std::getenv("PS2_MODELS_FULL")) {
        for (auto &c : g_chunks) c.used = true, c.last = gs::strips::position() - 0x90000000u;
        for (std::size_t k = 0; k < static_cast<std::size_t>(std::atoi(left)) / 24; ++k) g_chunks[g_chunks.size() - 1 - k] = {};
        const std::size_t many = g_free.size() - static_cast<std::size_t>(std::atoi(left));
        for (std::uint32_t n = 0; n < many; ++n) {
            const std::uint16_t k = g_free.back();
            g_free.pop_back();
            Entry &e = g_entries[k];
            e = Entry{};
            e.address = 0xA00000u + static_cast<std::uint32_t>(n * 0x1600000ull / many & ~15ull), e.words = 256, e.lines = 16, e.chunk = static_cast<std::uint16_t>(n * (g_chunks.size() - 1 - static_cast<std::size_t>(std::atoi(left)) / 24) / many);
            enter(k);
        }
    }
#endif
}

void picture_over() {
    g_cones = 64;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const unsigned every = std::getenv("PS2_MODELS_EVERY") ? static_cast<unsigned>(std::atoi(std::getenv("PS2_MODELS_EVERY"))) : 0; every) {
        static unsigned pictures = 0;
        static Counts before;
        if (++pictures % every == 0) {
            const Counts &c = g_counts;
            std::uint32_t kb = 0;
            for (const Chunk &k : g_chunks) kb += k.used ? kChunk / 1024 : 0;
            std::fprintf(stderr, "[count] turned away %u\n", g_counts.turned), std::fprintf(stderr, "[count] frame %llu: %u of them drawn\n[count] models: %u drawn, %u unseen, %u kept, %u known, %u KB\n", static_cast<unsigned long long>(frame_count()), every, c.drawn - before.drawn, c.unseen - before.unseen, c.kept - before.kept, static_cast<unsigned>(kEntries - 1 - g_free.size()), kb);
            before = c;
            report();
        }
    }
#endif
    constexpr unsigned kQuiet = 20;
    static std::uint32_t before = 0;
    static unsigned quiet = 0;
    if (!on()) return;
    if (g_met != before) {
        before = g_met, quiet = 0;
        return;
    }
    if (++quiet <= kQuiet || g_learning || g_waiting || g_ready) return;
    if (kEntries - 1 - g_free.size() < kEntries / 4 || g_as_before) return;
    const std::uint32_t now = gs::strips::position(), under_way = now - gs::strips::free_before();
    for (const Chunk &c : g_chunks)
        if (c.used && now - c.last < under_way) return;
    for (Chunk &c : g_chunks) {
        for (std::uint16_t k = c.entries; k; k = g_rest[k].mate) {
            forget(k);
            g_free.push_back(k);
        }
        c = {};
    }
    for (auto &f : g_filling) f = {};
    g_entry = nullptr;
    ++g_counts.emptied;
}

bool on() { return g_room.memory; }

namespace {
Entry *find(std::uint32_t address) {
    for (std::uint16_t k = g_rows[row_of(address)]; k; k = g_entries[k].next)
        if (g_entries[k].address == address) return &g_entries[k];
    return nullptr;
}

inline void leave(const Entry &e, Settings &now) {
    if (e.sets & 1u) now.mode = e.mode_after;
    if (e.sets & 2u) now.mask = e.mask_after;
    if (e.sets & 4u) std::memcpy(now.row, g_rest[&e - g_entries.get()].row_after, sizeof now.row);
}

bool still_known(Entry &e, const std::uint32_t *at);
bool all_the_same(const Entry &e, const std::uint32_t *at);
inline bool still(Entry &e, const std::uint32_t *at) {
    if (!e.known || !beside::g_sending || !beside::untouched(e.address, e.words * 4u, e.known)) return still_known(e, at);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool truth = std::getenv("PS2_KNOWN_TRUTH");
    if (truth) {
        static std::uint64_t right = 0, wrong = 0;
        ++(all_the_same(e, at) ? right : wrong);
        if ((right + wrong) % 20000 == 0) std::fprintf(stderr, "[known] batches as they were %llu, changed without a word %llu\n", static_cast<unsigned long long>(right), static_cast<unsigned long long>(wrong));
    }
#endif
    return true;
}
bool all_the_same(const Entry &e, const std::uint32_t *at) {
    const std::uint32_t *const sums = g_rest[&e - g_entries.get()].sums;
    for (std::uint32_t n = 0; n < e.lines; ++n)
        if (line(at, e.words, n) != sums[n]) return false;
    return true;
}
bool still_known(Entry &e, const std::uint32_t *at) {
    if (beside::g_sending) {
        if (all_the_same(e, at)) {
            e.known = beside::g_sending;
            ++e.uses;
            return true;
        }
    } else if (same(e, at)) {
        ++e.uses;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        static const bool truth = std::getenv("PS2_MODELS_TRUTH");
        if (truth) {
            const std::uint32_t *const sums = g_rest[&e - g_entries.get()].sums;
            static std::uint64_t right = 0, wrong = 0;
            bool all = true;
            for (std::uint32_t n = 0; n < e.lines; ++n)
                if (line(at, e.words, n) != sums[n]) {
                    all = false;
                    if (wrong < 40) std::fprintf(stderr, "[models] %08X: piece %u of %u is different, used %u times\n", e.address, n, e.lines, e.uses);
                }
            ++(all ? right : wrong);
            if ((right + wrong) % 200000 == 0) std::fprintf(stderr, "[models] as they were %llu, changed unseen %llu\n", static_cast<unsigned long long>(right), static_cast<unsigned long long>(wrong));
        }
#endif
        return true;
    }
    ++g_counts.changed;
    g_restless[row_of(e.address) & 1023u] = {e.address, g_meetings + 100000u};
    forget(static_cast<std::uint16_t>(&e - g_entries.get()));
    return false;
}
}

std::uint32_t g_fresh_from = 0, g_fresh_bytes = 0;

std::size_t meet(const std::uint32_t *at, std::size_t left, std::uint32_t top, Settings &now) {
    g_learning = g_waiting = g_ready = false;
    const std::uintptr_t o = reinterpret_cast<std::uintptr_t>(at) - reinterpret_cast<std::uintptr_t>(g_ram);
    if (o >= kRamSize || static_cast<std::uint32_t>(o) - g_fresh_from < g_fresh_bytes || top + 242 > 1024) return 0;
    const std::uint32_t address = static_cast<std::uint32_t>(o);
    ++g_meetings;
    if (Entry *const e = find(address)) {
        if (e->words > left || e->cycle != now.cycle || now.mode || (e->sets & 8u && e->mask_before != now.mask) || !still(*e, at)) return 0;
        g_passed = {at, e->words, top, now};
        g_entry = e;
        g_waiting = true;
        leave(*e, now);
        return e->words;
    }
    const Restless &r = g_restless[row_of(address) & 1023u];
    if ((r.address == address && static_cast<std::int32_t>(r.until - g_meetings) > 0) || now.mode || (now.cycle & 0xFFu) != (now.cycle >> 8 & 0xFFu)) return 0;
    g_lesson = {at, 0, top, false, 0, now, now};
    g_learning = true;
    return 0;
}

bool meet_whole(const std::uint32_t *at, std::uint32_t words, std::uint32_t top, Settings &now) {
    const std::uintptr_t o = reinterpret_cast<std::uintptr_t>(at) - reinterpret_cast<std::uintptr_t>(g_ram);
    if (o >= kRamSize || static_cast<std::uint32_t>(o) - g_fresh_from < g_fresh_bytes || top + 242 > 1024) return false;
    Entry *const e = find(static_cast<std::uint32_t>(o));
    if (!e || e->words != words || e->cycle != now.cycle || now.mode || (e->sets & 8u && e->mask_before != now.mask)) return false;
    ++g_meetings;
    if (!still(*e, at)) return false;
    g_learning = g_ready = false;
    g_passed = {at, words, top, now};
    g_entry = e;
    g_waiting = true;
    leave(*e, now);
    return true;
}

void expect(const std::uint8_t *data) {
    const std::uintptr_t o = reinterpret_cast<std::uintptr_t>(data) - reinterpret_cast<std::uintptr_t>(g_ram);
    if (o >= kRamSize) return;
    __builtin_prefetch(data + 64);
    const std::uint16_t k = g_rows[row_of(static_cast<std::uint32_t>(o))];
    const std::uint8_t *const e = reinterpret_cast<const std::uint8_t *>(&g_entries[k]);
    __builtin_prefetch(e);
    __builtin_prefetch(e + 32);
    __builtin_prefetch(e + 64);
    __builtin_prefetch(e + 96);
}

void learned(const std::uint32_t *end, const Settings &now) {
    g_learning = false;
    g_lesson.words = static_cast<std::size_t>(end - g_lesson.at);
    g_lesson.after = now;
    g_ready = g_lesson.words > 8 && ((where(g_lesson.at) & 63u) + g_lesson.words * 4 + 63) / 64 <= kLines;
}

void next(const std::uint32_t *at, std::uint32_t command, std::uint32_t top, const Settings &now) {
    const std::uint32_t op = command >> 24;
    switch (op) {
    case 0x00: return;
    case 0x05: g_lesson.sets |= 1u; return;
    case 0x20: g_lesson.sets |= 2u; return;
    case 0x30: g_lesson.sets |= 4u; return;
    default: break;
    }
    if ((op & 0xE0u) == 0x60u) {
        const std::uint32_t first = (command & 0x3FFu) + (command & 0x8000u ? top : 0u), count = command >> 16 & 0xFFu ? command >> 16 & 0xFFu : 256u;
        if (first >= top && first + count <= top + 193) {
            if (op & 0x10u && !(g_lesson.sets & 2u)) g_lesson.masked = true;
            if (!now.mode || g_lesson.sets & 4u) {
                if (now.mode) g_lesson.sets |= 4u;
                return;
            }
            g_learning = false;
            return;
        }
    }
    learned(at, now);
}

Waiting take() {
    g_waiting = false;
    ++g_counts.others;
    return g_passed;
}

namespace {

bool make_pair(const std::uint8_t *mem, std::uint32_t top, std::uint32_t total, std::uint8_t *to, float *least, float *most, float *last, float *other, std::uint8_t *alpha) {
    for (int a = 0; a < 3; ++a) least[a] = INFINITY, most[a] = -INFINITY;
    alpha[0] = 255, alpha[1] = 0;
    for (std::uint32_t n = 0; n < total * 2; ++n, to += gs::fast::kFormBytes[3] / 2) {
        const std::uint32_t from = top + n / 2 + (n & 1u ? 32 : 0);
        std::int32_t c[4];
        std::memcpy(c, mem + (from + 128) * 16, 16);
        for (int a = 0; a < 4; ++a) {
            if (c[a] < 0 || c[a] > 255) return false;
            to[12 + a] = static_cast<std::uint8_t>(c[a]);
        }
        alpha[0] = std::min(alpha[0], to[15]), alpha[1] = std::max(alpha[1], to[15]);
        std::memcpy(to, mem + from * 16, 12);
        std::memcpy(to + 16, mem + (from + 64) * 16, 8);
        float spot[3];
        std::memcpy(spot, to, 12);
        for (int a = 0; a < 3; ++a) {
            if (!(std::fabs(spot[a]) < 1e15f)) return false;
            least[a] = std::min(least[a], spot[a]), most[a] = std::max(most[a], spot[a]), (n & 1u ? other : last)[a] = spot[a];
        }
    }
    return true;
}

bool make(const Reading &reading, const std::uint8_t *mem, std::uint32_t top, std::uint32_t total, std::uint8_t *to, Form &form, float *least, float *most, float *last, std::uint8_t *alpha) {
    struct Unpacked { std::int32_t p[4], t[4], c[4]; } all[kMost];
    bool small = reading.whole, good = true;
    const auto within = [](std::int32_t v, std::int32_t low, std::int32_t high) { return v >= low && v <= high; };
    for (std::uint32_t n = 0; n < total; ++n) {
        Unpacked &u = all[n];
        std::memcpy(u.p, mem + (top + n) * 16, 16), std::memcpy(u.t, mem + (top + 64 + n) * 16, 16), std::memcpy(u.c, mem + (top + 128 + n) * 16, 16);
        if (reading.whole) {
            for (int a = 0; a < 3; ++a) small &= within(u.p[a], -32768, 32767);
            for (int a = 0; a < 2; ++a) small &= reading.normal == 2 || within(u.t[a], -32768, 32767);
            for (int a = 0; a < 3 && reading.normal; ++a) good &= within((reading.normal == 2 ? u.t : u.c)[a], -128, 127);
        }
        for (int a = 0; a < 4 && reading.normal != 1; ++a) good &= within(u.c[a], 0, 255);
    }
    if (!good) return false;
    form = small ? Form::Small : reading.normal ? Form::Normal : Form::Large;
    for (int a = 0; a < 3; ++a) least[a] = INFINITY, most[a] = -INFINITY;
    alpha[0] = 255, alpha[1] = 0;
    for (std::uint32_t n = 0; n < total; ++n, to += gs::fast::kFormBytes[static_cast<int>(form)]) {
        const Unpacked &u = all[n];
        const std::int32_t *const normal = reading.normal == 2 ? u.t : u.c;
        float spot[3], st[2] = {}, across[3] = {};
        std::uint8_t paint[4] = {};
        if (reading.normal != 1)
            for (int a = 0; a < 4; ++a) paint[a] = static_cast<std::uint8_t>(u.c[a]);
        alpha[0] = std::min(alpha[0], paint[3]), alpha[1] = std::max(alpha[1], paint[3]);
        if (reading.whole) {
            for (int a = 0; a < 3; ++a) spot[a] = static_cast<float>(u.p[a]);
            for (int a = 0; a < 2 && reading.normal != 2; ++a) st[a] = static_cast<float>(u.t[a]) * (1.0f / 4096.0f);
            for (int a = 0; a < 3 && reading.normal; ++a) across[a] = static_cast<float>(normal[a]) * 0.00787402f;
        } else {
            std::memcpy(spot, u.p, 12);
            if (reading.normal != 2) std::memcpy(st, u.t, 8);
            if (reading.normal) std::memcpy(across, normal, 12);
        }
        for (int a = 0; a < 3; ++a) {
            if (!(std::fabs(spot[a]) < 1e15f) || !(std::fabs(across[a]) <= 1.0f + 1.0f / 127)) return false;
            least[a] = std::min(least[a], spot[a]), most[a] = std::max(most[a], spot[a]), last[a] = spot[a];
        }
        if (form == Form::Small) {
            const std::int16_t s[6] = {static_cast<std::int16_t>(u.p[0]), static_cast<std::int16_t>(u.p[1]), static_cast<std::int16_t>(u.p[2]), 0, static_cast<std::int16_t>(u.t[0]), static_cast<std::int16_t>(u.t[1])};
            const std::int8_t m[4] = {static_cast<std::int8_t>(normal[0]), static_cast<std::int8_t>(normal[1]), static_cast<std::int8_t>(normal[2]), 0};
            std::memcpy(to, s, 12);
            if (reading.normal == 2) std::memcpy(to + 8, m, 4);
            std::memcpy(to + 12, reading.normal == 1 ? reinterpret_cast<const std::uint8_t *>(m) : paint, 4);
        } else {
            std::memcpy(to, spot, 12);
            std::memcpy(to + 12, paint, 4);
            std::memcpy(to + 16, st, 8);
            if (form == Form::Normal) {
                std::int16_t s[4] = {};
                for (int a = 0; a < 3; ++a) s[a] = static_cast<std::int16_t>(std::lrint(across[a] * kOne));
                std::memcpy(to + 24, s, 8);
            }
        }
    }
    return true;
}

}

void keep(const Vu0Regs &, const std::uint8_t *mem, std::uint32_t address, std::uint32_t top, std::uint32_t itop) {
    g_ready = false;
    const Kind kind = kind_at(address, itop);
    if (!kind.good || g_lesson.top != top || !known_code()) return refuse(0, address, itop);
    if (g_free.empty() && make_way(true) < 0) return refuse(7, address, itop);
    const std::uint32_t tag = top + 192, low = word(mem, tag, 0), high = word(mem, tag, 1), total = low & 0x7FFFu, prim = (high >> 15) & 0x7FFu;
    if ((high >> 26) != (3u << 2) || !((high >> 14) & 1u) || (prim & 15u) != 12u || (word(mem, tag, 2) & 0xFFFu) != 0x412u || total < 3 || total > (kind.reading.pair ? kMost / 2 : kMost)) return refuse(1, address, itop);
    const std::uint32_t strips = word(mem, top + 64, 3) & 0xFFFFu;
    if (!strips || strips > kMost / 3) return refuse(2, address, itop);
    std::uint64_t ends = 0, odd = 0;
    std::uint32_t made = 0;
    std::uint8_t run[kRuns] = {};
    bool quads = true;
    for (std::uint32_t s = 0; s < strips; ++s) {
        const std::uint32_t l = word(mem, top + 65 + s, 3) & 0xFFFFu, n = l / 3u + 2u;
        if (l % 3u || n < 3 || made + n > total) return refuse(3, address, itop);
        const std::uint64_t mine = n >= 64 ? ~0ull : (1ull << n) - 1;
        ends |= (mine & ~3ull) << made;
        odd |= (mine & 0xAAAAAAAAAAAAAAAAull) << made;
        if (s < kRuns) run[s] = static_cast<std::uint8_t>(n - 2);
        quads &= n == 4;
        made += n;
    }
    if (made != total) return refuse(4, address, itop);
    Form form = Form::Pair;
    alignas(16) std::uint8_t vertices[kMost * 32];
    float least[3], most[3], last[3], other[3] = {};
    std::uint8_t alpha[2];
    if (!(kind.reading.pair ? make_pair(mem, top, total, vertices, least, most, last, other, alpha) : make(kind.reading, mem, top, total, vertices, form, least, most, last, alpha))) return refuse(5, address, itop);
    const std::uint32_t each = gs::fast::kFormBytes[static_cast<int>(form)];
    std::uint8_t *const at = room(form, total * each);
    if (!at) return refuse(6, address, itop);
    if (g_free.empty()) return;
    std::memcpy(at, vertices, total * each);

    const std::uint16_t k = g_free.back();
    g_free.pop_back();
    Entry &e = g_entries[k];
    Rest &o = g_rest[k];
    e = Entry{};
    e.address = where(g_lesson.at);
    e.words = static_cast<std::uint16_t>(g_lesson.words);
    e.chunk = static_cast<std::uint16_t>((at - g_room.memory) / kChunk);
    e.count = static_cast<std::uint8_t>(total);
    e.reading = kind.reading.bits();
    e.form = form;
    e.sets = static_cast<std::uint8_t>(g_lesson.sets | (g_lesson.masked ? 8u : 0u));
    e.cycle = static_cast<std::uint16_t>(g_lesson.before.cycle);
    e.mask_before = g_lesson.before.mask;
    e.mask_after = g_lesson.after.mask;
    e.first = static_cast<std::uint32_t>(at - g_room.memory) / each;
    e.prim = static_cast<std::uint16_t>(prim);
    e.strips = static_cast<std::uint8_t>(quads ? kQuads : strips <= kRuns ? strips : 0);
    e.triangles = static_cast<std::uint8_t>(total - 2 * strips);
    std::memcpy(e.run, run, sizeof e.run);
    e.alpha_least = alpha[0], e.alpha_most = alpha[1];
    e.lines = static_cast<std::uint8_t>(((e.address & 63u) + e.words * 4u + 63u) / 64u);
    e.mode_after = g_lesson.after.mode;
    std::memcpy(o.row_after, g_lesson.after.row, sizeof o.row_after);
    o.ends = ends;
    o.odd = odd;
    std::memcpy(o.other, other, sizeof o.other);
    for (std::uint32_t n = 0; n < e.lines; ++n) o.sums[n] = line(g_lesson.at, e.words, n);
    e.sum = o.sums[e.lines > 1];
    for (int a = 0; a < 3; ++a) e.middle[a] = (least[a] + most[a]) * 0.5f, e.reach[a] = (most[a] - least[a]) * 0.5f * 1.0001f, e.last[a] = last[a];
    enter(k);
    ++g_counts.kept;
}

namespace {

float share_at(const std::uint8_t *mem, std::uint32_t top) {
    const std::uint32_t v = word(mem, top + kShare, 3);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

bool light(const Kind &k, const std::uint8_t *mem, std::uint32_t top, gs::fast::View &v) {
    float c[kMostConstants][4];
    const std::uint32_t count = k.constants;
    std::memcpy(c, mem + (top + kConstants) * 16, count * 16u);
    for (std::uint32_t n = 0; n < count * 4; ++n) c[n / 4][n % 4] = real(c[n / 4][n % 4]);
    const auto set = [&v](int to, const float *from) { std::memcpy(v.light[to], from, 16); };
    const auto all = [&v](int to, float value) {
        for (float &f : v.light[to]) f = value;
    };
    for (int n = 0; n < 3; ++n) v.power[n] = n == k.power ? 1.0f : 0.0f;
    switch (k.light) {
    case Kind::None: all(0, 1), all(1, 0), all(2, 255); break;
    case Kind::Scaled: set(0, c[0]), set(1, c[2]), set(2, c[1]); break;
    case Kind::Switched: {
        const std::int32_t level = static_cast<std::int32_t>(word(mem, top + 203u + (word(mem, top + 202u, 0) & 0x3FFu), 0));
        if (!(level & 0xFFFF)) return false;
        set(0, c[0]), all(1, 0), all(2, 255);
        v.light[0][3] = static_cast<float>(level) * 0.00392157f;
        break;
    }
    case Kind::Four:
        for (int n = 0; n < 8; ++n) set(n, c[n]);
        for (int n = 8; n < 15; ++n) all(n, 0);
        set(15, c[8]);
        break;
    case Kind::TwoAndTwo:
        for (int n = 0; n < 6; ++n) set(n, c[n]);
        all(6, 0), all(7, 0), set(8, c[0]), set(9, c[1]), set(10, c[2]), all(11, 0), all(12, 0), set(13, c[6]), set(14, c[7]), set(15, c[8]);
        break;
    case Kind::Eight:
        for (int n = 0; n < 16; ++n) set(n, c[n]);
        break;
    case Kind::Reflected:
        for (int n = 0; n < static_cast<int>(gs::fast::kLights[static_cast<int>(k.look)]); ++n) set(n, c[n]);
        break;
    }
    if (k.reading.pair) {
        const float share = share_at(mem, top);
        v.light[3][0] = 1.0f - share, v.light[3][1] = share, v.light[3][2] = v.light[3][3] = 0;
    }
    return true;
}

constexpr std::uint8_t kOrder[8] = {28, 29, 30, 31, 25, 26, 24, 23};
struct alignas(16) Matrix {
    float m[8][4];
    float side[7][8];
    float eye[4];
    std::int8_t hand = 0;
    std::uint32_t id = 0;
    bool counts = false;
    bool there = false;
} g_matrix;

struct Half {
    std::uint32_t top = ~0u;
    bool matrix = false, lamps = false;
} g_half[2];

struct {
    std::uint32_t matrix = 0, says = 0, share = 0;
    Form form = Form::Small;
    std::uint8_t light[kMostConstants * 16];
} g_sent;

void forget_view() {
    g_sent.matrix = 0;
    g_matrix.there = false;
    for (Half &h : g_half) h = {};
}

Half &half_at(std::uint32_t top) {
    if (g_half[0].top == top) return g_half[0];
    if (g_half[1].top == top) return g_half[1];
    Half &h = g_half[g_half[0].top == ~0u ? 0 : 1];
    h = {top, false, false};
    return h;
}

bool alike(const void *a, const void *b, std::uint32_t quadwords) {
#ifdef __ARM_NEON
    const auto *x = static_cast<const std::uint32_t *>(a), *y = static_cast<const std::uint32_t *>(b);
    uint32x4_t other = vdupq_n_u32(0);
    for (std::uint32_t k = 0; k < quadwords; ++k) other = vorrq_u32(other, veorq_u32(vld1q_u32(x + k * 4), vld1q_u32(y + k * 4)));
    const uint32x2_t half = vorr_u32(vget_low_u32(other), vget_high_u32(other));
    return !(vget_lane_u32(half, 0) | vget_lane_u32(half, 1));
#else
    return !std::memcmp(a, b, quadwords * 16u);
#endif
}

void take_matrix(const void *from) {
    Matrix &x = g_matrix;
    if (x.id && alike(x.m, from, 8)) return;
    std::memcpy(x.m, from, sizeof x.m);
    if (!++x.id) x.id = 1;
    g_half[0].matrix = g_half[1].matrix = false;
    x.there = false;
    x.counts = false;
    for (int k = 0; k < 3; ++k) {
        std::uint32_t v;
        std::memcpy(&v, &x.m[6][k], 4);
        x.counts |= v < 0x7F7FFFFFu || v >= 0x80000000u;
    }
    for (int k = 0; k < 8; ++k) {
        const int c = k >> 1;
        for (int j = 0; j < 4; ++j) x.side[j][k] = k >= 6 ? 0.0f : k & 1 ? x.m[j][3] + x.m[j][c] : x.m[j][3] - x.m[j][c];
        for (int j = 0; j < 3; ++j) x.side[4 + j][k] = std::fabs(x.side[j][k]);
    }
    x.hand = 0;
}

void find_eye() {
    Matrix &x = g_matrix;
    const auto row = [&x](int k, double *to) { for (int j = 0; j < 4; ++j) to[j] = static_cast<double>(x.m[j][k]); };
    double a[4], b[4], c[4];
    row(0, a), row(1, b), row(3, c);
    const double bc[3] = {b[1] * c[2] - b[2] * c[1], b[2] * c[0] - b[0] * c[2], b[0] * c[1] - b[1] * c[0]};
    const double ca[3] = {c[1] * a[2] - c[2] * a[1], c[2] * a[0] - c[0] * a[2], c[0] * a[1] - c[1] * a[0]};
    const double ab[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    const double all = a[0] * bc[0] + a[1] * bc[1] + a[2] * bc[2];
    x.hand = all > 0 ? 1 : all < 0 ? -1 : 2;
    if (x.hand == 2) return;
    for (int j = 0; j < 3; ++j) x.eye[j] = static_cast<float>(-(a[3] * bc[j] + b[3] * ca[j] + c[3] * ab[j]) / all);
    x.eye[3] = 0;
    if (!(std::fabs(x.eye[0]) + std::fabs(x.eye[1]) + std::fabs(x.eye[2]) < 1e9f)) x.hand = 2;
}

void make_cone(Entry &e, int way) {
    e.cone = 0;
    e.sets = static_cast<std::uint8_t>(way < 0 ? e.sets | 16u : e.sets & ~16u);
    if (e.form == Form::Pair) return;
    const Rest &o = g_rest[&e - g_entries.get()];
    const std::size_t each = gs::fast::kFormBytes[static_cast<int>(e.form)];
    const std::uint8_t *const at = g_room.memory + e.first * each;
    float spot[kMost][3], face[kMost][3], sum[3] = {};
    std::uint8_t corner[kMost];
    for (std::uint32_t n = 0; n < e.count; ++n) {
        if (e.form == Form::Small) {
            std::int16_t s[3];
            std::memcpy(s, at + n * each, 6);
            for (int k = 0; k < 3; ++k) spot[n][k] = s[k];
        } else std::memcpy(spot[n], at + n * each, 12);
    }
    std::uint32_t many = 0;
    for (std::uint32_t n = 2; n < e.count; ++n) {
        if (!(o.ends >> n & 1u)) continue;
        const float *const a = spot[n - 2], *const b = spot[n - 1], *const c = spot[n];
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float f[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const float length = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        if (!(length > 1e-12f)) continue;
        const float turn = ((o.odd >> n & 1u) ? 1.0f : -1.0f) * static_cast<float>(way) / length;
        for (int k = 0; k < 3; ++k) f[k] *= turn, face[many][k] = f[k], sum[k] += f[k];
        corner[many++] = static_cast<std::uint8_t>(n);
    }
    const float length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
    if (!many || !(length > 1e-3f)) return;
    float axis[3], whole = 0;
    for (int k = 0; k < 3; ++k) e.axis[k] = static_cast<std::int8_t>(std::lrint(sum[k] / length * 127.0f)), whole += static_cast<float>(e.axis[k] * e.axis[k]);
    whole = std::sqrt(whole);
    for (int k = 0; k < 3; ++k) axis[k] = static_cast<float>(e.axis[k]) / whole;
    float least = 1, back = 0;
    for (std::uint32_t n = 0; n < many; ++n) {
        const float along = face[n][0] * axis[0] + face[n][1] * axis[1] + face[n][2] * axis[2];
        if (along < 0.05f) return;
        least = std::min(least, along);
        const float *const a = spot[corner[n]];
        back = std::max(back, ((e.middle[0] - a[0]) * face[n][0] + (e.middle[1] - a[1]) * face[n][1] + (e.middle[2] - a[2]) * face[n][2]) / along);
    }
    back += (e.reach[0] + e.reach[1] + e.reach[2]) * 1e-3f + (std::fabs(e.middle[0]) + std::fabs(e.middle[1]) + std::fabs(e.middle[2])) * 1e-6f;
    for (int k = 0; k < 3; ++k) e.apex[k] = e.middle[k] - axis[k] * back;
    const float wide = std::ceil(std::sqrt(std::max(0.0f, 1.0f - least * least)) * whole + 0.5f);
    e.cone = wide < 128.0f ? static_cast<std::uint8_t>(wide) : 0;
}

inline bool turned_away(const Kind &kind, Entry &e) {
    if (!g_matrix.hand) find_eye();
    const int way = kind.turn == 1 ? g_matrix.hand : -g_matrix.hand;
    if (e.cone == kUnknown) {
        if (g_matrix.hand == 2 || !g_cones) return false;
        --g_cones;
        make_cone(e, way);
    }
    if (!e.cone || way != (e.sets & 16u ? -1 : 1)) return false;
#ifdef __ARM_NEON
    const float32x4_t d = vsubq_f32(vld1q_f32(e.apex), vld1q_f32(g_matrix.eye));
    const float32x4_t a = vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u32(vld1_dup_u32(reinterpret_cast<const std::uint32_t *>(e.axis)))))));
    const float32x4_t p = vmulq_f32(d, a), q = vmulq_f32(d, d);
    const float32x2_t both = vadd_f32(vpadd_f32(vget_low_f32(p), vget_low_f32(q)), vtrn_f32(vget_high_f32(p), vget_high_f32(q)).val[0]);
    const float along = vget_lane_f32(both, 0), far = vget_lane_f32(both, 1);
#else
    float along = 0, far = 0;
    for (int k = 0; k < 3; ++k) {
        const float d = e.apex[k] - g_matrix.eye[k];
        along += d * static_cast<float>(e.axis[k]), far += d * d;
    }
#endif
    const float wide = e.cone;
    return along > 0.0f && along * along >= wide * wide * far;
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
void truth_about(const Kind &kind, const Entry &e) {
    const Rest &o = g_rest[&e - g_entries.get()];
    const std::size_t each = gs::fast::kFormBytes[static_cast<int>(e.form)];
    const std::uint8_t *const at = g_room.memory + e.first * each;
    static std::uint32_t told = 0;
    for (std::uint32_t n = 2; n < e.count; ++n) {
        if (!(o.ends >> n & 1u)) continue;
        double c[3][4];
        for (int v = 0; v < 3; ++v) {
            float q[3];
            if (e.form == Form::Small) {
                std::int16_t w[3];
                std::memcpy(w, at + (n - 2 + v) * each, 6);
                for (int k = 0; k < 3; ++k) q[k] = w[k];
            } else std::memcpy(q, at + (n - 2 + v) * each, 12);
            for (int k = 0; k < 4; ++k) c[v][k] = double(g_matrix.m[0][k]) * q[0] + double(g_matrix.m[1][k]) * q[1] + double(g_matrix.m[2][k]) * q[2] + g_matrix.m[3][k];
        }
        double all = c[0][0] * (c[1][1] * c[2][3] - c[2][1] * c[1][3]) - c[1][0] * (c[0][1] * c[2][3] - c[2][1] * c[0][3]) + c[2][0] * (c[0][1] * c[1][3] - c[1][1] * c[0][3]);
        if (o.odd >> n & 1u) all = -all;
        if (kind.turn == 2) all = -all;
        if (all <= 0) continue;
        const double wide = all / std::fabs(c[0][3] * c[1][3] * c[2][3]) * 320 * 224 / 2;
        if (told++ < 40) std::fprintf(stderr, "[truth] %08X vertex %u of %u: to be seen, %.4f pixels; form %d look %d turn %d cone %u axis %d %d %d, w %.3f %.3f %.3f, eye %.2f %.2f %.2f apex %.2f %.2f %.2f box %.2f %.2f %.2f +- %.2f %.2f %.2f hand %d\n", e.address, n, e.count, wide, static_cast<int>(e.form), static_cast<int>(kind.look), kind.turn, e.cone, e.axis[0], e.axis[1], e.axis[2], c[0][3], c[1][3], c[2][3], double(g_matrix.eye[0]), double(g_matrix.eye[1]), double(g_matrix.eye[2]), double(e.apex[0]), double(e.apex[1]), double(e.apex[2]), double(e.middle[0]), double(e.middle[1]), double(e.middle[2]), double(e.reach[0]), double(e.reach[1]), double(e.reach[2]), g_matrix.hand);
    }
}
#endif

bool beyond(const Entry &e) {
    const Matrix &x = g_matrix;
#ifdef __ARM_NEON
    const float32x4_t box = vld1q_f32(e.middle), reach = vld1q_f32(e.reach);
    const float32x2_t xy = vget_low_f32(box), z = vget_high_f32(box), rxy = vget_low_f32(reach), rz = vget_high_f32(reach);
    uint32x2_t out = vdup_n_u32(0);
    for (int k = 0; k < 8; k += 4) {
        float32x4_t d = vld1q_f32(x.side[3] + k);
        d = vmlaq_lane_f32(d, vld1q_f32(x.side[0] + k), xy, 0);
        d = vmlaq_lane_f32(d, vld1q_f32(x.side[1] + k), xy, 1);
        d = vmlaq_lane_f32(d, vld1q_f32(x.side[2] + k), z, 0);
        d = vmlaq_lane_f32(d, vld1q_f32(x.side[4] + k), rxy, 0);
        d = vmlaq_lane_f32(d, vld1q_f32(x.side[5] + k), rxy, 1);
        d = vmlaq_lane_f32(d, vld1q_f32(x.side[6] + k), rz, 0);
        const uint32x4_t less = vcltq_f32(d, vdupq_n_f32(0.0f));
        out = vorr_u32(out, vorr_u32(vget_low_u32(less), vget_high_u32(less)));
    }
    return vget_lane_u32(vpmax_u32(out, out), 0);
#else
    for (int k = 0; k < 6; ++k) {
        float d = x.side[3][k];
        for (int j = 0; j < 3; ++j) d += x.side[j][k] * e.middle[j] + x.side[4 + j][k] * e.reach[j];
        if (d < 0.0f) return true;
    }
    return false;
#endif
}

inline bool little(const Kind &kind, const Entry &e) {
    const auto &m = g_matrix.m;
    const float most = kind.look == gs::fast::Look::Mirror || kind.look == gs::fast::Look::Gleam ? 22.5f : 1.25f;
#ifdef __ARM_NEON
    const float32x2_t reach = vld1_f32(e.reach);
    float32x2_t over = vmul_lane_f32(vabs_f32(vld1_f32(m[0])), reach, 0);
    over = vmla_lane_f32(over, vabs_f32(vld1_f32(m[1])), reach, 1);
    over = vmla_n_f32(over, vabs_f32(vld1_f32(m[2])), e.reach[2]);
    over = vmul_f32(over, vabs_f32(vld1_f32(m[4])));
    const float w = m[0][3] * e.middle[0] + m[1][3] * e.middle[1] + m[2][3] * e.middle[2] + m[3][3];
    return vget_lane_f32(vpmax_f32(over, over), 0) < most * w;
#else
    float over[2];
    for (int k = 0; k < 2; ++k) over[k] = (std::fabs(m[0][k]) * e.reach[0] + std::fabs(m[1][k]) * e.reach[1] + std::fabs(m[2][k]) * e.reach[2]) * std::fabs(m[4][k]);
    return std::max(over[0], over[1]) < most * (m[0][3] * e.middle[0] + m[1][3] * e.middle[1] + m[2][3] * e.middle[2] + m[3][3]);
#endif
}

bool close_to_the_eye(const Entry &e) {
    const auto &m = g_matrix.m;
    float at[4], over[4];
    for (int k = 0; k < 4; ++k) {
        at[k] = m[0][k] * e.middle[0] + m[1][k] * e.middle[1] + m[2][k] * e.middle[2] + m[3][k];
        over[k] = std::fabs(m[0][k]) * e.reach[0] + std::fabs(m[1][k]) * e.reach[1] + std::fabs(m[2][k]) * e.reach[2];
    }
    bool close = !(at[3] - over[3] > 0.0f);
    for (int k = 0; k < 2; ++k) close |= !((std::fabs(at[k]) + over[k]) * std::fabs(m[7][k]) <= (at[3] - over[3]) * std::fabs(m[7][3]));
    float below = 0, above = 0;
    for (int j = 0; j < 3; ++j) below += std::fabs(m[j][3] - m[j][2]) * e.reach[j], above += std::fabs(m[j][3] + m[j][2]) * e.reach[j];
    return close || !((m[4][2] > 0.0f ? at[3] - at[2] - below : at[3] + at[2] - above) >= 0.0f);
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
std::uint32_t g_telling = 0;
#endif
bool show(const Kind &k, Form form, const std::uint8_t *mem, std::uint32_t top, Half &half) {
    const std::uint8_t *const lamps = mem + (top + kConstants) * 16;
    const std::uint32_t share = k.reading.pair ? word(mem, top + kShare, 3) : 0;
    if (g_sent.matrix == g_matrix.id && g_sent.says == k.says && g_sent.form == form && g_sent.share == share && k.light != Kind::Switched) {
        if (half.lamps || !k.constants) return true;
        if (alike(g_sent.light, lamps, k.constants)) {
            half.lamps = true;
            return true;
        }
    }
    gs::fast::View v;
    if (!light(k, mem, top, v)) return false;
    const auto &m = g_matrix.m;
    std::memcpy(v.matrix, m, 64);
    std::memcpy(v.scale, m[4], 16);
    std::memcpy(v.base, m[5], 16);
    v.limit = real(m[6][3]);
    v.look = k.look;
    v.form = form;
    v.one = form == Form::Small ? 0.00787402f : 1.0f / kOne;
    v.texel = form == Form::Small ? 1.0f / 4096.0f : 1.0f;
    v.turn = k.turn;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool tell = std::getenv("PS2_VIEWS_LOG"); tell) {
        std::fprintf(stderr, "[view] %08X look %d form %d turn %d matrix", g_telling, static_cast<int>(v.look), static_cast<int>(v.form), v.turn);
        for (int k = 0; k < 16; ++k) std::fprintf(stderr, " %.9g", static_cast<double>(v.matrix[k / 4][k % 4]));
        std::fprintf(stderr, " scale %g %g %g %g base %g %g %g %g limit %g\n", static_cast<double>(v.scale[0]), static_cast<double>(v.scale[1]), static_cast<double>(v.scale[2]), static_cast<double>(v.scale[3]), static_cast<double>(v.base[0]), static_cast<double>(v.base[1]), static_cast<double>(v.base[2]), static_cast<double>(v.base[3]), static_cast<double>(v.limit));
    }
#endif
    gs::queue::render().post(gs::queue::kView, 0, 0, &v, static_cast<std::uint32_t>(v.bytes()));
    ++g_counts.views;
    g_sent.matrix = g_matrix.id;
    g_sent.says = k.says;
    g_sent.share = share;
    g_sent.form = form;
    std::memcpy(g_sent.light, lamps, k.constants * 16u);
    g_half[0].lamps = g_half[1].lamps = false;
    half.lamps = true;
    return true;
}

}

namespace {
inline bool draw(Vu0Regs &r, const std::uint8_t *mem, const Kind &kind, Entry &e, std::uint32_t top, Half &half) {
    if (kind.reading.pair) {
        const float share = share_at(mem, top);
        if (!(share >= 0.0f && share <= 1.0f)) return false;
    }
    ++g_met;
    bool unseen = kind.cuts && beyond(e);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool no_turned = std::getenv("PS2_NO_TURNED");
#else
    constexpr bool no_turned = false;
#endif
    if (!unseen && kind.turn && e.cone && !no_turned && turned_away(kind, e)) {
        unseen = true, ++g_counts.turned, --g_counts.unseen;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool truth = std::getenv("PS2_TURNED_TRUTH"); truth) truth_about(kind, e);
#endif
    }
    if (!unseen && g_less.load(std::memory_order_relaxed) && little(kind, e)) unseen = true, ++g_counts.little, --g_counts.unseen;
    if (kind.cuts && !unseen && !g_room.cuts && close_to_the_eye(e)) {
        ++g_counts.close;
        return false;
    }
    if (kind.loads && !g_matrix.there) {
        for (int k = 0; k < 8; ++k) std::memcpy(&r.vf[kOrder[k]], g_matrix.m[k], 16);
        g_matrix.there = true;
    }
    r.vi[14] = kind.packet ? static_cast<std::uint16_t>(top + 217) : 0;
    if (kind.packet) vu::kick_registers(mem + r.vi[14] * 16u, r.vi[14]);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    g_telling = e.address;
#endif
    if (unseen || !show(kind, e.form, mem, top, half)) {
        ++g_counts.unseen;
        return true;
    }
    const auto &m = g_matrix.m;
    float last[3] = {e.last[0], e.last[1], e.last[2]};
    if (kind.reading.pair) {
        const float share = share_at(mem, top), *const other = g_rest[&e - g_entries.get()].other;
        for (int a = 0; a < 3; ++a) last[a] = last[a] * (1.0f - share) + other[a] * share;
    }
    const float q = 1.0f / (m[0][3] * last[0] + m[1][3] * last[1] + m[2][3] * last[2] + m[3][3]);
    const std::uint32_t alpha = e.alpha_least | e.alpha_most << 8;
    if (e.strips) gs::strips::model(e.prim, q, alpha, e.first, e.count, e.run, e.strips, e.triangles);
    else {
        const Rest &o = g_rest[&e - g_entries.get()];
        gs::strips::model(e.prim, q, alpha, e.first, e.count, o.ends, o.odd);
    }
    Chunk &c = g_chunks[e.chunk];
    c.last = gs::strips::position();
    c.used = true;
    ++g_counts.drawn;
    return true;
}
}

void written(std::uint32_t first, std::uint32_t count) {
    for (Half &h : g_half) {
        if (first < h.top + kConstants + kMostConstants && first + count > h.top + kConstants) h.lamps = false;
        if (first < h.top + kMatrix + 8 && first + count > h.top + kMatrix) h.matrix = false;
    }
}

void disturbed() {
    g_matrix.there = false;
    for (Half &h : g_half) h.matrix = h.lamps = false;
}

bool program(Vu0Regs &r, std::uint8_t *mem, std::uint32_t address, std::uint32_t top, std::uint32_t itop) {
    Entry &e = *g_entry;
    const Kind &kind = kind_at(address, itop);
    if (!kind.good || kind.reading.bits() != e.reading || g_passed.top != top || !known_code()) {
        refuse(7, address, itop);
        return false;
    }
    Half &half = half_at(top);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool truth = std::getenv("PS2_MODELS_TRUTH");
    if (truth) {
        static std::uint64_t asked = 0, lamps = 0, matrix = 0;
        ++asked;
        if (half.lamps && kind.constants && g_sent.says == kind.says && std::memcmp(g_sent.light, mem + (top + kConstants) * 16, kind.constants * 16u)) {
            if (++lamps < 20) std::fprintf(stderr, "[models] %08X: other lamps than thought, program %03X|%04X\n", e.address, itop, address);
        }
        if (kind.loads && half.matrix && std::memcmp(g_matrix.m, mem + (top + kMatrix) * 16, 128)) {
            if (++matrix < 20) std::fprintf(stderr, "[models] %08X: another matrix than thought, program %03X|%04X\n", e.address, itop, address);
        }
        if (asked % 200000 == 0) std::fprintf(stderr, "[models] %llu asked, other lamps %llu, other matrix %llu\n", static_cast<unsigned long long>(asked), static_cast<unsigned long long>(lamps), static_cast<unsigned long long>(matrix));
    }
#endif
    if (kind.loads) {
        if (!half.matrix) take_matrix(mem + (top + kMatrix) * 16), half.matrix = true;
    } else if (!g_matrix.there) {
        alignas(16) float m[8][4];
        for (int k = 0; k < 8; ++k) std::memcpy(m[k], &r.vf[kOrder[k]], 16);
        take_matrix(m);
        g_matrix.there = true;
    }
    if (g_matrix.counts) {
        refuse(8, address, itop);
        return false;
    }
    if (!draw(r, mem, kind, e, top, half)) return false;
    g_waiting = false;
    return true;
}

std::uint32_t follow(Vu0Regs &r, std::uint8_t *mem, const vif::ListEntry *e, std::uint32_t count, Turns &turns, Settings &now) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool off = std::getenv("PS2_MODELS_TRUTH") || std::getenv("PS2_NO_FOLLOW");
    if (off) return 0;
#endif
    if (count < 2 || g_passed.top != turns.tops || !known_code()) return 0;
    Entry *batch = g_entry;
    Waiting waiting = g_passed;
    Turns t = turns;
    const std::uint32_t fresh_from = g_fresh_from, fresh_bytes = g_fresh_bytes;
    const std::uint8_t *const ram = g_ram;
    std::uint32_t n = 0;
    for (; n < count; ++n) {
        const vif::ListEntry &one = e[n];
        const std::uint32_t c0 = one.commands[0], c1 = one.commands[1], words = one.qwc * 4;
        if (!c0 && c1 >> 24 == 0x6Cu) {
            const std::uint32_t num = c1 >> 16 & 0xFFu, first = (c1 & 0x3FFu) + (c1 & 0x8000u ? t.tops : 0u);
            if (!num || num * 4 != words || now.mode || (now.cycle & 0xFFu) != (now.cycle >> 8 & 0xFFu) || first + num > 1024 || touches(t.tops, first, num)) break;
            copy_words(mem + first * 16, one.data, num * 16u);
            written(first, num);
            continue;
        }
        if (c0 >> 24 != 0x04u || c1 >> 24 != 0x14u || !words) break;
        const std::uintptr_t o = reinterpret_cast<std::uintptr_t>(one.data) - reinterpret_cast<std::uintptr_t>(ram);
        const std::uint32_t itop = c0 & 0x3FFu, tops = t.base + (t.dbf ? 0 : t.ofst);
        if (o >= kRamSize || static_cast<std::uint32_t>(o) - fresh_from < fresh_bytes || tops + 242 > 1024) break;
        if (n + 3 < count) __builtin_prefetch(e[n + 3].data + 64);
        Entry *next = &g_entries[batch->after];
        if (next->address != static_cast<std::uint32_t>(o)) {
            if (!(next = find(static_cast<std::uint32_t>(o)))) break;
            batch->after = static_cast<std::uint16_t>(next - g_entries.get());
        }
        const Entry *const later = &g_entries[g_entries[next->after].after];
        __builtin_prefetch(later), __builtin_prefetch(reinterpret_cast<const char *>(later) + 32), __builtin_prefetch(reinterpret_cast<const char *>(later) + 64), __builtin_prefetch(reinterpret_cast<const char *>(later) + 96);
        const Kind &kind = kind_at((c1 & 0xFFFFu) * 8, itop);
        if (!kind.good || kind.reading.bits() != batch->reading || next->words != words || next->cycle != now.cycle || now.mode || (next->sets & 8u && next->mask_before != now.mask)) break;
        if (!kind.loads && !g_matrix.there) break;
        ++g_meetings;
        if (!still(*next, reinterpret_cast<const std::uint32_t *>(one.data))) break;
        Half &half = half_at(t.tops);
        if (kind.loads && !half.matrix) take_matrix(mem + (t.tops + kMatrix) * 16), half.matrix = true;
        if (g_matrix.counts || !draw(r, mem, kind, *batch, t.tops, half)) break;
        t.itops = itop;
        t.next();
        batch = next;
        waiting = {reinterpret_cast<const std::uint32_t *>(one.data), words, t.tops, now};
        leave(*batch, now);
    }
    if (!n) return 0;
    turns = t;
    g_entry = batch;
    g_passed = waiting;
    g_learning = g_ready = false;
    return n;
}

void draw_less(bool yes) {
    g_less_detail.store(yes, std::memory_order_relaxed);
    g_less.store(yes, std::memory_order_relaxed);
}
bool draws_less() { return g_less.load(std::memory_order_relaxed); }

bool taken_from(std::uint32_t from, std::uint32_t to) {
    if (!on()) return false;
#ifndef PS2_VITA
    if (g_as_before) {
        for (std::uint32_t p = from >> kPage; p <= (to - 1) >> kPage; ++p)
            if (g_marks[p].load(std::memory_order_relaxed)) return true;
        return false;
    }
#endif
    for (std::uint32_t p = from >> kPage; p <= (to - 1) >> kPage; ++p)
        if (g_pages[p].load(std::memory_order_relaxed)) return true;
    return false;
}

void forget(std::uint32_t from, std::uint32_t to) {
#ifndef PS2_VITA
    if (g_as_before) {
        for (std::uint32_t k = 1; k < kEntries; ++k) {
            const Entry &e = g_entries[k];
            if (e.address && e.address < to && e.address + e.words * 4u > from) forget(static_cast<std::uint16_t>(k));
        }
        for (std::uint32_t p = (from + (1u << kPage) - 1) >> kPage; p < to >> kPage; ++p) g_marks[p].store(0, std::memory_order_relaxed);
        return;
    }
#endif
    constexpr std::uint32_t kLongest = kLines * 64u;
    for (std::uint32_t p = (from > kLongest ? from - kLongest : 0) >> kPage; p <= (to - 1) >> kPage; ++p)
        for (std::uint16_t k = g_begin[p], next; k; k = next) {
            next = g_rest[k].near;
            const Entry &e = g_entries[k];
            if (e.address < to && e.address + e.words * 4u > from) forget(k);
        }
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
void report() {
    static const char *const why[9] = {"program", "tag", "strips", "lengths", "count", "numbers", "room", "read otherwise", "limits"};
    for (const auto &[k, n] : g_refusals) std::fprintf(stderr, "[models] %-14s %03X|%04X %u\n", why[k >> 32], static_cast<unsigned>(k >> 16 & 0xFFFFu), static_cast<unsigned>(k & 0xFFFFu), n);
}
#elif !defined(PS2_VITA)
void report() {}
#endif

Counts take_counts() {
    Counts c = g_counts;
    g_counts = {};
    if (!on()) return c;
    c.known = kEntries - 1 - static_cast<std::uint32_t>(g_free.size());
    for (const Chunk &k : g_chunks) c.kb += k.used ? kChunk / 1024 : 0;
    return c;
}

}
