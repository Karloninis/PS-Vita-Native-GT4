#include "vif.hpp"

#include "dmac.hpp"
#include "gs/gif.hpp"
#include "gs/queue.hpp"
#ifdef PS2_GPU_VU
#include "gs/gpu_vu.hpp"
#include "gs/models.hpp"
#include "ps2/system.hpp"
#include "ps2/memory.hpp"
#endif
#include "copy.hpp"
#include "hw.hpp"
#include "spans.hpp"
#include "vu_micro.hpp"

#include "ps2/state.hpp"

#ifdef PS2_FAST_FLOAT
#include <arm_neon.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace ps2::vif {

namespace {

#ifdef PS2_GPU_VU
using Filling = models::Settings;
#else
struct Filling { std::uint32_t cycle, mode, mask, row[4]; };
#endif
#ifdef PS2_GPU_VU
using Turns = models::Turns;
#else
struct Turns {
    std::uint32_t itops = 0, base = 0, ofst = 0, tops = 0, itop = 0, top = 0;
    bool dbf = false;
    void next() { top = tops, itop = itops, dbf = !dbf, tops = base + (dbf ? ofst : 0); }
};
#endif
struct Unit : Filling, Turns {
    Unit() : Filling{} {}
    std::uint32_t stat = 0, err = 0, mark = 0, num = 0, code = 0;
    std::uint32_t col[4] = {};
    bool stalled = false;
    std::vector<std::uint32_t> pending;
};

constexpr std::size_t kAfter = 4;
Unit g_units[2];
Unit g_vu_side;
std::uint64_t g_commands[2][128];
std::uint8_t g_dry_run[16384];

bool on_vu_thread() { return gs::queue::role() == gs::queue::Role::Vu; }
bool shadow(int unit) { return unit == 1 && gs::queue::vu_active() && !on_vu_thread(); }
Unit &state(int unit) { return unit == 1 && on_vu_thread() ? g_vu_side : g_units[unit]; }

std::uint8_t *vu_data(int unit) { return unit ? g_vu1_mem : g_vu0_mem; }
std::uint32_t vu_qwords(int unit) { return unit ? 1024u : 256u; }

std::uint32_t element_bits(std::uint32_t vl) {
    switch (vl) {
    case 0: return 32;
    case 1: return 16;
    case 2: return 8;
    default: return 16;
    }
}

std::uint32_t unpack_words(std::uint32_t cmd, const Unit &u, std::uint32_t num) {
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const std::uint32_t cl = u.cycle & 0xFFu, wl = (u.cycle >> 8) & 0xFFu;
    std::uint32_t data = num;
    if (wl > cl && wl) data = (num / wl) * cl + std::min(num % wl, cl);
    const std::uint32_t bits = (vn == 3 && vl == 3) ? 16u : (vn + 1) * element_bits(vl);
    return (data * bits + 31) / 32;
}

#ifdef PS2_GPU_VU
bool g_in_place = false;
bool g_shadow_stale = false;
void unpack_deferred(const gpu_vu::Deferred &d);

void do_deferred() {
    const gpu_vu::Deferred *list;
    const std::uint32_t n = gpu_vu::take_deferred(list);
    for (std::uint32_t i = 0; i < n; ++i) unpack_deferred(list[i]);
}

void catch_up(int unit) {
    if (unit != 1 || !g_shadow_stale || on_vu_thread()) return;
    g_shadow_stale = false;
    flush_vu_thread();
    g_units[1] = g_vu_side;
}
#endif

#ifdef PS2_GPU_VU
bool g_replaying = false;
std::size_t run(int unit, const std::uint32_t *words, std::size_t count);

const models::Settings &settings_of(const Unit &u) { return u; }
void set(Unit &u, const models::Settings &s) { static_cast<models::Settings &>(u) = s; }

void unpack_passed(Unit &u) {
    const models::Waiting w = models::take();
    const models::Settings now = settings_of(u);
    const std::uint32_t tops = u.tops, code = u.code;
    const bool in_place = g_in_place;
    set(u, w.before);
    u.tops = w.top;
    g_replaying = g_in_place = true;
    run(1, w.at, w.words);
    g_replaying = false;
    g_in_place = in_place;
    u.tops = tops;
    u.code = code;
    set(u, now);
}
#endif

#ifdef PS2_GPU_VU
}
bool g_lost = false;
namespace {
struct {
    Unit unit;
    Vu0Regs regs;
    std::uint8_t memory[16384], code[16384];
    std::uint32_t generation = 0;
} g_good;
#endif

void run_program(Unit &u, int unit, std::uint32_t address) {
#ifdef PS2_GPU_VU
    if (unit == 1) {
        if (models::g_waiting) {
            if (models::program(vu::regs(1), g_vu1_mem, address, u.top, u.itop)) return;
            unpack_passed(u);
        } else if (models::g_ready) {
            models::keep(vu::regs(1), g_vu1_mem, address, u.top, u.itop);
        }
    }
#endif
    vu::run(unit, address);
#ifdef PS2_GPU_VU
    if (unit == 1) models::disturbed();
#endif
}

void run_vu(int unit, std::uint32_t address) {
    Unit &u = state(unit);
    if (unit == 1) {
        u.next();
        if (shadow(unit)) return;
        vu::set_tops(1, u.top, u.itop);
#ifdef PS2_GPU_VU
        if (gpu_vu::active() && on_vu_thread()) {
            if (gpu_vu::start_program(address, u.top, unpack_deferred)) return;
            gpu_vu::touch_constants();
        }
#endif
    } else {
        u.itop = u.itops;
        vu::set_tops(0, 0, u.itop);
    }
#ifdef PS2_VITA
    if (unit == 1 && spans::g_vector.on) {
        const std::uint64_t before = spans::g_vector.us[spans::kProgram];
        {
            PS2_SPAN(g_vector, kProgram);
            run_program(u, unit, address);
        }
        spans::tally(address, spans::g_vector.us[spans::kProgram] - before);
        return;
    }
#endif
    run_program(u, unit, address);
}

template <std::uint32_t Bits, std::uint32_t Components, bool Usn>
void unpack_fast(std::uint8_t *mem, std::uint32_t mask, std::uint32_t addr, std::uint32_t wl, std::uint32_t skip, const std::uint8_t *bytes, std::uint32_t num) {
    std::uint32_t cycle = 0;
    for (std::uint32_t n = 0; n < num; ++n) {
        std::uint32_t value[4];
        for (std::uint32_t j = 0; j < Components; ++j) {
            const std::size_t at = static_cast<std::size_t>(n) * Components + j;
            if constexpr (Bits == 32) {
                std::memcpy(&value[j], bytes + at * 4, 4);
            } else if constexpr (Bits == 16) {
                std::uint16_t h;
                std::memcpy(&h, bytes + at * 2, 2);
                value[j] = Usn ? h : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(h)));
            } else {
                value[j] = Usn ? bytes[at] : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(bytes[at])));
            }
        }
        if constexpr (Components == 1) {
            value[1] = value[2] = value[3] = value[0];
        } else if constexpr (Components == 2) {
            value[2] = value[0];
            value[3] = value[1];
        } else if constexpr (Components == 3) {
            value[3] = 0;
        }
        std::memcpy(mem + (addr & mask) * 16, value, 16);
        ++addr;
        if (++cycle >= wl) {
            addr += skip;
            cycle = 0;
        }
    }
}

