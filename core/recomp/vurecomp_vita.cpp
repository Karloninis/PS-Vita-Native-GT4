#include "ps2/vu_ops.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kMask = 16383u;
constexpr int kAcc = 32;

struct Program {
    std::uint64_t key;
    std::uint32_t entry;
    std::vector<std::uint8_t> code;
};

std::uint32_t word(const std::vector<std::uint8_t> &code, std::uint32_t at) {
    std::uint32_t v;
    std::memcpy(&v, code.data() + (at & kMask), 4);
    return v;
}

std::string label(std::uint32_t pc) { return std::format("L_{:04X}", pc); }

bool lane(unsigned dest, int i) { return dest & (8u >> i); }

using ps2::vu::is_branch;
using ps2::vu::lower_major;

std::string V(unsigned i) { return i ? std::format("f{}", i) : "kZeroOne"; }

using Lanes = std::array<std::uint8_t, 33>;

Lanes g_carried{};

struct Emit {
    std::set<int> used, written;
    Lanes live{};
    bool guard = false;
    Lanes raw{};

    std::string rd(unsigned i) {
        if (i) used.insert(static_cast<int>(i));
        return V(i);
    }
    std::string acc() {
        used.insert(kAcc);
        return "acc";
    }
    std::string num(unsigned i, unsigned lanes) {
        const std::string v = rd(i);
        return guard && i && (raw[i] & lanes) ? "real(" + v + ")" : v;
    }
    std::string sum(unsigned lanes) {
        const std::string v = acc();
        return guard && (raw[kAcc] & lanes) ? "real(" + v + ")" : v;
    }
    void known(int reg, unsigned d, bool number) {
        std::uint8_t &r = raw[static_cast<std::size_t>(reg)];
        r = static_cast<std::uint8_t>(number ? r & ~d : r | d);
    }
    std::string assign(int reg, unsigned d, const std::string &value) {
        const std::string name = reg == kAcc ? "acc" : std::format("f{}", reg);
        used.insert(reg);
        written.insert(reg);
        const unsigned keep = live[static_cast<std::size_t>(reg)] & ~d;
        if (!keep) return std::format("{} = {}; ", name, value);
        return std::format("{0} = sel<{1}>({2}, {0}); ", name, 15u & ~keep, value);
    }
};

struct Upper {
    std::string pre, post;
    bool sets_flags = false, clips = false;
};

