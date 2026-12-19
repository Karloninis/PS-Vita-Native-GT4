#include "fast.hpp"
#include "iop.hpp"
#include "kernel.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace ps2::iop {

alignas(64) std::uint8_t g_ram[kRamSize + 16];
Cpu g_cpu;

namespace {

inline std::int32_t simm(std::uint32_t w) { return static_cast<std::int16_t>(w & 0xFFFFu); }

std::vector<std::uint8_t> g_probes;

#ifdef PS2_IOP_SEEN
struct Seen {
    std::vector<std::uint32_t> ran = std::vector<std::uint32_t>(kRamSize / 4), entered = std::vector<std::uint32_t>(kRamSize / 4);
    std::uint64_t calls = 0;
    void write() const {
        const char *const path = std::getenv("PS2_IOP_SEEN");
        std::FILE *const f = path ? std::fopen(path, "wb") : nullptr;
        if (!f) return;
        std::fwrite(ran.data(), 4, ran.size(), f);
        std::fwrite(entered.data(), 4, entered.size(), f);
        std::fwrite(g_ram, 1, kRamSize, f);
        std::fclose(f);
        std::uint64_t all = 0;
        for (const std::uint32_t n : ran) all += n;
        std::fprintf(stderr, "[iop] %llu instructions in %llu pieces\n", static_cast<unsigned long long>(all), static_cast<unsigned long long>(calls));
    }
} g_seen;
#endif

bool load_probes() {
    const char *spec = std::getenv("PS2_IOP_PROBE");
    if (!spec) return false;
    g_probes.assign(kRamSize / 32, 0);
    for (const char *p = spec; *p;) {
        char *end = nullptr;
        const std::uint32_t a = static_cast<std::uint32_t>(std::strtoul(p, &end, 16)) & (kRamSize - 1);
        g_probes[a >> 5] |= static_cast<std::uint8_t>(1u << ((a >> 2) & 7u));
        p = *end ? end + 1 : end;
    }
    return true;
}

void probe(const Cpu &c, std::uint32_t pc) {
    const kernel::Thread *t = kernel::current();
    std::fprintf(stderr, "[iop-probe] 0x%08X a0 %08X a1 %08X a2 %08X a3 %08X v0 %08X v1 %08X s0 %08X s1 %08X ra %08X thread %d time %llu\n", pc, c.r[4], c.r[5], c.r[6],
                 c.r[7], c.r[2], c.r[3], c.r[16], c.r[17], c.r[31], t ? t->id : 0, static_cast<unsigned long long>(kernel::now()));
    static const char *reg = std::getenv("PS2_IOP_PROBE_MEM");
    if (reg) {
        const std::uint32_t base = phys(c.r[std::atoi(reg) & 31]);
        if (base + 64 <= kRamSize) {
            std::fprintf(stderr, "[iop-probe]   r%s:", reg);
            for (std::uint32_t i = 0; i < 16; ++i) std::fprintf(stderr, " %08X", ram32(base + i * 4));
            std::fprintf(stderr, "\n");
        }
    }
}

void bad(Cpu &c, std::uint32_t pc, std::uint32_t w) {
    std::fprintf(stderr, "[iop] unknown instruction %08X at 0x%08X (ra 0x%08X)\n", w, pc, c.r[31]);
    kernel::fault("unknown instruction");
}

}

std::uint32_t fetch(std::uint32_t pc) {
    const std::uint32_t p = phys(pc);
    if (p < 0x00800000u) return ram32(p);
    return kernel::fetch_special(pc);
}