#ifdef PS2_FAST_FLOAT
enum class Into { Plain, Row, Some };

template <std::uint32_t Bits, std::uint32_t Components, bool Usn>
inline uint32x4_t element(const std::uint8_t *bytes) {
    uint32x4_t v;
    if constexpr (Bits == 32) v = Components < 3 ? vcombine_u32(vreinterpret_u32_u8(vld1_u8(bytes)), vdup_n_u32(0)) : vreinterpretq_u32_u8(vld1q_u8(bytes));
    else if constexpr (Bits == 16) v = Usn ? vmovl_u16(vreinterpret_u16_u8(vld1_u8(bytes))) : vreinterpretq_u32_s32(vmovl_s16(vreinterpret_s16_u8(vld1_u8(bytes))));
    else {
        const uint8x8_t b = vld1_u8(bytes);
        v = Usn ? vmovl_u16(vget_low_u16(vmovl_u8(b))) : vreinterpretq_u32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(b)))));
    }
    if constexpr (Components == 1) v = vdupq_lane_u32(vget_low_u32(v), 0);
    else if constexpr (Components == 2) v = vcombine_u32(vget_low_u32(v), vget_low_u32(v));
    else if constexpr (Components == 3) v = vsetq_lane_u32(0, v, 3);
    return v;
}

template <std::uint32_t Bits, std::uint32_t Components, bool Usn, Into How>
void unpack_neon(std::uint32_t *to, const std::uint8_t *bytes, std::uint32_t num, std::uint32_t *row, const std::uint32_t *keep) {
    constexpr std::uint32_t kSize = Bits / 8 * Components;
    if constexpr (How == Into::Plain && Bits == 32 && Components == 3) {
        uint32x4x4_t four;
        four.val[3] = vdupq_n_u32(0);
        for (; num >= 4; num -= 4, bytes += 48, to += 16) {
            const uint32x4x3_t v = vld3q_u32(reinterpret_cast<const std::uint32_t *>(bytes));
            four.val[0] = v.val[0], four.val[1] = v.val[1], four.val[2] = v.val[2];
            vst4q_u32(to, four);
        }
    }
    if constexpr (How == Into::Plain && Bits == 8 && Components == 4 && Usn) {
        for (; num >= 4; num -= 4, bytes += 16, to += 16) {
            const uint8x16_t v = vld1q_u8(bytes);
            const uint16x8_t low = vmovl_u8(vget_low_u8(v)), high = vmovl_u8(vget_high_u8(v));
            vst1q_u32(to, vmovl_u16(vget_low_u16(low))), vst1q_u32(to + 4, vmovl_u16(vget_high_u16(low)));
            vst1q_u32(to + 8, vmovl_u16(vget_low_u16(high))), vst1q_u32(to + 12, vmovl_u16(vget_high_u16(high)));
        }
    }
    uint32x4_t sum = How == Into::Row ? vld1q_u32(row) : vdupq_n_u32(0);
    const uint32x4_t stays = How == Into::Some ? vld1q_u32(keep) : vdupq_n_u32(0);
    for (; num; --num, bytes += kSize, to += 4) {
        uint32x4_t v = element<Bits, Components, Usn>(bytes);
        if constexpr (How == Into::Row) v = sum = vaddq_u32(sum, v);
        if constexpr (How == Into::Some) v = vbslq_u32(stays, vld1q_u32(to), v);
        vst1q_u32(to, v);
    }
    if constexpr (How == Into::Row) vst1q_u32(row, sum);
}

