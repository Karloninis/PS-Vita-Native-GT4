#include "film.hpp"

#include "blocks.hpp"
#include "ipu.hpp"
#include "../gs/queue.hpp"
#include "../spans.hpp"

#include "ps2/memory.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace ps2::ipu::film {

bool g_any = false;
std::uint32_t g_quiet = 0;

namespace {

using gs::queue::Header;

struct Setup {
    std::uint8_t *current;
    const std::uint8_t *newer, *older;
    std::uint32_t height, words;
};

void take(const std::uint8_t *picture, std::uint32_t height, std::uint8_t *to, int hx, int hy, bool avg) {
    const std::ptrdiff_t column = static_cast<std::ptrdiff_t>(height) * 384;
    {
        const int x = hx >> 1, y = hy >> 1, ox = x & 15, oy = y & 15;
        const bool half_x = hx & 1, half_y = hy & 1, wide = ox + half_x > 0;
        const std::uint8_t *const a = picture + (x >> 4) * column + (y >> 4) * 384, *const b = wide ? a + column : a;
        alignas(16) std::uint8_t area[33 * 32];
        const int rows = 16 + half_y;
        for (int k = 0; k < rows; ++k) {
            const int line = oy + k, o = (line < 16 ? 0 : 384 - 256) + line * 16;
#ifdef __ARM_NEON
            vst1q_u8(area + k * 32, vld1q_u8(a + o));
            if (wide) vst1q_u8(area + k * 32 + 16, vld1q_u8(b + o));
#else
            std::memcpy(area + k * 32, a + o, 16);
            std::memcpy(area + k * 32 + 16, b + o, 16);
#endif
        }
        blocks::move<16>(to, area + ox, half_x, half_y, avg);
    }
    hx >>= 1, hy >>= 1;
    const int x = hx >> 1, y = hy >> 1, ox = x & 7, oy = y & 7;
    const bool half_x = hx & 1, half_y = hy & 1, wide = ox + half_x > 0;
    const std::uint8_t *const a = picture + (x >> 3) * column + (y >> 3) * 384, *const b = wide ? a + column : a;
    for (int plane = 256; plane < 384; plane += 64) {
        alignas(16) std::uint8_t area[10 * 16];
        const int rows = 8 + half_y;
        for (int k = 0; k < rows; ++k) {
            const int line = oy + k;
            const std::ptrdiff_t o = plane + (line < 8 ? 0 : 384 - 64) + line * 8;
            std::memcpy(area + k * 16, a + o, 8);
            std::memcpy(area + k * 16 + 8, b + o, 8);
        }
        blocks::move<8>(to + plane, area + ox, half_x, half_y, avg);
    }
}

blocks::Block g_block;

const std::uint32_t *rebuild(const Setup &s, const std::uint32_t *w) {
    const std::uint32_t head = *w++;
    std::uint8_t *const to = s.current + static_cast<std::size_t>(head & 0xFFFFu) * 384;
    const auto moved = [&](const std::uint8_t *from, bool avg) {
        const std::uint32_t v = *w++;
        take(from, s.height, to, static_cast<std::int16_t>(v), static_cast<std::int16_t>(v >> 16), avg);
    };
    if (head & kForward) moved(s.older, false);
    if (head & kBackward) moved(s.newer, head & kForward);
    const std::uint32_t pattern = head >> 24;
    for (int b = 0; b < 6; ++b) {
        if (!(pattern & (32u >> b))) continue;
        w = blocks::unpack(w, g_block);
        std::uint8_t *const at = to + (b < 4 ? (b & 1) * 8 + (b >> 1) * 128 : 256 + (b - 4) * 64);
        if (head & kOwn) blocks::show<false>(g_block, at, b < 4 ? 16 : 8);
        else blocks::show<true>(g_block, at, b < 4 ? 16 : 8);
    }
    return w;
}

struct Native {
    std::uint32_t address = ~0u, bytes = 0, used = 0;
    bool good = false;
    bool in_ram = false;
    bool skipped = false;
    std::unique_ptr<std::uint8_t[]> memory;
    std::uint8_t *at = nullptr;
};
Native g_natives[6];
std::uint32_t g_uses = 0;

constexpr std::uint64_t kMark = 0x9D3F60C1B7E25A84ull;
constexpr std::uint32_t kNoSlot = ~0u;

struct Note {
    std::uint64_t mark;
    std::uint32_t slot, serial;
};

struct Slot {
    std::atomic<std::uint64_t> state{0};
    std::uint32_t serial() const { return static_cast<std::uint32_t>(state.load(std::memory_order_acquire) >> 32); }
    std::uint32_t width = 0, height = 0;
    std::uint8_t *to = nullptr;
    std::uint32_t complete = 0;
    bool over = false;
    std::uint32_t sends = 0;
    std::uint32_t still = 0;
    std::atomic<std::uint32_t> ready{0};
};
Room g_room;
Slot g_slots[8];
std::uint32_t g_serial = 0;
std::atomic<std::uint32_t> g_returned{0}, g_completed{0};
std::atomic<std::uint32_t> g_returned_wanted{0}, g_completed_wanted{0};
std::atomic<bool> g_short{false};

std::uint8_t *pixels_of(std::uint32_t slot) { return g_room.at + static_cast<std::size_t>(slot) * g_room.bytes; }

void tell(std::atomic<std::uint32_t> &count, std::atomic<std::uint32_t> &wanted) {
    count.fetch_add(1);
    if (wanted.exchange(0)) gs::queue::notify(count);
}

void wait_ready(const Slot &s, std::uint32_t serial) {
    for (;;) {
        const std::uint32_t seen = g_completed.load();
        if (s.ready.load(std::memory_order_acquire) == serial) return;
        g_completed_wanted.store(1);
        if (g_completed.load() == seen) gs::queue::wait(g_completed, seen);
    }
}

enum : std::uint32_t { kBlocks = 1, kColours = 2, kReady = 3, kStill = 4 };

struct Ready {
    std::uint8_t *to;
    std::uint8_t yuv[384];
};

struct Colours {
    const std::uint8_t *yuv;
    std::uint32_t slot, serial, rows, first, count, low, mid, stride;
    bool last;
};

struct Still {
    std::uint32_t slot, serial, file, bytes;
};
struct File {
    std::vector<std::uint8_t> bytes;
    std::atomic<bool> in_use{false};
} g_files[3];

gs::queue::Ring g_ring;
bool g_on = false;
std::uint32_t g_posted = 0, g_colours = 0;
std::atomic<std::uint32_t> g_done{0}, g_colours_done{0};
std::atomic<std::uint32_t> g_done_wanted{0};

void post(std::uint32_t type, const void *a, std::uint32_t bytes) {
    g_ring.post(static_cast<gs::queue::Type>(type), 0, 0, a, bytes);
    ++g_posted;
}

void join() {
    for (;;) {
        const std::uint32_t seen = g_done.load();
        if (seen == g_posted) return;
        g_done_wanted.store(1);
        if (g_done.load() == seen) gs::queue::wait(g_done, seen);
    }
}

void complete(std::uint32_t slot, std::uint32_t serial) {
    g_slots[slot].ready.store(serial, std::memory_order_release);
    tell(g_completed, g_completed_wanted);
    g_colours_done.fetch_add(1);
}

void colour(const Colours &c) {
    std::uint8_t *const to = pixels_of(c.slot);
    const std::uint8_t *from = c.yuv + static_cast<std::size_t>(c.first) * 384;
    std::uint32_t x = c.first / c.rows, y = c.first % c.rows;
    for (std::uint32_t k = 0; k < c.count; ++k, from += 384) {
#ifdef __ARM_NEON
        for (int line = 384; line < 768; line += 32) __builtin_prefetch(from + line);
#endif
        blocks::colour32(from, to + static_cast<std::size_t>(y) * 16 * c.stride + x * 64, c.stride, c.low, c.mid);
        if (++y == c.rows) y = 0, ++x;
    }
    if (!c.last) return;
#ifndef PS2_VITA
    static const bool log = std::getenv("PS2_FILM_LOG") != nullptr;
    if (log) {
        std::uint64_t h = 1469598103934665603ull;
        for (std::uint32_t k = 0; k < (c.first + c.count) * 384; ++k) h = (h ^ c.yuv[k]) * 1099511628211ull;
        std::fprintf(stderr, "[film] put together: %016llX\n", static_cast<unsigned long long>(h));
    }
#endif
    complete(c.slot, c.serial);
}

void put_together(const Still &s) {
    const Slot &to = g_slots[s.slot];
    const std::uint32_t columns = to.width / 16, rows = to.height / 16;
    const std::size_t stride = to.width * 4;
    const std::uint32_t n = ipu::still(g_files[s.file].bytes.data(), s.bytes, columns, rows, pixels_of(s.slot), stride);
    g_files[s.file].in_use.store(false, std::memory_order_release);
    if (n < columns * rows) {
        static unsigned said = 0;
        if (said++ < 10) std::fprintf(stderr, "[film] a still picture of %ux%u breaks off after %u of %u macroblocks\n", to.width, to.height, n, columns * rows);
        for (std::uint32_t k = n; k < columns * rows; ++k)
            for (std::uint32_t line = 0; line < 16; ++line) std::memset(pixels_of(s.slot) + (k / columns * 16 + line) * stride + k % columns * 64, 0, 64);
    }
    complete(s.slot, s.serial);
}

struct {
    Setup setup;
    std::uint32_t words[4096 + kMost];
} g_book;
std::uint32_t g_used = 0;
Pictures g_pictures;
bool g_skip = false;

void flush() {
    if (!g_used) return;
    g_book.setup.words = g_used;
    post(kBlocks, &g_book, static_cast<std::uint32_t>(sizeof(Setup)) + g_used * 4);
    g_used = 0;
}

std::uint32_t ram(std::uint32_t a) { return a & 0x1FFFFFFFu; }

Native &native(std::uint32_t address, std::uint32_t size, bool content) {
    Native *n = nullptr;
    for (Native &k : g_natives)
        if (k.address == address) n = &k;
    if (!n) {
        for (Native &k : g_natives) {
            if (k.address < address + size && address < k.address + k.bytes) k.good = false, k.address = ~0u, k.used = 0;
            if (!n || k.used < n->used) n = &k;
        }
        n->address = address;
        n->good = false;
    }
    if (n->bytes < size) {
        join();
        n->memory = std::make_unique_for_overwrite<std::uint8_t[]>(size + 64);
        n->at = n->memory.get() + (64 - reinterpret_cast<std::uintptr_t>(n->memory.get()) % 64) % 64;
        n->bytes = size;
        n->good = false;
    }
    if (content && !n->good) {
        join();
        std::memcpy(n->at, g_ram + address, size);
        n->skipped = false;
        n->in_ram = true;
    }
    n->good = true;
    n->used = ++g_uses;
    return *n;
}

struct {
    Native *picture = nullptr;
    std::uint32_t first = 0, columns = 0, rows = 0;
} g_theirs;

void take_over(std::uint32_t until) {
    auto &t = g_theirs;
    if (!t.picture) return;
    until = std::min(until, t.columns * t.rows);
    const bool many = until > t.first + 64;
    if (many) join();
    for (std::uint32_t k = t.first; k < until; ++k) {
        const std::size_t at = static_cast<std::size_t>(k % t.columns * t.rows + k / t.columns) * 384;
        const std::uint8_t *const from = g_ram + t.picture->address + at;
        if (many) {
            std::memcpy(t.picture->at + at, from, 384);
            continue;
        }
        Ready r{t.picture->at + at, {}};
        std::memcpy(r.yuv, from, 384);
        post(kReady, &r, sizeof r);
    }
    t.picture = nullptr;
}

}