Upper upper(Emit &em, std::uint32_t hi, bool flags_live) {
    Upper u;
    const unsigned dest = (hi >> 21) & 15u, ft = (hi >> 16) & 31u, fs = (hi >> 11) & 31u, fd = (hi >> 6) & 31u, bc = hi & 3u, funct = hi & 63u;
    enum Kind { Nop, Add, Sub, Madd, Msub, Max, Min, Mul, Abs, Ftoi, Itof, Clip, Opmula, Opmsub } kind = Nop;
    enum Src { Vec, Bc, Q, I } src = Vec;
    int target = -1, frac = 0;
    bool flags = false;
    static const int kFrac[4] = {0, 4, 12, 15};
    const auto set = [&](Kind k, Src s, int t, bool f) { kind = k; src = s; target = t; flags = f; };
    const int d5 = static_cast<int>(fd), t5 = static_cast<int>(ft);
    if (funct < 0x3C) {
        static const Kind kBc[7] = {Add, Sub, Madd, Msub, Max, Min, Mul};
        if (funct < 0x1C) {
            const Kind k = kBc[funct >> 2];
            set(k, Bc, d5, k != Max && k != Min);
        } else switch (funct) {
        case 0x1C: set(Mul, Q, d5, true); break;
        case 0x1D: set(Max, I, d5, false); break;
        case 0x1E: set(Mul, I, d5, true); break;
        case 0x1F: set(Min, I, d5, false); break;
        case 0x20: set(Add, Q, d5, true); break;
        case 0x21: set(Madd, Q, d5, true); break;
        case 0x22: set(Add, I, d5, true); break;
        case 0x23: set(Madd, I, d5, true); break;
        case 0x24: set(Sub, Q, d5, true); break;
        case 0x25: set(Msub, Q, d5, true); break;
        case 0x26: set(Sub, I, d5, true); break;
        case 0x27: set(Msub, I, d5, true); break;
        case 0x28: set(Add, Vec, d5, true); break;
        case 0x29: set(Madd, Vec, d5, true); break;
        case 0x2A: set(Mul, Vec, d5, true); break;
        case 0x2B: set(Max, Vec, d5, false); break;
        case 0x2C: set(Sub, Vec, d5, true); break;
        case 0x2D: set(Msub, Vec, d5, true); break;
        case 0x2E: set(Opmsub, Vec, d5, true); break;
        case 0x2F: set(Min, Vec, d5, false); break;
        default: break;
        }
    } else {
        const unsigned index = ((hi >> 6) & 31u) * 4u + (funct & 3u);
        static const Kind kBc[4] = {Add, Sub, Madd, Msub};
        if (index < 0x10) set(kBc[index >> 2], Bc, kAcc, true);
        else switch (index) {
        case 0x10: case 0x11: case 0x12: case 0x13: set(Itof, Vec, t5, false); frac = kFrac[index & 3u]; break;
        case 0x14: case 0x15: case 0x16: case 0x17: set(Ftoi, Vec, t5, false); frac = kFrac[index & 3u]; break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: set(Mul, Bc, kAcc, true); break;
        case 0x1C: set(Mul, Q, kAcc, true); break;
        case 0x1D: set(Abs, Vec, t5, false); break;
        case 0x1E: set(Mul, I, kAcc, true); break;
        case 0x1F: set(Clip, Vec, -1, false); break;
        case 0x20: set(Add, Q, kAcc, true); break;
        case 0x21: set(Madd, Q, kAcc, true); break;
        case 0x22: set(Add, I, kAcc, true); break;
        case 0x23: set(Madd, I, kAcc, true); break;
        case 0x24: set(Sub, Q, kAcc, true); break;
        case 0x25: set(Msub, Q, kAcc, true); break;
        case 0x26: set(Sub, I, kAcc, true); break;
        case 0x27: set(Msub, I, kAcc, true); break;
        case 0x28: set(Add, Vec, kAcc, true); break;
        case 0x29: set(Madd, Vec, kAcc, true); break;
        case 0x2A: set(Mul, Vec, kAcc, true); break;
        case 0x2C: set(Sub, Vec, kAcc, true); break;
        case 0x2D: set(Msub, Vec, kAcc, true); break;
        case 0x2E: set(Opmula, Vec, kAcc, true); break;
        default: break;
        }
    }
    if (kind == Nop) return u;
    if (kind == Clip) {
        u.pre = std::format("const std::uint32_t uclip = clip(cf, {}, {}); ", em.num(fs, 14), em.num(ft, 1));
        u.post = "cf = uclip; ";
        u.clips = true;
        return u;
    }
    unsigned d = dest;
    if (kind == Opmula || kind == Opmsub) d = 0xE;
    if (d == 0 || (target == 0 && !(flags && flags_live))) return u;

    const bool constant = src == Bc && ft == 0;
    const bool one = constant && bc == 3u;
    const bool whole = kind == Itof || kind == Max || kind == Min || kind == Abs;
    const std::string s = whole ? em.rd(fs) : em.num(fs, kind == Opmula || kind == Opmsub ? 15u : d);
    const auto scalar = [&]() -> std::string { return src == Q ? "q" : "iv"; };
    const auto splat = [&]() -> std::string {
        if (constant) return one ? "vdupq_n_f32(1.0f)" : "vdupq_n_f32(0.0f)";
        if (src == Bc) return std::format("dup<{}>({})", bc, whole ? em.rd(ft) : em.num(ft, 8u >> bc));
        if (src == Vec) return whole ? em.rd(ft) : em.num(ft, d);
        return scalar();
    };
    std::string e;
    switch (kind) {
    case Add: e = constant && !one ? s : std::format("vaddq_f32({}, {})", s, splat()); break;
    case Sub: e = constant && !one ? s : std::format("vsubq_f32({}, {})", s, splat()); break;
    case Mul:
        if (constant) e = one ? s : "vdupq_n_f32(0.0f)";
        else if (src == Vec) e = std::format("vmulq_f32({}, {})", s, em.num(ft, d));
        else if (src == Bc) e = std::format("mul<{}>({}, {})", bc, s, em.num(ft, 8u >> bc));
        else e = std::format("vmulq_f32({}, {})", s, scalar());
        break;
    case Madd:
        if (constant) e = one ? std::format("vaddq_f32({}, {})", em.sum(d), s) : em.sum(d);
        else if (src == Vec) e = std::format("vmlaq_f32({}, {}, {})", em.sum(d), s, em.num(ft, d));
        else if (src == Bc) e = std::format("mla<{}>({}, {}, {})", bc, em.sum(d), s, em.num(ft, 8u >> bc));
        else e = std::format("vmlaq_f32({}, {}, {})", em.sum(d), s, scalar());
        break;
    case Msub:
        if (constant) e = one ? std::format("vsubq_f32({}, {})", em.sum(d), s) : em.sum(d);
        else if (src == Vec) e = std::format("vmlsq_f32({}, {}, {})", em.sum(d), s, em.num(ft, d));
        else if (src == Bc) e = std::format("mls<{}>({}, {}, {})", bc, em.sum(d), s, em.num(ft, 8u >> bc));
        else e = std::format("vmlsq_f32({}, {}, {})", em.sum(d), s, scalar());
        break;
    case Max: e = std::format("larger({}, {})", s, splat()); break;
    case Min: e = std::format("smaller({}, {})", s, splat()); break;
    case Abs: e = std::format("vabsq_f32({})", s); break;
    case Ftoi: e = std::format("ftoi<{}>({})", frac, s); break;
    case Itof: e = std::format("itof<{}>({})", frac, s); break;
    case Opmula: e = std::format("vmulq_f32(yzx({}), zxy({}))", s, em.num(ft, 15)); break;
    default: e = std::format("vmlsq_f32({}, yzx({}), zxy({}))", em.sum(15), s, em.num(ft, 15)); break;
    }
    u.pre = std::format("const V uv = {}; ", e);
    u.sets_flags = flags;
    if (target != 0) u.post = em.assign(target, d, "uv"), em.known(target, d, kind != Abs && kind != Ftoi);
    if (flags && flags_live) u.post += std::format("{{ Reg128 uf; vs(uf, uv); flags(r, uf, {}u); fl.set_mac(r.mac, r.status); }} ", d);
    return u;
}

struct Lower {
    std::string code, after_upper;
    bool reads_flags = false, reads_status = false, reads_clip = false, sets_clip = false;
    bool branch = false, jump = false;
    std::uint32_t target = 0;
    bool supported = true;
};

