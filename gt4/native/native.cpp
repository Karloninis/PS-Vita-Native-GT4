#include "functions.hpp"

#include <algorithm>

#ifdef PS2_FAST_FLOAT
#include <arm_neon.h>
#endif

namespace gen {
namespace {

constexpr u32 kContext = 0x70002000u;
enum : u32 { kList = 504, kDirty = 472, kSent = 480, kMay = 488, kMaterial = 540 };

PS2_EE_INLINE void noted(const u8 *from, u32 bytes) {
    u8 *const notes = RAM - kNotesBefore;
    for (u32 n = note_of(from), last = note_of(from + bytes - 1);; n = (n + 1) & (kNotes - 1)) {
        notes[n] = 1;
        if (n == last) break;
    }
}

PS2_EE_INLINE u8 *registers(u8 *to, u32 mask, const u8 *numbers, const u8 *values) {
    while (mask) {
        const u32 n = (u32)__builtin_ctz(mask);
        mask &= mask - 1;
        const u32 low = LD32(values + n * 8), high = LD32(values + n * 8 + 4), number = numbers[n];
        ram32 *const w = (ram32 *)to;
        w[0] = low, w[1] = high, w[2] = number, w[3] = 0;
        to += 16;
    }
    return to;
}
PS2_EE_INLINE s32 cost_of(u32 mask) { return 11 * (mask ? 32 - __builtin_clz(mask) : 1) + 2; }

PS2_EE_INLINE u32 send_registers(u8 *x, u8 *to, s32 &cost) {
    const u64 dirty = LD64(x + kDirty), now = dirty & LD64(x + kMay);
    if (!now) {
        cost += 9;
        return 0;
    }
    *(ram64 *)(x + kDirty) = dirty & ~now;
    *(ram64 *)(x + kSent) = LD64(x + kSent) | now;
    const u32 general = (u32)(now >> 32) & 1023u, first = (u32)now & 8191u, second = (u32)(now >> 16) & 8191u;
    u8 *const from = to;
    if (general) cost += 28 + cost_of(general), to = registers(to, general, RAM + 0x62A040, x + 288);
    if (first) cost += 9 + cost_of(first), to = registers(to, first, RAM + 0x62A050, x + 368);
    if (second) cost += 10 + cost_of(second), to = registers(to, second, RAM + 0x62A060, x + 368);
    cost += 9;
    return (u32)(to - from) >> 4;
}

PS2_EE_INLINE bool list_registers(u8 *x, u32 place, s32 &cost) {
    const u32 at = LD32(x + kList);
    if (at >= RAMSIZE - 1024u) return false;
    u8 *const list = RAM + at;
    const u32 n = send_registers(x, list + 32, cost);
    ram32 *const w = (ram32 *)list;
    w[0] = (n + 1) | 0x10000000u, w[1] = 0, w[2] = 0, w[3] = (n + 1) << 16 | 0x6C00C000u | place;
    w[4] = n | 0x8000u, w[5] = 0x10000000u, w[6] = 0xE, w[7] = 0;
    noted(list, 32 + 16 * n);
    *(ram32 *)(x + kList) = at + 32 + 16 * n;
    cost += 42;
    return true;
}

struct Mesh {
    const u8 *vertices, *triangles, *cells, *cuts;
    u8 *result;
    F limit;
    s32 cost;
    bool lost;
};
struct Line { F from[3], to[3], box[6]; };
#define CROSS(to, a, b) const F to##0 = FSUB(FMUL(a##1, b##2), FMUL(a##2, b##1)), to##1 = FSUB(FMUL(a##2, b##0), FMUL(a##0, b##2)), to##2 = FSUB(FMUL(a##0, b##1), FMUL(a##1, b##0))
#define DOT(a, b) FADD(FADD(FMUL(a##0, b##0), FMUL(a##1, b##1)), FMUL(a##2, b##2))
#define LESS(to, p, o) const F to##0 = FSUB(LDF(p), o##0), to##1 = FSUB(LDF(p + 4), o##1), to##2 = FSUB(LDF(p + 8), o##2)

PS2_EE_INLINE bool meets(Mesh &m, const Line &l, u32 cell) {
    const u8 *const list = m.cells + cell * 16;
    s32 left = (s16)LD16(list), cost = 27;
    if (left <= 0) {
        m.cost += cost;
        return false;
    }
    const u32 numbers_at = LD32(list + 8);
    if (numbers_at >= RAMSIZE - 0x10000u) {
        m.lost = true;
        return true;
    }
    const u8 *const vertices = m.vertices, *const triangles = m.triangles, *numbers = RAM + numbers_at;
    const F nought = ASF(0u), o0 = l.from[0], o1 = l.from[1], o2 = l.from[2];
    const F d0 = FSUB(l.to[0], o0), d1 = FSUB(l.to[1], o1), d2 = FSUB(l.to[2], o2);
    F nearest = m.limit, g0 = nought, g1 = nought, g2 = nought, wa = nought, wb = nought, wc = nought;
    s32 found = -1;
    do {
        const u32 number = LD16(numbers);
        numbers += 2;
        const u8 *const t = triangles + number * 12, *const a = vertices + LD16(t) * 16, *const b = vertices + LD16(t + 2) * 16, *const c = vertices + LD16(t + 4) * 16;
        cost += 171;
        LESS(a, a, o);
        LESS(b, b, o);
        CROSS(p, d, a);
        const F one = DOT(b, p);
        if (FLT(nought, one)) continue;
        cost += 32;
        LESS(c, c, o);
        const F two = DOT(c, p);
        if (FLT(two, nought)) continue;
        cost += 49;
        CROSS(q, b, c);
        const F three = DOT(d, q);
        if (FLT(nought, three)) continue;
        cost += 73;
        const F va0 = LDF(a), va1 = LDF(a + 4), va2 = LDF(a + 8);
        LESS(e, b, va);
        LESS(f, c, va);
        CROSS(n, e, f);
        const F along = DOT(n, d);
        F far = nought;
        if (!FEQ(along, nought)) {
            cost += 20;
            far = DOT(n, a);
            if (FLT(nought, far) || FLT(far, along)) continue;
            far = FDIV(far, along);
        }
        if (!FLT(far, nearest)) continue;
        nearest = far, wa = one, wb = FNEG(two), wc = three, found = (s32)number;
        g0 = n0, g1 = n1, g2 = n2;
    } while (--left);
    m.cost += cost;
    if (found < 0) return false;

    m.cost += 3 * 69 + 92 + 12;
    u8 *const r = m.result;
    const u8 *const t = triangles + (u32)found * 12, *const a = vertices + LD16(t) * 16, *const b = vertices + LD16(t + 2) * 16, *const c = vertices + LD16(t + 4) * 16;
    const F from[3] = {o0, o1, o2}, along[3] = {d0, d1, d2};
    for (u32 k = 0; k < 3; ++k) {
        const F at = FADD(FMUL(along[k], nearest), from[k]), u = LDF(a + 4 * k), v = LDF(b + 4 * k), w = LDF(c + 4 * k);
        F least, most;
        if (FLT(u, v)) least = FMIN(u, w), most = FMAX(v, w);
        else most = FMAX(u, w), least = FMIN(v, w);
        const F lower = FMIN(most, at);
        SSF(r + 4 * k, FMAX(least, lower));
    }
    *(ram16 *)(r + 46) = (u16)cell, *(ram16 *)(r + 44) = (u16)found;
    *(ram32 *)(r + 12) = LD8(t + 6) & 31u, *(ram32 *)(r + 16) = LD8(t + 7);
    const F unit = ASF(0x3F800000u), sum = FADD(FADD(wa, wc), wb);
    const F length = FRSQRT(unit, FADD(FADD(FMUL(g0, g0), FMUL(g1, g1)), FMUL(g2, g2)));
    const auto between = [&](u32 x, u32 y, u32 z, F all) {
        const F first = FDIV(ITOF(ASF(x)), all), second = FDIV(ITOF(ASF(y)), all), third = FDIV(ITOF(ASF(z)), all);
        const F more = FDIV(FADD(FMUL(FSUB(second, first), wb), FMUL(FSUB(third, first), wa)), sum);
        const F low = FMAX(FADD(first, more), nought);
        return FMIN(low, unit);
    };
    SSF(r + 20, between(LD8(a + 14), LD8(b + 14), LD8(c + 14), ASF(0x437F0000u)));
    SSF(r + 24, between(LD8(a + 15) & 127u, LD8(b + 15) & 127u, LD8(c + 15) & 127u, ASF(0x42FE0000u)));
    const F p0 = FMUL(g0, length), p1 = FMUL(g1, length), p2 = FMUL(g2, length), v0 = LDF(a), v1 = LDF(a + 4), v2 = LDF(a + 8);
    SSF(r + 28, p0);
    SSF(r + 32, p1);
    SSF(r + 36, p2);
    SSF(r + 40, FNEG(DOT(p, v)));
    noted(r, 48);
    return true;
}

bool goes(Mesh &m, Line l, u32 cut, s32 depth, u32 cell) {
    while (depth >= 0) {
        const u32 how = LD8(m.cuts + cut), axis = how >> 6, above = 1u << depth;
        if (axis == 3) {
            m.lost = true;
            return true;
        }
        const F unit = ASF(0x3F800000u), nought = ASF(0u), part = FMUL(FADD(ITOF(ASF(how & 63u)), ASF(0x3F000000u)), ASF(0x3C800000u));
        F &low = l.box[axis], &high = l.box[3 + axis];
        const F rest = FSUB(unit, part), upper = FMUL(high, part), lower = FMUL(low, rest), middle = FADD(lower, upper);
        const F begin = l.from[axis], end = l.to[axis], before = FSUB(begin, middle), after = FSUB(end, middle);
        const bool below = FLT(before, nought);
        --depth, cell <<= 1;
        m.cost += 59 + 16;
        if (!FLT(FMUL(before, after), nought)) [[likely]] {
            if (below) high = middle, ++cut;
            else low = middle, cut += above, ++cell;
            continue;
        }
        const F whole = FDIV(unit, FSUB(end, begin)), u = FMUL(FSUB(middle, begin), whole), v = FMUL(after, whole);
        Line first = l;
        for (u32 k = 0; k < 3; ++k) first.to[k] = FADD(FMUL(v, l.from[k]), FMUL(u, l.to[k]));
        first.to[axis] = middle;
        m.cost += 83 + (below ? 10 : 31);
        (below ? first.box[3 + axis] : first.box[axis]) = middle;
        if (goes(m, first, below ? cut + 1 : cut + above, depth, below ? cell : cell + 1)) {
            m.cost -= 59;
            return true;
        }
        for (u32 k = 0; k < 3; ++k) l.from[k] = first.to[k];
        if (below) low = middle, cut += above, ++cell;
        else high = middle, ++cut;
    }
    m.cost += 25 + 16;
    return meets(m, l, cell);
}
}

bool native_voices(u32 at, u32 low, u32 high, u32 least, s32 &cost) {
    if (at >= RAMSIZE - 48u * 224u || least >= RAMSIZE - 16u) return false;
    const u8 *voice = RAM + at;
    u8 *const found = RAM + least;
    u32 which = LD32(found);
    s32 important = (s32)LD32(found + 4), old = (s32)LD32(found + 8), n = 0;
    bool any = false;
    for (int k = 0; k < 48; ++k, voice += 224) {
        n += 3;
        if (!((LD32(voice) & low) | (LD32(voice + 4) & high))) continue;
        n += 26;
        const s32 i = (s32)LD32(voice + 52), o = (s32)LD32(voice + 20);
        if (i > important || (i == important && o < old)) continue;
        which = at + (u32)k * 224u, important = i, old = o, any = true;
    }
    if (any) {
        NOTE(found);
        SS32(found + 8, (u32)old);
        SS32(found, which);
        SS32(found + 4, (u32)important);
    }
    cost += n;
    return true;
}

#ifdef CHECK_NATIVE
#define NATIVE(name) static s32 name##_([[maybe_unused]] u32 back)
#else
#define NATIVE(name) s32 name([[maybe_unused]] u32 back)
#endif

NATIVE(native_registers) {
    const u32 to = LDL(CPU.r[4].w), mask = LDL(CPU.r[5].w), numbers = LDL(CPU.r[6].w), values = LDL(CPU.r[7].w);
    if (LDH(CPU.r[5].w) || to >= RAMSIZE - 1024u || numbers >= RAMSIZE - 64u || values < kContext || values >= kContext + 0x1E00u) return 0;
    u8 *const from = RAM + to, *const end = registers(from, mask, RAM + numbers, SPR + (values - 0x70000000u));
    if (end != from) noted(from, (u32)(end - from));
    STN(CPU.r[2].w, to + (u32)(end - from));
    STN(CPU.r[4].w, to + (u32)(end - from));
    return cost_of(mask);
}

NATIVE(native_send_registers) {
    const u32 to = LDL(CPU.r[5].w);
    if (LDL(CPU.r[4].w) != kContext || to >= RAMSIZE - 1024u) return 0;
    s32 cost = 0;
    const u32 n = send_registers(SPR + 0x2000, RAM + to, cost);
    if (n) noted(RAM + to, 16 * n);
    STN(CPU.r[2].w, n);
    STN(CPU.r[31].w, back);
    return cost;
}

NATIVE(native_list_registers) {
    if (LDL(CPU.r[4].w) != kContext) return 0;
    s32 cost = 0;
    if (!list_registers(SPR + 0x2000, LDL(CPU.r[5].w), cost)) return 0;
    STN(CPU.r[31].w, back);
    return cost;
}

NATIVE(native_voice) {
    constexpr u32 kVoices = 0x00650500u, kLock = 0x00655340u;
    const s32 wanted = (s32)LDL(CPU.r[4].w);
    const u8 *voice = RAM + kVoices;
    for (int k = 0; k < 48; ++k, voice += 52)
        if (!LD32(voice + 20) || (s32)LD32(voice + 36) < wanted) return 0;
    if (!LD32(RAM + kLock)) {
        const u32 on = CPU.cop0[12] >> 16 & 1u;
        if (LD32(RAM + kLock + 4) != on) ST32(RAM + kLock + 4, on);
    }
    STN(CPU.r[2].w, 0);
    STN(CPU.r[31].w, back);
    return 1314;
}

NATIVE(native_geometry) {
    if (LDL(CPU.r[5].w) != kContext || BUDGET < 1000) return 0;
    u8 *const x = SPR + 0x2000;
    const u32 at = LDL(CPU.r[4].w);
    if (at >= RAMSIZE - 0x1000u) return 0;
    const u8 *const piece = RAM + at;
    u32 left = LD16(piece + 10);
    const u32 program_at = LD32(x + 20);
    if (!left || !program_at) {
        STN(CPU.r[31].w, back);
        return 20;
    }
    if (LD8(piece + 9) & 128u || LD32(x + kList) >= RAMSIZE - 0x8000u) return 0;
    const s32 budget = BUDGET;
    BUDGET = 0x40000000;
    s32 cost = 20;
    bool gone = false;
    const auto call = [&](u32 (*f)(u32), u32 from) {
        STN(CPU.r[4].w, kContext);
        if (f(from)) gone = true;
    };
    if (LD8(x)) cost += 25, call(f_0049E480, 0x0049D38Cu);
    const u32 wants = LD8(piece + 8);
    if (wants) {
        cost += 5;
        STN(CPU.r[5].w, at);
        call(f_0049D080, 0x0049D3A0u);
    }
    u32 program = LD32(x + 20);
    const F scale = LDF(piece + 4);
    if (!LD8(x + 3) || !FEQ(LDF(x + 32), scale)) {
        cost += 14;
        STN(CPU.r[5].w, 0xC1u);
        CPU.f[12] = BITS(scale);
        call(f_0049E548, 0x0049D3D8u);
        *(ram8 *)(x + 3) = 1;
        --program;
    }
    const u32 mask = LD8(piece + 9) & 64u ? 0x3F3F3F3Fu : 0xC0C0C0C0u;
    *(ram32 *)(x + 4128) = LD32(x + 4128) + LD16(piece + 12);
    *(ram32 *)(x + 4132) = LD32(x + 4132) + LD16(piece + 14);
    *(ram32 *)(x + 4136) = LD32(x + 4136) + left;
    *(ram32 *)(x + 64) = mask;
    u32 before = 0x20000000u, after = mask, extra = 2;
    for (const u8 *part = piece + 16; left; part += 8) {
        --left;
        u32 list = LD32(x + kList);
        ram32 *w = (ram32 *)(RAM + list);
        NOTE(w);
        w[0] = LD16(part + 4) | 0x30000000u, w[1] = LD32(part) & 0xFFFFFFFu, w[2] = before, w[3] = after;
        *(ram32 *)(x + kList) = list + 16;
        if (const u32 material = LD16(part + 6))
            if (const u32 target = LD32(x + kMaterial)) {
                cost += 8;
                STN(CPU.r[4].w, material);
                if (CALL(target, 0x0049D4CCu)) gone = true;
            }
        if (LD8(piece + 8)) {
            program += 60;
            cost += 7 + 51;
            const u32 wanted = LD8(piece + 8), kind = wanted & 31u, how = wanted >> 5;
            if (kind < 7) {
                cost += 18;
                if (kind == 4 || kind == 1) {
                    if (LD16(x + 72) & 7u) extra = 2;
                    if (extra == 2) {
                        CPU.f[12] = LD32(piece + 4);
                        if (kind == 4) cost += 9, call(f_0049EB90, 0x0049D20Cu);
                        else cost += 12, call(f_0049EA80, 0x0049D23Cu);
                    }
                }
            }
            if (extra && LD32(x + 48)) {
                --extra;
                u8 *const to = RAM + LD32(x + kList);
                NOTE(to);
                SSQ(to, LDQ(x + 48));
                *(ram32 *)(x + kList) = LD32(x + kList) + 16;
            }
            if (how < 3 && how) {
                const u32 here = LD32(x + kList);
                w = (ram32 *)(RAM + here);
                NOTE(w), NOTE(w + 7);
                w[0] = 0x10000001u, w[1] = 0, w[2] = 0x20000000u, w[3] = 0x3F3F3F3Fu, w[4] = 0x7001C0F2u, w[5] = LD32(x + 3120), w[6] = 0x20000000u, w[7] = LD32(x + 64);
                *(ram32 *)(x + kList) = here + 32;
            }
        }
        if (LD64(x + kDirty) & LD64(x + kMay)) {
            cost += 8;
            list_registers(x, 0xD9u, cost);
            program -= 5;
        }
        after = program | 0x14000000u;
        before = (LD32(x + 24) + LD32(x + 28)) | 0x4000000u;
        program = LD32(x + 20);
        cost += 9;
    }
    const u32 list = LD32(x + kList);
    ram32 *const w = (ram32 *)(RAM + list);
    NOTE(w);
    w[0] = 0x10000000u, w[1] = 0, w[2] = before, w[3] = after;
    *(ram32 *)(x + kList) = list + 16;
    cost += 0x40000000 - BUDGET;
    BUDGET = budget;
    STN(CPU.r[31].w, back);
    if (gone) STOP(0x0049D328u, "a function that cannot be left was left");
    return cost;
}

NATIVE(native_line) {
    const u32 at = LDL(CPU.r[4].w), result = LDL(CPU.r[5].w), box = LDL(CPU.r[6].w), from = LDL(CPU.r[7].w), to = LDL(CPU.r[8].w);
    if (at >= RAMSIZE - 256u || result >= RAMSIZE - 64u || box >= RAMSIZE - 64u || from >= RAMSIZE - 64u || to >= RAMSIZE - 64u) return 0;
    const u8 *const mesh = RAM + at;
    const u32 vertices = LD32(mesh + 116), triangles = LD32(mesh + 120), cells = LD32(mesh + 124), cuts = LD32(mesh + 128);
    if (vertices >= RAMSIZE - 4096u || triangles >= RAMSIZE - 4096u || cells >= RAMSIZE - 4096u || cuts >= RAMSIZE - 4096u) return 0;
    Mesh m{RAM + vertices, RAM + triangles, RAM + cells, RAM + cuts, RAM + result, LDF(RAM + 0x6A39F4), 0, false};
    Line l;
    for (u32 k = 0; k < 3; ++k) l.from[k] = LDF(RAM + from + 4 * k), l.to[k] = LDF(RAM + to + 4 * k);
    for (u32 k = 0; k < 6; ++k) l.box[k] = LDF(RAM + box + 4 * k);
    const bool met = goes(m, l, LDL(CPU.r[9].w), (s32)LDL(CPU.r[10].w), LDL(CPU.r[11].w));
    if (m.lost) return 0;
    STN(CPU.r[2].w, met ? 1u : 0u);
    STN(CPU.r[31].w, back);
    return m.cost;
}

#ifdef PS2_FAST_FLOAT
PS2_EE_INLINE uint32x4_t above(float32x4_t a, float32x4_t b) {
    uint32x4_t r;
    __asm__("vcgt.f32 %q0, %q1, %q2" : "=w"(r) : "w"(a), "w"(b));
    return r;
}
bool native_corners(const u8 *from, u32 count, u32 &any, u32 &all) {
    using V = float32x4_t;
    using U = uint32x4_t;
    Vu0Regs &v = CPU.vu0;
    const V a = vu::vec(v.vf[24]), b = vu::vec(v.vf[25]), c = vu::vec(v.vf[26]), d = vu::vec(v.vf[27]), again = vu::vec(v.vf[23]);
    const V unit = vdupq_n_f32(1.0f);
    U in_all = vdupq_n_u32(~0u), in_any = vdupq_n_u32(0);
    const U sign = vdupq_n_u32(0x80000000u);
    const auto outside = [sign](V x, V y, V z, V w) -> U {
        const V most = vreinterpretq_f32_s32(vsubq_s32(vreinterpretq_s32_f32(w), vshrq_n_s32(vreinterpretq_s32_f32(w), 31))), least = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(most), sign));
        U r = above(x, most);
        r = vsliq_n_u32(r, above(least, x), 1);
        r = vsliq_n_u32(r, above(y, most), 2);
        r = vsliq_n_u32(r, above(least, y), 3);
        r = vsliq_n_u32(r, above(z, most), 4);
        return vsliq_n_u32(r, above(least, z), 5);
    };
    const float *p = reinterpret_cast<const float *>(from), *const last = p + 3 * (count - 4);
    while (true) {
        const float32x4x3_t s = vld3q_f32(p);
#define ROW(half, n) vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(s.val[0], half(a), n), s.val[1], half(b), n), s.val[2], half(c), n), unit, half(d), n)
        const V x = ROW(vget_low_f32, 0), y = ROW(vget_low_f32, 1), z = ROW(vget_high_f32, 0), w = ROW(vget_high_f32, 1);
#undef ROW
        in_all = vandq_u32(in_all, outside(x, y, z, w));
        in_any = vorrq_u32(in_any, outside(vmulq_lane_f32(x, vget_low_f32(again), 0), vmulq_lane_f32(y, vget_low_f32(again), 1), vmulq_lane_f32(z, vget_high_f32(again), 0), vmulq_lane_f32(w, vget_high_f32(again), 1)));
        if (p == last) break;
        p = std::min(p + 12, last);
    }
    const uint32x2_t e = vand_u32(vget_low_u32(in_all), vget_high_u32(in_all)), f = vorr_u32(vget_low_u32(in_any), vget_high_u32(in_any));
    const uint32x2x2_t t = vtrn_u32(e, f);
    const u64 one = vget_lane_u64(vreinterpret_u64_u32(t.val[0]), 0), two = vget_lane_u64(vreinterpret_u64_u32(t.val[1]), 0);
    all &= (u32)one & (u32)two & 63u;
    any |= ((u32)(one >> 32) | (u32)(two >> 32)) & 63u;
    return true;
}
#else
bool native_corners(const u8 *, u32, u32 &, u32 &) { return false; }
#endif

