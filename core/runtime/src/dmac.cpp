#include "dmac.hpp"

#include "beside.hpp"
#include "kernel.hpp"

#include "gs/gif.hpp"
#include "gs/gs.hpp"
#ifdef PS2_GPU_VU
#include "gs/fast.hpp"
#include "gs/gpu_vu.hpp"
#include "gs/models.hpp"
#include "gs/queue.hpp"
#include "ipu/film.hpp"
#endif
#include "ipu/ipu.hpp"
#include "hw.hpp"
#include "spans.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "vif.hpp"

#include "ps2/state.hpp"

#include <map>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace ps2::dmac {

namespace {

struct Channel {
    std::uint32_t chcr = 0, madr = 0, qwc = 0, tadr = 0, asr[2] = {}, sadr = 0;
    bool paused = false, pause_end = false, tag_end = false;
};

Channel g_ch[10];
std::uint32_t g_ctrl = 0, g_pcr = 0, g_sqwc = 0, g_rbsr = 0, g_rbor = 0, g_stadr = 0, g_enable = 0;

constexpr std::uint32_t kBase[10] = {0x10008000u, 0x10009000u, 0x1000A000u, 0x1000B000u, 0x1000B400u,
                                     0x1000C000u, 0x1000C400u, 0x1000C800u, 0x1000D000u, 0x1000D400u};

std::uint64_t g_starts[10];
bool g_mfifo_waiting = false;

constexpr std::uint32_t kPage = 12, kPages = kRamSize >> kPage;
std::uint32_t g_page_list[kPages];
struct SentImage { std::uint32_t from, to; };
constexpr std::uint32_t kSent = 8192;
SentImage g_sent[kSent];
std::uint32_t g_page_image[kPages];
std::uint32_t g_image_lines[kRamSize / 64 / 32];

void image_lines(std::uint32_t at, std::uint32_t bytes) {
    const std::uint32_t first = at / 64, last = (at + bytes - 1) / 64;
    for (std::uint32_t w = first / 32; w <= last / 32; ++w) {
        const std::uint32_t mask = (w == first / 32 ? ~0u << (first & 31u) : ~0u) & (w == last / 32 ? ~0u >> (31u - (last & 31u)) : ~0u);
        if (mask & ~__atomic_load_n(&g_image_lines[w], __ATOMIC_RELAXED)) __atomic_fetch_or(&g_image_lines[w], mask, __ATOMIC_RELAXED);
    }
}

bool image_lines_written(std::uint32_t at, std::uint32_t bytes) {
    const std::uint32_t first = at / 64, last = (at + bytes - 1) / 64;
    std::uint32_t any = 0;
    for (std::uint32_t w = first / 32; w <= last / 32; ++w) {
        const std::uint32_t mask = (w == first / 32 ? ~0u << (first & 31u) : ~0u) & (w == last / 32 ? ~0u >> (31u - (last & 31u)) : ~0u);
        if (!(__atomic_load_n(&g_image_lines[w], __ATOMIC_RELAXED) & mask)) continue;
        any |= __atomic_fetch_and(&g_image_lines[w], ~mask, __ATOMIC_RELAXED) & mask;
    }
    return any;
}

void note_image(std::uint32_t at, std::uint32_t bytes) {
    image_lines(at, bytes);
    const std::uint32_t number = gs::g_images_sent.load(std::memory_order_relaxed);
    g_sent[number % kSent] = {at, at + bytes};
    for (std::uint32_t p = at >> kPage; p <= (at + bytes - 1) >> kPage && p < kPages; ++p) __atomic_store_n(&g_page_image[p], number + 1, __ATOMIC_RELAXED);
    gs::g_images_sent.store(number + 1, std::memory_order_release);
}

bool image_needed(std::uint32_t from, std::uint32_t to) {
    const std::uint32_t done = gs::g_images_done.load(std::memory_order_acquire), sent = gs::g_images_sent.load(std::memory_order_acquire);
    std::uint32_t last = done;
    for (std::uint32_t p = from >> kPage; p <= (to - 1) >> kPage; ++p)
        if (const std::uint32_t there = __atomic_load_n(&g_page_image[p], __ATOMIC_RELAXED); there && static_cast<std::int32_t>(there - last) > 0) last = there;
    if (static_cast<std::int32_t>(last - sent) > 0) last = sent;
    if (last == done) return false;
    if (sent - done > kSent) return true;
    for (std::uint32_t n = done; n != last; ++n)
        if (const SentImage &i = g_sent[n % kSent]; i.from < to && i.to > from) return true;
    return false;
}

void image_copied(std::uint32_t from, std::uint32_t to) {
    const std::uint32_t done = gs::g_images_done.load(std::memory_order_acquire);
    const std::uint32_t sent = gs::g_images_sent.load(std::memory_order_acquire);
    if (sent - done > kSent) return;
    for (std::uint32_t n = done; n != sent; ++n)
        if (SentImage &i = g_sent[n % kSent]; i.from < to && i.to > from) i.to = i.from;
}

bool mfifo_vif1() { return ((g_ctrl >> 2) & 3u) == 2u; }
std::uint32_t ring(std::uint32_t a) { return g_rbor | (a & g_rbsr); }
bool tag_data_in_ring(std::uint32_t chcr) {
    const std::uint32_t id = (chcr >> 28) & 7u;
    return id == 1 || id == 7;
}

bool in_vu_memory(std::uint32_t address) { return !(address & 0x80000000u) && (address & 0x1FFF0000u) == 0x11000000u; }

std::uint8_t *vu_memory(std::uint32_t address) {
    switch ((address >> 12) & 0xCu) {
    case 0x0: return g_vu0_code + (address & 0xFF0u);
    case 0x4: return g_vu0_mem + (address & 0xFF0u);
    case 0x8: return g_vu1_code + (address & 0x3FF0u);
    default: return g_vu1_mem + (address & 0x3FF0u);
    }
}

const std::uint8_t *source(std::uint32_t address) {
    if (address & 0x80000000u) return g_spr + (address & (kScratchpadSize - 1));
    if (in_vu_memory(address)) return vu_memory(address);
    return g_ram + (address & (kRamSize - 16));
}

std::uint8_t *target(std::uint32_t address) {
    if (address & 0x80000000u) return g_spr + (address & (kScratchpadSize - 1));
    if (in_vu_memory(address)) return vu_memory(address);
    return g_ram + (address & (kRamSize - 16));
}

void deliver(int ch, std::uint32_t address, std::uint32_t qwc) {
    if (!qwc) return;
    static std::vector<std::uint8_t> buffer;
    if (in_vu_memory(address)) flush_vu_thread();
    const std::size_t bytes = static_cast<std::size_t>(qwc) * 16;
    const std::size_t room = (address & 0x80000000u) ? kScratchpadSize - (address & (kScratchpadSize - 1)) : in_vu_memory(address) ? 0 : kRamSize - (address & (kRamSize - 16));
    const std::uint8_t *data = source(address);
    if (bytes > room || ch == 9) {
        buffer.resize(bytes);
        for (std::uint32_t i = 0; i < qwc; ++i) std::memcpy(buffer.data() + i * 16, source(address + i * 16), 16);
        data = buffer.data();
    }
    switch (ch) {
    case 0: vif::transfer(0, data, qwc); break;
    case 1: vif::transfer(1, data, qwc); break;
    case 2:
#ifdef PS2_GPU_VU
        if (data >= g_ram && data < g_ram + kRamSize) note_image(static_cast<std::uint32_t>(data - g_ram), static_cast<std::uint32_t>(bytes));
#endif
        gif::transfer(3, data, qwc);
        break;
    case 9:
        for (std::uint32_t i = 0; i < qwc; ++i)
            std::memcpy(g_spr + ((g_ch[9].sadr + i * 16) & (kScratchpadSize - 1)), data + i * 16, 16);
        g_ch[9].sadr = (g_ch[9].sadr + qwc * 16) & (kScratchpadSize - 1);
        break;
    default:
        std::fprintf(stderr, "[dma] channel %d data (%u qwords) not handled\n", ch, qwc);
        break;
    }
}

void deliver_ring(int ch, std::uint32_t address, std::uint32_t qwc) {
    while (qwc) {
        const std::uint32_t room = ((g_rbsr - (address & g_rbsr)) >> 4) + 1;
        const std::uint32_t n = std::min(qwc, room);
        deliver(ch, address, n);
        address = ring(address + n * 16);
        qwc -= n;
    }
}

bool vif_stalled(int ch) { return (ch == 0 || ch == 1) && vif::stalled(ch); }

bool vif_fifo_holds_rest(int ch) { return vif::queued_words(ch) <= (ch == 1 ? 64u : 32u); }

void pause(int ch, bool end) {
    g_ch[ch].paused = true;
    g_ch[ch].pause_end = end;
}

void run_chain(int ch);

void finish(int ch) {
    Channel &c = g_ch[ch];
    static const bool trace = std::getenv("PS2_TRACE_DMA") != nullptr;
    if (trace && ch <= 4) std::fprintf(stderr, "[dma] ch%d done chcr 0x%08X tadr 0x%08X madr 0x%08X\n", ch, c.chcr, c.tadr, c.madr);
    c.chcr &= ~0x100u;
    if (ch == 1) gif::vif1_idle();
    hw::dmac_raise(static_cast<unsigned>(ch));
    if (ch == 8 && g_mfifo_waiting && (g_ch[1].chcr & 0x100u) && !g_ch[1].paused) {
        g_mfifo_waiting = false;
        run_chain(1);
    }
}

void spr_to_ram(Channel &c, std::uint32_t qwc) {
    const bool wrap = mfifo_vif1();
    for (std::uint32_t i = 0; i < qwc; ++i) {
        const std::uint32_t at = wrap ? ring(c.madr + i * 16) : c.madr + i * 16;
        std::memcpy(target(at), g_spr + ((c.sadr + i * 16) & (kScratchpadSize - 1)), 16);
        watch_span(at, 16, "dma:spr_to_ram");
    }
    c.sadr = (c.sadr + qwc * 16) & (kScratchpadSize - 1);
}

std::uint32_t spr_advance(std::uint32_t madr, std::uint32_t qwc) {
    return mfifo_vif1() ? ring(madr + qwc * 16) : madr + qwc * 16;
}

void run_from_spr_chain() {
    Channel &c = g_ch[8];
    const bool tie = c.chcr & 0x80u;
    bool end = false;
    if (c.qwc) {
        end = ((c.chcr >> 28) & 7u) == 7u || (tie && (c.chcr & 0x80000000u));
        spr_to_ram(c, c.qwc);
        c.madr = spr_advance(c.madr, c.qwc);
        c.qwc = 0;
    }
    for (int guard = 0; !end && guard < 1'000'000; ++guard) {
        std::uint64_t tag;
        std::memcpy(&tag, g_spr + (c.sadr & (kScratchpadSize - 1)), 8);
        c.sadr = (c.sadr + 16) & (kScratchpadSize - 1);
        c.chcr = (c.chcr & 0xFFFFu) | (static_cast<std::uint32_t>(tag >> 16) << 16);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu;
        c.madr = static_cast<std::uint32_t>(tag >> 32);
        spr_to_ram(c, qwc);
        c.madr = spr_advance(c.madr, qwc);
        end = ((tag >> 28) & 7u) == 7u || (tie && ((tag >> 31) & 1u));
    }
    finish(8);
}

void run_interleave(int ch) {
    Channel &c = g_ch[ch];
    if (in_vu_memory(c.madr)) flush_vu_thread();
    const std::uint32_t transfer = (g_sqwc >> 16) & 0xFFu, skip = g_sqwc & 0xFFu;
    for (std::uint32_t i = 0; i < c.qwc; ++i) {
        std::uint8_t *spr = g_spr + (c.sadr & (kScratchpadSize - 1));
        if (ch == 8) {
            std::memcpy(target(c.madr), spr, 16);
            watch_span(c.madr, 16, "dma:spr_to_ram");
        } else {
            std::memcpy(spr, source(c.madr), 16);
        }
        c.sadr = (c.sadr + 16) & (kScratchpadSize - 1);
        c.madr += 16;
        if ((i + 1) % transfer == 0) c.madr += skip * 16;
    }
    c.qwc = 0;
    finish(ch);
}

void run_normal(int ch) {
    Channel &c = g_ch[ch];
    if ((ch == 8 || ch == 9) && ((c.chcr >> 2) & 3u) == 2u && ((g_sqwc >> 16) & 0xFFu)) {
        run_interleave(ch);
        return;
    }
    if (ch == 8) {
        spr_to_ram(c, c.qwc);
        c.madr = spr_advance(c.madr, c.qwc);
        c.qwc = 0;
        finish(8);
        return;
    } else if ((c.chcr & 1u) || ch == 2 || ch == 0 || ch == 9) {
        deliver(ch, c.madr, c.qwc);
    } else if (ch == 1) {
        for (std::uint32_t i = 0, n = 1; i < c.qwc; i += n, n = 1) {
            while (i + n < c.qwc && target(c.madr + (i + n) * 16) == target(c.madr + i * 16) + n * 16) ++n;
            gs::read_image(target(c.madr + i * 16), n);
            watch_span(c.madr + i * 16, n * 16, "dma:gs_read_image");
        }
    } else {
        std::fprintf(stderr, "[dma] channel %d reads from a device (not emulated)\n", ch);
    }
    c.madr += c.qwc * 16;
    c.qwc = 0;
    if (vif_stalled(ch) && !vif_fifo_holds_rest(ch)) {
        pause(ch, true);
        return;
    }
    finish(ch);
}

bool chain_ends_after_current(const Channel &c) {
    const std::uint32_t id = (c.chcr >> 28) & 7u;
    return id == 0 || id == 7 || ((c.chcr & 0x80u) && (c.chcr & 0x80000000u));
}

void run_chain(int ch) {
    Channel &c = g_ch[ch];
    const bool mfifo = ch == 1 && mfifo_vif1();
    if (c.qwc) {
        const bool end = chain_ends_after_current(c);
        if (mfifo && tag_data_in_ring(c.chcr)) {
            deliver_ring(ch, c.madr, c.qwc);
            c.madr = ring(c.madr + c.qwc * 16);
        } else {
            deliver(ch, c.madr, c.qwc);
            c.madr += c.qwc * 16;
        }
        c.qwc = 0;
        if (vif_stalled(ch) && !(end && vif_fifo_holds_rest(ch))) {
            pause(ch, end);
            return;
        }
        if (end) {
            finish(ch);
            return;
        }
    }
    const bool tte = c.chcr & 0x40u, tie = c.chcr & 0x80u;
    for (int guard = 0; guard < 1'000'000; ++guard) {
        if (mfifo && ring(c.tadr) == ring(g_ch[8].madr)) {
            g_mfifo_waiting = true;
            return;
        }
        const std::uint8_t *tagp = source(c.tadr);
        std::uint64_t tag;
        std::memcpy(&tag, tagp, 8);
        c.chcr = (c.chcr & 0xFFFFu) | (static_cast<std::uint32_t>(tag >> 16) << 16);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu;
        const std::uint32_t id = static_cast<std::uint32_t>(tag >> 28) & 7u;
        const bool irq = (tag >> 31) & 1u;
        const std::uint32_t addr = static_cast<std::uint32_t>(tag >> 32) & 0x7FFFFFF0u;
        const std::uint32_t addr_full = addr | (static_cast<std::uint32_t>(tag >> 63) << 31);
        if (tte && (ch == 0 || ch == 1)) {
            std::uint8_t q[16];
            std::memcpy(q, tagp, 16);
            std::memset(q, 0, 8);
            vif::transfer(ch, q, 1);
        }
        if (tte && ch == 9) {
            std::memcpy(g_spr + (c.sadr & (kScratchpadSize - 1)), tagp, 16);
            c.sadr = (c.sadr + 16) & (kScratchpadSize - 1);
        }
        bool end = false;
        const std::uint32_t tag_at = c.tadr;
        std::uint32_t data = c.tadr + 16;
        switch (id) {
        case 0: data = addr_full; c.tadr += 16; end = true; break;
        case 1: c.tadr = data + qwc * 16; break;
        case 2: c.tadr = addr_full; break;
        case 3: case 4: data = addr_full; c.tadr += 16; break;
        case 5: {
            const std::uint32_t asp = (c.chcr >> 4) & 3u;
            if (asp < 2) c.asr[asp] = data + qwc * 16;
            c.chcr = (c.chcr & ~0x30u) | (std::min(asp + 1, 2u) << 4);
            c.tadr = addr_full;
            break;
        }
        case 6: {
            const std::uint32_t asp = (c.chcr >> 4) & 3u;
            if (asp > 0) {
                c.tadr = c.asr[asp - 1];
                c.chcr = (c.chcr & ~0x30u) | ((asp - 1) << 4);
            } else {
                end = true;
            }
            break;
        }
        default: end = true; break;
        }
        if (mfifo) {
            if (id == 1 || id == 7) {
                data = ring(data);
                if (id == 1) c.tadr = data + qwc * 16;
            }
            c.tadr = ring(c.tadr);
        }
        c.madr = data;
        if (ch == 2 && g_starts[2] <= 2) std::fprintf(stderr, "[dma] gif tag id %u qwc %u addr 0x%08X data 0x%08X\n", id, qwc, addr_full, data);
        static const bool trace_tags = std::getenv("PS2_TRACE_DMA1") != nullptr;
        if (trace_tags && ch == 1) std::fprintf(stderr, "[dma] ch1 tag at 0x%08X id %u qwc %u irq %d addr 0x%08X next 0x%08X\n", tag_at, id, qwc, irq ? 1 : 0, addr_full, c.tadr);
        if (mfifo && (id == 1 || id == 7)) {
            deliver_ring(ch, data, qwc);
            c.madr = ring(data + qwc * 16);
        } else {
            deliver(ch, data, qwc);
            c.madr = data + qwc * 16;
        }
        if (vif_stalled(ch) && !((end || (tie && irq)) && vif_fifo_holds_rest(ch))) {
            pause(ch, end || (tie && irq));
            return;
        }
        if (end || (tie && irq)) break;
    }
    c.qwc = 0;
    finish(ch);
}

#ifdef PS2_GPU_VU
using vif::ListEntry;
#ifdef PS2_CHECK_REFS
std::uint64_t print_of(const std::uint8_t *p, std::size_t n) {
    std::uint64_t h = n;
    for (std::size_t i = 0; i + 8 <= n; i += 8) {
        std::uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    return h;
}
struct Seen { std::uint64_t print = 0; std::uint32_t uses = 0, changes = 0, qwc = 0; };
std::map<std::uint32_t, Seen> g_seen;
std::atomic<std::uint32_t> g_late{0};
#endif
constexpr std::uint32_t kLists = 3, kEntries = 12288, kOwn = 1u << 20, kHeavy = 20000;
struct List {
    std::unique_ptr<ListEntry[]> entries;
    std::unique_ptr<std::uint8_t[]> own;
};
struct Piece {
    std::uint32_t list, first, count, last;
};
List g_lists[kLists];
std::uint32_t g_chains_handed = 0;
std::atomic<std::uint32_t> g_chains_walked{0};
bool g_picture_wanted = true;
std::uint32_t g_referred = 0, g_referred_before = 0;
bool g_left_empty = false;
bool g_empty_frame = false;
bool g_sent_some = false;
bool g_old_lists = false;
unsigned g_frames_without = 0;

struct {
    bool active = false, send = false, tte = false, tie = false, end = false;
    std::uint32_t list = 0, first = 0, count = 0, own = 0, tadr = 0, asr[2] = {}, asp = 0, start = 0;
} g_open;

constexpr std::uint32_t kFrameBuffer = 0xA0000;
bool made_for_this_frame(const std::uint8_t *data) {
    return static_cast<std::uint32_t>(data - g_ram) - g_open.start < kFrameBuffer;
}

void send_piece(bool last) {
    auto &o = g_open;
    if (o.send && (o.count || last)) {
        const Piece p{o.list, o.first, o.count, last};
        gs::queue::vu().post(gs::queue::kVif1Chain, 0, 0, &p, sizeof p);
    }
    o.first += o.count;
    o.count = 0;
}

void add_entry(std::uint32_t a, std::uint32_t b, const std::uint8_t *data, std::uint32_t qwc, bool copy) {
    auto &o = g_open;
    if (!o.send) return;
    if (!copy && qwc) copy = made_for_this_frame(data);
    List &list = g_lists[o.list];
    if (o.first + o.count >= kEntries || (copy && o.own + qwc * 16 > kOwn)) {
        send_piece(false);
        flush_vu_thread();
        o.first = o.own = 0;
        if (copy && qwc * 16 > kOwn) copy = false;
    }
    if (copy && qwc) {
        std::memcpy(list.own.get() + o.own, data, static_cast<std::size_t>(qwc) * 16);
        data = list.own.get() + o.own;
        o.own += qwc * 16;
    } else if (qwc && data >= g_ram && data < g_ram + kRamSize) {
        const std::uint32_t at = static_cast<std::uint32_t>(data - g_ram), last = std::min(at + qwc * 16, kRamSize) - 1;
        const bool image = (b >> 24 & 0x7Eu) == 0x50u;
        for (std::uint32_t p = at >> kPage; p <= last >> kPage; ++p) g_page_list[p] = g_chains_handed + 1;
        if (image) note_image(at, last + 1 - at);
    }
    list.entries[o.first + o.count++] = ListEntry{{a, b}, data, qwc};
#ifdef PS2_CHECK_REFS
    if (!copy && qwc) {
        ListEntry &e = list.entries[o.first + o.count - 1];
        e.print = print_of(data, qwc * 16ull);
        Seen &s = g_seen[static_cast<std::uint32_t>(data - g_ram)];
        if (s.uses && (s.print != e.print || s.qwc != qwc)) ++s.changes;
        s.print = e.print;
        s.qwc = qwc;
        ++s.uses;
    }
#endif
}

void read_list(Channel &c) {
    PS2_SPAN(g_main, kList);
    auto &o = g_open;
    while (!o.end) {
        const std::uint8_t *at = source(o.tadr);
        std::uint64_t tag;
        std::memcpy(&tag, at, 8);
        c.chcr = (c.chcr & 0xFFFFu) | (static_cast<std::uint32_t>(tag) & 0xFFFF0000u);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu, id = static_cast<std::uint32_t>(tag >> 28) & 7u;
        const std::uint32_t address = static_cast<std::uint32_t>(tag >> 32) & 0xFFFFFFF0u;
        std::uint32_t commands[2] = {0, 0};
        if (o.tte) std::memcpy(commands, at + 8, 8);
        std::uint32_t data = o.tadr + 16;
        bool inside = true;
        switch (id) {
        case 0: data = address; inside = false; o.end = true; break;
        case 1: o.tadr = data + qwc * 16; break;
        case 2: o.tadr = address; break;
        case 3: case 4: data = address; inside = false; o.tadr += 16; break;
        case 5:
            if (o.asp < 2) o.asr[o.asp] = data + qwc * 16;
            o.asp = std::min(o.asp + 1, 2u);
            o.tadr = address;
            break;
        case 6:
            if (o.asp > 0) o.tadr = o.asr[--o.asp];
            else o.end = true;
            break;
        default: o.end = true; break;
        }
        if (o.tie && ((tag >> 31) & 1u)) o.end = true;
        const std::uint8_t *const from = source(data);
        const bool copy = inside || (data & 0x80000000u);
        if (!inside) g_referred += qwc;
        std::uint32_t stop = 0;
        if (!vif::words_needed(commands[0])) {
            const std::uint32_t op = (commands[1] >> 24) & 0x7Fu;
            for (const std::uint32_t k : commands)
                if (((k >> 24) & 0x7Fu) == 0x06u) gif::set_path3_masked((k >> 15) & 1u);
            if (op == 0x50u || op == 0x51u) gif::scan_signals(2, from, std::min(qwc, (commands[1] & 0xFFFFu) ? commands[1] & 0xFFFFu : 0x10000u));
            if ((commands[1] & 0x80000000u) && !vif::words_needed(commands[1])) stop = commands[1];
        }
        if (stop) {
            add_entry(commands[0], stop & 0x7FFFFFFFu, nullptr, 0, false);
            send_piece(false);
            if (qwc) add_entry(0, 0, from, qwc, copy);
            c.tadr = o.tadr;
            vif::stop_for_interrupt(stop);
            if (!vif::stalled(1)) continue;
            pause(1, false);
            return;
        }
        add_entry(commands[0], commands[1], from, qwc, copy);
    }
    send_piece(true);
    if (o.send) ++g_chains_handed;
    o.active = false;
    c.tadr = o.tadr;
    c.qwc = 0;
    finish(1);
}

bool hand_over(Channel &c) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool never = std::getenv("PS2_NO_LISTS");
    if (never) return false;
#endif
    if (!gs::queue::vu_active() || !(c.chcr & 1u) || mfifo_vif1() || c.qwc || !vif::between_transfers()) return false;
    auto &o = g_open;
    o = {};
    o.active = true;
    o.send = !g_left_empty && (g_picture_wanted || g_referred_before < kHeavy);
    if (g_left_empty) g_empty_frame = true;
    g_left_empty = false;
    g_sent_some |= o.send;
    o.tte = c.chcr & 0x40u;
    o.tie = c.chcr & 0x80u;
    o.tadr = o.start = c.tadr;
    o.asr[0] = c.asr[0];
    o.asr[1] = c.asr[1];
    o.asp = (c.chcr >> 4) & 3u;
    if (o.send) {
        for (std::uint32_t done = g_chains_walked.load(); g_chains_handed - done >= kLists - 1; done = g_chains_walked.load()) gs::queue::wait_for(Why::list, g_chains_walked, done);
        o.list = g_chains_handed % kLists;
        List &list = g_lists[o.list];
        if (!list.entries) {
            list.entries = std::make_unique_for_overwrite<ListEntry[]>(kEntries);
            list.own = std::make_unique_for_overwrite<std::uint8_t[]>(kOwn);
        }
    }
    vif::handed_over();
    g_old_lists = true;
    ++g_ways[1];
    read_list(c);
    return true;
}

constexpr std::uint32_t kGame = 0x2050;
enum GamesByte : std::uint32_t { kTextures = 0x16, kRoom = 0x17, kFinished = 0x18, kBusy1 = 0x29, kBusy2 = 0x35, kWaiters1 = 0x2C, kWaiters2 = 0x38 };
enum News : std::uint32_t { kNone, kAllSent, kGoOn };
struct Sending {
    std::uint32_t tadr[2] = {}, asr[2] = {}, asp = 0, start = 0, number = 0, referred = 0, tag[2] = {};
    std::int32_t textures = 0, room = 0, finished = 0;
    const std::uint8_t *rest = nullptr;
    std::uint32_t rest_qwc = 0, known = 0, frame = 0;
    const std::uint8_t *lists = nullptr;
    bool over[2] = {}, waits[2] = {}, send = false, empty = false, tte = false, tie[2] = {}, lost = false, back = false;
};
struct Trail {
    static constexpr std::uint32_t kMost = 8;
    std::uint32_t at[kMost] = {}, tag[kMost] = {}, to[kMost] = {}, count = 0;
    void add(std::uint32_t where, std::uint32_t what, std::uint32_t address) {
        const std::uint32_t k = count++ % kMost;
        at[k] = where, tag[k] = what, to[k] = address;
    }
};
Trail g_trail[2];
Sending g_sent_picture;
std::atomic<std::uint32_t> g_news{kNone};
bool g_under_way = false;

inline const std::uint8_t *place(const Sending &s, std::uint32_t address) { return address < kRamSize ? (address - s.start < kFrameBuffer ? s.lists : g_ram) + (address & ~15u) : source(address); }
inline bool alone(std::uint32_t command) { return (command >> 24 & 0x7Fu) < 0x20u || !vif::words_needed(command); }

void broken(Sending &s, int list, const char *what, std::uint32_t value) {
    static unsigned said = 0;
    if (said++ < 4) {
        std::fprintf(stderr, "[lists] frame %llu: %s (%08X) in the list %d of the buffer at %08X, read %s; VIF1 at %08X, GIF at %08X, counters %d %d %d\n", static_cast<unsigned long long>(frame_count()), what, value, list, s.start, s.lists == g_ram ? "in the game's memory" : "in the other memory", s.tadr[0], s.tadr[1],
                     s.textures, s.room, s.finished);
        for (int l = 0; l < 2; ++l) {
            const Trail &t = g_trail[l];
            for (std::uint32_t k = t.count > Trail::kMost ? t.count - Trail::kMost : 0; k != t.count; ++k) {
                const std::uint32_t at = t.at[k % Trail::kMost];
                std::fprintf(stderr, "  list %d, tag %u at %08X: %08X %08X", l, k, at, t.tag[k % Trail::kMost], t.to[k % Trail::kMost]);
                if (at < kRamSize - 128)
                    for (const std::uint8_t *memory : {static_cast<const std::uint8_t *>(g_ram), s.lists}) {
                        std::uint32_t w[28];
                        std::memcpy(w, memory + (at & ~15u), sizeof w);
                        std::fprintf(stderr, "\n   ");
                        for (const std::uint32_t v : w) std::fprintf(stderr, " %X", v);
                        if (memory == s.lists) break;
                    }
                std::fprintf(stderr, "\n");
            }
        }
        std::fprintf(stderr, "  %s\n", beside::lists_state().c_str());
    }
    s.over[0] = s.over[1] = s.lost = true;
    s.rest_qwc = 0;
}

void draws(Sending &s) {
    constexpr std::uint32_t kMost = 128;
    ListEntry e[kMost];
    std::uint32_t n = 0;
    const auto out = [&] {
        if (n && !s.lost) vif::walk(e, n), s.lost = vif::g_lost;
        n = 0;
    };
    const auto add = [&](std::uint32_t a, std::uint32_t b, const std::uint8_t *data, std::uint32_t qwc, bool inside) {
        if (!s.send) return;
        if (qwc && !inside && data >= g_ram && data < g_ram + kRamSize && static_cast<std::uint32_t>(data - g_ram) - s.start >= kFrameBuffer) {
            const std::uint32_t at = static_cast<std::uint32_t>(data - g_ram), last = std::min(at + qwc * 16, kRamSize) - 1;
            for (std::uint32_t p = at >> kPage; p <= last >> kPage; ++p) __atomic_store_n(&g_page_list[p], s.number, __ATOMIC_RELAXED);
            if ((b >> 24 & 0x7Eu) == 0x50u) note_image(at, last + 1 - at);
        }
        if (n == kMost) out();
        e[n++] = ListEntry{{a, b}, data, qwc};
    };
    if (s.rest_qwc) add(0, 0, s.rest, std::exchange(s.rest_qwc, 0u), true);
    while (!s.over[0] && !s.waits[0]) {
        if (s.send && s.tte) {
            const std::uint32_t number = s.number, start = s.start;
            std::uint32_t at = s.tadr[0], referred = 0, last = s.tag[0];
            const std::uint8_t *const lists = s.lists, *const mine = at - start < kFrameBuffer ? lists : g_ram;
            const std::uint32_t until = mine == g_ram ? kRamSize - 16 : std::min(start + kFrameBuffer, kRamSize - 16);
            while (at < until) {
                const auto *const w = reinterpret_cast<const std::uint32_t *>(mine + (at & ~15u));
                __builtin_prefetch(w + 40);
                const std::uint32_t id = w[0] >> 28, qwc = w[0] & 0xFFFFu, c0 = w[2], c1 = w[3], op = c0 >> 24;
                if (id == 3) {
                    if (w[1] >= kRamSize) break;
                } else if (id != 1) break;
                if (op != 0x20 && (op > 0x20 || (c1 >> 24 & 0x80u) || (c1 >> 24 & 0x7Eu) == 0x50u)) break;
                if (n == kMost) out();
                last = w[0];
                const std::uint8_t *data = reinterpret_cast<const std::uint8_t *>(w + 4);
                if (id == 1) at += 16 + qwc * 16;
                else {
                    const std::uint32_t from = w[1] & ~15u;
                    at += 16;
                    referred += qwc;
                    if (from - start < kFrameBuffer) data = lists + from;
                    else if (data = g_ram + from; qwc)
                        for (std::uint32_t p = from >> kPage, end = std::min(from + qwc * 16, kRamSize) - 1 >> kPage; p <= end; ++p) __atomic_store_n(&g_page_list[p], number, __ATOMIC_RELAXED);
                }
                e[n++] = ListEntry{{c0, c1}, data, qwc};
            }
            s.tadr[0] = at, s.referred += referred, s.tag[0] = last;
        }
        std::uint32_t tag[4];
        std::memcpy(tag, place(s, s.tadr[0]), 16);
        s.tag[0] = tag[0];
        g_trail[0].add(s.tadr[0], tag[0], tag[1]);
        const std::uint32_t qwc = tag[0] & 0xFFFFu, address = tag[1] & 0xFFFFFFF0u;
        const std::uint32_t commands[2] = {s.tte ? tag[2] : 0, s.tte ? tag[3] : 0};
        std::uint32_t data = s.tadr[0] + 16;
        bool inside = true;
        switch (tag[0] >> 28 & 7u) {
        case 0: data = address; inside = false; s.over[0] = true; break;
        case 1: s.tadr[0] = data + qwc * 16; break;
        case 2: s.tadr[0] = address; break;
        case 3: case 4: data = address; inside = false; s.tadr[0] += 16; break;
        case 5:
            if (s.asp < 2) s.asr[s.asp] = data + qwc * 16;
            s.asp = std::min(s.asp + 1, 2u);
            s.tadr[0] = address;
            break;
        case 6:
            if (s.asp > 0) s.tadr[0] = s.asr[--s.asp];
            else s.over[0] = true;
            break;
        default: s.over[0] = true; break;
        }
        const std::uint8_t *const from = place(s, data);
        if (!inside) s.referred += qwc;
        std::uint32_t stop = 0;
        if (alone(commands[0])) {
            const std::uint32_t op = commands[1] >> 24 & 0x7Fu;
            if (op == 0x50u || op == 0x51u) gif::scan_signals(2, from, std::min(qwc, (commands[1] & 0xFFFFu) ? commands[1] & 0xFFFFu : 0x10000u));
            if ((commands[1] & 0x80000000u) && alone(commands[1])) stop = commands[1];
        }
        if (stop) {
            add(commands[0], stop & 0x7FFFFFFFu, nullptr, 0, true);
            out();
            s.rest = from, s.rest_qwc = qwc;
            if (stop & 0x40000u) s.waits[0] = --s.finished < 0;
            else {
                if (stop & 0x10000u) s.waits[0] = --s.textures < 0;
                if ((stop & 0x20000u) && ++s.room == 0) s.waits[1] = false;
            }
            if (s.waits[0]) return;
            if (s.rest_qwc) add(0, 0, s.rest, std::exchange(s.rest_qwc, 0u), true);
        } else add(commands[0], commands[1], from, qwc, inside);
        if (!s.tie[0] || !(tag[0] & 0x80000000u) || s.over[0]) continue;
        out();
        gif::vif1_idle();
        vif::settle();
        gpu_vu::flush();
        for (std::uint32_t more = 1; more == 1;) {
            std::uint32_t wanted[4];
            std::memcpy(wanted, place(s, s.tadr[0]), 16);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
            if (static const bool trace = std::getenv("PS2_TRACE_READBACK"); trace) std::fprintf(stderr, "[wanted] %llu at %08X (picture's lists at %08X, %s): %08X %08X %08X %08X, send %d\n", static_cast<unsigned long long>(frame_count()), s.tadr[0], s.start, s.lists == g_ram ? "brought" : "in place", wanted[0], wanted[1], wanted[2], wanted[3], s.send);
#endif
            if (!(wanted[0] & 0xFFFFu) || (wanted[0] & 0xFFFFu) != wanted[0] || (wanted[2] > 1 && !has_code(wanted[2] & 0x1FFFFFFFu))) return broken(s, 0, "pixels are to be read, but that is no order", wanted[2]);
            if (wanted[2] > 1 || !gs::reads_small(wanted[0] & 0xFFFFu)) {
                s.back = true;
                return;
            }
            if (s.send) {
                std::uint8_t *const to = target(wanted[1]);
                gs::read_image(to, wanted[0] & 0xFFFFu);
                wrote(to, (wanted[0] & 0xFFFFu) * 16);
            }
            s.tadr[0] += 16;
            more = wanted[2];
        }
        s.waits[1] = false;
    }
    out();
    if (s.over[0]) gif::vif1_idle();
}

void sends_textures(Sending &s) {
    while (!s.over[1] && !s.waits[1]) {
        std::uint64_t tag;
        std::memcpy(&tag, place(s, s.tadr[1]), 8);
        s.tag[1] = static_cast<std::uint32_t>(tag);
        const std::uint32_t qwc = s.tag[1] & 0xFFFFu, address = static_cast<std::uint32_t>(tag >> 32) & 0xFFFFFFF0u;
        g_trail[1].add(s.tadr[1], s.tag[1], address);
        std::uint32_t data = s.tadr[1] + 16;
        switch (s.tag[1] >> 28 & 7u) {
        case 0: data = address; s.over[1] = true; break;
        case 1: s.tadr[1] = data + qwc * 16; break;
        case 2: s.tadr[1] = address; break;
        case 3: case 4: data = address; s.tadr[1] += 16; break;
        default: s.over[1] = true; break;
        }
        if (qwc) {
            const std::uint8_t *const from = place(s, data);
            if (const std::uint32_t id = s.tag[1] >> 28 & 7u; (id == 0 || id >= 3) && !gif::list_expects(qwc)) return broken(s, 1, "an image that nobody expects", data);
            if (from >= g_ram && from < g_ram + kRamSize) note_image(static_cast<std::uint32_t>(from - g_ram), qwc * 16);
            gif::list_data(from, qwc);
        }
        if (!s.tie[1] || !(s.tag[1] & 0x80000000u) || s.over[1]) continue;
        if (s.tag[1] & 0x40000u) {
            s.waits[1] = true;
            if (++s.finished == 0) s.waits[0] = false;
        } else {
            if (s.tag[1] & 0x10000u) s.waits[1] = --s.room < 0;
            if ((s.tag[1] & 0x20000u) && ++s.textures == 0) s.waits[0] = false;
        }
    }
}
#endif

void start(int ch) {
    Channel &c = g_ch[ch];
    c.paused = false;
    c.tag_end = c.qwc && chain_ends_after_current(c);
    ++g_starts[ch];
    static const bool trace = std::getenv("PS2_TRACE_DMA") != nullptr;
    if (trace) std::fprintf(stderr, "[dma] %llu ch%d chcr 0x%08X madr 0x%08X qwc %u tadr 0x%08X thread %d%s\n", static_cast<unsigned long long>(frame_count()), ch, c.chcr, c.madr, c.qwc, c.tadr,
                            kernel::current_thread(), kernel::in_handler() ? " (handler)" : "");
    if (ch == 5 || ch == 6 || ch == 7) {
        finish(ch);
        return;
    }
    if (ch == 3 || ch == 4) {
        if (ch == 3 && !c.qwc) finish(ch);
        else ipu::dma_started(ch);
        return;
    }
    const std::uint32_t mode = (c.chcr >> 2) & 3u;
#ifdef PS2_GPU_VU
    if (mode == 1 && ch == 1 && hand_over(c)) return;
#endif
    if (mode == 1 && ch == 8) run_from_spr_chain();
    else if (mode == 1) run_chain(ch);
    else run_normal(ch);
}

}