void start(const Room &room) {
#ifndef PS2_VITA
    if (std::getenv("PS2_NO_FILM_THREAD")) return;
#endif
    if (!room.at || room.pictures < 3) return;
    g_room = room;
    g_room.pictures = std::min<std::uint32_t>(g_room.pictures, std::size(g_slots));
    g_ring.start(1u << 20);
    g_on = true;
}

bool on() { return g_on; }

void run_thread() {
    gs::queue::role() = gs::queue::Role::Film;
    if (!g_on) return;
    for (;;) {
        Header h;
        const std::uint8_t *payload;
        if (!g_ring.peek(h, payload)) {
            g_ring.wait_for_work(-1);
            continue;
        }
        if (h.type == kBlocks) {
            PS2_SPAN(g_film, kMacroblock);
            Setup s;
            std::memcpy(&s, payload, sizeof s);
            const auto *w = reinterpret_cast<const std::uint32_t *>(payload + sizeof s);
            for (const std::uint32_t *const all = w + s.words; w < all;) w = rebuild(s, w);
        } else if (h.type == kColours) {
            {
                PS2_SPAN(g_film, kColour);
                Colours c;
                std::memcpy(&c, payload, sizeof c);
                colour(c);
            }
            PS2_SPAN_NEXT(g_film, 4);
        } else if (h.type == kReady) {
            Ready r;
            std::memcpy(&r, payload, sizeof r);
            std::memcpy(r.to, r.yuv, sizeof r.yuv);
        } else if (h.type == kStill) {
            PS2_SPAN(g_film, kMacroblock);
            Still s;
            std::memcpy(&s, payload, sizeof s);
            put_together(s);
        }
        g_ring.pop(h);
        tell(g_done, g_done_wanted);
    }
}