using NeonUnpack = void (*)(std::uint32_t *, const std::uint8_t *, std::uint32_t, std::uint32_t *, const std::uint32_t *);
template <std::uint32_t Bits, Into How>
constexpr NeonUnpack neon_pair(std::uint32_t components, bool usn) {
    switch (components) {
    case 1: return usn ? unpack_neon<Bits, 1, true, How> : unpack_neon<Bits, 1, false, How>;
    case 2: return usn ? unpack_neon<Bits, 2, true, How> : unpack_neon<Bits, 2, false, How>;
    case 3: return usn ? unpack_neon<Bits, 3, true, How> : unpack_neon<Bits, 3, false, How>;
    default: return usn ? unpack_neon<Bits, 4, true, How> : unpack_neon<Bits, 4, false, How>;
    }
}
struct NeonTable {
    NeonUnpack at[3][3][4][2];
    constexpr NeonTable() : at{} {
        for (std::uint32_t c = 0; c < 4; ++c)
            for (int s = 0; s < 2; ++s) {
                at[0][0][c][s] = neon_pair<32, Into::Plain>(c + 1, s), at[0][1][c][s] = neon_pair<16, Into::Plain>(c + 1, s), at[0][2][c][s] = neon_pair<8, Into::Plain>(c + 1, s);
                at[1][0][c][s] = neon_pair<32, Into::Row>(c + 1, s), at[1][1][c][s] = neon_pair<16, Into::Row>(c + 1, s), at[1][2][c][s] = neon_pair<8, Into::Row>(c + 1, s);
                at[2][0][c][s] = neon_pair<32, Into::Some>(c + 1, s), at[2][1][c][s] = neon_pair<16, Into::Some>(c + 1, s), at[2][2][c][s] = neon_pair<8, Into::Some>(c + 1, s);
            }
    }
};
constexpr NeonTable kNeon;

inline bool unpack_usual(Unit &u, std::uint8_t *mem, std::uint32_t wrap, std::uint32_t addr, std::uint32_t vl, std::uint32_t vn, bool usn, bool masked, std::uint32_t cl, std::uint32_t wl, const std::uint8_t *bytes, std::uint32_t num) {
    addr &= wrap - 1;
    if (vl == 3 || cl != wl || addr + num > wrap) return false;
    int how;
    alignas(16) std::uint32_t keep[4];
    if (!masked) {
        if (u.mode != 0 && u.mode != 2) return false;
        how = u.mode == 2;
    } else {
        const std::uint32_t m = u.mask & 0xFFu;
        if (u.mode != 0 || m * 0x01010101u != u.mask || ((m ^ (m >> 1)) & 0x55u)) return false;
        for (int j = 0; j < 4; ++j) keep[j] = (m >> (j * 2)) & 1u ? ~0u : 0u;
        how = 2;
    }
    kNeon.at[how][vl][vn][usn](reinterpret_cast<std::uint32_t *>(mem + addr * 16), bytes, num, u.row, keep);
    return true;
}
#endif

using FastUnpack = void (*)(std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t *, std::uint32_t);

template <std::uint32_t Bits>
constexpr FastUnpack fast_pair(std::uint32_t components, bool usn) {
    switch (components) {
    case 1: return usn ? unpack_fast<Bits, 1, true> : unpack_fast<Bits, 1, false>;
    case 2: return usn ? unpack_fast<Bits, 2, true> : unpack_fast<Bits, 2, false>;
    case 3: return usn ? unpack_fast<Bits, 3, true> : unpack_fast<Bits, 3, false>;
    default: return usn ? unpack_fast<Bits, 4, true> : unpack_fast<Bits, 4, false>;
    }
}

constexpr FastUnpack kFastUnpack[4][4][2] = {
    {{fast_pair<32>(1, false), fast_pair<32>(1, true)}, {fast_pair<32>(2, false), fast_pair<32>(2, true)}, {fast_pair<32>(3, false), fast_pair<32>(3, true)}, {fast_pair<32>(4, false), fast_pair<32>(4, true)}},
    {{fast_pair<16>(1, false), fast_pair<16>(1, true)}, {fast_pair<16>(2, false), fast_pair<16>(2, true)}, {fast_pair<16>(3, false), fast_pair<16>(3, true)}, {fast_pair<16>(4, false), fast_pair<16>(4, true)}},
    {{fast_pair<8>(1, false), fast_pair<8>(1, true)}, {fast_pair<8>(2, false), fast_pair<8>(2, true)}, {fast_pair<8>(3, false), fast_pair<8>(3, true)}, {fast_pair<8>(4, false), fast_pair<8>(4, true)}},
    {{fast_pair<16>(1, false), fast_pair<16>(1, true)}, {fast_pair<16>(2, false), fast_pair<16>(2, true)}, {fast_pair<16>(3, false), fast_pair<16>(3, true)}, {fast_pair<16>(4, false), fast_pair<16>(4, true)}},
};

