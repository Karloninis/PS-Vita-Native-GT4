#include "vu_kernels.hpp"

#ifdef __ARM_NEON

#include "hw.hpp"
#include "vu_micro.hpp"
#include "gs/models.hpp"
#include "gs/strips.hpp"
#include "ps2/vu_ops.hpp"

#include <arm_neon.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2::vu::kernels {

namespace {

using F = float32x4_t;
using U = uint32x4_t;

constexpr std::uint32_t kMost = 64;

inline F inverse(F w) {
    register F in asm("q0") = w;
    register F out asm("q1");
    const float one = 1.0f;
    asm("vdiv.f32 s4, %1, s0\n\tvdiv.f32 s5, %1, s1\n\tvdiv.f32 s6, %1, s2\n\tvdiv.f32 s7, %1, s3" : "=w"(out) : "t"(one), "w"(in));
    return out;
}

inline F real(F v) {
    const U bits = vreinterpretq_u32_f32(v), sign = vandq_u32(bits, vdupq_n_u32(0x80000000u));
    return vreinterpretq_f32_u32(vorrq_u32(vminq_u32(vbicq_u32(bits, vdupq_n_u32(0x80000000u)), vdupq_n_u32(0x7F7FFFFFu)), sign));
}

inline const float *qword(const std::uint8_t *mem, std::uint32_t q) { return reinterpret_cast<const float *>(mem + q * 16u); }
inline std::uint32_t word(const std::uint8_t *mem, std::uint32_t q, unsigned lane) {
    std::uint32_t v;
    std::memcpy(&v, mem + q * 16u + lane * 4u, 4);
    return v;
}
inline void put_bytes(std::uint8_t *to, U v) {
    const uint16x4_t h = vshrn_n_u32(v, 16);
    vst1_lane_u32(reinterpret_cast<std::uint32_t *>(to), vreinterpret_u32_u8(vshrn_n_u16(vcombine_u16(h, h), 8)), 0);
}
inline std::uint64_t bits_of(const std::uint8_t *bytes, std::uint8_t which) {
    const uint8x16_t weight = vreinterpretq_u8_u64(vdupq_n_u64(0x8040201008040201ull)), ask = vdupq_n_u8(which);
    const auto part = [&](int k) { return vandq_u8(vtstq_u8(vld1q_u8(bytes + k * 16), ask), weight); };
    const uint8x16_t a = part(0), b = part(1), c = part(2), d = part(3);
    const uint8x8_t ab = vpadd_u8(vpadd_u8(vget_low_u8(a), vget_high_u8(a)), vpadd_u8(vget_low_u8(b), vget_high_u8(b)));
    const uint8x8_t cd = vpadd_u8(vpadd_u8(vget_low_u8(c), vget_high_u8(c)), vpadd_u8(vget_low_u8(d), vget_high_u8(d)));
    return vget_lane_u64(vreinterpret_u64_u8(vpadd_u8(ab, cd)), 0);
}

inline std::uint64_t ones(std::uint32_t n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }

struct Room {
    float at[kMost / 4 + 1][16];
    float seen[kMost / 4 + 1][16];
    std::uint8_t sides[kMost + 16];
    std::uint8_t turned[kMost + 16];
};

template <bool Whole>
std::uint32_t place(const float *from, const Vu0Regs &r, Room &room, std::uint32_t count) {
    const F c0 = vld1q_f32(r.vf[28].f), c1 = vld1q_f32(r.vf[29].f), c2 = vld1q_f32(r.vf[30].f), c3 = vld1q_f32(r.vf[31].f);
    for (std::uint32_t k = 0, g = 0; k < count; k += 4, ++g, from += 16) {
        const float32x4x4_t v = vld4q_f32(from);
        F a = v.val[0], b = v.val[1], c = v.val[2];
        if (Whole) a = vcvtq_f32_s32(vreinterpretq_s32_f32(a)), b = vcvtq_f32_s32(vreinterpretq_s32_f32(b)), c = vcvtq_f32_s32(vreinterpretq_s32_f32(c));
        F x = vmulq_lane_f32(a, vget_low_f32(c0), 0), y = vmulq_lane_f32(a, vget_low_f32(c0), 1), z = vmulq_lane_f32(a, vget_high_f32(c0), 0), w = vmulq_lane_f32(a, vget_high_f32(c0), 1);
        x = vmlaq_lane_f32(x, b, vget_low_f32(c1), 0), y = vmlaq_lane_f32(y, b, vget_low_f32(c1), 1), z = vmlaq_lane_f32(z, b, vget_high_f32(c1), 0), w = vmlaq_lane_f32(w, b, vget_high_f32(c1), 1);
        x = vmlaq_lane_f32(x, c, vget_low_f32(c2), 0), y = vmlaq_lane_f32(y, c, vget_low_f32(c2), 1), z = vmlaq_lane_f32(z, c, vget_high_f32(c2), 0), w = vmlaq_lane_f32(w, c, vget_high_f32(c2), 1);
        x = vaddq_f32(x, vdupq_lane_f32(vget_low_f32(c3), 0)), y = vaddq_f32(y, vdupq_lane_f32(vget_low_f32(c3), 1));
        z = vaddq_f32(z, vdupq_lane_f32(vget_high_f32(c3), 0)), w = vaddq_f32(w, vdupq_lane_f32(vget_high_f32(c3), 1));
        float *const to = room.at[g];
        vst1q_f32(to, x), vst1q_f32(to + 4, y), vst1q_f32(to + 8, z), vst1q_f32(to + 12, w);
        const F plus = vabsq_f32(w), minus = vnegq_f32(plus);
        U f = vcgtq_f32(x, plus);
        f = vsriq_n_u32(f, vcgtq_f32(minus, x), 1);
        f = vsriq_n_u32(f, vcgtq_f32(y, plus), 2);
        f = vsriq_n_u32(f, vcgtq_f32(minus, y), 3);
        f = vsriq_n_u32(f, vcgtq_f32(z, plus), 4);
        f = vsriq_n_u32(f, vcgtq_f32(minus, z), 5);
        put_bytes(room.sides + k, f);
    }
    vst1q_u8(room.sides + count, vdupq_n_u8(0xFF));
    uint8x16_t all = vld1q_u8(room.sides);
    for (std::uint32_t k = 16; k < count; k += 16) all = vandq_u8(all, vld1q_u8(room.sides + k));
    uint8x8_t both = vand_u8(vget_low_u8(all), vget_high_u8(all));
    both = vand_u8(both, vreinterpret_u8_u32(vrev64_u32(vreinterpret_u32_u8(both))));
    const std::uint32_t four = vget_lane_u32(vreinterpret_u32_u8(both), 0), two = four & (four >> 16);
    return two & (two >> 8) & 0xFCu;
}

template <bool Limits>
void look(const Vu0Regs &r, Room &room, std::uint32_t count) {
    const F limit = real(vld1q_f32(r.vf[24].f)), zero = vdupq_n_f32(0);
    F px0 = zero, py0 = zero, dx0 = zero, dy0 = zero;
    for (std::uint32_t k = 0, g = 0; k < count; k += 4, ++g) {
        const float *const from = room.at[g];
        F x = vld1q_f32(from), y = vld1q_f32(from + 4), z = vld1q_f32(from + 8);
        const F q = inverse(vld1q_f32(from + 12));
        if (Limits) x = vminq_f32(x, vdupq_lane_f32(vget_low_f32(limit), 0)), y = vminq_f32(y, vdupq_lane_f32(vget_low_f32(limit), 1)), z = vminq_f32(z, vdupq_lane_f32(vget_high_f32(limit), 0));
        x = vmulq_f32(x, q), y = vmulq_f32(y, q), z = vmulq_f32(z, q);
        float *const to = room.seen[g];
        vst1q_f32(to, x), vst1q_f32(to + 4, y), vst1q_f32(to + 8, z), vst1q_f32(to + 12, q);
        const F dx = vsubq_f32(vextq_f32(px0, x, 3), x), dy = vsubq_f32(vextq_f32(py0, y, 3), y);
        const F cross = vmlsq_f32(vmulq_f32(vextq_f32(dx0, dx, 3), dy), dx, vextq_f32(dy0, dy, 3));
        put_bytes(room.turned + k, vsriq_n_u32(vcleq_f32(cross, zero), vcgeq_f32(cross, zero), 1));
        px0 = x, py0 = y, dx0 = dx, dy0 = dy;
    }
}

struct Finish {
    F scale, base;
    float32x2_t limit;
};

template <bool Whole>
inline void write(std::uint32_t *to, const Finish &f, const float *at, const float *seen, const float *coordinates, const std::uint32_t *colours) {
    const F q = vld1q_f32(seen + 12);
    const U x = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmlaq_lane_f32(vdupq_lane_f32(vget_low_f32(f.base), 0), vld1q_f32(seen), vget_low_f32(f.scale), 0), 4));
    const U y = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmlaq_lane_f32(vdupq_lane_f32(vget_low_f32(f.base), 1), vld1q_f32(seen + 4), vget_low_f32(f.scale), 1), 4));
    const U z = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmlaq_lane_f32(vdupq_lane_f32(vget_high_f32(f.base), 0), vld1q_f32(seen + 8), vget_high_f32(f.scale), 0), 4));
    const F pw = vmulq_f32(vminq_f32(vld1q_f32(at + 12), vdupq_lane_f32(f.limit, 0)), q);
    const U w = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmlaq_lane_f32(vdupq_lane_f32(vget_high_f32(f.base), 1), pw, vget_high_f32(f.scale), 1), 4));
    const uint32x4x4_t c = vld4q_u32(colours);
    uint32x4x4_t a;
    a.val[0] = vsliq_n_u32(x, y, 16);
    a.val[1] = vreinterpretq_u32_f32(vcvtq_f32_u32(vshrq_n_u32(vshlq_n_u32(z, 4), 8)));
    a.val[2] = vsliq_n_u32(vsliq_n_u32(vsliq_n_u32(c.val[0], c.val[1], 8), c.val[2], 16), c.val[3], 24);
    const float32x4x4_t st = vld4q_f32(coordinates);
    const F s = Whole ? vcvtq_n_f32_s32(vreinterpretq_s32_f32(st.val[0]), 12) : st.val[0], t = Whole ? vcvtq_n_f32_s32(vreinterpretq_s32_f32(st.val[1]), 12) : st.val[1];
    a.val[3] = vreinterpretq_u32_f32(vmulq_f32(s, q));
    uint32x4x3_t b;
    b.val[0] = vreinterpretq_u32_f32(vmulq_f32(t, q));
    b.val[1] = vreinterpretq_u32_f32(q);
    b.val[2] = vshrq_n_u32(vshlq_n_u32(w, 20), 24);
    vst4q_lane_u32(to, a, 0), vst3q_lane_u32(to + 4, b, 0);
    vst4q_lane_u32(to + 7, a, 1), vst3q_lane_u32(to + 11, b, 1);
    vst4q_lane_u32(to + 14, a, 2), vst3q_lane_u32(to + 18, b, 2);
    vst4q_lane_u32(to + 21, a, 3), vst3q_lane_u32(to + 25, b, 3);
}