void begin(const Pictures &p, std::uint32_t first, std::uint32_t type) {
    g_pictures = p;
    Setup &s = g_book.setup;
    s.height = p.height;
    if (!g_on) {
        s.current = g_ram + p.current, s.newer = g_ram + p.newer, s.older = g_ram + p.older;
        return;
    }
    take_over(g_theirs.picture && g_theirs.picture->address == p.current ? first : ~0u);
#ifdef PS2_VITA
    constexpr bool all = false;
#else
    static const bool all = std::getenv("PS2_FILM_ALL") != nullptr;
#endif
    if (!first) g_skip = !all && type == 3 && g_colours - g_colours_done.load() >= 3;
    if (type > 1) s.older = native(p.older, p.size, true).at;
    if (type > 2) s.newer = native(p.newer, p.size, true).at;
    Native &n = native(p.current, p.size, first != 0);
    n.skipped = g_skip;
    n.in_ram = false;
    s.current = n.at;
}

std::uint32_t *room() { return g_book.words + g_used; }

void add(const std::uint32_t *end) {
    if (!g_on) {
        rebuild(g_book.setup, g_book.words);
        return;
    }
    if (g_skip) return;
    g_used = static_cast<std::uint32_t>(end - g_book.words);
    if (g_used > 4096) flush();
}