void unpack_any(Unit &u, int unit, std::uint32_t cmd, const std::uint32_t *data, bool dry, std::uint8_t *mem) {
    if (dry && u.mode != 2) {
        u.num = 0;
        return;
    }
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const bool masked = (cmd >> 28) & 1u;
    const bool usn = (cmd >> 14) & 1u;
    std::uint32_t num = (cmd >> 16) & 0xFFu;
    if (!num) num = 256;
    std::uint32_t addr = cmd & 0x3FFu;
    if (unit == 1 && ((cmd >> 15) & 1u)) addr += u.tops;
    const std::uint32_t cl = u.cycle & 0xFFu, wl = (u.cycle >> 8) & 0xFFu;
    const std::uint32_t components = vn + 1;
    const std::uint32_t bits = element_bits(vl);
    std::size_t bit_pos = 0;
    auto read_element = [&]() -> std::uint32_t {
        const std::size_t word = bit_pos / 32, shift = bit_pos % 32;
        std::uint32_t raw = data[word] >> shift;
        if (bits < 32) raw &= (1u << bits) - 1u;
        bit_pos += bits;
        if (bits == 16) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(raw)));
        if (bits == 8) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(raw)));
        return raw;
    };
    std::uint32_t cycle = 0;
    const std::uint32_t wrap = vu_qwords(unit);
    if (!masked && u.mode == 0 && !(wl > cl) && !(vn == 3 && vl == 3)) {
        kFastUnpack[vl][vn][usn ? 1 : 0](mem, wrap - 1, addr, wl, cl - wl, reinterpret_cast<const std::uint8_t *>(data), num);
        u.num = 0;
        return;
    }
    for (std::uint32_t n = 0; n < num; ++n) {
        const bool fill = wl > cl && cycle >= cl;
        std::uint32_t value[4] = {0, 0, 0, 0};
        if (!fill) {
            if (vn == 3 && vl == 3) {
                const std::uint32_t c = read_element() & 0xFFFFu;
                value[0] = (c & 0x1Fu) << 3;
                value[1] = ((c >> 5) & 0x1Fu) << 3;
                value[2] = ((c >> 10) & 0x1Fu) << 3;
                value[3] = ((c >> 15) & 1u) << 7;
            } else {
                for (std::uint32_t j = 0; j < components; ++j) value[j] = read_element();
                if (components == 1) value[1] = value[2] = value[3] = value[0];
                else if (components == 2) { value[2] = value[0]; value[3] = value[1]; }
            }
        }
        std::uint8_t *q = mem + (addr % wrap) * 16;
        const std::uint32_t mrow = std::min<std::uint32_t>(cycle, 3u);
        for (std::uint32_t j = 0; j < 4; ++j) {
            std::uint32_t m = masked ? (u.mask >> ((mrow * 4 + j) * 2)) & 3u : 0u;
            if (fill && m == 0) m = 1;
            std::uint32_t out;
            if (m == 3) continue;
            if (m == 1) out = u.row[j];
            else if (m == 2) out = u.col[mrow];
            else if (u.mode == 1) out = value[j] + u.row[j];
            else if (u.mode == 2) { out = value[j] + u.row[j]; u.row[j] = out; }
            else out = value[j];
            std::memcpy(q + j * 4, &out, 4);
        }
        ++addr;
        ++cycle;
        if (cl >= wl) {
            if (cycle >= wl) {
                addr += cl - wl;
                cycle = 0;
            }
        } else if (cycle >= wl) {
            cycle = 0;
        }
    }
    u.num = 0;
}

void unpack_now(int unit, std::uint32_t cmd, const std::uint32_t *data) {
    PS2_SPAN_IF(on_vu_thread(), g_vector, kUnpack);
    Unit &u = state(unit);
    const bool dry = shadow(unit);
#ifdef PS2_GPU_VU
    if (unit == 1 && !dry) {
        const std::uint32_t n = (cmd >> 16) & 0xFFu, cl = u.cycle & 0xFFu, wl = (u.cycle >> 8) & 0xFFu;
        models::written((cmd & 0x3FFu) + (cmd & 0x8000u ? u.tops : 0u), (n ? n : 256u) * (cl > wl ? 4u : 1u));
    }
#endif
    std::uint8_t *const mem = dry ? g_dry_run : vu_data(unit);
#ifdef PS2_FAST_FLOAT
    if (!dry) {
        const std::uint32_t num = (cmd >> 16) & 0xFFu, at = (cmd & 0x3FFu) + (unit == 1 && (cmd & 0x8000u) ? u.tops : 0u);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        static const bool check = std::getenv("PS2_CHECK_UNPACK") != nullptr;
        static std::uint8_t other[16384];
        Unit was;
        if (check) was = u, std::memcpy(other, mem, vu_qwords(unit) * 16);
#endif
        if (unpack_usual(u, mem, vu_qwords(unit), at, (cmd >> 24) & 3u, (cmd >> 26) & 3u, (cmd >> 14) & 1u, (cmd >> 28) & 1u, u.cycle & 0xFFu, (u.cycle >> 8) & 0xFFu, reinterpret_cast<const std::uint8_t *>(data), num ? num : 256u)) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
            if (check) {
                static std::uint32_t good = 0, bad = 0;
                unpack_any(was, unit, cmd, data, false, other);
                const bool same = !std::memcmp(other, mem, vu_qwords(unit) * 16) && !std::memcmp(was.row, u.row, 16);
                ++(same ? good : bad);
                if (!same && bad < 20) std::fprintf(stderr, "[check] unpack %08X mode %u mask %08X cycle %04X differs\n", cmd, u.mode, u.mask, u.cycle);
                if ((good + bad) % 20000 == 0) std::fprintf(stderr, "[check] unpacking: %u the same, %u not\n", good, bad);
            }
#endif
            u.num = 0;
            return;
        }
    }