Lower lower(Emit &em, std::uint32_t w, std::uint32_t pc, bool exact_div) {
    Lower l;
    const unsigned dest = (w >> 21) & 15u, it = (w >> 16) & 15u, is = (w >> 11) & 15u, id = (w >> 6) & 15u, ft = (w >> 16) & 31u, fs = (w >> 11) & 31u;
    const std::int32_t imm11 = static_cast<std::int32_t>(w << 21) >> 21;
    std::string &c = l.code;
    const auto load = [&](const std::string &where) { return ft && dest ? em.assign(static_cast<int>(ft), dest, "ld(" + where + ")") : std::string(); };
    const auto save = [&](const std::string &where) { return dest ? std::format("st<{}>({}, {}); ", dest, where, em.rd(fs)) : std::string(); };
    const auto first = [&] { int i = 0; while (i < 4 && !lane(dest, i)) ++i; return i; };
    const auto words = [&](const std::string &v) { return ft && dest ? em.assign(static_cast<int>(ft), dest, "word(" + v + ")") : std::string(); };
    if ((w >> 25) == 0x40u) {
        const unsigned funct = w & 63u;
        if (funct < 0x3C) {
            switch (funct) {
            case 0x30: c = std::format("set_vi(r, {}, r.vi[{}] + r.vi[{}]); ", id, is, it); break;
            case 0x31: c = std::format("set_vi(r, {}, r.vi[{}] - r.vi[{}]); ", id, is, it); break;
            case 0x32: c = std::format("set_vi(r, {}, r.vi[{}] + {}u); ", it, is, static_cast<std::uint32_t>(static_cast<std::int32_t>(((w >> 6) & 31u) << 27) >> 27)); break;
            case 0x34: c = std::format("set_vi(r, {}, r.vi[{}] & r.vi[{}]); ", id, is, it); break;
            case 0x35: c = std::format("set_vi(r, {}, r.vi[{}] | r.vi[{}]); ", id, is, it); break;
            default: l.supported = false; break;
            }
            return l;
        }
        const unsigned index = ((w >> 6) & 31u) * 4u + (funct & 3u), fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
        const auto num = [&](unsigned reg, unsigned n) { return !reg ? std::string(n == 3 ? "1.0f" : "0.0f") : std::format("lane<{}>({})", n, em.guard && index >= 0x38 && index <= 0x3A ? "real(" + em.rd(reg) + ")" : em.rd(reg)); };
        const auto divide = [&](const std::string &fast, const std::string &exact) {
            const std::string value = exact_div ? std::format("({}, r.q)", exact) : fast;
            return std::format("if (qp) q = qn; qn = {}; qp = true; ", exact_div ? "word(" + value + ")" : value);
        };
        switch (index) {
        case 0x30: if (ft && dest) c = em.assign(static_cast<int>(ft), dest, em.rd(fs)); break;
        case 0x31: if (ft && dest) c = em.assign(static_cast<int>(ft), dest, "next(" + em.rd(fs) + ")"); break;
        case 0x34: c = load(std::format("at(mem, r.vi[{}])", is)) + std::format("set_vi(r, {}, r.vi[{}] + 1u); ", is, is); break;
        case 0x35: c = save(std::format("at(mem, r.vi[{}])", it)) + std::format("set_vi(r, {}, r.vi[{}] + 1u); ", it, it); break;
        case 0x36: c = std::format("set_vi(r, {}, r.vi[{}] - 1u); ", is, is) + load(std::format("at(mem, r.vi[{}])", is)); break;
        case 0x37: c = std::format("set_vi(r, {}, r.vi[{}] - 1u); ", it, it) + save(std::format("at(mem, r.vi[{}])", it)); break;
        case 0x38: c = divide(std::format("quot({}, {})", num(fs, fsf), num(ft, ftf)), std::format("vu::div(r, bits({}), bits({}))", num(fs, fsf), num(ft, ftf))); break;
        case 0x39: c = divide(std::format("root({})", num(ft, ftf)), std::format("vu::sqrt(r, bits({}))", num(ft, ftf))); break;
        case 0x3A: c = divide(std::format("rroot({}, {})", num(fs, fsf), num(ft, ftf)), std::format("vu::rsqrt(r, bits({}), bits({}))", num(fs, fsf), num(ft, ftf))); break;
        case 0x3B: c = "if (qp) { q = qn; qp = false; } "; break;
        case 0x3C: c = std::format("set_vi(r, {}, bits({})); ", it, num(fs, fsf)); break;
        case 0x3D: c = words(std::format("static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(r.vi[{}])))", is)); break;
        case 0x3E: if (dest) c = std::format("{{ std::uint16_t v; std::memcpy(&v, at(mem, r.vi[{}]) + {}, 2); set_vi(r, {}, v); }} ", is, first(), it); break;
        case 0x3F:
            c = std::format("{{ float *p = at(mem, r.vi[{}]); const std::uint32_t v = r.vi[{}]; ", is, it);
            for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("std::memcpy(p + {}, &v, 4); ", i);
            c += "} ";
            break;
        case 0x40: c = "r.r = vu::rand_next(r.r); " + words("r.r | fp::kOne"); break;
        case 0x41: c = words("(r.r & 0x7FFFFFu) | fp::kOne"); break;
        case 0x42: c = std::format("r.r = bits({}) & 0x7FFFFFu; ", num(fs, fsf)); break;
        case 0x43: c = std::format("r.r = (r.r ^ bits({})) & 0x7FFFFFu; ", num(fs, fsf)); break;
        case 0x64: c = words("r.p"); break;
        case 0x68: c = std::format("set_vi(r, {}, vu::top(1)); ", it); break;
        case 0x69: c = std::format("set_vi(r, {}, vu::itop(1)); ", it); break;
        case 0x6C: c = std::format("vu::kick(1, r.vi[{}]); ", is); break;
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E:
            c = std::format("{}efu(r, {}u, {}u, {}u); ", fs ? std::format("vs(r.vf[{}], {}); ", fs, em.rd(fs)) : "", index, fs, fsf);
            break;
        case 0x7B: break;
        default: l.supported = false; break;
        }
        return l;
    }
    const std::uint32_t imm15 = ((w >> 10) & 0x7800u) | (w & 0x7FFu), imm12 = ((w >> 10) & 0x800u) | (w & 0x7FFu);
    const std::uint32_t target = (pc + 8u + static_cast<std::uint32_t>(imm11) * 8u) & kMask;
    const auto plus = [&](unsigned reg) { return imm11 ? std::format("r.vi[{}] + {}u", reg, static_cast<std::uint32_t>(imm11)) : std::format("r.vi[{}]", reg); };
    switch (w >> 25) {
    case 0x00: c = load("at(mem, " + plus(is) + ")"); break;
    case 0x01: c = save("at(mem, " + plus(it) + ")"); break;
    case 0x04: if (dest) c = std::format("{{ std::uint16_t v; std::memcpy(&v, at(mem, {}) + {}, 2); set_vi(r, {}, v); }} ", plus(is), first(), it); break;
    case 0x05:
        c = std::format("{{ float *p = at(mem, {}); const std::uint32_t v = r.vi[{}]; ", plus(is), it);
        for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("std::memcpy(p + {}, &v, 4); ", i);
        c += "} ";
        break;
    case 0x08: c = std::format("set_vi(r, {}, r.vi[{}] + {}u); ", it, is, imm15); break;
    case 0x09: c = std::format("set_vi(r, {}, r.vi[{}] - {}u); ", it, is, imm15); break;
    case 0x10: c = std::format("set_vi(r, 1, CLIP_READ == {}u ? 1u : 0u); ", w & 0xFFFFFFu); l.reads_clip = true; break;
    case 0x11: c = std::format("cf = {}u; CLIP_SET ", w & 0xFFFFFFu); l.sets_clip = true; break;
    case 0x12: c = std::format("set_vi(r, 1, (CLIP_READ & {}u) ? 1u : 0u); ", w & 0xFFFFFFu); l.reads_clip = true; break;
    case 0x13: c = std::format("set_vi(r, 1, (CLIP_READ | {}u) == 0xFFFFFFu ? 1u : 0u); ", w & 0xFFFFFFu); l.reads_clip = true; break;
    case 0x14: c = std::format("set_vi(r, {}, (fl.status() & 0xFFFu) == {}u ? 1u : 0u); ", it, imm12); l.reads_flags = l.reads_status = true; break;
    case 0x15: l.after_upper = std::format("r.status = (r.status & 0x3Fu) | {}u; fl.force_mac(r.mac, r.status); ", imm12 & 0xFC0u); l.reads_flags = l.reads_status = true; break;
    case 0x16: c = std::format("set_vi(r, {}, fl.status() & {}u); ", it, imm12); l.reads_flags = l.reads_status = true; break;
    case 0x17: c = std::format("set_vi(r, {}, (fl.status() & 0xFFFu) | {}u); ", it, imm12); l.reads_flags = l.reads_status = true; break;
    case 0x18: c = std::format("set_vi(r, {}, (fl.mac() & 0xFFFFu) == r.vi[{}] ? 1u : 0u); ", it, is); l.reads_flags = true; break;
    case 0x1A: c = std::format("set_vi(r, {}, fl.mac() & r.vi[{}]); ", it, is); l.reads_flags = true; break;
    case 0x1B: c = std::format("set_vi(r, {}, (fl.mac() & 0xFFFFu) | r.vi[{}]); ", it, is); l.reads_flags = true; break;
    case 0x1C: c = std::format("set_vi(r, {}, CLIP_READ & 0xFFFu); ", it); l.reads_clip = true; break;
    case 0x20: c = "pend = true; "; l.branch = true; l.target = target; break;
    case 0x21: c = std::format("set_vi(r, {}, {}u); pend = true; ", it, (pc + 16u) / 8u); l.branch = true; l.target = target; break;
    case 0x24: c = std::format("jpc = (static_cast<std::uint32_t>(r.vi[{}]) * 8u) & {}u; pendj = true; ", is, kMask); l.jump = true; break;
    case 0x25: c = std::format("jpc = (static_cast<std::uint32_t>(r.vi[{}]) * 8u) & {}u; set_vi(r, {}, {}u); pendj = true; ", is, kMask, it, (pc + 16u) / 8u); l.jump = true; break;
    case 0x28: c = std::format("pend = r.vi[{}] == r.vi[{}]; ", is, it); l.branch = true; l.target = target; break;
    case 0x29: c = std::format("pend = r.vi[{}] != r.vi[{}]; ", is, it); l.branch = true; l.target = target; break;
    case 0x2C: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) < 0; ", is); l.branch = true; l.target = target; break;
    case 0x2D: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) > 0; ", is); l.branch = true; l.target = target; break;
    case 0x2E: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) <= 0; ", is); l.branch = true; l.target = target; break;
    case 0x2F: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) >= 0; ", is); l.branch = true; l.target = target; break;
    default: l.supported = false; break;
    }
    return l;
}

