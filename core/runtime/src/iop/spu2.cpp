#include "spu2.hpp"
#include "../spans.hpp"

#include "aside.hpp"
#include "hw.hpp"
#include "iop.hpp"
#include "kernel.hpp"

#include "../gs/queue.hpp"

#include "ps2/state.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

#ifdef __ARM_FEATURE_SIMD32
#include <arm_acle.h>
#endif
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2::iop::spu2 {

namespace {

constexpr std::uint32_t kRamWords = 1u << 20;
constexpr std::uint32_t kRamMask = kRamWords - 1;
constexpr std::uint64_t kCyclesPerSample = 768;
constexpr unsigned kBatch = 64;
constexpr unsigned kInputFrames = 512;
constexpr std::uint32_t kInputBase[2] = {0x2000u, 0x2400u};
constexpr unsigned kSpuLine = 9;
constexpr std::uint32_t kRingWords = 0x200;
static_assert(kRingWords % kBatch == 0, "a batch must not straddle the ring end");

enum Phase : int { kOff, kAttack, kDecay, kSustain, kRelease };

struct Envelope {
    int counter = 0;
    std::int32_t level = 0;

    int cycles(int rate, bool decrease, bool exponential) const {
        const int n = 1 << std::max(0, (rate >> 2) - 11);
        return exponential && !decrease && level > 0x6000 ? n * 4 : n;
    }
    std::int32_t after(int rate, bool decrease, bool exponential) const {
        int delta = (decrease ? -8 + (rate & 3) : 7 - (rate & 3)) << std::max(0, 11 - (rate >> 2));
        if (exponential && decrease) delta = delta * level / 0x8000;
        return std::clamp(level + delta, 0, 0x7FFF);
    }
    void step(int rate, bool decrease, bool exponential) {
        if (++counter < cycles(rate, decrease, exponential)) return;
        counter = 0;
        level = after(rate, decrease, exponential);
    }
};

struct Voice {
    std::uint16_t voll = 0, volr = 0, pitch = 0, adsr1 = 0, adsr2 = 0;
    Envelope vol[2];
    std::uint32_t ssa = 0, lsax = 0, next = 0, block[2] = {};
    bool lsax_written = false, key_on = false, end = false;
    Phase phase = kOff;
    Envelope env;
    std::int16_t buffer[56] = {};
    std::int32_t s1 = 0, s2 = 0;
    std::uint32_t position = 0;
};

struct Transfer {
    std::uint32_t madr = 0, bytes = 0;
    int channel = -1;
};

struct Core {
    Voice voices[24];
    std::uint16_t attr = 0, admas = 0;
    std::uint32_t irqa = 0x800u, tsa = 0;
    std::uint16_t mvol[2] = {0x3FFF, 0x3FFF}, bvol[2] = {0x7FFF, 0x7FFF}, avol[2] = {0x7FFF, 0x7FFF}, evol[2] = {};
    bool irq = false;
    std::int16_t input[kInputFrames][2] = {};
    unsigned input_read = 0, input_count = 0;
    std::deque<Transfer> transfers;
    std::uint16_t regs[0x200] = {};
};

std::vector<std::uint16_t> g_ram(kRamWords);
std::vector<std::uint16_t> g_heard(kRamWords);
Core g_cores[2];
std::uint32_t g_statx_settling[2] = {};
bool g_block_end[2][24][2];

std::uint16_t g_spdif_out = 0, g_spdif_mode = 0, g_spdif_media = 0;
std::vector<std::int16_t> g_audio;
bool g_record = false;
std::function<void(const std::int16_t *, std::size_t)> g_sink;
std::uint64_t g_next_tick = 0;
bool g_tick_pending = false;

__attribute__((noinline)) void irq_met(Core &k, std::uint32_t address, std::uint32_t words) {
    k.irq = true;
    static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
    if (trace) std::fprintf(stderr, "[spu2] core %d irq at 0x%05X (access 0x%05X+%u) time %llu\n", static_cast<int>(&k - g_cores), k.irqa, address, words,
                            static_cast<unsigned long long>(kernel::now()));
    hw::raise_interrupt(kSpuLine);
}
inline void check_irq(std::uint32_t address, std::uint32_t words) {
    for (Core &k : g_cores)
        if (((k.irqa - address) & kRamMask) < words && (k.attr & 0x40u) && !k.irq) irq_met(k, address, words);
}

enum : std::uint8_t { kFirst = 1, kOver = 2, kUnheard = 4, kEven = 8, kSweeps = 16 };

struct Part {
    std::uint8_t core, voice;
    std::uint8_t flags;
    std::uint8_t raw;
    std::uint8_t count, blocks;
    std::uint16_t step;
    std::uint32_t position;
    std::int16_t left, right;
    std::int16_t level, unused;
};
static_assert(sizeof(Part) == 20);

struct Batch {
    std::uint32_t parts, ring;
    std::int32_t master[2][2];
    std::int16_t input_volume[2][2];
    std::uint16_t input[2], unused[2];
};

struct Sounding {
    std::int16_t buffer[56];
    std::int32_t s1, s2;
};
Sounding g_sounding[2][24];

gs::queue::Ring g_to_play;
std::atomic<bool> g_playing{false};
std::atomic<std::uint32_t> g_caught_up{0};

void catch_up() {
    if (!g_playing.load(std::memory_order_acquire)) return;
    const std::uint32_t seen = g_caught_up.load();
    g_to_play.post(gs::queue::kVuFence, 0, 0, nullptr, 0);
    while (g_caught_up.load() == seen) gs::queue::wait(g_caught_up, seen);
}

void changed(std::uint32_t at, std::uint32_t halfwords) {
    while (halfwords) {
        const std::uint32_t n = std::min({halfwords, kRamWords - at, 4096u});
        if (g_playing.load(std::memory_order_acquire)) g_to_play.post(gs::queue::kSoundData, at, n, &g_ram[at], n * 2);
        else std::memcpy(&g_heard[at], &g_ram[at], n * 2);
        at = (at + n) & kRamMask;
        halfwords -= n;
    }
}

inline void enter_block(Voice &v, bool (&ends)[2], int which) {
    const std::uint32_t at = v.next & kRamMask;
    const unsigned flags = g_ram[at] >> 8;
    v.block[which] = at;
    ends[which] = (flags & 1u) != 0;
    if ((flags & 4u) && !v.lsax_written) v.lsax = at;
    v.next = (at + 8) & kRamMask;
    if (flags & 1u) {
        v.next = v.lsax;
        if (!(flags & 2u)) {
            v.phase = kRelease;
            v.env.level = 0;
        }
    }
}

void key_on(Voice &v, bool (&ends)[2]) {
    v.key_on = false;
    v.lsax_written = false;
    v.end = false;
    v.next = v.ssa;
    v.position = 0;
    v.phase = kAttack;
    v.env = Envelope{};
    enter_block(v, ends, 0);
    enter_block(v, ends, 1);
    check_irq(v.block[0], 8);
}

void update_envelope(Voice &v) {
    Envelope &e = v.env;
    switch (v.phase) {
    case kAttack:
        e.step((v.adsr1 >> 8) & 0x7F, false, v.adsr1 & 0x8000u);
        if (e.level >= 0x7FFF) v.phase = kDecay;
        break;
    case kDecay:
        e.step(((v.adsr1 >> 4) & 0xF) << 2, true, true);
        if (e.level <= ((v.adsr1 & 0xF) + 1) * 0x800) v.phase = kSustain;
        break;
    case kSustain:
        e.step((v.adsr2 >> 6) & 0x7F, v.adsr2 & 0x4000u, v.adsr2 & 0x8000u);
        break;
    case kRelease:
        e.step((v.adsr2 & 0x1F) << 2, true, v.adsr2 & 0x20u);
        if (e.level <= 0) v.phase = kOff;
        break;
    default:
        break;
    }
}

struct Rest {
    std::uint16_t adsr1, adsr2;
    std::int32_t level, around;
    int phase = -1;
    bool still;
};
Rest g_rest[2][24];

__attribute__((noinline)) bool find_rest(const Voice &v, Rest &rest) {
    const Envelope &e = v.env;
    int rate;
    bool decrease, exponential;
    rest.phase = -1;
    if (v.phase == kAttack ? e.level >= 0x7FFF : v.phase == kDecay ? e.level <= ((v.adsr1 & 0xF) + 1) * 0x800 : v.phase == kRelease && e.level <= 0) return false;
    switch (v.phase) {
    case kAttack: rate = (v.adsr1 >> 8) & 0x7F, decrease = false, exponential = v.adsr1 & 0x8000u; break;
    case kDecay: rate = ((v.adsr1 >> 4) & 0xF) << 2, decrease = exponential = true; break;
    case kSustain: rate = (v.adsr2 >> 6) & 0x7F, decrease = v.adsr2 & 0x4000u, exponential = v.adsr2 & 0x8000u; break;
    case kRelease: rate = (v.adsr2 & 0x1F) << 2, decrease = true, exponential = v.adsr2 & 0x20u; break;
    default: return false;
    }
    rest = {v.adsr1, v.adsr2, e.level, e.cycles(rate, decrease, exponential) - 1, v.phase, (v.phase == kSustain || v.phase == kRelease) && e.level == e.after(rate, decrease, exponential)};
    return true;
}

inline int pass_quiet(Voice &v, int most, Rest &rest) {
    Envelope &e = v.env;
    if ((rest.phase != v.phase || rest.level != e.level || rest.adsr2 != v.adsr2 || rest.adsr1 != v.adsr1) && !find_rest(v, rest)) return 0;
    const int quiet = rest.around - e.counter;
    if (quiet >= most) {
        e.counter += most;
        return most;
    }
    if (quiet < 0) return 0;
    if (rest.still) {
        e.counter = (e.counter + most) & rest.around;
        return most;
    }
    e.counter += quiet;
    return quiet;
}

std::int32_t volume(std::uint16_t reg, Envelope &e) {
    if (!(reg & 0x8000u)) return static_cast<std::int16_t>(reg << 1);
    e.step(reg & 0x7F, reg & 0x2000u, reg & 0x4000u);
    return e.level;
}

std::int16_t clamp16(std::int32_t v) { return static_cast<std::int16_t>(std::clamp(v, -32768, 32767)); }

inline std::int32_t between(const std::int16_t *b, std::uint32_t frac) {
#ifdef __ARM_FEATURE_SIMD32
    std::uint32_t two;
    std::memcpy(&two, b, 4);
    return __smuad(static_cast<int16x2_t>(two), static_cast<int16x2_t>((0x1000u - frac) | frac << 16)) >> 12;
#else
    return (b[0] * static_cast<std::int32_t>(0x1000 - frac) + b[1] * static_cast<std::int32_t>(frac)) >> 12;
#endif
}

void fill(std::int16_t *to, unsigned n, std::int16_t v) {
#ifdef __ARM_NEON
    const int16x8_t all = vdupq_n_s16(v);
    for (; n >= 8; n -= 8, to += 8) vst1q_s16(to, all);
#endif
    for (; n; --n) *to++ = v;
}

constexpr std::uint32_t ring_at(std::uint32_t core, std::uint32_t ring) { return (ring < 4 ? 0u : 0x1000u) + core * 0x800u + (ring & 3u) * kRingWords; }

struct Line {
    alignas(16) std::int32_t side[2][kBatch];
};

__attribute__((noinline)) unsigned levels_of(Voice &v, Rest &rest, unsigned count, std::int16_t *level, std::int32_t &same) {
    fill(level, count, static_cast<std::int16_t>(v.env.level));
    bool even = true;
    while (count < kBatch && v.phase != kOff) {
        unsigned more = static_cast<unsigned>(pass_quiet(v, static_cast<int>(kBatch - count), rest));
        if (more) {
            fill(level + count, more, static_cast<std::int16_t>(v.env.level));
        } else {
            update_envelope(v);
            level[count] = static_cast<std::int16_t>(v.env.level);
            more = 1;
        }
        even &= level[count] == level[0];
        count += more;
    }
    same = even && count ? level[0] : -1;
    return count;
}

std::uint8_t *plan_voice(Voice &v, int core, int number, int raw, bool watched, std::uint8_t *to) {
    bool(&ends)[2] = g_block_end[core][number];
    Part p;
    unsigned flags = 0;
    auto *const first_block = reinterpret_cast<std::uint32_t *>(to + sizeof p), *block = first_block;
    if (v.key_on) {
        key_on(v, ends);
        flags = kFirst;
        *block++ = v.block[0];
        *block++ = v.block[1];
    }
    std::int16_t level[kBatch];
    std::int32_t same = v.env.level;
    unsigned count = static_cast<unsigned>(pass_quiet(v, kBatch, g_rest[core][number]));
    if (count < kBatch) count = levels_of(v, g_rest[core][number], count, level, same);
    const std::uint32_t step = std::min<std::uint32_t>(v.pitch, 0x3FFFu);
    std::uint32_t position = v.position;
    p.position = position;
    p.step = static_cast<std::uint16_t>(step);
    constexpr std::uint32_t kEnd = 28u << 12;
    position += step * count;
    if (position >= kEnd) {
        const Phase phase = v.phase;
        v.phase = kAttack;
        std::uint32_t gone = 0;
        do {
            position -= kEnd;
            gone += kEnd;
            v.end |= ends[0];
            v.block[0] = v.block[1];
            ends[0] = ends[1];
            if (watched) check_irq(v.block[0], 8);
            enter_block(v, ends, 1);
            *block++ = v.block[1];
            if (v.phase != kAttack) {
                flags |= kOver;
                count = (gone - p.position + step - 1) / step;
                position = p.position + count * step - gone;
                break;
            }
        } while (position >= kEnd);
        v.phase = flags & kOver ? kOff : phase;
    }
    v.position = position;
    p.core = static_cast<std::uint8_t>(core);
    p.voice = static_cast<std::uint8_t>(number);
    p.raw = static_cast<std::uint8_t>(raw);
    p.count = static_cast<std::uint8_t>(count);
    p.blocks = static_cast<std::uint8_t>(block - first_block);
    p.left = static_cast<std::int16_t>(v.voll << 1);
    p.right = static_cast<std::int16_t>(v.volr << 1);
    p.level = static_cast<std::int16_t>(same);
    p.unused = 0;
    std::uint8_t *const start = to;
    to = reinterpret_cast<std::uint8_t *>(block);
    if (!raw && !v.voll && !v.volr) {
        flags |= kUnheard;
    } else {
        if (same >= 0) {
            flags |= kEven;
        } else {
            for (unsigned n = count; n < kBatch; ++n) level[n] = 0;
            std::memcpy(to, level, sizeof level);
            to += sizeof level;
        }
        if ((v.voll | v.volr) & 0x8000u) {
            flags |= kSweeps;
            std::int16_t moving[2][kBatch] = {};
            for (int s = 0; s < 2; ++s)
                for (unsigned n = 0; n < count; ++n) moving[s][n] = static_cast<std::int16_t>(volume(s ? v.volr : v.voll, v.vol[s]));
            std::memcpy(to, moving, sizeof moving);
            to += sizeof moving;
        }
    }
    p.flags = static_cast<std::uint8_t>(flags);
    std::memcpy(start, &p, sizeof p);
    return to;
}

void decode_block(Sounding &v, std::uint32_t at, std::int16_t *out) {
    static const int kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    const std::uint16_t header = g_heard[at];
    const int shift = header & 0xF, filter = std::min((header >> 4) & 0xF, 4);
    const int first = kFilter[filter][0], second = kFilter[filter][1];
#if defined(__ARM_FEATURE_SIMD32) && defined(__ARM_FEATURE_SAT)
    if (shift <= 12 && at + 8 <= kRamWords) {
        const std::uint16_t *from = &g_heard[at + 1], *const end = from + 7;
        const int16x2_t both = static_cast<int16x2_t>((static_cast<std::uint32_t>(first) & 0xFFFFu) | static_cast<std::uint32_t>(second) << 16);
        const int up = 12 - shift;
        std::uint32_t last = (static_cast<std::uint32_t>(v.s1) & 0xFFFFu) | static_cast<std::uint32_t>(v.s2) << 16;
        const auto next = [&](std::int32_t four) {
            const std::int32_t sample = __ssat(static_cast<std::int32_t>(static_cast<std::uint32_t>(four) << up) + (__smlad(static_cast<int16x2_t>(last), both, 32) >> 6), 16);
            last = (static_cast<std::uint32_t>(sample) & 0xFFFFu) | last << 16;
            *out++ = static_cast<std::int16_t>(sample);
        };
        do {
            const std::int32_t word = static_cast<std::int16_t>(*from++);
            next(word << 28 >> 28);
            next(word << 24 >> 28);
            next(word << 20 >> 28);
            next(word >> 12);
        } while (from != end);
        v.s1 = static_cast<std::int16_t>(last);
        v.s2 = static_cast<std::int32_t>(last) >> 16;
        return;
    }
#endif
    std::int32_t s1 = v.s1, s2 = v.s2;
    for (int i = 0; i < 7; ++i) {
        const std::uint32_t word = g_heard[(at + 1 + static_cast<unsigned>(i)) & kRamMask];
        for (int k = 0; k < 4; ++k) {
            std::int32_t sample = static_cast<std::int16_t>(((word >> (k * 4)) & 0xF) << 12) >> shift;
            sample = std::clamp(sample + ((s1 * first + s2 * second + 32) >> 6), -32768, 32767);
            s2 = s1;
            s1 = sample;
            *out++ = static_cast<std::int16_t>(sample);
        }
    }
    v.s1 = s1;
    v.s2 = s2;
}

void pick(const std::int16_t *b, std::uint32_t position, std::uint32_t step, std::int16_t *to, unsigned n) {
#ifdef __ARM_NEON
    if (int eights = static_cast<int>(n / 8)) {
        static const std::uint16_t count[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        uint16x8_t part = vmlaq_n_u16(vdupq_n_u16(static_cast<std::uint16_t>(position)), vld1q_u16(count), static_cast<std::uint16_t>(step));
        const uint16x8_t on = vdupq_n_u16(static_cast<std::uint16_t>(step * 8));
        const int16x8_t one = vdupq_n_s16(0x1000);
        std::uint32_t t0, t1, t2, t3;
#define PS2_PAIRS(D, E)                                                                                                                                       \
    "lsr %[t0], %[at], #12\n add %[at], %[at], %[step]\n lsr %[t1], %[at], #12\n add %[at], %[at], %[step]\n"                                                 \
    "ldr %[t0], [%[b], %[t0], lsl #1]\n lsr %[t2], %[at], #12\n ldr %[t1], [%[b], %[t1], lsl #1]\n add %[at], %[at], %[step]\n"                               \
    "lsr %[t3], %[at], #12\n ldr %[t2], [%[b], %[t2], lsl #1]\n vmov " D ", %[t0], %[t1]\n ldr %[t3], [%[b], %[t3], lsl #1]\n add %[at], %[at], %[step]\n"     \
    "vmov " E ", %[t2], %[t3]\n"
        asm volatile("1:\n" PS2_PAIRS("d0", "d1") PS2_PAIRS("d2", "d3")
                     "vmov q2, %q[part]\n"
                     "vuzp.16 q0, q1\n"
                     "vbic.i16 q2, #0xF000\n"
                     "vadd.i16 %q[part], %q[part], %q[on]\n"
                     "vsub.i16 q3, %q[one], q2\n"
                     "subs %[n], %[n], #1\n"
                     "vmull.s16 q12, d0, d6\n"
                     "vmull.s16 q13, d1, d7\n"
                     "vmlal.s16 q12, d2, d4\n"
                     "vmlal.s16 q13, d3, d5\n"
                     "vshrn.s32 d0, q12, #12\n"
                     "vshrn.s32 d1, q13, #12\n"
                     "vst1.16 {d0-d1}, [%[to]]!\n"
                     "bne 1b\n"
                     : [at] "+r"(position), [to] "+r"(to), [n] "+r"(eights), [part] "+w"(part), [t0] "=&r"(t0), [t1] "=&r"(t1), [t2] "=&r"(t2), [t3] "=&r"(t3)
                     : [b] "r"(b), [step] "r"(step), [on] "w"(on), [one] "w"(one)
                     : "q0", "q1", "q2", "q3", "q12", "q13", "cc", "memory");
#undef PS2_PAIRS
        n &= 7u;
    }
#endif
    for (; n; --n, position += step) *to++ = static_cast<std::int16_t>(between(b + (position >> 12), position & 0xFFFu));
}

#ifdef __ARM_NEON
inline void mix(const std::int16_t *from, const std::int16_t *level, int16x4_t by, std::int32_t *left, std::int32_t *right, unsigned eights) {
#define PS2_MIX(LOUDNESS)                                                                                                                                     \
    "1: vld1.16 {d0-d1}, [%[from]]!\n" LOUDNESS "vld1.32 {d16-d19}, [%[left]]\n"                                                                              \
    "vqdmulh.s16 q1, q0, %P[by][0]\n vqdmulh.s16 q2, q0, %P[by][1]\n vld1.32 {d20-d23}, [%[right]]\n subs %[n], %[n], #1\n"                                   \
    "vaddw.s16 q8, q8, d2\n vaddw.s16 q9, q9, d3\n vaddw.s16 q10, q10, d4\n vaddw.s16 q11, q11, d5\n"                                                         \
    "vst1.32 {d16-d19}, [%[left]]!\n vst1.32 {d20-d23}, [%[right]]!\n bne 1b\n"
    if (level)
        asm volatile(PS2_MIX("vld1.16 {d2-d3}, [%[level]]!\n vqdmulh.s16 q0, q0, q1\n")
                     : [from] "+r"(from), [level] "+r"(level), [left] "+r"(left), [right] "+r"(right), [n] "+r"(eights)
                     : [by] "x"(by)
                     : "q0", "q1", "q2", "q8", "q9", "q10", "q11", "cc", "memory");
    else
        asm volatile(PS2_MIX("vqdmulh.s16 q0, q0, %P[by][2]\n")
                     : [from] "+r"(from), [left] "+r"(left), [right] "+r"(right), [n] "+r"(eights)
                     : [by] "x"(by)
                     : "q0", "q1", "q2", "q8", "q9", "q10", "q11", "cc", "memory");
#undef PS2_MIX
}
#endif

inline void keep(std::int16_t *to, const std::int16_t *from) {
#ifdef __ARM_NEON
    for (unsigned n = 0; n < 56; n += 8) vst1q_s16(to + n, vld1q_s16(from + n));
#else
    std::memcpy(to, from, 56 * sizeof *to);
#endif
}

constexpr unsigned kMostBlocks = kBatch / 7 + 2;

std::int32_t g_loud = 0, g_loudest = 0;
constexpr std::int32_t kFaint = 32, kLoud = 2048;

const std::uint8_t *play_voice(const std::uint8_t *from, Line (&sums)[2], std::int16_t (*raws)[kBatch]) {
    Part p;
    std::memcpy(&p, from, sizeof p);
    const std::uint8_t *blocks = from + sizeof p;
    from = blocks + p.blocks * 4u;
    Sounding &v = g_sounding[p.core][p.voice];
    alignas(16) std::int16_t line[56 + kMostBlocks * 28];
    std::int16_t *end = line + 56;
    unsigned left = p.blocks;
    if (p.flags & kFirst) {
        v.s1 = v.s2 = 0;
        end = line;
    } else if (left) {
        keep(line, v.buffer);
    }
    for (; left; --left, blocks += 4, end += 28) {
        std::uint32_t at;
        std::memcpy(&at, blocks, 4);
        decode_block(v, at, end);
    }
    if (p.blocks) keep(v.buffer, end - 56);
    if (p.flags & kUnheard) return from;
    if (!(p.flags & kSweeps)) {
        const std::int32_t loud = std::max(std::abs(p.left + 0), std::abs(p.right + 0));
        g_loud = std::max(g_loud, loud);
        if (loud < kFaint && g_loudest >= kLoud && !p.raw) return p.flags & kEven ? from : from + kBatch * 2;
    }

    const unsigned count = p.count;
    alignas(16) std::int16_t sample[kBatch + 8];
    pick(p.blocks ? line : v.buffer, p.position, p.step, sample, count);
    if ((p.flags & kOver) && count) sample[count - 1] = 0;
    const unsigned whole = (count + 7u) & ~7u;
    for (unsigned n = count; n < whole; ++n) sample[n] = 0;
    const std::int16_t *level = nullptr;
    if (!(p.flags & kEven)) {
        level = reinterpret_cast<const std::int16_t *>(from);
        from += kBatch * sizeof *level;
    }
    Line &sum = sums[p.core];
    std::int16_t *const raw = p.raw ? raws[p.raw + 1] : nullptr;
    if (p.flags & kSweeps) {
        const std::int16_t *const moving = reinterpret_cast<const std::int16_t *>(from);
        from += 2 * kBatch * sizeof *moving;
        for (unsigned n = 0; n < count; ++n) {
            const std::int32_t x = sample[n] * (level ? level[n] : p.level) >> 15;
            for (unsigned s = 0; s < 2; ++s) sum.side[s][n] += x * moving[s * kBatch + n] >> 15;
            if (raw) raw[n] = clamp16(x);
        }
        return from;
    }
#ifdef __ARM_NEON
    if (!whole) return from;
    const int16x4_t by = {p.left, p.right, p.level, 0};
    mix(sample, level, by, sum.side[0], sum.side[1], whole / 8);
    if (raw)
        for (unsigned n = 0; n < whole; n += 8)
            vst1q_s16(raw + n, level ? vqdmulhq_s16(vld1q_s16(sample + n), vld1q_s16(level + n)) : vqdmulhq_lane_s16(vld1q_s16(sample + n), by, 2));
#else
    for (unsigned n = 0; n < whole; ++n) {
        const std::int32_t x = sample[n] * (level ? level[n] : p.level) >> 15;
        sum.side[0][n] += x * p.left >> 15;
        sum.side[1][n] += x * p.right >> 15;
        if (raw) raw[n] = clamp16(x);
    }
#endif
    return from;
}

void narrow(const std::int32_t *from, std::int16_t *to) {
#ifdef __ARM_NEON
    for (unsigned n = 0; n < kBatch; n += 8) vst1q_s16(to + n, vcombine_s16(vqmovn_s32(vld1q_s32(from + n)), vqmovn_s32(vld1q_s32(from + n + 4))));
#else
    for (unsigned n = 0; n < kBatch; ++n) to[n] = clamp16(from[n]);
#endif
}

void play(const std::uint8_t *from) {
    Batch b;
    std::memcpy(&b, from, sizeof b);
    from += sizeof b;
    static const char *const mute = std::getenv("PS2_SPU2_MUTE");
    static const bool mute_music = mute && std::strcmp(mute, "music") == 0, mute_voices = mute && std::strcmp(mute, "voices") == 0;
    alignas(16) std::int16_t out[kBatch * 2];
    Line sum[2] = {};
    alignas(16) std::int16_t rings[2][8][kBatch] = {};
    const std::int16_t *input[2];
    for (int c = 0; c < 2; ++c) {
        input[c] = reinterpret_cast<const std::int16_t *>(from);
        from += b.input[c] * 4u;
    }
    g_loud = 0;
    for (std::uint32_t k = 0; k < b.parts; ++k) from = play_voice(from, sum, rings[*from]);
    g_loudest = g_loud;
    for (int c = 0; c < 2; ++c) {
        if (mute_voices) sum[c] = {};
        for (int s = 0; s < 2; ++s) narrow(sum[c].side[s], rings[c][4 + s]);
        unsigned n = 0;
#ifdef __ARM_NEON
        if (!mute_music)
            for (; n + 8 <= b.input[c]; n += 8) {
                const int16x8x2_t both = vld2q_s16(input[c] + n * 2);
                if (!c) vst1q_s16(rings[0][0] + n, both.val[0]), vst1q_s16(rings[0][1] + n, both.val[1]);
                for (int s = 0; s < 2; ++s) {
                    std::int32_t *const to = sum[c].side[s] + n;
                    vst1q_s32(to, vsraq_n_s32(vld1q_s32(to), vmull_n_s16(vget_low_s16(both.val[s]), b.input_volume[c][s]), 15));
                    vst1q_s32(to + 4, vsraq_n_s32(vld1q_s32(to + 4), vmull_n_s16(vget_high_s16(both.val[s]), b.input_volume[c][s]), 15));
                }
            }
#endif
        for (; n < b.input[c]; ++n) {
            const std::int16_t l = input[c][n * 2], r = input[c][n * 2 + 1];
            if (!c) rings[0][0][n] = l, rings[0][1][n] = r;
            if (mute_music) continue;
            sum[c].side[0][n] += l * b.input_volume[c][0] >> 15;
            sum[c].side[1][n] += r * b.input_volume[c][1] >> 15;
        }
    }
#ifdef __ARM_NEON
    for (unsigned n = 0; n < kBatch; n += 8) {
        int16x8x2_t both;
        for (int s = 0; s < 2; ++s) {
            const std::int32_t *const first = sum[0].side[s] + n, *const second = sum[1].side[s] + n;
            const int32x4_t x0 = vshrq_n_s32(vmulq_n_s32(vld1q_s32(first), b.master[0][s]), 15), x1 = vshrq_n_s32(vmulq_n_s32(vld1q_s32(first + 4), b.master[0][s]), 15);
            vst1q_s16(rings[1][s] + n, vcombine_s16(vqmovn_s32(x0), vqmovn_s32(x1)));
            const int32x4_t y0 = vsraq_n_s32(x0, vmulq_n_s32(vld1q_s32(second), b.master[1][s]), 15), y1 = vsraq_n_s32(x1, vmulq_n_s32(vld1q_s32(second + 4), b.master[1][s]), 15);
            both.val[s] = vcombine_s16(vqmovn_s32(y0), vqmovn_s32(y1));
        }
        vst2q_s16(out + n * 2, both);
    }
#else
    for (int s = 0; s < 2; ++s) {
        const std::int32_t first = b.master[0][s], second = b.master[1][s];
        for (unsigned n = 0; n < kBatch; ++n) {
            const std::int32_t x = sum[0].side[s][n] * first >> 15, y = sum[1].side[s][n] * second >> 15;
            rings[1][s][n] = clamp16(x);
            out[n * 2 + s] = clamp16(x + y);
        }
    }
#endif
    for (std::uint32_t c = 0; c < 2; ++c)
        for (std::uint32_t r = 0; r < 8; ++r) {
            std::memcpy(&g_ram[ring_at(c, r) + b.ring], rings[c][r], kBatch * 2);
            std::memcpy(&g_heard[ring_at(c, r) + b.ring], rings[c][r], kBatch * 2);
        }
    if (g_record) g_audio.insert(g_audio.end(), out, out + kBatch * 2);
    if (g_sink) g_sink(out, kBatch);
}

void feed_input(int core) {
    Core &k = g_cores[core];
    while (!k.transfers.empty() && k.input_count + 256 <= kInputFrames) {
        Transfer &t = k.transfers.front();
        const std::uint32_t chunk = std::min<std::uint32_t>(t.bytes, 1024);
        const std::uint32_t frames = std::max<std::uint32_t>(chunk / 4, 1);
        const std::uint8_t *src = ram_ptr(t.madr);
        for (std::uint32_t i = 0; i < frames; ++i) {
            std::int16_t l, r;
            std::memcpy(&l, src + i * 2, 2);
            std::memcpy(&r, src + chunk / 2 + i * 2, 2);
            const unsigned slot = (k.input_read + k.input_count + i) % kInputFrames;
            k.input[slot][0] = l;
            k.input[slot][1] = r;
            g_ram[kInputBase[core] + slot] = static_cast<std::uint16_t>(l);
            g_ram[kInputBase[core] + 0x200 + slot] = static_cast<std::uint16_t>(r);
        }
        k.input_count += frames;
        t.madr += chunk;
        t.bytes -= chunk;
        if (!t.bytes) {
            const int channel = t.channel;
            k.transfers.pop_front();
            if (channel >= 0) kernel::schedule(kernel::now() + 32, kernel::Job{kernel::kJobDmaDone, static_cast<std::uint32_t>(channel)});
        }
    }
}

std::int32_t master(std::uint16_t reg) { return reg & 0x8000u ? 0x7FFF : static_cast<std::int16_t>(reg << 1); }

void tick() {
    PS2_SPAN_OF(aside::track(), kSound);
    alignas(16) static std::uint8_t plan[sizeof(Batch) + 2 * kBatch * 4 + 48 * (sizeof(Part) + (4 + kBatch / 7) * 4 + 3 * kBatch * 2)];
    Batch b{};
    std::uint8_t *to = plan + sizeof b;
    for (int c = 0; c < 2; ++c) {
        Core &k = g_cores[c];
        const unsigned n = std::min(kBatch, k.input_count);
        b.input[c] = static_cast<std::uint16_t>(n);
        b.input_volume[c][0] = static_cast<std::int16_t>(k.bvol[0]);
        b.input_volume[c][1] = static_cast<std::int16_t>(k.bvol[1]);
        for (int s = 0; s < 2; ++s) b.master[c][s] = master(k.mvol[s]);
        for (unsigned i = 0; i < n; ++i, to += 4) std::memcpy(to, k.input[(k.input_read + i) % kInputFrames], 4);
    }
    const bool watched = (g_cores[0].attr | g_cores[1].attr) & 0x40u;
    for (int c = 0; c < 2; ++c) {
        Core &k = g_cores[c];
        for (int i = 0; i < 24; ++i) {
            Voice &v = k.voices[i];
            if (!v.key_on && v.phase == kOff) continue;
            to = plan_voice(v, c, i, i == 1 ? 1 : i == 3 ? 2 : 0, watched, to);
            ++b.parts;
        }
        if (const unsigned n = b.input[c]) {
            const unsigned first = std::min(n, kInputFrames - k.input_read);
            if (watched) {
                check_irq(kInputBase[c] + k.input_read, first);
                if (n > first) check_irq(kInputBase[c], n - first);
            }
            k.input_read = (k.input_read + n) % kInputFrames;
            k.input_count -= n;
        }
    }
    b.ring = static_cast<std::uint32_t>(g_next_tick / (kBatch * kCyclesPerSample) % (kRingWords / kBatch) * kBatch);
    if (watched)
        for (std::uint32_t c = 0; c < 2; ++c)
            for (std::uint32_t r = 0; r < 8; ++r) check_irq(ring_at(c, r) + b.ring, kBatch);
    std::memcpy(plan, &b, sizeof b);
    if (g_playing.load(std::memory_order_acquire)) g_to_play.post(gs::queue::kGif, 0, 0, plan, static_cast<std::uint32_t>(to - plan));
    else play(plan);
    feed_input(0);
    feed_input(1);
    g_next_tick += kBatch * kCyclesPerSample;
    kernel::schedule(g_next_tick, kernel::Job{kernel::kJobSpuTick});
}

void keep_ticking() {
    if (g_tick_pending) return;
    g_tick_pending = true;
    g_next_tick = kernel::now() + kBatch * kCyclesPerSample;
    kernel::schedule(g_next_tick, kernel::Job{kernel::kJobSpuTick});
}

std::uint32_t set_hi(std::uint32_t address, std::uint32_t v) { return ((v & 0xFu) << 16) | (address & 0xFFFFu); }
std::uint32_t set_lo(std::uint32_t address, std::uint32_t v) { return (address & 0xF0000u) | (v & 0xFFFFu); }

std::uint32_t read_voice(Core &k, std::uint32_t off) {
    if (off < 0x180u) {
        const Voice &v = k.voices[off >> 4];
        switch (off & 0xFu) {
        case 0x0: return v.voll;
        case 0x2: return v.volr;
        case 0x4: return v.pitch;
        case 0x6: return v.adsr1;
        case 0x8: return v.adsr2;
        case 0xA: return static_cast<std::uint32_t>(v.env.level);
        case 0xC: return static_cast<std::uint32_t>(v.vol[0].level);
        default: return static_cast<std::uint32_t>(v.vol[1].level);
        }
    }
    const Voice &v = k.voices[(off - 0x1C0u) / 12];
    const std::uint32_t nax = (v.block[0] + 1 + (v.position >> 14)) & kRamMask;
    switch ((off - 0x1C0u) % 12) {
    case 0: return v.ssa >> 16;
    case 2: return v.ssa & 0xFFFFu;
    case 4: return v.lsax >> 16;
    case 6: return v.lsax & 0xFFFFu;
    case 8: return nax >> 16;
    default: return nax & 0xFFFFu;
    }
}

void write_voice(Core &k, std::uint32_t off, std::uint32_t value) {
    if (off < 0x180u) {
        Voice &v = k.voices[off >> 4];
        switch (off & 0xFu) {
        case 0x0:
            v.voll = static_cast<std::uint16_t>(value);
            if (!(value & 0x8000u)) v.vol[0].level = static_cast<std::int16_t>(value << 1);
            break;
        case 0x2:
            v.volr = static_cast<std::uint16_t>(value);
            if (!(value & 0x8000u)) v.vol[1].level = static_cast<std::int16_t>(value << 1);
            break;
        case 0x4: v.pitch = static_cast<std::uint16_t>(value); break;
        case 0x6: v.adsr1 = static_cast<std::uint16_t>(value); break;
        case 0x8: v.adsr2 = static_cast<std::uint16_t>(value); break;
        case 0xA: v.env.level = static_cast<std::int16_t>(value); break;
        default: break;
        }
        return;
    }
    Voice &v = k.voices[(off - 0x1C0u) / 12];
    switch ((off - 0x1C0u) % 12) {
    case 0: v.ssa = set_hi(v.ssa, value); break;
    case 2: v.ssa = set_lo(v.ssa, value); break;
    case 4: v.lsax = set_hi(v.lsax, value); v.lsax_written = true; break;
    case 6: v.lsax = set_lo(v.lsax, value); v.lsax_written = true; break;
    case 8: v.next = set_hi(v.next, value); break;
    default: v.next = set_lo(v.next, value); break;
    }
}

void key(Core &k, std::uint32_t mask, bool on) {
    for (int i = 0; i < 24; ++i) {
        if (!(mask & (1u << i))) continue;
        Voice &v = k.voices[i];
        if (on) v.key_on = true;
        else if (v.key_on) v.key_on = false;
        else if (v.phase != kOff) v.phase = kRelease;
    }
}

std::uint32_t read_core(int core, std::uint32_t off) {
    Core &k = g_cores[core];
    if (off < 0x180u || (off >= 0x1C0u && off < 0x2E0u)) return read_voice(k, off);
    switch (off) {
    case 0x19A: return k.attr;
    case 0x19C: return k.irqa >> 16;
    case 0x19E: return k.irqa & 0xFFFFu;
    case 0x1A8: return k.tsa >> 16;
    case 0x1AA: return k.tsa & 0xFFFFu;
    case 0x1B0: return k.admas;
    case 0x340:
    case 0x342: {
        std::uint32_t endx = 0;
        for (int i = 0; i < 24; ++i)
            if (k.voices[i].end) endx |= 1u << i;
        return off == 0x340 ? endx & 0xFFFFu : endx >> 16;
    }
    case 0x344:
        if (g_statx_settling[core]) {
            --g_statx_settling[core];
            return 0;
        }
        return 0x80u;
    default: return k.regs[off >> 1];
    }
}

void write_core(int core, std::uint32_t off, std::uint32_t value) {
    Core &k = g_cores[core];
    static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
    if (trace && off >= 0x180u && !(off >= 0x1C0u && off < 0x2E0u) && off != 0x1AC)
        std::fprintf(stderr, "[spu2] core %d reg 0x%03X = 0x%04X\n", core, off, value);
    if (off < 0x180u || (off >= 0x1C0u && off < 0x2E0u)) {
        write_voice(k, off, value);
        return;
    }
    k.regs[off >> 1] = static_cast<std::uint16_t>(value);
    switch (off) {
    case 0x19A:
        if ((value & 0x8000u) && !(k.attr & 0x8000u)) g_statx_settling[core] = 16;
        k.attr = static_cast<std::uint16_t>(value);
        if (!(value & 0x40u)) k.irq = false;
        break;
    case 0x19C: k.irqa = set_hi(k.irqa, value); break;
    case 0x19E: k.irqa = set_lo(k.irqa, value); break;
    case 0x1A0: key(k, value, true); break;
    case 0x1A2: key(k, value << 16, true); break;
    case 0x1A4: key(k, value, false); break;
    case 0x1A6: key(k, value << 16, false); break;
    case 0x1A8: k.tsa = set_hi(k.tsa, value); break;
    case 0x1AA: k.tsa = set_lo(k.tsa, value); break;
    case 0x1AC:
        check_irq(k.tsa, 1);
        g_ram[k.tsa] = static_cast<std::uint16_t>(value);
        changed(k.tsa, 1);
        k.tsa = (k.tsa + 1) & kRamMask;
        break;
    case 0x1B0:
        k.admas = static_cast<std::uint16_t>(value);
        if (!value) k.input_count = k.input_read = 0;
        break;
    case 0x340:
        for (int i = 0; i < 16; ++i) k.voices[i].end = false;
        break;
    case 0x342:
        for (int i = 16; i < 24; ++i) k.voices[i].end = false;
        break;
    default: break;
    }
}

std::uint16_t *master_reg(int core, std::uint32_t off) {
    Core &k = g_cores[core];
    switch (off) {
    case 0x0: return &k.mvol[0];
    case 0x2: return &k.mvol[1];
    case 0x4: return &k.evol[0];
    case 0x6: return &k.evol[1];
    case 0x8: return &k.avol[0];
    case 0xA: return &k.avol[1];
    case 0xC: return &k.bvol[0];
    case 0xE: return &k.bvol[1];
    default: return nullptr;
    }
}

std::uint32_t read_global(std::uint32_t off) {
    switch (off) {
    case 0x7C0: return g_spdif_out;
    case 0x7C2: return (g_cores[0].irq ? 4u : 0u) | (g_cores[1].irq ? 8u : 0u);
    case 0x7C6: return g_spdif_mode;
    case 0x7C8: return g_spdif_media;
    default: return 0;
    }
}

void write_global(std::uint32_t off, std::uint32_t value) {
    switch (off) {
    case 0x7C0: g_spdif_out = static_cast<std::uint16_t>(value); break;
    case 0x7C6: g_spdif_mode = static_cast<std::uint16_t>(value); break;
    case 0x7C8: g_spdif_media = static_cast<std::uint16_t>(value); break;
    default: break;
    }
}

}

void run_thread() {
    gs::queue::role() = gs::queue::Role::Sound;
    g_to_play.start(512u << 10);
    g_to_play.patient(8);
    g_playing.store(true);
    for (;;) {
        gs::queue::Header h;
        const std::uint8_t *payload;
        if (!g_to_play.peek(h, payload)) {
            g_to_play.wait_for_work(-1);
            continue;
        }
        if (h.type == gs::queue::kGif) {
            {
                PS2_SPAN(g_sound, kSound);
                play(payload);
            }
            static std::uint32_t batches = 0;
            if (++batches % 13 == 0) PS2_SPAN_NEXT(g_sound, 31);
        } else if (h.type == gs::queue::kSoundData) std::memcpy(&g_heard[h.arg0], payload, h.arg1 * 2);
        else {
            g_caught_up.fetch_add(1);
            gs::queue::notify(g_caught_up);
        }
        g_to_play.pop(h);
    }
}

void frame_over() {
    if (g_playing.load(std::memory_order_acquire)) g_to_play.announce();
}

void reset() {
    catch_up();
    std::memset(g_sounding, 0, sizeof g_sounding);
    kernel::register_job(kernel::kJobSpuTick, [](const kernel::Job &) { tick(); });
    std::fill(g_ram.begin(), g_ram.end(), 0);
    std::fill(g_heard.begin(), g_heard.end(), 0);
    for (Core &k : g_cores) k = Core{};
    std::memset(g_block_end, 0, sizeof g_block_end);
    g_spdif_out = g_spdif_mode = g_spdif_media = 0;
    g_audio.clear();
    g_record = std::getenv("PS2_DUMP_AUDIO") != nullptr;
    g_next_tick = 0;
    g_tick_pending = false;
}

std::uint16_t *ram() { return g_ram.data(); }

std::uint32_t read(std::uint32_t a, unsigned size) {
    keep_ticking();
    const std::uint32_t off = a & 0x7FEu;
    std::uint32_t value = 0;
    if (off < 0x760u) value = read_core((off & 0x400u) ? 1 : 0, off & 0x3FEu);
    else if (off < 0x7B0u) {
        if (const std::uint16_t *reg = master_reg((off - 0x760u) / 0x28, (off - 0x760u) % 0x28)) value = *reg;
    } else value = read_global(off);
    if (size == 4) value |= read(a + 2, 2) << 16;
    return value;
}

void write(std::uint32_t a, std::uint32_t v, unsigned size) {
    keep_ticking();
    if (size == 4) {
        write(a, v & 0xFFFFu, 2);
        write(a + 2, v >> 16, 2);
        return;
    }
    const std::uint32_t off = a & 0x7FEu;
    v &= 0xFFFFu;
    if (off < 0x760u) write_core((off & 0x400u) ? 1 : 0, off & 0x3FEu, v);
    else if (off < 0x7B0u) {
        if (std::uint16_t *reg = master_reg((off - 0x760u) / 0x28, (off - 0x760u) % 0x28)) *reg = static_cast<std::uint16_t>(v);
    } else write_global(off, v);
}

void dma(int core, std::uint32_t madr, std::uint32_t words, bool to_spu, int channel) {
    keep_ticking();
    Core &k = g_cores[core];
    if (to_spu && (k.admas & (1u << core))) {
        k.transfers.push_back(Transfer{madr, words * 4, channel});
        feed_input(core);
        return;
    }
    const std::uint32_t halfwords = words * 2;
    if (to_spu) check_irq(k.tsa, halfwords);
    for (std::uint32_t i = 0; i < halfwords; ++i) {
        std::uint16_t *spu = &g_ram[(k.tsa + i) & kRamMask];
        std::uint8_t *iop = ram_ptr(madr + i * 2);
        if (to_spu) std::memcpy(spu, iop, 2);
        else std::memcpy(iop, spu, 2);
    }
    if (to_spu) changed(k.tsa, halfwords);
    k.tsa = (k.tsa + halfwords) & kRamMask;
    if (channel >= 0) kernel::schedule(kernel::now() + 64 + words / 4, kernel::Job{kernel::kJobDmaDone, static_cast<std::uint32_t>(channel)});
}

void stop_dma(int core) { g_cores[core].transfers.clear(); }

void set_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { g_sink = std::move(sink); }

void dump_voices() {
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 24; ++i) {
            const Voice &v = g_cores[c].voices[i];
            if (v.phase == kOff && !v.end) continue;
            const std::uint16_t header = g_ram[v.block[0] & kRamMask];
            std::fprintf(stderr, "[spu2] core %d voice %d phase %d ssa 0x%05X lsax 0x%05X block 0x%05X flags %X next 0x%05X pitch 0x%04X env %d end %d\n", c, i,
                         static_cast<int>(v.phase), v.ssa, v.lsax, v.block[0], header >> 8, v.next, v.pitch, v.env.level, v.end ? 1 : 0);
        }
}

void dump_audio(const char *path) {
    catch_up();
    std::FILE *f = std::fopen(path, "wb");
    if (!f) return;
    const std::uint32_t bytes = static_cast<std::uint32_t>(g_audio.size() * 2);
    const std::uint32_t header[] = {0x46464952u, 36 + bytes, 0x45564157u, 0x20746D66u, 16,         0x00020001u,
                                    48000,       48000 * 4,  0x00100004u, 0x61746164u, bytes};
    std::fwrite(header, 4, sizeof header / 4, f);
    std::fwrite(g_audio.data(), 2, g_audio.size(), f);
    std::fclose(f);
}

}