#endif
    unpack_any(u, unit, cmd, data, dry, mem);
}

#ifdef PS2_GPU_VU
void unpack_deferred(const gpu_vu::Deferred &d) {
    Unit &u = g_vu_side;
    const std::uint32_t cycle = u.cycle, tops = u.tops;
    u.cycle = d.cycle;
    u.tops = d.tops;
    unpack_now(1, d.command, d.data);
    u.cycle = cycle;
    u.tops = tops;
}

void unpack(int unit, std::uint32_t cmd, const std::uint32_t *data) {
    if (unit == 1 && gpu_vu::active() && on_vu_thread()) {
        Unit &u = g_vu_side;
        if (cmd & 0x8000u) {
            const std::uint32_t num = (cmd >> 16) & 0xFFu;
            if (g_in_place && !(cmd & 0x10000000u) && u.mode == 0 && gpu_vu::defer(cmd, u.cycle, u.tops, data, unpack_words(cmd, u, num ? num : 256u))) {
                u.num = 0;
                return;
            }
            do_deferred();
        } else {
            gpu_vu::touch_constants();
        }
    }
    unpack_now(unit, cmd, data);
}
#else
void unpack(int unit, std::uint32_t cmd, const std::uint32_t *data) { unpack_now(unit, cmd, data); }
#endif

std::uint32_t data_words(int unit, std::uint32_t cmd) {
    const Unit &u = state(unit);
    const std::uint32_t op = (cmd >> 24) & 0x7Fu;
    const std::uint32_t num = (cmd >> 16) & 0xFFu;
    switch (op) {
    case 0x20: return 1;
    case 0x30: case 0x31: return 4;
    case 0x4A: return (num ? num : 256u) * 2u;
    case 0x50: case 0x51: return ((cmd & 0xFFFFu) ? (cmd & 0xFFFFu) : 0x10000u) * 4u;
    default:
        if ((op & 0x60u) == 0x60u) return unpack_words(cmd, u, num ? num : 256u);
        return 0;
    }
}

void execute(int unit, std::uint32_t cmd, const std::uint32_t *data) {
    Unit &u = state(unit);
    const std::uint32_t op = (cmd >> 24) & 0x7Fu, imm = cmd & 0xFFFFu, num = (cmd >> 16) & 0xFFu;
    u.code = cmd;
    if (!on_vu_thread()) ++g_commands[unit][op];
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const char *const trace = std::getenv("PS2_TRACE_VIF");
    static const std::uint64_t trace_frame = trace ? std::strtoull(trace, nullptr, 10) : 0;
    if (trace && unit == 1 && !shadow(1) && frame_count() == trace_frame) {
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(data) - reinterpret_cast<std::uintptr_t>(g_ram);
        if ((op & 0x60u) == 0x60u) {
            static const char *const kinds[16] = {"S32", "S16", "S8", "?", "V2-32", "V2-16", "V2-8", "?", "V3-32", "V3-16", "V3-8", "?", "V4-32", "V4-16", "V4-8", "V4-5"};
            std::fprintf(stderr, "[v1] unpack %s%s%s x%u to %03X%s", kinds[op & 15u], (imm >> 14) & 1u ? "u" : "", op & 0x10u ? " masked" : "", num, (cmd & 0x3FFu), (cmd >> 15) & 1u ? "+top" : "");
            if (at < kRamSize) std::fprintf(stderr, " from %08X", static_cast<unsigned>(at));
            if (data && num == 1 && (op & 15u) == 12) {
                float f[4];
                std::memcpy(f, data, 16);
                std::fprintf(stderr, "  %08X %08X %08X %08X  %g %g %g %g", data[0], data[1], data[2], data[3], f[0], f[1], f[2], f[3]);
            }
            std::fprintf(stderr, "\n");
        } else if (op == 0x50 || op == 0x51) std::fprintf(stderr, "[v1] direct %u from %08X\n", imm, static_cast<unsigned>(at));
        else if (op == 0x20) std::fprintf(stderr, "[v1] stmask %08X\n", data[0]);
        else if (op == 0x14 || op == 0x15) std::fprintf(stderr, "[v1] MSCAL%s %04X top %03X\n", op == 0x15 ? "F" : "", imm * 8u, u.tops);
        else if (op) std::fprintf(stderr, "[v1] %s %04X%s\n", op == 0x01 ? "stcycl" : op == 0x02 ? "offset" : op == 0x03 ? "base" : op == 0x04 ? "itop" : op == 0x05 ? "stmod" : op == 0x10 ? "flushe" : op == 0x11 ? "flush" : op == 0x13 ? "flusha" : op == 0x17 ? "MSCNT" : op == 0x30 ? "strow" : op == 0x31 ? "stcol" : "other", imm, cmd >> 31 ? " i" : "");
    }
#endif
    switch (op) {
    case 0x00: break;
    case 0x01: u.cycle = imm; break;
    case 0x02: u.ofst = imm & 0x3FFu; u.dbf = false; u.tops = u.base; break;
    case 0x03: u.base = imm & 0x3FFu; break;
    case 0x04: u.itops = imm & 0x3FFu; break;
    case 0x05: u.mode = imm & 3u; break;
    case 0x06: gif::set_path3_masked((imm >> 15) & 1u); break;
    case 0x07: u.mark = imm; break;
    case 0x10: case 0x11: case 0x13: break;
    case 0x14: case 0x15: run_vu(unit, imm * 8u); break;
    case 0x17: run_vu(unit, shadow(unit) ? 0u : vu::tpc(unit)); break;
    case 0x20: u.mask = data[0]; break;
    case 0x30: std::memcpy(u.row, data, 16); break;
    case 0x31: std::memcpy(u.col, data, 16); break;
    case 0x4A: {
        if (shadow(unit)) break;
        std::uint8_t *code = unit ? g_vu1_code : g_vu0_code;
        const std::uint32_t size = unit ? 16384u : 4096u;
        const std::uint32_t count = num ? num : 256u;
        bool changed = false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint8_t *at = code + ((imm * 8u + i * 8u) & (size - 1));
            if (std::memcmp(at, data + i * 2, 8) == 0) continue;
            std::memcpy(at, data + i * 2, 8);
            changed = true;
        }
        if (changed) vu::code_changed(unit);
        break;
    }
    case 0x50: case 0x51:
        if (shadow(unit)) gif::scan_signals(2, reinterpret_cast<const std::uint8_t *>(data), imm ? imm : 0x10000u);
        else gif::transfer(2, reinterpret_cast<const std::uint8_t *>(data), imm ? imm : 0x10000u);
        break;
    default:
#ifdef PS2_GPU_VU
        if ((models::g_waiting || models::g_ready) && (op & 0x60u) == 0x60u && unit == 1 && on_vu_thread()) {
            if (models::touches(u.tops, (cmd & 0x3FFu) + (cmd & 0x8000u ? u.tops : 0u), num ? num : 256u)) {
                if (models::g_waiting) unpack_passed(u);
                models::g_ready = false;
            }
        }
#endif
        if ((op & 0x60u) == 0x60u) unpack(unit, cmd, data);
        else {
            std::fprintf(stderr, "[vif%d] unknown command 0x%08X\n", unit, cmd);
#ifdef PS2_GPU_VU
            g_lost = g_lost || (unit == 1 && on_vu_thread());
#endif
        }
        break;
    }
    if ((cmd & 0x80000000u) && !(u.err & 1u)) {
        u.stat |= 0xC00u;
        u.stalled = true;
        if (!on_vu_thread()) hw::intc_raise(4u + static_cast<unsigned>(unit));
    }
}