void end() { flush(); }

void hand_back(const Pictures &p, std::uint32_t first, std::uint32_t type) {
    if (!g_on || !p.height || p.size > kRamSize) return;
    flush();
    Native *current = nullptr;
    for (Native &n : g_natives) {
        if (!n.good) continue;
        if (n.address == p.current) current = &n;
        if (n.in_ram || !((type > 1 && n.address == p.older) || (type > 2 && n.address == p.newer)) || n.bytes < p.size) continue;
        join();
        std::memcpy(g_ram + n.address, n.at, p.size);
        wrote(g_ram + n.address, p.size);
        n.in_ram = true;
    }
    if (g_theirs.picture && g_theirs.picture == current) return;
    take_over(~0u);
    if (current) g_theirs = {current, first, p.size / 384 / p.height, p.height};
}

namespace {

struct {
    Native *from = nullptr;
    Slot *slot = nullptr;
    std::uint32_t next = 0;
} g_keeping;

Native *native_with(const std::uint8_t *yuv) {
    take_over(~0u);
    for (Native &k : g_natives)
        if (k.good && yuv >= g_ram + k.address && yuv < g_ram + k.address + k.bytes) return &k;
    return nullptr;
}

Slot &take_slot(const std::uint8_t *to, std::uint32_t bytes) {
    for (Slot &s : g_slots)
        if (s.to && s.to < to + bytes && to < s.to + s.width * s.height * 4) s.over = true;
    for (int tries = 0;; ++tries) {
        const std::uint32_t seen = g_returned.load();
        Slot *best = nullptr;
        std::uint64_t was = 0;
        for (std::uint32_t k = 0; k < g_room.pictures; ++k) {
            Slot &s = g_slots[k];
            const std::uint64_t state = s.state.load(std::memory_order_acquire);
            const std::uint32_t taken = state >> 16 & 0xFFFFu, back = state & 0xFFFFu;
            if (state) {
                if (taken != back) continue;
                if (back != (s.sends & 0xFFFFu) && tries < 10) continue;
                if (!s.over && tries < 20) continue;
            }
            if (!best || state < was) best = &s, was = state;
        }
        if (best) {
            if (best->still && !best->over && best->to) fill_in(best->to, best->width * best->height * 4);
            if (!best->state.compare_exchange_strong(was, static_cast<std::uint64_t>(g_serial + 1) << 32)) continue;
            ++g_serial;
            best->sends = 0;
            best->still = 0;
            g_short.store(false, std::memory_order_relaxed);
            return *best;
        }
        if (tries >= 2 && !g_short.exchange(true)) gs::queue::render().wake();
        g_returned_wanted.store(1);
        if (g_returned.load() == seen) gs::queue::wait(g_returned, seen, 2);
    }
}

}