bool far_out(const Vu0Regs &r, const Room &room, std::uint32_t first) {
    const float *const allowed = r.vf[23].f;
    for (std::uint32_t k = first; k < first + 3; ++k) {
        const float *const p = room.at[k / 4] + k % 4;
        const float w = std::fabs(p[12] * allowed[3]);
        if (std::fabs(p[0] * allowed[0]) > w || std::fabs(p[4] * allowed[1]) > w || std::fabs(p[8] * allowed[2]) > w) return true;
    }
    return false;
}

void convert(std::uint8_t *mem, std::uint32_t top, std::uint32_t count) {
    for (std::uint32_t k = 0; k < count; ++k) {
        std::uint8_t *const p = mem + (top + k) * 16, *const t = p + 64 * 16;
        const int32x4_t v = vld1q_s32(reinterpret_cast<const std::int32_t *>(p)), c = vld1q_s32(reinterpret_cast<const std::int32_t *>(t));
        vst1q_s32(reinterpret_cast<std::int32_t *>(p), vsetq_lane_s32(vgetq_lane_s32(v, 3), vreinterpretq_s32_f32(vcvtq_f32_s32(v)), 3));
        vst1_s32(reinterpret_cast<std::int32_t *>(t), vreinterpret_s32_f32(vcvt_n_f32_s32(vget_low_s32(c), 12)));
    }
}