std::size_t run(int unit, const std::uint32_t *words, std::size_t count) {
    Unit &u = state(unit);
    std::size_t pos = 0;
#ifdef PS2_GPU_VU
    const bool known = unit == 1 && g_in_place && !g_replaying && models::on();
#endif
    while (pos < count && !u.stalled) {
        const std::uint32_t cmd = words[pos];
#ifdef PS2_GPU_VU
        if (known) {
            if (cmd == models::kBegin) {
                if (const std::size_t n = models::meet(words + pos, count - pos, u.tops, u)) {
                    pos += n;
                    continue;
                }
            } else if (models::g_learning) {
                models::next(words + pos, cmd, u.tops, settings_of(u));
            }
        }
#endif
        const std::size_t start = pos + 1;
        const std::uint32_t need = data_words(unit, cmd);
        if (start + need > count) break;
        execute(unit, cmd, words + start);
        pos = start + need;
    }
#ifdef PS2_GPU_VU
    if (known && models::g_learning) models::learned(words + pos, settings_of(u));
#endif
    return pos;
}

void process(int unit) {
    Unit &u = state(unit);
    const std::size_t pos = run(unit, u.pending.data(), u.pending.size());
    u.pending.erase(u.pending.begin(), u.pending.begin() + static_cast<std::ptrdiff_t>(pos));
}

}

void reset() {
    for (Unit &u : g_units) u = Unit{};
}

void reset_vu_side() { g_vu_side = Unit{}; }

void stats() {
    for (int u = 0; u < 2; ++u) {
        std::fprintf(stderr, "[vif%d]", u);
        for (int op = 0; op < 128; ++op)
            if (g_commands[u][op]) std::fprintf(stderr, " %02X:%llu", op, static_cast<unsigned long long>(g_commands[u][op]));
        std::fprintf(stderr, "\n");
    }
}

#ifdef PS2_GPU_VU
void transfer_in_place(const std::uint8_t *data, std::uint32_t qwc) {
    Unit &u = g_vu_side;
    if (u.pending.empty() && !u.stalled) {
        g_in_place = true;
        const auto *words = reinterpret_cast<const std::uint32_t *>(data);
        const std::size_t count = static_cast<std::size_t>(qwc) * 4;
        const std::size_t pos = run(1, words, count);
        g_in_place = false;
        if (pos < count) u.pending.assign(words + pos, words + count);
        return;
    }
    transfer(1, data, qwc);
}