struct Kernel {
    std::uint32_t at, leave;
    const char *name;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> code;
    std::uint64_t print;
    std::vector<int> needs;
};
const std::vector<Kernel> kKernels = {
    {0x27A8, 0, "transform", {{0x27A8, 0x2AD8}, {0x2E08, 0x3D50}}, 0x292FDFDCA52043A3ull, {23, 24, 25, 26, 28, 29, 30, 31}},
};
bool g_kernels = true;

std::uint64_t print_of(const std::vector<std::uint8_t> &code, const Kernel &k) {
    std::uint64_t h = 1469598103934665603ull;
    for (const auto &[from, to] : k.code)
        for (std::uint32_t a = from; a < to; ++a) h = (h ^ code[a & kMask]) * 1099511628211ull;
    return h;
}

const Kernel *kernel_at(const std::vector<std::uint8_t> &code, std::uint32_t pc) {
    if (!g_kernels) return nullptr;
    for (const Kernel &k : kKernels)
        if (k.at == pc) {
            const std::uint64_t h = print_of(code, k);
            if (h == k.print) return &k;
            static std::set<std::uint64_t> said;
            if (said.insert(h).second) std::printf("the code at %04X is not the one that %s stands for: %016llX\n", pc, k.name, static_cast<unsigned long long>(h));
        }
    return nullptr;
}

void replace_all(std::string &s, const std::string &from, const std::string &to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
}

int vi_written(const std::string &code) {
    const std::size_t at = code.find("set_vi(r, ");
    if (at == std::string::npos) return -1;
    return std::atoi(code.c_str() + at + 10);
}

struct Access {
    Lanes reads{}, writes{};
};

Access access(std::uint32_t lo, std::uint32_t hi) {
    Access a;
    const ps2::vu::VfUse use = ps2::vu::vf_use(lo, hi);
    for (unsigned i = 0; i < use.n; ++i) a.reads[use.reg[i]] |= use.mask[i];
    for (unsigned i = 0; i < use.wn; ++i) a.writes[use.wreg[i]] |= use.wmask[i];
    Emit probe;
    upper(probe, hi, false);
    const unsigned funct = hi & 63u, index = ((hi >> 6) & 31u) * 4u + (funct & 3u);
    const bool cross = funct == 0x2Eu || (funct >= 0x3Cu && index == 0x2Eu);
    const std::uint8_t d = static_cast<std::uint8_t>(cross ? 0xEu : (hi >> 21) & 15u);
    if (probe.written.count(kAcc)) a.writes[kAcc] |= d;
    if (probe.used.count(kAcc)) {
        const bool writes_only = probe.written.count(kAcc) && funct >= 0x3Cu && !(index >= 0x08 && index < 0x10) && index != 0x21 && index != 0x23 && index != 0x25 && index != 0x27 && index != 0x29 && index != 0x2D;
        if (!writes_only) a.reads[kAcc] |= d;
    }
    return a;
}