template <bool Whole>
bool batch(Vu0Regs &r, std::uint8_t *mem, std::uint32_t top) {
    if (top + 242 > 1024 || !gs::strips::on()) return false;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool off = std::getenv("PS2_NO_KERNELS") != nullptr;
    if (off) return false;
#endif
    const std::uint32_t tag = top + 192, low = word(mem, tag, 0), high = word(mem, tag, 1), total = low & 0x7FFFu, prim = (high >> 15) & 0x7FFu;
    if ((high >> 26) != (3u << 2) || !((high >> 14) & 1u) || (prim & 15u) != 12u || (word(mem, tag, 2) & 0xFFFu) != 0x412u || total < 3 || total > kMost) return false;
    const std::uint32_t strips = word(mem, top + 64, 3) & 0xFFFFu;
    if (!strips || strips > kMost / 3) return false;
    std::uint64_t ends = 0, odd = 0;
    std::uint32_t sum = 0;
    for (std::uint32_t s = 0; s < strips; ++s) {
        const std::uint32_t l = word(mem, top + 65 + s, 3) & 0xFFFFu, n = l / 3u + 2u;
        if (l % 3u || n < 3 || sum + n > total) return false;
        const std::uint64_t mine = ones(n);
        ends |= (mine & ~3ull) << sum;
        odd |= (mine & 0xAAAAAAAAAAAAAAAAull) << sum;
        sum += n;
    }
    if (sum != total) return false;

    Room room;
    if (place<Whole>(qword(mem, top), r, room, total)) {
        if (r.vi[14]) vu::kick(1, r.vi[14]);
        return true;
    }
    const float *const limit = r.vf[24].f;
    const auto open = [&](int k) { std::uint32_t v; std::memcpy(&v, limit + k, 4); return v >= 0x7F7FFFFFu && v < 0x80000000u; };
    if (open(0) && open(1) && open(2)) look<false>(r, room, total); else look<true>(r, room, total);

    const std::uint64_t outside = bits_of(room.sides, 0xFCu), forth = bits_of(room.turned, 0x80u), back = bits_of(room.turned, 0x40u);
    const std::uint64_t turned = (forth & ~odd) | (back & odd);
    std::uint64_t doubtful = ends & (outside | outside << 1 | outside << 2), shown = ends & ~doubtful & ~turned;
    bool ready = false;
    while (doubtful) {
        const std::uint32_t c = static_cast<std::uint32_t>(__builtin_ctzll(doubtful));
        doubtful &= doubtful - 1;
        if (room.sides[c - 2] & room.sides[c - 1] & room.sides[c] & 0xFCu) continue;
        if (!far_out(r, room, c - 2)) {
            shown |= ~turned & 1ull << c;
            continue;
        }
        if (!ready) {
            if (Whole) convert(mem, top, total);
            const std::uint32_t start[2] = {top + 242, 0};
            std::memcpy(mem + 870 * 16, start, 8);
            std::memcpy(r.vf[22].w, mem + tag * 16, 16);
            r.vf[27] = r.vf[26];
            r.vf[27].f[3] += 3072.0f;
            r.vi[13] = 63;
            ready = true;
        }
        r.vi[2] = static_cast<std::uint16_t>(top + c + 3);
        r.vi[3] = static_cast<std::uint16_t>(top + 64 + c + 1);
        r.vi[4] = static_cast<std::uint16_t>(top + 128 + c + 1);
        r.vi[7] = 34;
        r.vi[15] = odd >> c & 1u ? 1327 : 1313;
        run_routine(0x2E08);
    }
    if (r.vi[14]) vu::kick(1, r.vi[14]);
    if (!shown) return true;

    gs::strips::Batch out;
    if (!gs::strips::begin(total, out)) return true;
    std::uint16_t indices[kMost * 3];
    std::uint16_t *i = indices;
    for (int half = 0; half < 2; ++half) {
        std::uint32_t left = static_cast<std::uint32_t>(shown >> (half * 32));
        const std::uint32_t base = out.base + static_cast<std::uint32_t>(half) * 32 - 2;
        while (left) {
            const std::uint32_t c = base + static_cast<std::uint32_t>(__builtin_ctz(left)), two = c | (c + 1) << 16;
            left &= left - 1;
            std::memcpy(i, &two, 4);
            i[2] = static_cast<std::uint16_t>(c + 2);
            i += 3;
        }
    }
    const std::uint64_t used = shown | shown >> 1 | shown >> 2;
    Finish f{vld1q_f32(r.vf[25].f), vld1q_f32(r.vf[26].f), {}};
    f.limit = vdup_lane_f32(vget_high_f32(real(vld1q_f32(limit))), 1);
    auto *const to = reinterpret_cast<std::uint32_t *>(out.to);
    for (std::uint32_t g = 0; g * 4 < total; ++g) {
        if (!(used >> (g * 4) & 15u)) continue;
        const float *const st = qword(mem, top + 64 + g * 4);
        const auto *const colours = reinterpret_cast<const std::uint32_t *>(qword(mem, top + 128 + g * 4));
        if (Whole && !ready) write<true>(to + g * 28, f, room.at[g], room.seen[g], st, colours);
        else write<false>(to + g * 28, f, room.at[g], room.seen[g], st, colours);
    }
    gs::strips::end(out, prim, room.seen[(total - 1) / 4][12 + (total - 1) % 4], total, indices, static_cast<std::uint32_t>(i - indices));
    return true;
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
void poison(Vu0Regs &r, std::uint8_t *mem, std::uint32_t top, bool memory) {
    static const bool on = std::getenv("PS2_VU_POISON") != nullptr;
    if (!on) return;
    for (int k = 1; k < 28; ++k)
        if (k < 23 || k == 27) r.vf[k].w[0] = r.vf[k].w[1] = r.vf[k].w[2] = r.vf[k].w[3] = 0x4DEADBEEu;
    r.acc = r.vf[1];
    r.q = r.p = r.i = 0x4DEADBEEu;
    r.clip = 0xFFFFFFu;
    for (int k = 1; k < 16; ++k) r.vi[k] = 0xDEAD;
    if (memory) std::memset(mem + top * 16, 0xA5, 192 * 16);
}
#else
void poison(Vu0Regs &, std::uint8_t *, std::uint32_t, bool) {}
#endif

}