void transfer_entry(const std::uint32_t *commands, const std::uint8_t *data, std::uint32_t qwc) {
    Unit &u = g_vu_side;
    u.stalled = false;
    const auto *words = reinterpret_cast<const std::uint32_t *>(data);
    std::size_t count = static_cast<std::size_t>(qwc) * 4;
    if (!u.pending.empty()) {
        u.pending.reserve(u.pending.size() + 2 + count + kAfter);
        u.pending.insert(u.pending.end(), commands, commands + 2);
        u.pending.insert(u.pending.end(), words, words + count);
        process(1);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t need = data_words(1, commands[i]);
        if (!need) execute(1, commands[i], nullptr);
        else if (!i && need == 1) {
            execute(1, commands[0], commands + 1);
            break;
        }
        else if (i == 1 && need <= count) {
            g_in_place = true;
            execute(1, commands[i], words);
            g_in_place = false;
            words += need;
            count -= need;
        } else {
            u.pending.reserve(2 + count + kAfter);
            u.pending.assign(commands + i, commands + 2);
            u.pending.insert(u.pending.end(), words, words + count);
            process(1);
            return;
        }
        u.stalled = false;
    }
    if (!count) return;
    g_in_place = true;
    const std::size_t pos = run(1, words, count);
    g_in_place = false;
    if (pos < count) u.pending.assign(words + pos, words + count);
}

void walk(const ListEntry *e, std::uint32_t count) {
    Unit &u = g_vu_side;
    const bool quick = models::on();
    for (const ListEntry *const end = e + count; e != end && !g_lost; ++e) {
        if (!quick || !u.pending.empty()) {
            transfer_entry(e->commands, e->data, e->qwc);
            continue;
        }
        if (end - e > 3) models::expect(e[3].data);
        const std::uint32_t c0 = e->commands[0], c1 = e->commands[1], op = c0 >> 24;
        const auto *words = reinterpret_cast<const std::uint32_t *>(e->data);
        std::uint32_t left = e->qwc * 4;
        u.stalled = false;
        if (op == 0x04 && c1 >> 24 == 0x14 && models::g_waiting && !gpu_vu::active()) {
            PS2_SPAN(g_vector, kProgram);
            if (const std::uint32_t n = models::follow(vu::regs(1), g_vu1_mem, e, static_cast<std::uint32_t>(end - e), u, u)) {
                vu::set_tops(1, u.top, u.itop);
                u.num = 0;
                e += n - 1;
                u.code = e->commands[1];
                continue;
            }
        }
        if (op == 0x20) {
            u.mask = c1;
        } else {
            if (op == 0x04) u.itops = c0 & 0x3FFu;
            else if (op != 0x00 && op != 0x10 && op != 0x11 && op != 0x13) {
                transfer_entry(e->commands, e->data, e->qwc);
                continue;
            }
            const std::uint32_t then = c1 >> 24;
            bool other = false;
            if (then == 0x6C) {
                const std::uint32_t num = (c1 >> 16 & 0xFFu) ? c1 >> 16 & 0xFFu : 256u, first = (c1 & 0x3FFu) + (c1 & 0x8000u ? u.tops : 0u);
                other = u.mode || (u.cycle & 0xFFu) != (u.cycle >> 8 & 0xFFu) || num * 4 > left || first + num > 1024;
                if (!other) {
                    if ((models::g_waiting || models::g_ready) && models::touches(u.tops, first, num)) {
                        if (models::g_waiting) unpack_passed(u);
                        models::g_ready = false;
                    }
                    copy_words(g_vu1_mem + first * 16, words, num * 16u);
                    models::written(first, num);
                    u.num = 0;
                    words += num * 4;
                    left -= num * 4;
                }
            } else if (then == 0x14) run_vu(1, (c1 & 0xFFFFu) * 8u);
            else if (then == 0x04) u.itops = c1 & 0x3FFu;
            else other = then != 0x00 && then != 0x10 && then != 0x11 && then != 0x13;
            if (other) {
                const std::uint32_t rest[2] = {0, c1};
                transfer_entry(rest, e->data, e->qwc);
                continue;
            }
        }
        u.code = c1;
        if (!left) continue;
        if (words[0] == models::kBegin && models::meet_whole(words, left, u.tops, u)) continue;
        g_in_place = true;
        const std::size_t pos = run(1, words, left);
        g_in_place = false;
        if (pos < left) u.pending.assign(words + pos, words + left);
    }
}

void remember() {
    g_lost = false;
    g_good.unit = g_vu_side;
    g_good.regs = vu::regs(1);
    std::memcpy(g_good.memory, g_vu1_mem, sizeof g_good.memory);
    if (g_good.generation == vu::code_generation()) return;
    g_good.generation = vu::code_generation();
    std::memcpy(g_good.code, g_vu1_code, sizeof g_good.code);
}

void recover() {
    models::disturbed();
    std::fprintf(stderr, "[vif1] a list that makes no sense was left out\n");
    g_lost = false;
    models::g_waiting = models::g_ready = models::g_learning = false;
    g_vu_side = g_good.unit;
    vu::regs(1) = g_good.regs;
    std::memcpy(g_vu1_mem, g_good.memory, sizeof g_good.memory);
    if (g_good.generation != vu::code_generation()) {
        std::memcpy(g_vu1_code, g_good.code, sizeof g_good.code);
        vu::code_changed(1);
        g_good.generation = vu::code_generation();
    }
    gif::start_over();
}

void settle() {
    do_deferred();
    if (models::g_waiting) unpack_passed(g_vu_side);
}
bool between_transfers() { return g_shadow_stale || (g_units[1].pending.empty() && !g_units[1].stalled); }
void handed_over() { g_shadow_stale = true; }

std::uint32_t words_needed(std::uint32_t command) { return data_words(1, command); }