std::map<std::uint32_t, Lanes> liveness(const Program &p, const std::vector<std::uint32_t> &pcs, const std::set<std::uint32_t> &in,
                                        const std::function<std::vector<std::int64_t>(std::uint32_t)> &successors, std::map<std::uint32_t, Lanes> &after) {
    Lanes all;
    all.fill(0xF);
    all[kAcc] = 0xF;
    std::map<std::uint32_t, Lanes> live;
    std::map<std::uint32_t, Access> uses;
    for (std::uint32_t pc : pcs) {
        live[pc] = Lanes{};
        uses[pc] = access(word(p.code, pc), word(p.code, pc + 4));
    }
    const auto ends_at = [&](std::uint32_t pc) { const std::uint32_t prev = (pc - 8u) & kMask; return in.count(prev) && (word(p.code, prev + 4) & 0x40000000u); };
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = pcs.rbegin(); it != pcs.rend(); ++it) {
            const std::uint32_t pc = *it;
            Lanes out{};
            for (std::int64_t s : successors(pc)) {
                const bool known = s >= 0 && in.count(static_cast<std::uint32_t>(s));
                if (known && ends_at(pc) && static_cast<std::uint32_t>(s) == ((pc + 8u) & kMask)) continue;
                const Lanes &need = known ? live[static_cast<std::uint32_t>(s)] : ends_at(pc) ? g_carried : all;
                for (std::size_t r = 0; r < out.size(); ++r) out[r] |= need[r];
            }
            if (ends_at(pc)) for (std::size_t r = 0; r < out.size(); ++r) out[r] |= g_carried[r];
            after[pc] = out;
            const Access &a = uses[pc];
            Lanes now;
            for (std::size_t r = 0; r < now.size(); ++r) now[r] = static_cast<std::uint8_t>(a.reads[r] | (out[r] & ~a.writes[r]));
            if (now != live[pc]) {
                live[pc] = now;
                changed = true;
            }
        }
    }
    return live;
}

bool upper_sets_flags(std::uint32_t hi) { Emit em; return upper(em, hi, true).sets_flags; }
bool upper_clips(std::uint32_t hi) { Emit em; return upper(em, hi, true).clips; }

