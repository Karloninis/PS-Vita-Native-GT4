#include "fast_code.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace ps2::iop::fast {

bool g_on = false;
std::int32_t g_left = 0;
#ifdef PS2_IOP_CHECK
std::uint32_t g_outside = 0;
#define PS2_WENT_OUTSIDE ++g_outside
#else
#define PS2_WENT_OUTSIDE (void)0
#endif

namespace {

Table g_table{};
constexpr std::uint32_t kSlots = 8192;
Slot g_slots[kSlots];
std::vector<bool> g_good;
bool g_checked = false;

std::uint32_t place_of(std::uint32_t pc) { return (pc >> 2) * 0x9E3779B1u >> 19; }

void check() {
    g_checked = true;
    unsigned good = 0;
    for (unsigned f = 0; f < g_table.function_count; ++f) {
        bool same = true;
        for (unsigned k = g_table.first[f]; same && k < g_table.first[f + 1]; ++k) {
            const Range &r = g_table.ranges[k];
            std::uint32_t h = 0x9E3779B9u;
            for (std::uint32_t n = 0; n < r.words; ++n) h = (h ^ ram32(r.start + n * 4)) * 0x85EBCA77u, h ^= h >> 15;
            same = h == r.digest;
        }
        g_good[f] = same;
        good += same;
    }
    static unsigned before = ~0u;
    if (good != before) std::fprintf(stderr, "[iop] %u of %u translated functions fit\n", good, g_table.function_count);
    before = good;
}

}

void install(const Table &table) {
    g_table = table;
    for (Slot &s : g_slots) s = Slot{};
    for (unsigned k = 0; k < table.entry_count; ++k) {
        const Entry &e = table.entries[k];
        std::uint32_t at = place_of(e.pc);
        while (g_slots[at].pc != ~0u) at = (at + 1) % kSlots;
        g_slots[at] = {e.pc, e.function, e.label};
    }
    g_good.assign(table.function_count, false);
    g_checked = false;
    g_on = !std::getenv("PS2_IOP_SLOW");
}

void code_changed() { g_checked = false; }

const Slot *find(std::uint32_t pc) {
    if (!g_checked) check();
    for (std::uint32_t at = place_of(pc);; at = (at + 1) % kSlots) {
        const Slot &s = g_slots[at];
        if (s.pc == pc) return g_good[s.function] ? &s : nullptr;
        if (s.pc == ~0u) return nullptr;
    }
}

bool run(const Slot &slot) { return g_table.functions[slot.function](slot.label); }

bool outside_load(unsigned kind, unsigned reg, u32 a, u32 next) {
    Cpu &c = g_cpu;
    PS2_WENT_OUTSIDE;
    go(next);
    u32 v;
    switch (kind) {
    case 0x20: v = static_cast<u32>(static_cast<s32>(static_cast<std::int8_t>(read8(a)))); break;
    case 0x21: v = static_cast<u32>(static_cast<s32>(static_cast<std::int16_t>(read16(a)))); break;
    case 0x23: v = read32(a); break;
    case 0x24: v = read8(a); break;
    case 0x25: v = read16(a); break;
    case 0x22: {
        const u32 shift = (3u - (a & 3u)) * 8u;
        v = read32(a & ~3u) << shift | (c.r[reg] & ((1u << shift) - 1u));
        break;
    }
    default: {
        const u32 shift = (a & 3u) * 8u;
        v = read32(a & ~3u) >> shift | (c.r[reg] & ~(0xFFFFFFFFu >> shift));
        break;
    }
    }
    c.r[reg] = v;
    c.r[0] = 0;
    return kernel::switch_pending();
}

bool outside_store(unsigned kind, u32 v, u32 a, u32 next) {
    PS2_WENT_OUTSIDE;
    go(next);
    switch (kind) {
    case 0x28: write8(a, static_cast<std::uint8_t>(v)); break;
    case 0x29: write16(a, static_cast<std::uint16_t>(v)); break;
    case 0x2B: write32(a, v); break;
    case 0x2A: {
        const u32 shift = (3u - (a & 3u)) * 8u;
        write32(a & ~3u, v >> shift | (read32(a & ~3u) & ~(0xFFFFFFFFu >> shift)));
        break;
    }
    default: {
        const u32 shift = (a & 3u) * 8u;
        write32(a & ~3u, v << shift | (read32(a & ~3u) & ((1u << shift) - 1u)));
        break;
    }
    }
    return kernel::switch_pending();
}

bool outside_call(u32 next, u32 id) {
    PS2_WENT_OUTSIDE;
    --g_left;
    go(next);
    call_hle(g_cpu, id);
    g_cpu.r[0] = 0;
    return kernel::switch_pending();
}

bool call(u32 to) {
    const Slot *const s = find(to);
    return s && !s->label ? run(*s) : go(to);
}

}