namespace ps2::iop::spu2 {

void state(ps2::state::Stream &s) {
    catch_up();
    s.tag("spu2");
    s.vec(g_ram);
    if (s.loading()) g_heard = g_ram;
    for (Core &k : g_cores) {
        Sounding(&sounding)[24] = g_sounding[&k - g_cores];
        for (int i = 0; i < 24; ++i) {
            std::memcpy(k.voices[i].buffer, sounding[i].buffer, sizeof sounding[i].buffer);
            k.voices[i].s1 = sounding[i].s1;
            k.voices[i].s2 = sounding[i].s2;
        }
        s.pod(k.voices);
        if (s.loading())
            for (const Voice &v : k.voices) {
                for (int i = 0; i < 2; ++i) g_block_end[&k - g_cores][&v - k.voices][i] = (g_ram[v.block[i] & kRamMask] >> 8) & 1u;
                Sounding &o = sounding[&v - k.voices];
                std::memcpy(o.buffer, v.buffer, sizeof o.buffer);
                o.s1 = v.s1;
                o.s2 = v.s2;
            }
        s.pod(k.attr);
        s.pod(k.admas);
        s.pod(k.irqa);
        s.pod(k.tsa);
        s.pod(k.mvol);
        s.pod(k.bvol);
        s.pod(k.avol);
        s.pod(k.evol);
        s.pod(k.irq);
        s.pod(k.input);
        s.pod(k.input_read);
        s.pod(k.input_count);
        s.deque(k.transfers, [&s](Transfer &t) {
            s.pod(t.madr);
            s.pod(t.bytes);
            s.pod(t.channel);
        });
        s.pod(k.regs);
    }
    s.pod(g_spdif_out);
    s.pod(g_spdif_mode);
    s.pod(g_spdif_media);
    s.pod(g_next_tick);
    s.pod(g_tick_pending);
}

}