std::string generate(const Program &p, std::string &name, Lanes *entry_only = nullptr, bool guard = false) {
    const std::vector<std::uint32_t> pcs = ps2::vu::reachable(p.code.data(), kMask, p.entry);
    const std::set<std::uint32_t> in(pcs.begin(), pcs.end());
    Emit em;
    em.guard = guard;
    em.raw.fill(15);
    bool any_status = false, any_flags = false, any_q = false;
    for (std::uint32_t pc : pcs) {
        const std::uint32_t hi = word(p.code, pc + 4);
        if (hi & 0x80000000u) continue;
        Emit probe;
        const Lower l = lower(probe, word(p.code, pc), pc, false);
        any_status = any_status || l.reads_status;
        any_flags = any_flags || l.reads_flags;
    }
    std::map<std::uint32_t, Lower> lowers;
    for (std::uint32_t pc : pcs) {
        const std::uint32_t hi = word(p.code, pc + 4);
        Lower l;
        Emit probe;
        if (!(hi & 0x80000000u)) l = lower(probe, word(p.code, pc), pc, any_status);
        if (ps2::vu::branch_in_delay_slot(p.code.data(), kMask, pc)) l.supported = false;
        any_q = any_q || l.code.find("qn = ") != std::string::npos;
        lowers[pc] = l;
    }
    const auto successors = [&](std::uint32_t pc) {
        std::vector<std::int64_t> s{static_cast<std::int64_t>((pc + 8u) & kMask)};
        const std::uint32_t prev = (pc - 8u) & kMask;
        if (in.count(prev)) {
            const Lower &pl = lowers[prev];
            if (pl.branch) s.push_back(pl.target);
            if (pl.jump || (word(p.code, prev + 4) & 0x40000000u)) s.push_back(-1);
        }
        return s;
    };
    std::map<std::uint32_t, Lanes> after;
    const std::map<std::uint32_t, Lanes> lanes_live = liveness(p, pcs, in, successors, after);
    if (entry_only) {
        *entry_only = lanes_live.at(p.entry & kMask);
        return {};
    }
    for (std::uint32_t pc : pcs) {
        const std::uint32_t hi = word(p.code, pc + 4);
        const bool supported = lowers[pc].supported;
        em.live = after[pc];
        if (!(hi & 0x80000000u)) lowers[pc] = lower(em, word(p.code, pc), pc, any_status);
        lowers[pc].supported = lowers[pc].supported && supported;
    }
    std::map<std::uint32_t, bool> live_in;
    for (std::uint32_t pc : pcs) live_in[pc] = false;
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = pcs.rbegin(); it != pcs.rend(); ++it) {
            const std::uint32_t pc = *it;
            bool out = false;
            for (std::int64_t s : successors(pc)) out = out || (s >= 0 && in.count(static_cast<std::uint32_t>(s)) && live_in[static_cast<std::uint32_t>(s)]);
            bool reader_near = false;
            for (std::uint32_t k = 1; k <= 3; ++k) {
                const std::uint32_t q = (pc + 8u * k) & kMask;
                if (in.count(q) && (lowers[q].reads_flags || lowers[q].branch || lowers[q].jump)) reader_near = true;
            }
            const bool kills = upper_sets_flags(word(p.code, pc + 4)) && !reader_near;
            const bool v = lowers[pc].reads_flags || (!kills && out);
            if (v != live_in[pc]) {
                live_in[pc] = v;
                changed = true;
            }
        }
    }
    std::map<std::uint32_t, int> def;
    std::map<std::uint32_t, std::vector<std::uint32_t>> preds;
    std::set<std::uint32_t> targets;
    for (std::uint32_t pc : pcs) {
        const std::uint32_t lo = word(p.code, pc), hi = word(p.code, pc + 4);
        def[pc] = (hi & 0x80000000u) || ps2::vu::branch_delay_exempt(lo) ? -1 : vi_written(lowers[pc].code);
        if (lowers[pc].branch) targets.insert(lowers[pc].target & kMask);
        for (std::int64_t s : successors(pc))
            if (s >= 0 && in.count(static_cast<std::uint32_t>(s))) preds[static_cast<std::uint32_t>(s)].push_back(pc);
    }
    bool clip_history = false;
    for (std::uint32_t pc : pcs) {
        if (!lowers[pc].reads_clip) continue;
        std::set<std::uint32_t> front{pc};
        for (int k = 0; k < 3; ++k) {
            std::set<std::uint32_t> back;
            for (std::uint32_t at : front)
                for (std::uint32_t q : preds[at]) {
                    back.insert(q);
                    if (upper_clips(word(p.code, q + 4)) || lowers[q].sets_clip) clip_history = true;
                }
            front = back;
        }
    }
    std::map<std::uint32_t, int> delay;
    std::set<std::uint32_t> keep_bk, set_bi;
    for (std::uint32_t pc : pcs) {
        if (!lowers[pc].branch) continue;
        const std::uint32_t lo = word(p.code, pc), op = lo >> 25, it = (lo >> 16) & 15u, is = (lo >> 11) & 15u;
        std::uint32_t reads = 0;
        if (op == 0x28 || op == 0x29) reads = (1u << is) | (1u << it);
        else if (op >= 0x2C && op <= 0x2F) reads = 1u << is;
        reads &= ~1u;
        bool hit = false;
        for (std::uint32_t q : preds[pc]) hit = hit || (def[q] > 0 && ((reads >> def[q]) & 1u));
        if (!hit) continue;
        const bool dynamic = pc == (p.entry & kMask) || targets.count(pc) || !in.count((pc - 8u) & kMask);
        delay[pc] = dynamic ? 2 : 1;
        for (std::uint32_t q : preds[pc]) {
            if (def[q] > 0) keep_bk.insert(q);
            if (dynamic) set_bi.insert(q);
        }
    }
    bool q_timed = false;
    std::map<std::uint32_t, ps2::vu::QRead> q_reads;
    for (std::uint32_t pc : pcs)
        if (any_q && ps2::vu::reads_q(word(p.code, pc + 4))) {
            q_reads[pc] = ps2::vu::q_read_kind(p.code.data(), kMask, pc);
            q_timed = q_timed || q_reads[pc] == ps2::vu::kQDynamic;
        }
    const bool timed = q_timed || any_flags || clip_history;
    name = std::format("vu1_{:016X}", p.key);

    std::string o;
    for (std::uint32_t pc : pcs) {
        const std::uint32_t lo = word(p.code, pc), hi = word(p.code, pc + 4);
        bool out_live = false;
        for (std::int64_t s : successors(pc)) out_live = out_live || (s >= 0 && in.count(static_cast<std::uint32_t>(s)) && live_in[static_cast<std::uint32_t>(s)]);
        em.live = after[pc];
        if (targets.count(pc)) em.raw.fill(15);
        const Upper u = upper(em, hi, any_status ? true : (any_flags && out_live));
        if (!(hi & 0x80000000u)) {
            Emit other;
            lower(other, lo, pc, any_status);
            for (const int reg : other.written) em.known(reg, (lo >> 21) & 15u, false);
        }
        const Lower &l = lowers[pc];
        std::string text;
        if (keep_bk.count(pc)) text += std::format("next_bk = r.vi[{}]; ", def[pc]);
        text += u.pre;
        std::string lcode = l.code;
        if (const auto d = delay.find(pc); d != delay.end()) {
            for (int reg = 1; reg < 16; ++reg) {
                if (d->second == 2) replace_all(lcode, std::format("r.vi[{}]", reg), std::format("(bi == {} ? bk : r.vi[{}])", reg, reg));
                else if (reg == def[(pc - 8u) & kMask]) replace_all(lcode, std::format("r.vi[{}]", reg), "bk");
            }
        }
        replace_all(lcode, "CLIP_READ", clip_history ? "fl.clip()" : "cf");
        replace_all(lcode, "CLIP_SET", clip_history ? "fl.set_clip(cf, fl.now() - 4u);" : "");
        if (q_timed && lcode.find("qp = true; ") != std::string::npos) {
            const std::uint32_t latency = ps2::vu::q_unit_latency(lo, hi);
            lcode += std::format("qt = fl.t + {}u; ", ps2::vu::q_delay(p.code.data(), kMask, pc, latency));
        }
        if (hi & 0x80000000u) text += std::format("iv = word({}u); ", lo);
        else if (!l.supported) text += std::format("exit_pc = {}u; goto interpret_rest; ", pc);
        else text += lcode;
        if (keep_bk.count(pc)) text += "bk = next_bk; ";
        if (set_bi.count(pc)) text += std::format("bi = {}u; ", std::max(def[pc], 0));
        text += u.post;
        if (u.clips && clip_history) text += "fl.set_clip(cf, fl.now()); ";
        if (!(hi & 0x80000000u) && l.supported) text += l.after_upper;
        o += std::format("{}: ", label(pc));
        if (const Kernel *const k = kernel_at(p.code, pc)) {
            o += "{ ";
            for (const int reg : k->needs) o += std::format("KEEP_VF{} ", reg);
            if (k->leave) o += std::format("SYNC_VI if (vu::kernels::{}(r, mem)) {{ LOAD_VI goto {}; }} }} ", k->name, label(k->leave));
            else o += std::format("SYNC_VI if (vu::kernels::{}(r, mem)) {{ r.tpc = {}u; return; }} }} ", k->name, p.entry);
        }
        o += "{ ";
        if (timed) o += "++fl.t; ";
        if (clip_history)
            if (const std::uint32_t wait = ps2::vu::stall(p.code.data(), kMask, pc)) o += std::format("fl.stalls += {}u; ", wait);
        if (const auto k = q_reads.find(pc); k != q_reads.end()) {
            if (k->second == ps2::vu::kQNew) o += "if (qp) { q = qn; qp = false; } ";
            else if (k->second == ps2::vu::kQDynamic) o += "if (qp && fl.t >= qt) { q = qn; qp = false; } ";
        }
        o += text;
        if (hi & 0x40000000u) o += "ending = true; ";
        o += "}\n";
        const std::uint32_t prev = (pc - 8u) & kMask;
        if (in.count(prev)) {
            const Lower &pl = lowers[prev];
            if (word(p.code, prev + 4) & 0x40000000u) {
                const std::string after = std::format("{}u", (pc + 8u) & kMask);
                const std::string tpc = pl.branch ? std::format("pend ? {}u : {}", pl.target & kMask, after) : pl.jump ? "pendj ? jpc : " + after : after;
                o += std::format("    if (ending) {{ exit_pc = {}; goto finished; }}\n", tpc);
            }
            if (pl.branch) o += std::format("    if (pend) {{ pend = false; goto {}; }}\n", label(pl.target));
            if (pl.jump) o += "    if (pendj) { exit_pc = jpc; goto interpret_rest; }\n";
        }
        const std::uint32_t next = (pc + 8u) & kMask;
        if (!in.count(next)) o += std::format("    exit_pc = {}u; goto interpret_rest;\n", next);
    }

    std::string head = std::format("void {}(Vu0Regs &r, std::uint8_t *mem) {{\n", name);
    head += "    [[maybe_unused]] const V kZeroOne = {0.0f, 0.0f, 0.0f, 1.0f};\n";
    if (timed) head += "    FlagPipe fl;\n    fl.start(r);\n";
    head += "    bool pend = false, pendj = false, ending = false;\n    std::uint32_t jpc = 0, exit_pc = 0, cf = r.clip;\n    (void)pend; (void)pendj; (void)ending; (void)jpc;\n";
    head += "    V q = word(r.q), qn = q, iv = word(r.i);\n    bool qp = false;\n    (void)qn; (void)qp; (void)iv;\n";
    if (q_timed) head += "    std::uint32_t qt = 0;\n";
    if (!delay.empty()) head += "    std::uint16_t bk = 0, next_bk = 0;\n    unsigned bi = 0;\n    (void)bk; (void)next_bk; (void)bi;\n";
    std::string back, rest;
    const Lanes &needed = lanes_live.at(p.entry & kMask);
    for (int reg : em.used) {
        const std::string home = reg == kAcc ? "r.acc" : std::format("r.vf[{}]", reg), local = reg == kAcc ? "acc" : std::format("f{}", reg);
        const bool comes_in = needed[static_cast<std::size_t>(reg)] != 0;
        head += comes_in ? std::format("    V {} = vl({});\n", local, home) : std::format("    V {} = kZeroOne;\n", local);
        if (em.written.count(reg)) {
            if (const unsigned keep = g_carried[static_cast<std::size_t>(reg)]) back += std::format("    st<{}>({}.f, {});\n", keep, home, local);
            rest += std::format("    vs({}, {});\n", home, local);
        }
    }
    const std::string scalars = "    r.clip = cf; r.q = bits(lane<0>(qp ? qn : q)); r.i = bits(lane<0>(iv));\n";
    back += scalars;
    rest += scalars;
    o = head + std::format("    goto {};\n", label(p.entry & kMask)) + o + "finished:\n" + back + "    SYNC_VI r.tpc = exit_pc;\n    return;\ninterpret_rest:\n" + rest + "    SYNC_VI vu::interpret(1, exit_pc);\n}\n\n";

    for (int reg = 1; reg < 32; ++reg) replace_all(o, std::format("KEEP_VF{} ", reg), em.written.count(reg) ? std::format("vs(r.vf[{}], f{}); ", reg, reg) : "");
    std::string declare, sync, reload;
    replace_all(o, "set_vi(r, 0, ", "drop_vi(");
    replace_all(o, "r.vi[0]", "0u");
    for (int n = 1; n < 16; ++n) {
        const std::string set = std::format("set_vi(r, {}, ", n), get = std::format("r.vi[{}]", n);
        const bool written = o.find(set) != std::string::npos;
        if (!written && o.find(get) == std::string::npos) continue;
        replace_all(o, set, std::format("set_vi(i{}, ", n));
        replace_all(o, get, std::format("i{}", n));
        declare += std::format("    std::uint16_t i{} = r.vi[{}];\n", n, n);
        if (written) sync += std::format("r.vi[{}] = i{}; ", n, n);
        reload += std::format("i{} = r.vi[{}]; ", n, n);
    }
    o.insert(o.find("    goto L_"), declare);
    replace_all(o, "SYNC_VI ", sync);
    replace_all(o, "LOAD_VI ", reload);
    replace_all(o, "finished:\n", o.find("goto finished") != std::string::npos ? "finished:\n" : "");
    return o;
}

}