bool transform(Vu0Regs &r, std::uint8_t *mem) {
    const std::uint32_t top = (r.vi[2] - 1u) & 1023u;
    if (!batch<false>(r, mem, top)) return false;
    poison(r, mem, top, false);
    return true;
}

bool program(Vu0Regs &r, std::uint8_t *mem, std::uint32_t address, std::uint32_t top, std::uint32_t itop) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const char *const only = std::getenv("PS2_KERNELS");
    if (only && (*only == '1' || (*only == '2' && address >= 0x1E28) || (*only == '3' && address < 0x1E28))) return false;
#endif
    std::uint32_t kind;
    bool whole;
    if (address >= 0x1C48 && address < 0x1C98) kind = address - 0x1C48, whole = false;
    else if (address >= 0x1E28 && address < 0x1E78 && itop == 0x10) kind = address - 0x1E28, whole = true;
    else return false;
    if (kind != 0x00 && kind != 0x08 && kind != 0x28 && kind != 0x30) return false;
    if (!models::known_code() || top + 242 > 1024) return false;
    if (kind == 0x00 || kind == 0x28) {
        static const std::uint8_t order[8] = {28, 29, 30, 31, 25, 26, 24, 23};
        for (std::uint32_t k = 0; k < 8; ++k) std::memcpy(&r.vf[order[k]], mem + (top + 193 + k) * 16, 16);
    }
    r.vi[14] = kind < 0x28 ? static_cast<std::uint16_t>(top + 217) : 0;
    if (!(whole ? batch<true>(r, mem, top) : batch<false>(r, mem, top))) return false;
    poison(r, mem, top, true);
    return true;
}