#ifdef PS2_GPU_VU
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
void note_referred(const Sending &s);
#endif
bool send_picture(std::uint32_t geometry, std::uint32_t textures) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool never = std::getenv("PS2_NO_SENDER") || std::getenv("PS2_NO_LISTS");
#else
    constexpr bool never = false;
#endif
    Channel &v = g_ch[1], &t = g_ch[2];
    const auto place = [](std::uint32_t a) { return (a & 0x0FFFFFFFu) | ((a & 0x70000000u) == 0x70000000u ? 0x80000000u : 0u); };
    const std::uint8_t *lists = beside::lists_for(place(geometry));
    const bool lost = !lists;
    if (lost) beside::bring_lists(place(geometry)), lists = g_ram;
    if (never || !gs::queue::vu_active() || !geometry || !textures || ipu::film::playing() || mfifo_vif1() || !vif::between_transfers() || ((v.chcr | t.chcr) & 0x100u) || v.paused || t.paused || g_open.active) {
        if (lists != g_ram) beside::bring_lists(place(geometry));
        return false;
    }
    Sending s;
    s.lists = lists;
    s.known = beside::number_sent(), s.frame = beside::frame_sent();
    s.tadr[0] = place(geometry);
    s.tadr[1] = place(textures);
    s.start = beside::buffer_of(s.tadr[0]);
    s.over[0] = s.over[1] = lost;
    s.send = !g_left_empty && (g_picture_wanted || g_referred_before < kHeavy);
    s.empty = g_left_empty || lost;
    if (g_left_empty || lost) g_empty_frame = true;
    g_left_empty = false;
    g_sent_some |= s.send && !s.empty;
    for (int ch = 1; ch <= 2; ++ch) {
        Channel &c = g_ch[ch];
        c.qwc = 0;
        c.tadr = s.tadr[ch - 1];
        c.chcr = (c.chcr & 0xFEC0u) | 0x105u;
        s.tie[ch - 1] = c.chcr & 0x80u;
        ++g_starts[ch];
    }
    s.tte = v.chcr & 0x40u;
    g_spr[kGame + kBusy1] = g_spr[kGame + kBusy2] = 1;
    s.textures = static_cast<std::int8_t>(g_spr[kGame + kTextures]);
    s.room = static_cast<std::int8_t>(g_spr[kGame + kRoom]);
    s.finished = static_cast<std::int8_t>(g_spr[kGame + kFinished]);
    s.number = ++g_chains_handed;
    vif::handed_over();
    g_under_way = true;
    ++g_ways[0];
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    note_referred(s);
    if (static const char *const spoil = std::getenv("PS2_SPOIL"); spoil) {
        static const int every = std::atoi(spoil);
        static int count = 0;
        if (++count % every == 0 && s.start < kRamSize)
            for (const char *p = std::strchr(spoil, ' '); p; p = std::strchr(p + 1, ',')) std::memset(const_cast<std::uint8_t *>(s.lists) + s.start + std::strtoul(p + 1, nullptr, 16), 0, 16);
    }