bool has(const std::uint8_t *yuv) { return g_on && native_with(yuv); }

void restore(const std::uint8_t *yuv) {
    Native *const n = native_with(yuv);
    if (!n || n->in_ram) return;
    join();
    std::memcpy(g_ram + n->address, n->at, n->bytes);
    wrote(g_ram + n->address, n->bytes);
    n->in_ram = true;
}

bool keep(const std::uint8_t *yuv, std::uint8_t *to, std::uint32_t n, std::uint32_t columns, std::uint32_t rows, std::uint32_t low, std::uint32_t mid) {
    Native *const from = g_on ? native_with(yuv) : nullptr;
    if (!from) return false;
    const std::uint32_t at = static_cast<std::uint32_t>(yuv - (g_ram + from->address)), first = at / 384, total = columns * rows;
    if (at % 384 || first + n > total || total * 384 > from->bytes || total * 1024 > g_room.bytes) return false;
    auto &k = g_keeping;
    if (from->skipped) {
        const Note note{kMark, kNoSlot, 0};
        if (!first) std::memcpy(to, &note, sizeof note), wrote(to, sizeof note);
        k = {};
        return true;
    }
    if (!first) {
        Slot &s = take_slot(to, total * 1024);
        s.width = columns * 16;
        s.height = rows * 16;
        s.to = to;
        s.over = false;
        k = {from, &s, 0};
    } else if (k.from != from || !k.slot || k.next != first || k.slot->to + static_cast<std::size_t>(first) * 1024 != to) {
        k = {};
        return false;
    }
    Slot &s = *k.slot;
    const std::uint32_t slot = static_cast<std::uint32_t>(&s - g_slots), serial = s.serial();
    k.next += n;
    const Colours c{from->at, slot, serial, rows, first, n, low, mid, columns * 64, k.next == total};
    post(kColours, &c, sizeof c);
    const Note note{kMark, slot, serial};
    for (std::uint32_t i = 0; i < n; ++i) std::memcpy(to + static_cast<std::size_t>(i) * 1024, &note, sizeof note);
    if (k.next == total) {
        s.complete = serial;
        ++g_colours;
        k = {};
    }
    g_any = true;
    g_quiet = 0;
    return true;
}