int unit0(int argc, char **argv) {
    std::ifstream f(argv[2], std::ios::binary);
    std::vector<std::uint8_t> code(kMask + 1);
    f.read(reinterpret_cast<char *>(code.data()), 4096);
    for (int k = 1; k < 4; ++k) std::memcpy(code.data() + k * 4096, code.data(), 4096);
    std::uint64_t h = 1469598103934665603ull;
    for (int k = 0; k < 4096; ++k) h = (h ^ code[static_cast<std::size_t>(k)]) * 1099511628211ull;
    g_carried.fill(15);
    std::string text = "#include \"ps2/vu_neon.hpp\"\n\nnamespace gen {\n\nusing namespace ps2;\nusing namespace ps2::vuops;\nusing namespace ps2::vun;\n\n", table;
    int count = 0;
    for (int k = 4; k < argc; ++k) {
        Program p{0, static_cast<std::uint32_t>(std::strtoul(argv[k], nullptr, 16)), code};
        std::uint32_t back = 0;
        for (const std::uint32_t pc : ps2::vu::reachable(p.code.data(), kMask, p.entry)) if (word(p.code, pc) >> 25 == 0x21u) back = pc + 16u;
        for (const std::uint32_t pc : ps2::vu::reachable(p.code.data(), kMask, p.entry))
            if (word(p.code, pc) >> 25 == 0x24u) {
                const std::uint32_t b = 0x40000000u | (static_cast<std::uint32_t>((static_cast<std::int32_t>(back) - static_cast<std::int32_t>(pc) - 8) / 8) & 0x7FFu);
                std::memcpy(p.code.data() + pc, &b, 4);
            }
        std::string name, body = generate(p, name, nullptr, true);
        const std::string mine = std::format("vu0_{:03X}", p.entry);
        replace_all(body, name, mine);
        replace_all(body, "at(mem, ", "at0(mem, ");
        replace_all(body, "vu::interpret(1, exit_pc);", "r.tpc = exit_pc;");
        text += body;
        table += std::format("    {{0x{:03X}u, {}}},\n", p.entry, mine);
        ++count;
    }
    text += std::format("const vu::Unit0Program kUnit0[] = {{\n{}}};\n\n}}\n\nvoid register_generated_vu0() {{ ps2::vu::register_unit0(gen::kUnit0, {}u, 0x{:016X}ull); }}\n", table, count, h);
    std::ofstream(argv[3]) << text;
    std::printf("%d programs of unit 0\n", count);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 4 && std::string(argv[1]) == "--unit0") return unit0(argc, argv);
    g_kernels = !std::getenv("NO_KERNELS");
    if (argc < 3) {
        std::fprintf(stderr, "usage: vurecomp <recorded programs dir> <out dir>\n");
        return 1;
    }
    const fs::path in_dir = argv[1], out_dir = argv[2];
    std::vector<Program> programs;
    for (const auto &e : fs::directory_iterator(in_dir)) {
        if (e.path().extension() != ".bin") continue;
        unsigned long long key = 0;
        unsigned entry = 0;
        if (std::sscanf(e.path().stem().string().c_str(), "%llx_%x", &key, &entry) != 2) continue;
        std::ifstream f(e.path(), std::ios::binary);
        Program p{key, entry, std::vector<std::uint8_t>(kMask + 1)};
        f.read(reinterpret_cast<char *>(p.code.data()), static_cast<std::streamsize>(p.code.size()));
        const auto pcs = ps2::vu::reachable(p.code.data(), kMask, entry);
        if (ps2::vu::program_key(p.code.data(), pcs, entry) != key) {
            std::fprintf(stderr, "%s: key mismatch, skipped\n", e.path().filename().c_str());
            continue;
        }
        if (ps2::vu::branch_in_delay_slot(p.code.data(), kMask, entry)) continue;
        programs.push_back(std::move(p));
    }
    std::set<std::uint64_t> keys;
    for (const Program &p : programs) keys.insert(p.key);
    if (argc > 3 && !programs.empty()) {
        const std::vector<std::uint8_t> image = programs[0].code;
        std::set<std::uint32_t> after, targets;
        for (std::uint32_t pc = 0; pc <= kMask; pc += 8) {
            const std::uint32_t lo = word(image, pc), hi = word(image, pc + 4), op = lo >> 25;
            if (hi & 0x40000000u) after.insert((pc + 16u) & kMask);
            if (hi & 0x80000000u) continue;
            const std::int32_t by = static_cast<std::int32_t>(lo << 21) >> 21;
            if (op == 0x20 || op == 0x21 || (op >= 0x28 && op <= 0x2F)) targets.insert((pc + 8u + static_cast<std::uint32_t>(by) * 8u) & kMask);
            if (op == 0x20 || op == 0x24) after.insert((pc + 16u) & kMask);
            if (op == 0x21 || op == 0x25) targets.insert((pc + 16u) & kMask);
        }
        std::set<std::uint32_t> entries;
        for (const std::uint32_t pc : after)
            if (!targets.count(pc)) entries.insert(pc);
        for (std::uint32_t pc = 8; pc + 8 <= kMask; pc += 8) {
            const std::uint32_t lo = word(image, pc), hi = word(image, pc + 4);
            if ((hi & 0x80000000u) || (lo >> 25) != 0x40u || (lo & 0x7FFu) != 0x6BCu) continue;
            entries.insert(pc);
            entries.insert(pc + 8);
            if (word(image, pc - 8) >> 25 == 0x21u) entries.insert(pc - 8);
        }
        for (const Kernel &k : kKernels)
            if (!std::strcmp(k.name, "transform")) entries.insert(0x2E08);
        std::size_t more = 0;
        for (const std::uint32_t entry : entries) {
            if (ps2::vu::branch_in_delay_slot(image.data(), kMask, entry)) continue;
            const std::uint64_t key = ps2::vu::program_key(image.data(), ps2::vu::reachable(image.data(), kMask, entry), entry);
            if (keys.insert(key).second) programs.push_back(Program{key, entry, image}), ++more;
        }
        std::printf("%zu recorded programs, %zu more starts\n", programs.size() - more, more);
    }
    const std::size_t recorded = programs.size();
    for (std::size_t i = 0; i < recorded; ++i) {
        std::set<std::uint32_t> targets;
        for (std::uint32_t pc : ps2::vu::reachable(programs[i].code.data(), kMask, programs[i].entry)) {
            const std::uint32_t lo = word(programs[i].code, pc), hi = word(programs[i].code, pc + 4);
            if (hi & 0x80000000u) continue;
            const std::uint32_t op = lo >> 25;
            if (op == 0x21 || op == 0x25) targets.insert((pc + 16u) & kMask);
            if (op == 0x08 && ((lo >> 11) & 15u) == 0) targets.insert(((((lo >> 10) & 0x7800u) | (lo & 0x7FFu)) * 8u) & kMask);
        }
        for (std::uint32_t target : targets) {
            const std::uint64_t key = ps2::vu::program_key(programs[i].code.data(), ps2::vu::reachable(programs[i].code.data(), kMask, target), target);
            if (ps2::vu::branch_in_delay_slot(programs[i].code.data(), kMask, target)) continue;
            if (keys.insert(key).second) programs.push_back(Program{key, target, programs[i].code});
        }
    }
    std::sort(programs.begin(), programs.end(), [](const Program &a, const Program &b) { return a.key < b.key; });
    for (bool changed = true; changed;) {
        changed = false;
        for (const Program &p : programs) {
            Lanes entry{};
            std::string unused;
            generate(p, unused, &entry);
            if (std::getenv("LIVE_IN")) {
                std::string which;
                for (std::size_t r = 1; r < entry.size(); ++r)
                    if (entry[r]) which += std::format(" vf{}:{:X}", r, entry[r]);
                std::printf("start %04X%s\n", p.entry, which.c_str());
            }
            for (std::size_t r = 0; r < entry.size(); ++r)
                if (entry[r] & ~g_carried[r]) {
                    g_carried[r] |= entry[r];
                    changed = true;
                }
        }
    }
    fs::create_directories(out_dir);
    for (const auto &e : fs::directory_iterator(out_dir))
        if (e.path().filename().string().rfind("vu1_", 0) == 0) fs::remove(e.path());
    const std::size_t per_file = 16;
    std::vector<std::string> names;
    for (std::size_t first = 0; first < programs.size(); first += per_file) {
        std::string text = "#include \"ps2/vu_neon.hpp\"\n#include \"vu_kernels.hpp\"\n\nnamespace gen {\n\nusing namespace ps2;\nusing namespace ps2::vuops;\nusing namespace ps2::vun;\n\n";
        for (std::size_t i = first; i < std::min(programs.size(), first + per_file); ++i) {
            std::string name;
            text += generate(programs[i], name);
            names.push_back(name);
        }
        text += "}\n";
        std::ofstream(out_dir / std::format("vu1_{:03}.cpp", first / per_file)) << text;
    }
    std::string table = "#include \"ps2/vu_ops.hpp\"\n\nnamespace gen {\n";
    for (const auto &n : names) table += std::format("void {}(ps2::Vu0Regs &r, std::uint8_t *mem);\n", n);
    table += "\nconst ps2::vu::Program kVuPrograms[] = {\n";
    for (std::size_t i = 0; i < programs.size(); ++i) table += std::format("    {{0x{:016X}ull, {}}},\n", programs[i].key, names[i]);
    if (programs.empty()) table += "    {0, nullptr},\n";
    table += std::format("}};\n\n}}\n\nvoid register_generated_vu() {{ ps2::vu::register_programs(gen::kVuPrograms, {}u); }}\n", programs.size());
    std::ofstream(out_dir / "vu1_table.cpp") << table;
    std::printf("%zu VU1 programs, %zu of them jump targets\n", programs.size(), programs.size() - recorded);
    return 0;
}