Bench bench(std::uint32_t *to, std::uint64_t (*clock)()) {
    constexpr std::uint32_t kCount = 40, kRounds = 400;
    alignas(16) static std::int32_t mem[192][4];
    for (std::uint32_t k = 0; k < kCount; ++k) {
        const int a = static_cast<int>(k);
        const std::int32_t p[4] = {a * 37 % 100 - 50, a * 53 % 100 - 50, a * 71 % 100 - 50, 0}, t[4] = {a * 100, a * 200, 4096, 0}, c[4] = {a, 2 * a, 3 * a, 128};
        std::memcpy(mem[k], p, 16), std::memcpy(mem[64 + k], t, 16), std::memcpy(mem[128 + k], c, 16);
    }
    static Vu0Regs r;
    const float matrix[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 1}, {0, 0, 0, 200}};
    for (int k = 0; k < 4; ++k) std::memcpy(&r.vf[28 + k], matrix[k], 16);
    for (int k = 0; k < 4; ++k) r.vf[24].f[k] = 1000.0f, r.vf[25].f[k] = 100.0f, r.vf[26].f[k] = 2000.0f;
    static Room room;
    const std::uint8_t *const bytes = reinterpret_cast<const std::uint8_t *>(mem);
    Bench b;
    volatile std::uint32_t sink = 0;
    std::uint64_t t = clock();
    for (std::uint32_t k = 0; k < kRounds; ++k) sink = sink + place<true>(qword(bytes, 0), r, room, kCount);
    std::uint64_t now = clock();
    b.matrix = static_cast<float>(now - t) / kRounds, t = now;
    for (std::uint32_t k = 0; k < kRounds; ++k) look<false>(r, room, kCount);
    now = clock();
    b.division = static_cast<float>(now - t) / kRounds, t = now;
    const Finish f{vld1q_f32(r.vf[25].f), vld1q_f32(r.vf[26].f), vdup_n_f32(1000.0f)};
    for (std::uint32_t k = 0; k < kRounds; ++k)
        for (std::uint32_t g = 0; g * 4 < kCount; ++g) write<true>(to + (k % 64 * kCount + g * 4) * 7, f, room.at[g], room.seen[g], qword(bytes, 64 + g * 4), reinterpret_cast<const std::uint32_t *>(qword(bytes, 128 + g * 4)));
    b.writing = static_cast<float>(clock() - t) / kRounds;
    return b;
}

}

#endif