static bool send(std::uint32_t object, std::uint32_t colours, std::uint32_t width, std::uint32_t height, std::uint32_t top, std::uint32_t bottom) {
    const auto of = [&](std::uint32_t o) { return load<std::uint32_t>(g_ram + object + o); };
    if (colours > kRamSize - 1024 || !width || !height || (width | height | top | bottom) & 15u || top >= bottom || bottom > height) return false;
    Note note;
    std::memcpy(&note, g_ram + colours, sizeof note);
    if (note.mark != kMark) return false;
    if (note.slot == kNoSlot) return true;
    if (note.slot >= g_room.pictures) return false;
    Slot &s = g_slots[note.slot];
    if (s.serial() != note.serial) return true;
    if (s.complete != note.serial || s.to != g_ram + colours || s.width < width || s.height != height) return false;
    const std::uint32_t rows = height / 16, last = s.width / 16 * rows - 1;
    for (const std::uint32_t k : {last / 2, last})
        if (std::memcmp(g_ram + colours + static_cast<std::size_t>(k) * 1024, &note, sizeof note)) return false;

    std::uint8_t *const work = g_spr + 0x2000;
    const std::uint32_t at = load<std::uint32_t>(work + 504), place = ram(at);
    if (at >= 0x40000000u || place > kRamSize - 128 || place & 15u) return false;
    const std::uint32_t words[32] = {
        0x10000007u, 0, 0x11000000u, 0x51000007u,
        4, 0x10000000u, 0xEu, 0,
        0, (of(0) >> 6 & 0xFFFFu) | ((((of(8) + 63u) & ~63u) >> 6) & 0xFFu) << 16 | of(4) << 24, 0x50u, 0,
        0, 0, 0x51u, 0,
        width, bottom - top, 0x52u, 0,
        0, 0, 0x53u, 0,
        0x8001u, 0x08000000u, 0, 0,
        static_cast<std::uint32_t>(note.mark), static_cast<std::uint32_t>(note.mark >> 32), note.slot | top / 16 << 8, note.serial,
    };
    std::memcpy(g_ram + place, words, sizeof words);
    wrote(g_ram + place, sizeof words);
    store<std::uint32_t>(work + 504, at + 128);
    store<std::uint32_t>(work + 4140, load<std::uint32_t>(work + 4140) + width / 16 * ((bottom - top) / 16) * 64);
    ++s.sends;
    g_quiet = 0;
    return true;
}

bool send(std::uint32_t object, std::uint32_t width, std::uint32_t top, std::uint32_t bottom) {
    if (!g_on || object > kRamSize - 256) return false;
    return send(object, ram(load<std::uint32_t>(g_ram + object + 136)), width, load<std::uint32_t>(g_ram + object + 148), top, bottom);
}
bool send_still(std::uint32_t object) {
    if (!g_on || object > kRamSize - 256) return false;
    const std::uint32_t height = load<std::uint32_t>(g_ram + object + 200);
    return send(object, ram(load<std::uint32_t>(g_ram + object + 216)), load<std::uint32_t>(g_ram + object + 196), height, 0, height);
}