#ifdef CHECK_NATIVE
}
#include <cstdio>
#include <cstdlib>
#include <vector>
namespace gen {
namespace {
thread_local bool g_inside = false;
s32 check(const char *name, s32 (*mine)(u32), u32 (*original)(u32), u32 back) {
    static thread_local std::vector<u8> before, after;
    constexpr u32 kAll = kHead + RAMSIZE, kPart = 1024;
    if (g_inside) return 0;
    static thread_local u32 asked = 0;
    static const u32 every = std::getenv("PS2_CHECK_EVERY") ? (u32)std::atoi(std::getenv("PS2_CHECK_EVERY")) : 1;
    if (++asked % every) return 0;
    u8 *const base = ps2::before(RAM, kHead);
    before.resize(kAll), after.resize(kAll);
    std::memcpy(before.data(), base, kAll);
    const Cpu cpu = CPU;
    u8 *const sp = HSP;
    const s32 budget = BUDGET, kMuch = 0x20000000;
    BUDGET = kMuch;
    const s32 n = mine(back);
    static thread_local u32 done = 0, left = 0, wrong = 0;
    if (!n) {
        ++left;
        BUDGET = budget;
        return 0;
    }
    const Cpu mine_cpu = CPU;
    const s32 mine_budget = BUDGET - n;
    for (u32 at = 0; at < kAll; at += kPart)
        if (std::memcmp(base + at, before.data() + at, kPart)) {
            std::memcpy(after.data() + at, base + at, kPart);
            std::memcpy(base + at, before.data() + at, kPart);
        } else std::memcpy(after.data() + at, before.data() + at, kPart);
    std::memcpy((void *)&CPU, &cpu, sizeof cpu);
    HSP = sp, BUDGET = kMuch;
    g_inside = true;
    const u32 r = original(back);
    g_inside = false;
    if (r) std::fprintf(stderr, "[native] %s: left in the middle\n", name);
    const auto say = [&](const char *what, u32 at, u32 a, u32 b) { if (++wrong < 60) std::fprintf(stderr, "[native] %s %u: %s %08X: %08X, should be %08X\n", name, done, what, at, a, b); };
    if (mine_budget != BUDGET) say("cycles", 0, (u32)(kMuch - mine_budget), (u32)(kMuch - BUDGET));
    const u32 stack = (u32)(sp - RAM);
    for (u32 at = 0; at < kAll; at += kPart) {
        if (!std::memcmp(base + at, after.data() + at, kPart)) continue;
        for (u32 k = at; k < at + kPart; k += 4) {
            u32 a, b;
            std::memcpy(&a, after.data() + k, 4), std::memcpy(&b, base + k, 4);
            if (a == b) continue;
            const u32 in = k - kHead;
            if (k < kNotes) {
                for (u32 m = 0; m < 4; ++m)
                    if (!after[k + m] && base[k + m] && !(k + m >= note_of(SPR) && k + m < note_of(SPR) + 0x6000 / kNoteSize)) say("not noted: number", k + m, 0, 1);
                continue;
            }
            if (k < kHead && k >= kHead - kCallsBefore && k < kHead - kPadBefore) continue;
            if (k >= kHead && in < stack && in >= stack - 8192) continue;
            say(k < kHead ? "scratchpad" : "memory", k < kHead ? k - (kHead - kPadBefore) : in, a, b);
        }
    }
    for (int k = 0; k < 32; ++k) {
        const bool kept = (k >= 16 && k <= 23) || (k >= 28 && k <= 31) || k == 2;
        if (kept && mine_cpu.r[k].w[0] != CPU.r[k].w[0] && !(k == 2 && original == f_0049D328) && !(k == 2 && original == f_0049E5F8)) say("register", (u32)k, mine_cpu.r[k].w[0], CPU.r[k].w[0]);
        if (k >= 20 && mine_cpu.f[k] != CPU.f[k]) say("float", (u32)k, mine_cpu.f[k], CPU.f[k]);
        for (int l = 0; l < 4; ++l)
            if (mine_cpu.vu0.vf[k].w[l] != CPU.vu0.vf[k].w[l]) say("vector", (u32)(k * 16 + l), mine_cpu.vu0.vf[k].w[l], CPU.vu0.vf[k].w[l]);
    }
    if (++done % 100 == 0) std::fprintf(stderr, "[native] %s: %u checked, %u wrong, %u left to the translation\n", name, done, wrong, left);
    const s32 cost = kMuch - BUDGET;
    BUDGET = budget;
    return cost;
}
}
s32 native_registers(u32 back) { return check("registers", native_registers_, f_004AB318, back); }
s32 native_send_registers(u32 back) { return check("send_registers", native_send_registers_, f_004AB350, back); }
s32 native_list_registers(u32 back) { return check("list_registers", native_list_registers_, f_0049E5F8, back); }
s32 native_geometry(u32 back) { return check("geometry", native_geometry_, f_0049D328, back); }
s32 native_voice(u32 back) { return check("voice", native_voice_, f_0055A5F0, back); }
s32 native_line(u32 back) { return check("line", native_line_, f_003E5BC8, back); }
#endif

}