namespace {

inline bool in_ram(std::uint32_t a) { return phys(a) < 0x00800000u; }
template <typename T>
inline T load(const std::uint8_t *ram, std::uint32_t a) {
    T v;
    std::memcpy(&v, ram + (a & (kRamSize - 1)), sizeof v);
    return v;
}
template <typename T>
inline void store(std::uint8_t *ram, std::uint32_t a, T v) { std::memcpy(ram + (a & (kRamSize - 1)), &v, sizeof v); }

template <bool Probing>
void interpret(Cpu &c, std::int64_t &budget);

#ifdef PS2_IOP_CHECK
void check_run(const fast::Slot &slot, Cpu &c) {
    static std::uint64_t turn = 0, checked = 0, skipped = 0, wrong = 0;
    static std::vector<std::uint8_t> before(kRamSize), after(kRamSize);
    if (++turn % PS2_IOP_CHECK) return void(fast::run(slot));
    const Cpu from = c;
    const std::int32_t left = fast::g_left;
    std::memcpy(before.data(), g_ram, kRamSize);
    const std::uint32_t outside = fast::g_outside;
    fast::run(slot);
    if (fast::g_outside != outside) {
        ++skipped;
        return;
    }
    const Cpu to = c;
    const std::int32_t remains = fast::g_left;
    std::memcpy(after.data(), g_ram, kRamSize);
    std::memcpy(g_ram, before.data(), kRamSize);
    c = from;
    const bool on = fast::g_on;
    fast::g_on = false;
    std::int64_t budget = left - remains;
    interpret<false>(c, budget);
    fast::g_on = on;
    ++checked;
    if (std::memcmp(&c, &to, sizeof c) || std::memcmp(g_ram, after.data(), kRamSize)) {
        if (++wrong <= 20) {
            std::fprintf(stderr, "[iop-check] from %08X, %d instructions: pc %08X, should be %08X;", from.pc, left - remains, to.pc, c.pc);
            for (int k = 0; k < 32; ++k)
                if (c.r[k] != to.r[k]) std::fprintf(stderr, " r%d %08X, should be %08X;", k, to.r[k], c.r[k]);
            if (c.hi != to.hi || c.lo != to.lo) std::fprintf(stderr, " hi/lo differ;");
            for (std::uint32_t a = 0, n = 0; a < kRamSize && n < 4; ++a)
                if (g_ram[a] != after[a]) std::fprintf(stderr, " [%05X] %02X, should be %02X;", a, after[a], g_ram[a]), ++n;
            std::fprintf(stderr, "\n");
        }
    }
    if (checked % 500 == 0) std::fprintf(stderr, "[iop-check] %llu runs the same but for %llu; %llu not comparable\n", static_cast<unsigned long long>(checked), static_cast<unsigned long long>(wrong), static_cast<unsigned long long>(skipped));
    fast::g_left = remains;
}
#endif

template <bool Probing>
void interpret(Cpu &c, std::int64_t &budget) {
    std::int32_t left = static_cast<std::int32_t>(std::min<std::int64_t>(budget, 1 << 30));
    const std::int64_t beyond = budget - left;
    std::uint32_t *const r = c.r;
    std::uint8_t *const ram = g_ram;
    std::uint32_t pc = c.pc, npc = c.npc;
    const auto put_down = [&] {
        c.pc = pc;
        c.npc = npc;
    };
    const auto take_up = [&] {
        pc = c.pc;
        npc = c.npc;
    };
    const auto stop = [&] { budget = beyond + left; };
    std::uint32_t along = ~0u;
    while (left > 0) {
        if (!Probing && pc != along && fast::g_on && npc == pc + 4) {
            if (const fast::Slot *const slot = fast::find(pc)) {
                const std::uint32_t from = pc;
                put_down();
                const std::int32_t before = fast::g_left = left;
#ifdef PS2_IOP_CHECK
                check_run(*slot, c);
#else
                fast::run(*slot);
#endif
                left = fast::g_left;
                take_up();
                r[0] = 0;
                if (kernel::switch_pending()) return stop();
                if (pc != from || left != before) continue;
            }
        }
        --left;
        const std::uint32_t here = pc;
        if constexpr (Probing) {
            const std::uint32_t a = here & (kRamSize - 1);
            if (g_probes[a >> 5] & (1u << ((a >> 2) & 7u))) probe(c, here);
        }
        const std::uint32_t w = in_ram(here) ? load<std::uint32_t>(ram, here) : kernel::fetch_special(here);
#ifdef PS2_IOP_SEEN
        {
            static std::uint32_t before = 0;
            if (in_ram(here)) {
                ++g_seen.ran[(here & (kRamSize - 1)) >> 2];
                if (here != before + 4) ++g_seen.entered[(here & (kRamSize - 1)) >> 2];
            }
            before = here;
        }
#endif
        pc = npc;
        npc += 4;
        along = here + 4;
        const auto rs = [w]() { return (w >> 21) & 31u; };
        const auto rt = [w]() { return (w >> 16) & 31u; };
        const auto rd = [w]() { return (w >> 11) & 31u; };
        const auto sa = [w]() { return (w >> 6) & 31u; };
        const auto at = [&]() { return r[rs()] + static_cast<std::uint32_t>(simm(w)); };
        const auto branch = [&](bool taken) { if (taken) npc = here + 4 + (static_cast<std::uint32_t>(simm(w)) << 2); };
        switch (w >> 26) {
        case 0x00:
            switch (w & 63u) {
            case 0x00: r[rd()] = r[rt()] << sa(); break;
            case 0x02: r[rd()] = r[rt()] >> sa(); break;
            case 0x03: r[rd()] = static_cast<std::uint32_t>(static_cast<std::int32_t>(r[rt()]) >> sa()); break;
            case 0x04: r[rd()] = r[rt()] << (r[rs()] & 31u); break;
            case 0x06: r[rd()] = r[rt()] >> (r[rs()] & 31u); break;
            case 0x07: r[rd()] = static_cast<std::uint32_t>(static_cast<std::int32_t>(r[rt()]) >> (r[rs()] & 31u)); break;
            case 0x08: npc = r[rs()]; break;
            case 0x09: { const std::uint32_t t = r[rs()]; r[rd()] = here + 8; npc = t; break; }
            case 0x0C:
                put_down();
                kernel::syscall(c, here);
                take_up();
                r[0] = 0;
                if (kernel::switch_pending()) return stop();
                break;
            case 0x0D:
                std::fprintf(stderr, "[iop] break at 0x%08X\n", here);
                break;
            case 0x0F: break;
            case 0x10: r[rd()] = c.hi; break;
            case 0x11: c.hi = r[rs()]; break;
            case 0x12: r[rd()] = c.lo; break;
            case 0x13: c.lo = r[rs()]; break;
            case 0x18: {
                const std::int64_t p = static_cast<std::int64_t>(static_cast<std::int32_t>(r[rs()])) * static_cast<std::int32_t>(r[rt()]);
                c.lo = static_cast<std::uint32_t>(p);
                c.hi = static_cast<std::uint32_t>(static_cast<std::uint64_t>(p) >> 32);
                break;
            }
            case 0x19: {
                const std::uint64_t p = static_cast<std::uint64_t>(r[rs()]) * r[rt()];
                c.lo = static_cast<std::uint32_t>(p);
                c.hi = static_cast<std::uint32_t>(p >> 32);
                break;
            }
            case 0x1A: {
                const auto n = static_cast<std::int32_t>(r[rs()]), d = static_cast<std::int32_t>(r[rt()]);
                if (d == 0) { c.lo = n < 0 ? 1u : 0xFFFFFFFFu; c.hi = static_cast<std::uint32_t>(n); }
                else if (n == INT32_MIN && d == -1) { c.lo = static_cast<std::uint32_t>(INT32_MIN); c.hi = 0; }
                else { c.lo = static_cast<std::uint32_t>(n / d); c.hi = static_cast<std::uint32_t>(n % d); }
                break;
            }
            case 0x1B: {
                const std::uint32_t n = r[rs()], d = r[rt()];
                if (d == 0) { c.lo = 0xFFFFFFFFu; c.hi = n; }
                else { c.lo = n / d; c.hi = n % d; }
                break;
            }
            case 0x20: case 0x21: r[rd()] = r[rs()] + r[rt()]; break;
            case 0x22: case 0x23: r[rd()] = r[rs()] - r[rt()]; break;
            case 0x24: r[rd()] = r[rs()] & r[rt()]; break;
            case 0x25: r[rd()] = r[rs()] | r[rt()]; break;
            case 0x26: r[rd()] = r[rs()] ^ r[rt()]; break;
            case 0x27: r[rd()] = ~(r[rs()] | r[rt()]); break;
            case 0x2A: r[rd()] = static_cast<std::int32_t>(r[rs()]) < static_cast<std::int32_t>(r[rt()]); break;
            case 0x2B: r[rd()] = r[rs()] < r[rt()]; break;
            default: put_down(); bad(c, here, w); return stop();
            }
            break;
        case 0x01: {
            const bool link = (rt() & 0x1Eu) == 0x10u;
            const bool taken = (rt() & 1u) ? static_cast<std::int32_t>(r[rs()]) >= 0 : static_cast<std::int32_t>(r[rs()]) < 0;
            if (link) r[31] = here + 8;
            branch(taken);
            break;
        }
        case 0x02: npc = (here & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2); break;
        case 0x03: r[31] = here + 8; npc = (here & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2); break;
        case 0x04: branch(r[rs()] == r[rt()]); break;
        case 0x05: branch(r[rs()] != r[rt()]); break;
        case 0x06: branch(static_cast<std::int32_t>(r[rs()]) <= 0); break;
        case 0x07: branch(static_cast<std::int32_t>(r[rs()]) > 0); break;
        case 0x08: case 0x09: r[rt()] = at(); break;
        case 0x0A: r[rt()] = static_cast<std::int32_t>(r[rs()]) < simm(w); break;
        case 0x0B: r[rt()] = r[rs()] < static_cast<std::uint32_t>(simm(w)); break;
        case 0x0C: r[rt()] = r[rs()] & (w & 0xFFFFu); break;
        case 0x0D: r[rt()] = r[rs()] | (w & 0xFFFFu); break;
        case 0x0E: r[rt()] = r[rs()] ^ (w & 0xFFFFu); break;
        case 0x0F: r[rt()] = w << 16; break;
        case 0x10:
            if (rs() == 0) r[rt()] = rd() == 12 ? c.status : rd() == 13 ? c.cause : rd() == 14 ? c.epc : rd() == 15 ? 0x1Fu : 0u;
            else if (rs() == 4) {
                if (rd() == 12) {
                    put_down();
                    kernel::set_status(c, r[rt()]);
                    take_up();
                } else if (rd() == 13) c.cause = r[rt()];
                else if (rd() == 14) c.epc = r[rt()];
            } else if ((w & 63u) == 0x10) {
                c.status = (c.status & ~0xFu) | ((c.status >> 2) & 0xFu);
            }
            r[0] = 0;
            put_down();
            if (kernel::switch_pending()) return stop();
            break;
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: {
            const std::uint32_t a = at();
            std::uint32_t v;
            if (in_ram(a)) [[likely]] {
                switch (w >> 26) {
                case 0x20: v = static_cast<std::uint32_t>(static_cast<std::int32_t>(load<std::int8_t>(ram, a))); break;
                case 0x21: v = static_cast<std::uint32_t>(static_cast<std::int32_t>(load<std::int16_t>(ram, a))); break;
                case 0x23: v = load<std::uint32_t>(ram, a); break;
                case 0x24: v = load<std::uint8_t>(ram, a); break;
                case 0x25: v = load<std::uint16_t>(ram, a); break;
                case 0x22: {
                    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
                    v = (load<std::uint32_t>(ram, a & ~3u) << shift) | (shift ? (r[rt()] & ((1u << shift) - 1u)) : 0u);
                    break;
                }
                default: {
                    const std::uint32_t shift = (a & 3u) * 8u;
                    v = (load<std::uint32_t>(ram, a & ~3u) >> shift) | (shift ? (r[rt()] & ~(0xFFFFFFFFu >> shift)) : 0u);
                    break;
                }
                }
                r[rt()] = v;
                break;
            }
            put_down();
            switch (w >> 26) {
            case 0x20: v = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(read8(a)))); break;
            case 0x21: v = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(read16(a)))); break;
            case 0x23: v = read32(a); break;
            case 0x24: v = read8(a); break;
            case 0x25: v = read16(a); break;
            case 0x22: {
                const std::uint32_t shift = (3u - (a & 3u)) * 8u;
                v = (read32(a & ~3u) << shift) | (shift ? (r[rt()] & ((1u << shift) - 1u)) : 0u);
                break;
            }
            default: {
                const std::uint32_t shift = (a & 3u) * 8u;
                v = (read32(a & ~3u) >> shift) | (shift ? (r[rt()] & ~(0xFFFFFFFFu >> shift)) : 0u);
                break;
            }
            }
            r[rt()] = v;
            r[0] = 0;
            if (kernel::switch_pending()) return stop();
            break;
        }
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E: {
            const std::uint32_t a = at(), v = r[rt()];
            if (in_ram(a)) [[likely]] {
                switch (w >> 26) {
                case 0x28: store(ram, a, static_cast<std::uint8_t>(v)); break;
                case 0x29: store(ram, a, static_cast<std::uint16_t>(v)); break;
                case 0x2B: store(ram, a, v); break;
                case 0x2A: {
                    const std::uint32_t shift = (3u - (a & 3u)) * 8u, mem = load<std::uint32_t>(ram, a & ~3u);
                    store(ram, a & ~3u, (v >> shift) | (shift ? (mem & ~(0xFFFFFFFFu >> shift)) : 0u));
                    break;
                }
                default: {
                    const std::uint32_t shift = (a & 3u) * 8u, mem = load<std::uint32_t>(ram, a & ~3u);
                    store(ram, a & ~3u, (v << shift) | (shift ? (mem & ((1u << shift) - 1u)) : 0u));
                    break;
                }
                }
                break;
            }
            put_down();
            switch (w >> 26) {
            case 0x28: write8(a, static_cast<std::uint8_t>(v)); break;
            case 0x29: write16(a, static_cast<std::uint16_t>(v)); break;
            case 0x2B: write32(a, v); break;
            case 0x2A: {
                const std::uint32_t shift = (3u - (a & 3u)) * 8u, mem = read32(a & ~3u);
                write32(a & ~3u, (v >> shift) | (shift ? (mem & ~(0xFFFFFFFFu >> shift)) : 0u));
                break;
            }
            default: {
                const std::uint32_t shift = (a & 3u) * 8u, mem = read32(a & ~3u);
                write32(a & ~3u, (v << shift) | (shift ? (mem & ((1u << shift) - 1u)) : 0u));
                break;
            }
            }
            if (kernel::switch_pending()) return stop();
            break;
        }
        case 0x2F: break;
        case kHleOpcode:
            c.pc = r[31];
            c.npc = c.pc + 4;
            r[0] = 0;
            call_hle(c, w & 0x03FFFFFFu);
            r[0] = 0;
            if (kernel::switch_pending()) return stop();
            take_up();
            continue;
        default:
            put_down();
            bad(c, here, w);
            return stop();
        }
        r[0] = 0;
    }
    put_down();
    stop();
}

}

void execute(Cpu &c, std::int64_t &budget) {
#ifdef PS2_IOP_SEEN
    if (++g_seen.calls % 8192 == 0) g_seen.write();
#endif
    static const bool probing = load_probes();
    const std::int32_t left = fast::g_left;
    if (probing) interpret<true>(c, budget);
    else interpret<false>(c, budget);
    fast::g_left = left;
}

}