bool still(std::uint32_t about, std::uint32_t to) {
    if (!g_on || about > kRamSize - 64 || !about) return false;
    to = ram(to);
    const std::uint32_t file = ram(load<std::uint32_t>(g_ram + about));
    if (file > kRamSize - 64 || std::memcmp(g_ram + file, "ipum", 4)) return false;
    const std::uint8_t *const head = g_ram + file;
    const std::uint32_t size = load<std::uint32_t>(head + 4), width = load<std::uint16_t>(head + 8), height = load<std::uint16_t>(head + 10), total = width / 16 * (height / 16);
    if (!total || (width | height) & 15u || width * height * 4 > g_room.bytes || size < 32 || size > 1u << 20 || (head[16] & 0x80u)) return false;
    if (to & 15u || !to || to + total * 1024 > kRamSize) return false;
    File *f = nullptr;
    for (File &k : g_files)
        if (!k.in_use.load(std::memory_order_acquire)) f = &k;
    if (!f) return false;
    const std::uint32_t bytes = std::min(size, kRamSize - file - 16);
    f->bytes.resize(bytes + 2048);
    std::memcpy(f->bytes.data(), head + 16, bytes);
    std::memset(f->bytes.data() + bytes, 0, 2048);
    for (Slot &s : g_slots)
        if (s.still == about) s.over = true;
    Slot &s = take_slot(g_ram + to, total * 1024);
    s.width = width, s.height = height;
    s.to = g_ram + to;
    s.over = false;
    s.still = about;
    const std::uint32_t slot = static_cast<std::uint32_t>(&s - g_slots), serial = s.serial();
    f->in_use.store(true, std::memory_order_relaxed);
    const Still job{slot, serial, static_cast<std::uint32_t>(f - g_files), bytes};
    post(kStill, &job, sizeof job);
    const Note note{kMark, slot, serial};
    for (std::uint32_t k = 0; k < total; ++k) std::memcpy(g_ram + to + static_cast<std::size_t>(k) * 1024, &note, sizeof note);
    wrote(g_ram + to, total * 1024);
    s.complete = serial;
    ++g_colours;
    g_any = true;
    g_quiet = 0;
    return true;
}

void fill_in(const std::uint8_t *data, std::uint32_t bytes) {
    if (!g_any) return;
    for (std::uint32_t k = 0; k < g_room.pictures; ++k) {
        const Slot &s = g_slots[k];
        const std::uint32_t pieces = s.width / 16 * (s.height / 16);
        if (!s.to || data >= s.to + pieces * 1024 || data + bytes <= s.to) continue;
        const std::uint32_t from = data > s.to ? static_cast<std::uint32_t>(data - s.to) / 1024 : 0, until = std::min(pieces, static_cast<std::uint32_t>(data + bytes - s.to + 1023) / 1024);
        for (std::uint32_t i = from; i < until; ++i) {
            Note note;
            std::memcpy(&note, s.to + i * 1024, sizeof note);
            if (note.mark != kMark || note.slot != k || note.serial != s.serial() || note.serial != s.complete) continue;
            wait_ready(s, note.serial);
            const std::uint32_t rows = s.height / 16, columns = s.width / 16, x = (s.still ? i % columns : i / rows) * 16, y = (s.still ? i / columns : i % rows) * 16;
            for (std::uint32_t line = 0; line < 16; ++line) std::memcpy(s.to + i * 1024 + line * 64, pixels_of(k) + (static_cast<std::size_t>(y + line) * s.width + x) * 4, 64);
            wrote(s.to + i * 1024, 1024);
        }
    }
}

bool shown(const std::uint8_t *at, Shown &out) {
    if (!g_on) return false;
    Note note;
    std::memcpy(&note, at, sizeof note);
    const std::uint32_t slot = note.slot & 255u, top = (note.slot >> 8) * 16;
    if (note.mark != kMark || slot >= g_room.pictures) return false;
    Slot &s = g_slots[slot];
    for (std::uint64_t state = s.state.load();;) {
        if (state >> 32 != note.serial) return false;
        if (s.state.compare_exchange_weak(state, (state & ~0xFFFF0000ull) | (state + 0x10000u & 0xFFFF0000u))) break;
    }
    wait_ready(s, note.serial);
    out = {pixels_of(slot) + static_cast<std::size_t>(top) * s.width * 4, slot, note.serial, s.width, s.height - top};
    return true;
}

void give_back(std::uint32_t slot) {
    std::atomic<std::uint64_t> &s = g_slots[slot].state;
    for (std::uint64_t state = s.load(); !s.compare_exchange_weak(state, (state & ~0xFFFFull) | (state + 1 & 0xFFFFu));) {}
    tell(g_returned, g_returned_wanted);
}

bool places_wanted() { return g_short.load(std::memory_order_relaxed); }

}