void stop_for_interrupt(std::uint32_t command) {
    Unit &u = g_units[1];
    u.code = command;
    if (u.err & 1u) return;
    u.stat |= 0xC00u;
    u.stalled = true;
    hw::intc_raise(5);
}
#endif

void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc) {
#ifdef PS2_GPU_VU
    catch_up(unit);
#endif
    if (shadow(unit)) gs::queue::vu().post(gs::queue::kVif1, qwc, 0, data, qwc * 16);
    Unit &u = state(unit);
    if (u.pending.empty() && !u.stalled) {
        const auto *words = reinterpret_cast<const std::uint32_t *>(data);
        const std::size_t count = static_cast<std::size_t>(qwc) * 4;
        const std::size_t pos = run(unit, words, count);
        if (pos < count) u.pending.assign(words + pos, words + count);
        return;
    }
    const std::size_t old = u.pending.size();
    u.pending.reserve(old + static_cast<std::size_t>(qwc) * 4 + kAfter);
    u.pending.resize(old + static_cast<std::size_t>(qwc) * 4);
    std::memcpy(u.pending.data() + old, data, static_cast<std::size_t>(qwc) * 16);
    process(unit);
}

bool stalled(int unit) { return state(unit).stalled; }
std::size_t queued_words(int unit) { return state(unit).pending.size(); }

std::uint32_t read(int unit, std::uint32_t reg) {
#ifdef PS2_GPU_VU
    if (unit == 1 && g_shadow_stale && !on_vu_thread()) {
        if (reg == 0x00) return g_units[1].stat | (g_units[1].stat & 0x800000u ? 16u << 24 : 0u);
        if (reg == 0x20) return g_units[1].err;
        if (reg == 0x80) return g_units[1].code;
    }
#endif
#ifdef PS2_GPU_VU
    catch_up(unit);
#endif
    const Unit &u = state(unit);
    switch (reg) {
    case 0x00: {
        std::uint32_t stat = u.stat | (u.dbf ? 0x80u : 0u);
        if (unit == 1 && (u.stat & 0x800000u)) stat |= 16u << 24;
        return stat;
    }
    case 0x20: return u.err;
    case 0x30: return u.mark;
    case 0x40: return u.cycle;
    case 0x50: return u.mode;
    case 0x60: return u.num;
    case 0x70: return u.mask;
    case 0x80: return u.code;
    case 0x90: return u.itops;
    case 0xA0: return u.base;
    case 0xB0: return u.ofst;
    case 0xC0: return u.tops;
    case 0xD0: return u.itop;
    case 0xE0: return u.top;
    default:
        if (reg >= 0x100 && reg < 0x140) return u.row[(reg - 0x100) >> 4];
        if (reg >= 0x140 && reg < 0x180) return u.col[(reg - 0x140) >> 4];
        return 0;
    }
}

void write(int unit, std::uint32_t reg, std::uint32_t value) {
#ifdef PS2_GPU_VU
    if (unit == 1 && g_shadow_stale && !on_vu_thread()) {
        Unit &u = g_units[1];
        if (reg == 0x20) u.err = value;
        if (reg == 0x00) {
            u.stat = (u.stat & ~0x800000u) | (value & 0x800000u);
            return;
        }
        if (reg == 0x10 && value == 8u) {
            u.stat &= ~0x3F00u;
            if (u.stalled) {
                u.stalled = false;
                dmac::resume(1);
            }
            return;
        }
    }
#endif
#ifdef PS2_GPU_VU
    catch_up(unit);
#endif
    if (shadow(unit)) gs::queue::vu().post(gs::queue::kVif1Write, reg, value, nullptr, 0);
    Unit &u = state(unit);
    switch (reg) {
    case 0x00:
        if (unit == 1) u.stat = (u.stat & ~0x800000u) | (value & 0x800000u);
        break;
    case 0x10:
        if (value & 1u) {
            Unit fresh{};
            std::memcpy(fresh.row, u.row, sizeof fresh.row);
            std::memcpy(fresh.col, u.col, sizeof fresh.col);
            u = fresh;
        }
        if (value & 8u) {
            u.stat &= ~0x3F00u;
            if (u.stalled) {
                u.stalled = false;
                process(unit);
                if (!u.stalled && !on_vu_thread()) dmac::resume(unit);
            }
        }
        break;
    case 0x20: u.err = value; break;
    case 0x30: u.mark = value; break;
    default:
        if (reg >= 0x100 && reg < 0x140) u.row[(reg - 0x100) >> 4] = value;
        else if (reg >= 0x140 && reg < 0x180) u.col[(reg - 0x140) >> 4] = value;
        break;
    }
}

}

namespace ps2::vif {

void state(ps2::state::Stream &s) {
    s.tag("vif");
    for (Unit *u : {&g_units[0], &g_units[1], &g_vu_side}) {
        s.pod(u->stat);
        s.pod(u->err);
        s.pod(u->mark);
        s.pod(u->cycle);
        s.pod(u->mode);
        s.pod(u->num);
        s.pod(u->mask);
        s.pod(u->code);
        s.pod(u->itops);
        s.pod(u->base);
        s.pod(u->ofst);
        s.pod(u->tops);
        s.pod(u->itop);
        s.pod(u->top);
        s.pod(u->row);
        s.pod(u->col);
        s.pod(u->dbf);
        s.pod(u->stalled);
        s.vec(u->pending);
    }
}

}