#endif
    gs::queue::vu().post(gs::queue::kSendPicture, 0, 0, &s, sizeof s);
    return true;
}

void send_on(const std::uint8_t *payload) {
    Sending s;
    std::memcpy(&s, payload, sizeof s);
    const std::uint32_t own = s.start < kRamSize ? std::min(kFrameBuffer, kRamSize - s.start) : 0;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const int slow = std::getenv("PS2_SLOW_LISTS") ? std::atoi(std::getenv("PS2_SLOW_LISTS")) : 0;
    if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
#endif
    models::g_fresh_from = s.start, models::g_fresh_bytes = own;
    gif::lists_own((own ? s.lists : g_ram) + (own ? s.start : 0), own);
    beside::g_sending = s.known;
    gs::queue::render().post(gs::queue::kKnown, s.known, s.frame, nullptr, 0);
    vif::remember();
    g_trail[0].count = g_trail[1].count = 0;
    while (!s.back && (!s.over[0] || !s.over[1])) {
        if (!s.over[0] && !s.waits[0]) draws(s);
        else if (!s.over[1] && !s.waits[1]) sends_textures(s);
        else {
            static bool said = false;
            if (!std::exchange(said, true)) std::fprintf(stderr, "[dma] the two lists of a picture wait for each other: %08X %08X, counters %d %d %d\n", s.tadr[0], s.tadr[1], s.textures, s.room, s.finished);
            s.waits[0] = s.waits[1] = false;
        }
    }
    if (s.lost) vif::recover();
    vif::settle();
    gpu_vu::flush();
    models::g_fresh_bytes = 0;
    gif::lists_own(g_ram, 0);
    beside::g_sending = 0;
    gs::queue::render().post(gs::queue::kKnown, 0, 0, nullptr, 0);
    g_chains_walked.fetch_add(1);
    gs::queue::notify(g_chains_walked);
    g_sent_picture = s;
    g_news.store(s.back ? kGoOn : kAllSent, std::memory_order_release);
    gs::queue::notify(g_news);
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
struct Referred {
    std::uint32_t at, qwc;
    std::uint64_t print;
    int list;
    std::uint32_t tag;
};
std::vector<Referred> g_referred_to;
std::uint64_t print_of_block(std::uint32_t at, std::uint32_t qwc) {
    std::uint64_t h = qwc;
    for (std::uint32_t k = 0; k < qwc * 2; ++k) {
        std::uint64_t v;
        std::memcpy(&v, g_ram + ((at + k * 8) & (kRamSize - 8)), 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    return h;
}
void note_referred(const Sending &s) {
    static const bool wanted = std::getenv("PS2_CHECK_SENT");
    if (!wanted) return;
    g_referred_to.clear();
    for (int list = 0; list < 2; ++list) {
        std::uint32_t tadr = s.tadr[list], asr[2] = {}, asp = 0;
        for (int steps = 0; steps < 200000; ++steps) {
            std::uint32_t tag[4];
            std::memcpy(tag, place(s, tadr), 16);
            const std::uint32_t at = tadr, qwc = tag[0] & 0xFFFFu, address = tag[1] & 0xFFFFFFF0u;
            bool over = false, inside = true;
            switch (tag[0] >> 28 & 7u) {
            case 0: inside = false, over = true; break;
            case 1: tadr += 16 + qwc * 16; break;
            case 2: tadr = address; break;
            case 3: case 4: inside = false, tadr += 16; break;
            case 5: if (asp < 2) asr[asp++] = tadr + 16 + qwc * 16; tadr = address; break;
            case 6: if (asp) tadr = asr[--asp]; else over = true; break;
            default: over = true; break;
            }
            static int lines = std::getenv("PS2_TAGS") ? std::atoi(std::getenv("PS2_TAGS")) : 0;
            if (lines && lines--) std::fprintf(stderr, "[tag] list %d at %08X: %08X %08X %08X %08X\n", list, at, tag[0], tag[1], tag[2], tag[3]);
            if (at - s.start >= kFrameBuffer) g_referred_to.push_back({at & (kRamSize - 1), 1 + (inside ? qwc : 0), 0, list, at});
            if (!inside && qwc && address - s.start >= kFrameBuffer) g_referred_to.push_back({address & (kRamSize - 1), qwc, 0, list, at});
            if (over) break;
            if (!list && (tag[0] & 0x80000000u)) {
                std::uint32_t wanted4[4];
                do std::memcpy(wanted4, place(s, tadr), 16), tadr += 16;
                while (wanted4[2] == 1);
            }
        }
    }
    for (Referred &r : g_referred_to) r.print = print_of_block(r.at, r.qwc);
    if (static const bool first = std::getenv("PS2_FIRST_TEXTURES"); first) {
        std::string line;
        std::uint32_t at = s.tadr[1];
        char t[40];
        for (int k = 0; k < 44; ++k) {
            std::uint32_t tag[4];
            std::memcpy(tag, place(s, at), 16);
            const std::uint32_t id = tag[0] >> 28 & 7u, qwc = tag[0] & 0xFFFFu;
            std::snprintf(t, sizeof t, " %X:%08X>%X", at & 0xFFFFFu, tag[0], tag[1]);
            line += t;
            if (id == 1) at += 16 + qwc * 16;
            else if (id == 2) at = tag[1] & 0x1FFFFF0u;
            else if (id == 3) at += 16;
            else break;
        }
        std::fprintf(stderr, "[first] %llu%s\n", static_cast<unsigned long long>(frame_count()), line.c_str());
    }
    static unsigned told = 0;
    if (++told % 300 == 5) {
        std::uint64_t qwc = 0;
        for (const Referred &r : g_referred_to) qwc += r.qwc;
        std::fprintf(stderr, "[sent] frame %llu: %zu blocks, %llu qwords outside the lists are looked at\n", static_cast<unsigned long long>(frame_count()), g_referred_to.size(), static_cast<unsigned long long>(qwc));
    }
}
void check_referred() {
    static unsigned said = 0;
    for (const Referred &r : g_referred_to)
        if (print_of_block(r.at, r.qwc) != r.print && said++ < 400)
            std::fprintf(stderr, "[sent] frame %llu: %08X +%u qwords changed while list %d was being sent (tag at %08X)\n", static_cast<unsigned long long>(frame_count()), r.at, r.qwc, r.list, r.tag);
    g_referred_to.clear();
}
#endif

void take_news() {
    if (!g_under_way) return;
    const std::uint32_t news = g_news.load(std::memory_order_acquire);
    if (news == kNone) return;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    check_referred();
#endif
    const Sending &s = g_sent_picture;
    beside::lists_read();
    g_news.store(kNone, std::memory_order_relaxed);
    g_under_way = false;
    if (!s.empty) g_referred_before = s.referred;
    g_frames_without = 0;
    g_spr[kGame + kTextures] = static_cast<std::uint8_t>(s.textures);
    g_spr[kGame + kRoom] = static_cast<std::uint8_t>(s.room);
    g_spr[kGame + kFinished] = static_cast<std::uint8_t>(s.finished);
    for (int ch = 1; ch <= 2; ++ch) {
        Channel &c = g_ch[ch];
        c.tadr = s.tadr[ch - 1];
        c.chcr = (c.chcr & 0xFEFFu) | (s.tag[ch - 1] & 0xFFFF0000u);
    }
    if (news == kGoOn && s.lists != g_ram) beside::bring_lists(s.start);
    if (news == kGoOn) {
        gs::lists_shadow_is_the_programs();
        g_ch[1].asr[0] = s.asr[0], g_ch[1].asr[1] = s.asr[1];
        g_ch[1].chcr |= s.asp << 4;
        gs::signal(0x61, 1);
        hw::dmac_raise(1);
        if (s.over[1]) hw::dmac_raise(2);
        return;
    }
    hw::dmac_raise(1);
    hw::dmac_raise(2);
}

bool awaited() {
    if (!g_under_way) return false;
    std::uint32_t waiters[2];
    std::memcpy(&waiters[0], g_spr + kGame + kWaiters1, 4);
    std::memcpy(&waiters[1], g_spr + kGame + kWaiters2, 4);
    return waiters[0] || waiters[1];
}

void all_sent() {
    if (!g_under_way) return;
    flush_vu_thread();
    take_news();
}

void wait_for_news() {
    while (g_news.load(std::memory_order_acquire) == kNone) gs::queue::wait_for(Why::list, g_news, kNone);
    take_news();
}

void walk_vif1_chain(const std::uint8_t *payload) {
    Piece p;
    std::memcpy(&p, payload, sizeof p);
    const ListEntry *e = g_lists[p.list].entries.get() + p.first;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const int slow = std::getenv("PS2_SLOW_LISTS") ? std::atoi(std::getenv("PS2_SLOW_LISTS")) : 0;
    if (slow && p.last) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
#endif
    static bool lost = false;
    if (!p.first) {
        lost = false;
        vif::remember();
    }
#ifdef PS2_CHECK_REFS
    for (std::uint32_t i = 0; i < p.count && !lost; ++i, ++e) {
        if (e->print && print_of(e->data, e->qwc * 16ull) != e->print && g_late.fetch_add(1) < 40)
            std::fprintf(stderr, "[late] changed before it was read: %08X %u\n", static_cast<unsigned>(e->data - g_ram), e->qwc);
        vif::transfer_entry(e->commands, e->data, e->qwc);
        lost = vif::g_lost;
    }
#else
    if (!lost) vif::walk(e, p.count), lost = vif::g_lost;
#endif
    if (!p.last) return;
    if (lost) vif::recover();
    vif::settle();
    gpu_vu::flush();
    g_chains_walked.fetch_add(1);
    gs::queue::notify(g_chains_walked);
}

#ifdef PS2_CHECK_REFS
void refs_report() {
    std::fprintf(stderr, "[refs] %u blocks changed before they were read\n", g_late.load());
    std::uint64_t still = 0, moving = 0, once = 0;
    for (const auto &[a, s] : g_seen) (s.uses == 1 ? once : s.changes ? moving : still) += s.qwc;
    std::fprintf(stderr, "[refs] qwords: never changed %llu, changed %llu, seen once %llu\n", (unsigned long long)still, (unsigned long long)moving, (unsigned long long)once);
    std::uint32_t from = 0, to = 0, n = 0, q = 0;
    const auto put = [&] { if (n) std::fprintf(stderr, "[refs]  %08X..%08X: %u blocks, %u qwords change\n", from, to, n, q); };
    for (const auto &[a, s] : g_seen) {
        if (!s.changes) continue;
        if (n && a > to + 0x4000) put(), n = 0;
        if (!n) from = a, q = 0;
        to = a + s.qwc * 16, ++n, q += s.qwc;
    }
    put();
}
#endif
void about_to_write(std::uint32_t at, std::uint32_t bytes) {
    at &= kRamSize - 1;
    bytes = std::min(bytes, kRamSize - at);
    if (!bytes || !gs::queue::active()) return;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool careless = std::getenv("PS2_CARELESS");
    if (careless) return;
    static const bool writes = std::getenv("PS2_TELL_WRITES");
    if (writes) std::fprintf(stderr, "[write] %llu %08X %u\n", static_cast<unsigned long long>(frame_count()), at, bytes);
#endif
    const std::uint32_t first = at >> kPage, last = (at + bytes - 1) >> kPage, walked = g_chains_walked.load();
    const bool sending = g_under_way && g_news.load(std::memory_order_relaxed) == kNone;
    bool list = false;
    for (std::uint32_t p = first; p <= last; ++p)
        if (const std::uint32_t by = __atomic_load_n(&g_page_list[p], __ATOMIC_RELAXED)) list |= static_cast<std::int32_t>(by - walked) > 0 || (sending && walked - by < 300);
    const bool image = image_needed(at, at + bytes);
    if (image_lines_written(at, bytes)) gs::look_again();
    const bool model = models::taken_from(at, at + bytes);
    if (!list && !image && !model) return;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool tell = std::getenv("PS2_TELL_WAITS");
    if (tell) std::fprintf(stderr, "[secure] frame %llu: %08X +%u%s%s%s\n", static_cast<unsigned long long>(frame_count()), at, bytes, list ? " list" : "", image ? " image" : "", model ? " model" : "");
#endif
    if (list || model) flush_vu_thread();
    if (model) models::forget(at, at + bytes);
    if (image) {
        gs::secure_images(at, bytes);
        image_copied(at, at + bytes);
    }
}
std::uint32_t g_ways[2];
std::uint32_t lists_waiting() { return g_chains_handed - g_chains_walked.load(); }
void picture_wanted(bool yes) { g_picture_wanted = yes; }
bool scene() { return g_referred_before >= kHeavy; }
void leave_empty() { g_left_empty = true; }
bool empty_frame() { return g_empty_frame; }
bool sent_some() { return g_sent_some; }
void frame_over() {
    ipu::film::frame_over();
    if (g_old_lists && !g_empty_frame) g_referred_before = g_referred;
    if (g_old_lists || g_under_way) g_frames_without = 0;
    else if (++g_frames_without > 8) g_referred_before = 0;
    g_old_lists = false;
    g_referred = 0;
    g_empty_frame = g_sent_some = false;
}
#endif

void resume(int ch) {
    Channel &c = g_ch[ch];
    if (!c.paused) return;
    c.paused = false;
#ifdef PS2_GPU_VU
    if (ch == 1 && g_open.active) {
        read_list(c);
        return;
    }
#endif
    if (c.pause_end || ((c.chcr >> 2) & 3u) != 1) {
        c.qwc = 0;
        finish(ch);
        return;
    }
    run_chain(ch);
}

bool ipu_pull(std::uint8_t *qword) {
    Channel &c = g_ch[4];
    if (!(c.chcr & 0x100u)) return false;
    const bool chain = ((c.chcr >> 2) & 3u) == 1;
    while (!c.qwc) {
        if (!chain || c.tag_end) {
            finish(4);
            return false;
        }
        std::uint64_t tag;
        std::memcpy(&tag, source(c.tadr), 8);
        c.chcr = (c.chcr & 0xFFFFu) | (static_cast<std::uint32_t>(tag >> 16) << 16);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu;
        const std::uint32_t id = static_cast<std::uint32_t>(tag >> 28) & 7u;
        const std::uint32_t addr = (static_cast<std::uint32_t>(tag >> 32) & 0x7FFFFFF0u) | (static_cast<std::uint32_t>(tag >> 63) << 31);
        const bool irq = (tag >> 31) & 1u, tie = c.chcr & 0x80u;
        std::uint32_t data = c.tadr + 16;
        switch (id) {
        case 0: data = addr; c.tadr += 16; c.tag_end = true; break;
        case 1: c.tadr = data + qwc * 16; break;
        case 2: c.tadr = addr; break;
        case 3: case 4: data = addr; c.tadr += 16; break;
        default: c.tag_end = true; break;
        }
        if (tie && irq) c.tag_end = true;
        static const bool trace = std::getenv("PS2_TRACE_DMA") != nullptr;
        if (trace) std::fprintf(stderr, "[dma] ch4 tag id %u qwc %u addr 0x%08X data 0x%08X next 0x%08X end %d\n", id, qwc, addr, data, c.tadr, c.tag_end);
        c.madr = data;
        c.qwc = qwc;
        if (!qwc && c.tag_end) {
            finish(4);
            return false;
        }
    }
    std::memcpy(qword, source(c.madr), 16);
    c.madr += 16;
    if (!--c.qwc && (!chain || c.tag_end)) finish(4);
    return true;
}

namespace {

template <typename F>
void walk_to_ipu(F &&f) {
    const Channel &c = g_ch[4];
    if (!(c.chcr & 0x100u)) return;
    if (c.qwc && !f(c.madr, c.qwc)) return;
    bool end = ((c.chcr >> 2) & 3u) != 1 || c.tag_end;
    std::uint32_t tadr = c.tadr;
    for (int k = 0; k < 8 && !end; ++k) {
        std::uint64_t tag;
        std::memcpy(&tag, source(tadr), 8);
        const std::uint32_t qwc = static_cast<std::uint32_t>(tag) & 0xFFFFu, id = static_cast<std::uint32_t>(tag >> 28) & 7u;
        const std::uint32_t addr = (static_cast<std::uint32_t>(tag >> 32) & 0x7FFFFFF0u) | (static_cast<std::uint32_t>(tag >> 63) << 31);
        std::uint32_t data = tadr + 16;
        switch (id) {
        case 0: data = addr; end = true; break;
        case 1: tadr = data + qwc * 16; break;
        case 2: tadr = addr; break;
        case 3: case 4: data = addr; tadr += 16; break;
        default: end = true; break;
        }
        if ((c.chcr & 0x80u) && ((tag >> 31) & 1u)) end = true;
        if (qwc && !f(data, qwc)) return;
    }
}

}

std::uint32_t ipu_ahead(const std::uint8_t *&at) {
    std::uint32_t bytes = 0;
    at = nullptr;
    walk_to_ipu([&](std::uint32_t data, std::uint32_t qwc) {
        const std::uint8_t *const p = source(data);
        if (!at) at = p;
        else if (p != at + bytes) return false;
        bytes += qwc * 16;
        return true;
    });
    return bytes;
}

std::uint32_t ipu_copy(std::uint8_t *to, std::uint32_t most) {
    std::uint32_t bytes = 0;
    walk_to_ipu([&](std::uint32_t data, std::uint32_t qwc) {
        const std::uint32_t n = std::min(most - bytes, qwc * 16);
        std::memcpy(to + bytes, source(data), n);
        bytes += n;
        return bytes < most;
    });
    return bytes;
}

void ipu_skip(std::uint32_t qwords) {
    Channel &c = g_ch[4];
    while (qwords) {
        if (c.qwc > 1 && qwords > 1) {
            const std::uint32_t n = std::min(qwords, c.qwc) - 1;
            c.madr += n * 16;
            c.qwc -= n;
            qwords -= n;
        }
        std::uint8_t q[16];
        if (!ipu_pull(q)) return;
        --qwords;
    }
}

std::uint32_t ipu_room(std::uint8_t *&to) {
    Channel &c = g_ch[3];
    if (!(c.chcr & 0x100u) || !c.qwc) return 0;
    to = target(c.madr);
    return c.qwc;
}

void ipu_wrote(std::uint32_t qwords) {
    Channel &c = g_ch[3];
    wrote(target(c.madr), qwords * 16);
    c.madr += qwords * 16;
    c.qwc -= qwords;
    if (!c.qwc) finish(3);
}

bool ipu_push(const std::uint8_t *qword) {
    Channel &c = g_ch[3];
    if (!(c.chcr & 0x100u) || !c.qwc) return false;
    std::memcpy(target(c.madr), qword, 16);
    watch_span(c.madr, 16, "dma:ipu_push");
    c.madr += 16;
    if (!--c.qwc) finish(3);
    return true;
}

void reset() {
    for (Channel &c : g_ch) c = Channel{};
    g_ctrl = g_pcr = g_sqwc = g_rbsr = g_rbor = g_stadr = g_enable = 0;
    g_mfifo_waiting = false;
}

void stats() {
    std::fprintf(stderr, "[dma] starts:");
    for (int ch = 0; ch < 10; ++ch) std::fprintf(stderr, " ch%d=%llu", ch, static_cast<unsigned long long>(g_starts[ch]));
    std::fprintf(stderr, "\n");
}

bool owns(std::uint32_t a) { return (a >= 0x10008000u && a < 0x1000E000u) || (a >= 0x1000E000u && a < 0x1000E070u); }

std::uint32_t read(std::uint32_t a) {
    switch (a) {
    case 0x1000E000u: return g_ctrl;
    case 0x1000E020u: return g_pcr;
    case 0x1000E030u: return g_sqwc;
    case 0x1000E040u: return g_rbsr;
    case 0x1000E050u: return g_rbor;
    case 0x1000E060u: return g_stadr;
    default: break;
    }
    for (int ch = 0; ch < 10; ++ch) {
        if (a < kBase[ch] || a >= kBase[ch] + 0x100u) continue;
        const Channel &c = g_ch[ch];
        static const bool trace = std::getenv("PS2_TRACE_DMA") != nullptr;
        if (trace && ch == 4)
            std::fprintf(stderr, "[dma] ch4 read 0x%02X chcr 0x%08X madr 0x%08X qwc %u tadr 0x%08X\n", a - kBase[ch], c.chcr, c.madr, c.qwc, c.tadr);
        switch (a - kBase[ch]) {
        case 0x00: return c.chcr;
        case 0x10: return c.madr;
        case 0x20: return c.qwc;
        case 0x30: return c.tadr;
        case 0x40: return c.asr[0];
        case 0x50: return c.asr[1];
        case 0x80: return c.sadr;
        default: return 0;
        }
    }
    return 0;
}

void write(std::uint32_t a, std::uint32_t v) {
    switch (a) {
    case 0x1000E000u: g_ctrl = v; return;
    case 0x1000E020u: g_pcr = v; return;
    case 0x1000E030u: g_sqwc = v; return;
    case 0x1000E040u: g_rbsr = v; return;
    case 0x1000E050u: g_rbor = v; return;
    case 0x1000E060u: g_stadr = v; return;
    default: break;
    }
    for (int ch = 0; ch < 10; ++ch) {
        if (a < kBase[ch] || a >= kBase[ch] + 0x100u) continue;
        Channel &c = g_ch[ch];
        switch (a - kBase[ch]) {
        case 0x00: {
            const bool was = c.chcr & 0x100u;
            c.chcr = v;
            if (!(v & 0x100u)) {
                c.paused = false;
                if (ch == 1) g_mfifo_waiting = false;
            }
            if (!was && (v & 0x100u)) start(ch);
            break;
        }
        case 0x10: c.madr = v; break;
        case 0x20: c.qwc = v & 0xFFFFu; break;
        case 0x30: c.tadr = v; break;
        case 0x40: c.asr[0] = v; break;
        case 0x50: c.asr[1] = v; break;
        case 0x80: c.sadr = v & (kScratchpadSize - 16); break;
        default: break;
        }
        return;
    }
}

}

namespace ps2::dmac {

void state(ps2::state::Stream &s) {
    s.tag("dmac");
    s.pod(g_ch);
    s.pod(g_ctrl);
    s.pod(g_pcr);
    s.pod(g_sqwc);
    s.pod(g_rbsr);
    s.pod(g_rbor);
    s.pod(g_stadr);
    s.pod(g_enable);
    if (s.loading()) {
        const Channel &v = g_ch[1];
        g_mfifo_waiting = mfifo_vif1() && (v.chcr & 0x100u) && !v.paused && !v.qwc && ring(v.tadr) == ring(g_ch[8].madr);
    }
}

}
