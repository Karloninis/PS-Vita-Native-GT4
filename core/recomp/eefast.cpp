#include "analysis.hpp"
#include "elf.hpp"
#include "r5900.hpp"

#include <algorithm>
#include <bitset>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using namespace recomp;
using enum Op;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;

enum : unsigned { kL = 0, kU = 36, kF = 68, kAcc = 100, kCc = 101, kSa = 102, kFcr = 103, kV = 104, kI = 136, kVacc = 152, kVq, kVimm, kVr, kVflags, kVclip, kH = 192, kItems = 228 };
constexpr unsigned kRegs = 36, kLo = 32, kHi = 33, kLo1 = 34, kHi1 = 35;
using Items = std::bitset<kItems>;
u64 upper(const Items &s) { return (s >> kH).to_ullong(); }
Items upper_items(u64 m) { return Items(m) << kH; }

struct Fx {
    Items use, def;
    Items more;
};

bool with_hilo(Op op) {
    switch (op) {
    case Pmfhl: case Pmthl: case Pmaddw: case Pmsubw: case Pmadduw: case Pmultw: case Pmultuw: case Pmulth: case Pmaddh: case Pmsubh: case Phmadh: case Phmsbh:
    case Pdivw: case Pdivuw: case Pdivbw: case Pmfhi: case Pmflo: case Pmthi: case Pmtlo: return true;
    default: return false;
    }
}
bool is_mmi(Op op) { return op == Plzcw || (op >= Pmfhl && op <= Pexcw); }
bool is_vu(Op op) { return op >= Vaddbc && op <= Vrxor; }

void vu_fx(const Insn &i, Fx &e) {
    const unsigned fs = i.fs(), ft = i.ft(), fd = i.fd(), dest = i.dest();
    auto use = [&](unsigned k) { e.use.set(k); };
    auto def = [&](unsigned k) { e.def.set(k); };
    auto put = [&](unsigned r, unsigned m) { if (m != 15) use(kV + r); def(kV + r); };
    const auto arith = [&](bool to_acc, bool with_acc, bool bc, bool two) {
        use(kV + fs);
        if (two) use(kV + ft);
        (void)bc;
        if (with_acc) use(kVacc);
        if (to_acc) { if (dest != 15) use(kVacc); def(kVacc); }
        else put(fd, dest);
        def(kVflags);
    };
    switch (i.op) {
    case Vaddbc: case Vsubbc: case Vmulbc: case Vadd: case Vmul: case Vsub: arith(false, false, true, true); break;
    case Vmaddbc: case Vmsubbc: case Vmadd: case Vmsub: arith(false, true, true, true); break;
    case Vmaxbc: case Vminibc: case Vmax: case Vmini: use(kV + fs); use(kV + ft); put(fd, dest); break;
    case Vmulq: case Vaddq: case Vsubq: arith(false, false, false, false); use(kVq); break;
    case Vmaddq: case Vmsubq: arith(false, true, false, false); use(kVq); break;
    case Vmuli: case Vaddi: case Vsubi: arith(false, false, false, false); use(kVimm); break;
    case Vmaddi: case Vmsubi: arith(false, true, false, false); use(kVimm); break;
    case Vmaxi: case Vminii: use(kV + fs); use(kVimm); put(fd, dest); break;
    case Vopmsub: use(kV + fs); use(kV + ft); use(kVacc); use(kV + fd); def(kV + fd); def(kVflags); break;
    case Viadd: case Visub: case Viand: case Vior: use(kI + (fs & 15)); use(kI + (ft & 15)); def(kI + (fd & 15)); break;
    case Viaddi: use(kI + (fs & 15)); def(kI + (ft & 15)); break;
    case Vaddabc: case Vsubabc: case Vmulabc: case Vadda: case Vsuba: case Vmula: arith(true, false, true, true); break;
    case Vmaddabc: case Vmsubabc: case Vmadda: case Vmsuba: arith(true, true, true, true); break;
    case Vmulaq: case Vaddaq: case Vsubaq: arith(true, false, false, false); use(kVq); break;
    case Vmaddaq: case Vmsubaq: arith(true, true, false, false); use(kVq); break;
    case Vmulai: case Vaddai: case Vsubai: arith(true, false, false, false); use(kVimm); break;
    case Vmaddai: case Vmsubai: arith(true, true, false, false); use(kVimm); break;
    case Vopmula: use(kV + fs); use(kV + ft); use(kVacc); def(kVacc); def(kVflags); break;
    case Vitof0: case Vitof4: case Vitof12: case Vitof15: case Vftoi0: case Vftoi4: case Vftoi12: case Vftoi15: case Vabs: case Vmove: case Vmr32:
        use(kV + fs); put(ft, dest); break;
    case Vclip: use(kV + fs); use(kV + ft); use(kVclip); def(kVclip); break;
    case Vnop: case Vwaitq: break;
    case Vlqi: case Vlqd: use(kI + (fs & 15)); put(ft, dest); def(kI + (fs & 15)); break;
    case Vsqi: case Vsqd: use(kI + (ft & 15)); use(kV + fs); def(kI + (ft & 15)); break;
    case Vdiv: case Vrsqrt: use(kV + fs); use(kV + ft); use(kVflags); def(kVq); break;
    case Vsqrt: use(kV + ft); def(kVq); break;
    case Vmtir: use(kV + fs); def(kI + (ft & 15)); break;
    case Vmfir: use(kI + (fs & 15)); put(ft, dest); break;
    case Vilwr: use(kI + (fs & 15)); def(kI + (ft & 15)); break;
    case Viswr: use(kI + (fs & 15)); use(kI + (ft & 15)); break;
    case Vrnext: use(kVr); put(ft, dest); def(kVr); break;
    case Vrget: use(kVr); put(ft, dest); break;
    case Vrinit: use(kV + fs); def(kVr); break;
    case Vrxor: use(kVr); use(kV + fs); def(kVr); break;
    default:
        for (unsigned k = kV; k <= kVclip; ++k) use(k);
        break;
    }
    e.use.reset(kV);
    e.def.reset(kV);
    e.use.reset(kI);
    e.def.reset(kI);
}

Fx fx(const Insn &i) {
    Fx e;
    const unsigned rs = i.rs(), rt = i.rt(), rd = i.rd();
    const auto g = [&](unsigned r) { if (r) e.use.set(kL + r); };
    const auto gh = [&](unsigned r) { if (r) e.use.set(kL + r), e.use.set(kH + r); };
    const auto gm = [&](unsigned r) { if (r) e.use.set(kL + r), e.more.set(kH + r); };
    const auto gq = [&](unsigned r) { if (r) gh(r), e.use.set(kU + r); };
    const auto d = [&](unsigned r) { if (r) e.def.set(kL + r), e.def.set(kH + r); };
    const auto dq = [&](unsigned r) { if (r) d(r), e.def.set(kU + r); };
    const auto fu = [&](unsigned r) { e.use.set(kF + r); };
    const auto fd = [&](unsigned r) { e.def.set(kF + r); };
    switch (i.op) {
    case Sll: case Srl: case Sra: case Dsll32: if (i.word) g(rt), d(rd); break;
    case Dsll: gm(rt), d(rd); break;
    case Dsrl: case Dsra: case Dsrl32: case Dsra32: gh(rt), d(rd); break;
    case Sllv: case Srlv: case Srav: case Add: case Addu: case Sub: case Subu: g(rs), g(rt), d(rd); break;
    case Dsllv: g(rs), gm(rt), d(rd); break;
    case Dsrlv: case Dsrav: g(rs), gh(rt), d(rd); break;
    case And: case Or: case Xor: case Nor: case Dadd: case Daddu: case Dsub: case Dsubu: gm(rs), gm(rt), d(rd); break;
    case Slt: case Sltu: gh(rs), gh(rt), d(rd); break;
    case Movz: case Movn: gm(rs), gh(rt), gm(rd), d(rd); break;
    case Mfhi: gm(kHi), d(rd); break;
    case Mflo: gm(kLo), d(rd); break;
    case Mfhi1: gm(kHi1), d(rd); break;
    case Mflo1: gm(kLo1), d(rd); break;
    case Mthi: gm(rs), d(kHi); break;
    case Mtlo: gm(rs), d(kLo); break;
    case Mthi1: gm(rs), d(kHi1); break;
    case Mtlo1: gm(rs), d(kLo1); break;
    case Mult: case Multu: g(rs), g(rt), d(kLo), d(kHi), d(rd); break;
    case Madd: case Maddu: g(rs), g(rt), g(kLo), g(kHi), d(kLo), d(kHi), d(rd); break;
    case Mult1: case Multu1: g(rs), g(rt), d(kLo1), d(kHi1), d(rd); break;
    case Madd1: case Maddu1: g(rs), g(rt), g(kLo1), g(kHi1), d(kLo1), d(kHi1), d(rd); break;
    case Div: case Divu: g(rs), g(rt), d(kLo), d(kHi); break;
    case Div1: case Divu1: g(rs), g(rt), d(kLo1), d(kHi1); break;
    case Mfsa: e.use.set(kSa), d(rd); break;
    case Mtsa: case Mtsab: case Mtsah: g(rs), e.def.set(kSa); break;
    case Tge: case Tgeu: case Tlt: case Tltu: case Teq: case Tne: gh(rs), gh(rt); break;
    case Tgei: case Tgeiu: case Tlti: case Tltiu: case Teqi: case Tnei: gh(rs); break;
    case Addi: case Addiu: case Andi: g(rs), d(rt); break;
    case Slti: case Sltiu: gh(rs), d(rt); break;
    case Ori: case Xori: case Daddi: case Daddiu: gm(rs), d(rt); break;
    case Lui: d(rt); break;
    case Lb: case Lbu: case Lh: case Lhu: case Lw: case Lwu: case Ld: g(rs), d(rt); break;
    case Lwl: g(rs), g(rt), d(rt); break;
    case Lwr: case Ldl: case Ldr: g(rs), gh(rt), d(rt); break;
    case Lq: g(rs), dq(rt); break;
    case Sq: g(rs), gq(rt); break;
    case Sb: case Sh: case Sw: case Swl: case Swr: g(rs), g(rt); break;
    case Sd: case Sdl: case Sdr: g(rs), gh(rt); break;
    case Lwc1: g(rs), fd(i.ft()); break;
    case Swc1: g(rs), fu(i.ft()); break;
    case Lqc2: g(rs); if (i.ft()) e.def.set(kV + i.ft()); break;
    case Sqc2: g(rs); if (i.ft()) e.use.set(kV + i.ft()); break;
    case Beq: case Bne: case Beql: case Bnel: gh(rs), gh(rt); break;
    case Blez: case Bgtz: case Bltz: case Bgez: case Blezl: case Bgtzl: case Bltzl: case Bgezl: case Bltzal: case Bgezal: case Bltzall: case Bgezall: gh(rs); break;
    case Jr: case Jalr: g(rs); break;
    case Bc1f: case Bc1t: case Bc1fl: case Bc1tl: e.use.set(kCc); break;
    case Mfc0: d(rt); break;
    case Mtc0: g(rt); break;
    case Mfc1: fu(i.fs()), d(rt); break;
    case Mtc1: g(rt), fd(i.fs()); break;
    case Cfc1: e.use.set(kCc), e.use.set(kFcr), d(rt); break;
    case Ctc1: g(rt), e.def.set(kCc), e.def.set(kFcr); break;
    case AddS: case SubS: case MulS: case DivS: case RsqrtS: case MaxS: case MinS: fu(i.fs()), fu(i.ft()), fd(i.fd()); break;
    case SqrtS: fu(i.ft()), fd(i.fd()); break;
    case AbsS: case MovS: case NegS: case CvtWS: case CvtSW: fu(i.fs()), fd(i.fd()); break;
    case AddaS: case SubaS: case MulaS: fu(i.fs()), fu(i.ft()), e.def.set(kAcc); break;
    case MaddS: case MsubS: e.use.set(kAcc), fu(i.fs()), fu(i.ft()), fd(i.fd()); break;
    case MaddaS: case MsubaS: e.use.set(kAcc), fu(i.fs()), fu(i.ft()), e.def.set(kAcc); break;
    case CEq: case CLt: case CLe: fu(i.fs()), fu(i.ft()), e.def.set(kCc); break;
    case CF: e.def.set(kCc); break;
    case Qmfc2: if (i.fs()) e.use.set(kV + i.fs()); dq(rt); break;
    case Qmtc2: gq(rt); if (i.fs()) e.def.set(kV + i.fs()); break;
    case Cfc2:
        if (i.fs() < 16) { if (i.fs()) e.use.set(kI + i.fs()); }
        else for (unsigned k = kVq; k <= kVclip; ++k) e.use.set(k);
        d(rt);
        break;
    case Ctc2:
        g(rt);
        if (i.fs() < 16) { if (i.fs()) e.def.set(kI + i.fs()); }
        else for (unsigned k = kVq; k <= kVclip; ++k) e.use.set(k);
        break;
    default:
        if (is_mmi(i.op)) {
            gq(rs), gq(rt), dq(rd);
            if (i.op == Plzcw) e.def.reset(kU + rd);
            if (i.op == Pmfhl || i.op == Psllvw || i.op == Psrlvw || i.op == Psravw) gq(rd);
            if (with_hilo(i.op)) for (unsigned k = kLo; k <= kHi1; ++k) gh(k);
            if (i.op == Qfsrv) e.use.set(kSa);
            if (!rd) e.def.reset(kL), e.def.reset(kH), e.def.reset(kU);
        } else if (is_vu(i.op)) vu_fx(i, e);
        break;
    }
    return e;
}

constexpr s32 kNowhere = 0x7FFFFFFF;

struct Facts {
    bool on = false;
    u64 narrow = 1;
    u32 known = 1;
    u32 value[32] = {};
    u32 frame = 0;
    s32 place[32] = {};
    u64 intact = 0;
    std::uint8_t from[32] = {};
    s32 slot[64];
    Facts() { std::fill(std::begin(slot), std::end(slot), kNowhere); }
    static Facts at_start() {
        Facts f;
        f.on = true;
        f.narrow = 1ull | 1ull << 28 | 1ull << 29 | 1ull << 31;
        f.frame = 1u << 29;
        f.intact = ~0ull;
        for (unsigned r = 1; r < 32; ++r) f.from[r] = static_cast<std::uint8_t>(r);
        return f;
    }
    static Facts unknown() {
        Facts f;
        f.on = true;
        f.narrow = 1ull | 1ull << 29;
        return f;
    }
    bool merge(const Facts &o) {
        if (!o.on) return false;
        if (!on) {
            *this = o;
            return true;
        }
        bool changed = false;
        const auto keep = [&](auto &mine, auto now) { if (mine != now) mine = now, changed = true; };
        keep(narrow, narrow & o.narrow);
        u32 k = known & o.known;
        for (unsigned r = 1; r < 32; ++r) if ((k >> r & 1) && value[r] != o.value[r]) k &= ~(1u << r);
        keep(known, k);
        u32 p = frame & o.frame;
        for (unsigned r = 1; r < 32; ++r) if ((p >> r & 1) && place[r] != o.place[r]) p &= ~(1u << r);
        keep(frame, p);
        keep(intact, intact & o.intact);
        for (unsigned r = 1; r < 32; ++r) if (from[r] != o.from[r]) keep(from[r], std::uint8_t{0});
        for (unsigned r = 0; r < 64; ++r) if (slot[r] != o.slot[r]) keep(slot[r], kNowhere);
        return changed;
    }
    void call(u64 preserved, unsigned link, u32 ret, u64 narrow_after) {
        const u32 g = static_cast<u32>(preserved) | 1u << 29;
        narrow = (narrow & (g | 1u)) | (narrow_after & ~static_cast<u64>(g));
        known &= g | 1u;
        frame &= g;
        intact &= preserved | 1ull << 29;
        for (unsigned r = 1; r < 32; ++r) if (!(g >> r & 1)) from[r] = 0;
        if (link) set_known(link, ret), intact &= ~(1ull << link), from[link] = 0;
    }
    void set_known(unsigned r, u32 v) {
        if (!r) return;
        known |= 1u << r;
        value[r] = v;
        narrow |= 1ull << r;
        frame &= ~(1u << r);
    }
    bool is(unsigned r) const { return narrow >> r & 1; }
    bool constant(unsigned r) const { return known >> r & 1; }
};

void step(Facts &t, const Insn &i) {
    const unsigned rs = i.rs(), rt = i.rt(), rd = i.rd();
    const auto is = [&](unsigned r) { return t.is(r); };
    unsigned bytes = 0, held = 64;
    switch (i.op) {
    case Sb: bytes = 1; break;
    case Sh: bytes = 2; break;
    case Sw: case Swl: case Swr: bytes = 4; break;
    case Sd: bytes = 8, held = rt; break;
    case Sdl: case Sdr: bytes = 8; break;
    case Sq: bytes = 16, held = rt; break;
    case Sqc2: bytes = 16; break;
    case Swc1: bytes = 4, held = 32 + i.ft(); break;
    default: break;
    }
    if (bytes && (t.frame >> rs & 1)) {
        s32 at = t.place[rs] + i.simm();
        if (i.op == Sdl || i.op == Sdr || i.op == Swl || i.op == Swr) at &= -static_cast<s32>(bytes);
        for (unsigned r = 0; r < 64; ++r) {
            if (t.slot[r] == kNowhere) continue;
            const s32 n = r < 32 ? 8 : 4;
            if (at < t.slot[r] + n && t.slot[r] < at + static_cast<s32>(bytes) && !(held == r && at == t.slot[r] && (t.intact >> r & 1))) t.slot[r] = kNowhere;
        }
        if (held < 64 && held && (t.intact >> held & 1)) t.slot[held] = at;
    }
    const auto def = [&](unsigned r, bool narrow) {
        if (!r) return;
        t.narrow = narrow ? t.narrow | 1ull << r : t.narrow & ~(1ull << r);
        if (r < 32) t.known &= ~(1u << r), t.frame &= ~(1u << r), t.intact &= ~(1ull << r), t.from[r] = 0;
    };
    const auto set = [&](unsigned r, u32 v) { if (r) def(r, true), t.set_known(r, v); };
    const auto copy = [&](unsigned to, unsigned from) {
        if (!to || to == from) return;
        const bool n = is(from), k = t.constant(from), f = t.frame >> from & 1;
        const std::uint8_t first = t.from[from];
        const u32 v = t.value[from];
        const s32 p = t.place[from];
        def(to, n);
        if (k) t.set_known(to, v);
        if (f) t.frame |= 1u << to, t.place[to] = p;
        t.from[to] = first;
        if (first == to) t.intact |= 1ull << to;
    };
    const auto def_narrow = [&](unsigned r) { if (r) t.narrow |= 1ull << r; };
    const auto k = [&](unsigned r) { return t.constant(r); };
    const auto v = [&](unsigned r) { return r ? t.value[r] : 0u; };
    switch (i.op) {
    case Sll: if (!i.word) break; if (k(rt)) set(rd, v(rt) << i.sa()); else def(rd, true); break;
    case Srl: if (k(rt)) set(rd, v(rt) >> i.sa()); else def(rd, true); break;
    case Sra: case Sllv: case Srlv: case Srav: case Sub: case Slt: case Sltu: def(rd, true); break;
    case Subu:
        if (k(rs) && k(rt)) set(rd, v(rs) - v(rt));
        else if ((t.frame >> rs & 1) && k(rt)) { const s32 p = t.place[rs] - static_cast<s32>(v(rt)); def(rd, true); if (rd) t.frame |= 1u << rd, t.place[rd] = p; }
        else def(rd, true);
        break;
    case Add: case Addu:
        if (k(rs) && k(rt)) set(rd, v(rs) + v(rt));
        else if ((t.frame >> rs & 1) && k(rt)) { const s32 p = t.place[rs] + static_cast<s32>(v(rt)); def(rd, true); if (rd) t.frame |= 1u << rd, t.place[rd] = p; }
        else if ((t.frame >> rt & 1) && k(rs)) { const s32 p = t.place[rt] + static_cast<s32>(v(rs)); def(rd, true); if (rd) t.frame |= 1u << rd, t.place[rd] = p; }
        else if (!rt) copy(rd, rs), def_narrow(rd);
        else if (!rs) copy(rd, rt), def_narrow(rd);
        else def(rd, true);
        break;
    case Addi: case Addiu:
        if (k(rs)) set(rt, v(rs) + static_cast<u32>(i.simm()));
        else if (t.frame >> rs & 1) { const s32 p = t.place[rs] + i.simm(); def(rt, true); if (rt) t.frame |= 1u << rt, t.place[rt] = p; }
        else def(rt, true);
        break;
    case Lui: set(rt, i.uimm() << 16); break;
    case Ori: if (k(rs)) set(rt, v(rs) | i.uimm()); else def(rt, is(rs)); break;
    case Xori: if (k(rs)) set(rt, v(rs) ^ i.uimm()); else def(rt, is(rs)); break;
    case Andi: if (k(rs)) set(rt, v(rs) & i.uimm()); else def(rt, true); break;
    case Slti: case Sltiu: def(rt, true); break;
    case Daddu: case Dadd: if (!rt) copy(rd, rs); else if (!rs) copy(rd, rt); else def(rd, false); if (!rs && !rt) set(rd, 0); break;
    case Or:
        if (k(rs) && k(rt)) set(rd, v(rs) | v(rt));
        else if (!rt) copy(rd, rs);
        else if (!rs) copy(rd, rt);
        else def(rd, is(rs) && is(rt));
        break;
    case And:
        if (k(rs) && k(rt)) set(rd, v(rs) & v(rt));
        else def(rd, (is(rs) && is(rt)) || (k(rs) && !(v(rs) >> 31)) || (k(rt) && !(v(rt) >> 31)));
        break;
    case Xor: case Nor: def(rd, is(rs) && is(rt)); break;
    case Movz: case Movn: def(rd, is(rd) && is(rs)); break;
    case Daddi: case Daddiu: if (!rs) set(rt, static_cast<u32>(i.simm())); else if (!i.simm()) copy(rt, rs); else def(rt, false); break;
    case Dsra32: def(rd, true); break;
    case Dsrl32: def(rd, i.sa() != 0); break;
    case Dsub: case Dsubu: case Dsll: case Dsrl: case Dsra: case Dsll32: case Dsllv: case Dsrlv: case Dsrav: def(rd, false); break;
    case Mfhi: def(rd, is(kHi)); break;
    case Mflo: def(rd, is(kLo)); break;
    case Mfhi1: def(rd, is(kHi1)); break;
    case Mflo1: def(rd, is(kLo1)); break;
    case Mthi: def(kHi, is(rs)); break;
    case Mtlo: def(kLo, is(rs)); break;
    case Mthi1: def(kHi1, is(rs)); break;
    case Mtlo1: def(kLo1, is(rs)); break;
    case Mult: case Multu: case Madd: case Maddu: def(kLo, true), def(kHi, true), def(rd, true); break;
    case Mult1: case Multu1: case Madd1: case Maddu1: def(kLo1, true), def(kHi1, true), def(rd, true); break;
    case Div: case Divu: def(kLo, true), def(kHi, true); break;
    case Div1: case Divu1: def(kLo1, true), def(kHi1, true); break;
    case Mfsa: def(rd, true); break;
    case Lb: case Lbu: case Lh: case Lhu: case Lw: def(rt, true); break;
    case Ld: case Lq: {
        const bool back = rt && rt < 32 && (t.frame >> rs & 1) && t.slot[rt] == t.place[rs] + i.simm();
        def(rt, rt == 31 && back);
        if (back) t.intact |= 1ull << rt, t.from[rt] = static_cast<std::uint8_t>(rt);
        break;
    }
    case Lwu: case Lwl: case Lwr: case Ldl: case Ldr: def(rt, i.op == Lwl || (i.op == Lwr && is(rt))); break;
    case Lwc1: {
        const unsigned r = 32 + i.ft();
        if ((t.frame >> rs & 1) && t.slot[r] == t.place[rs] + i.simm()) t.intact |= 1ull << r;
        else t.intact &= ~(1ull << r);
        break;
    }
    case Mfc0: case Mfc1: case Cfc1: case Cfc2: def(rt, true); break;
    case Qmfc2: def(rt, false); break;
    default: {
        const Fx e = fx(i);
        for (unsigned r = 1; r < kRegs; ++r) if (e.def[kL + r]) def(r, false);
        for (unsigned r = 0; r < 32; ++r) if (e.def[kF + r]) t.intact &= ~(1ull << (32 + r));
        if (with_hilo(i.op)) for (unsigned r = kLo; r <= kHi1; ++r) def(r, false);
        break;
    }
    }
}

enum class End { Fall, Branch, Jump, Call, CallPointer, Return, JumpPointer, Table, Syscall, Stop };

struct Block {
    u32 at = 0;
    std::vector<Insn> code;
    End end = End::Fall;
    Insn branch{};
    bool has_slot = false;
    Insn slot{};
    u32 taken_to = 0, next_to = 0;
    int taken = -1, next = -1;
    std::vector<int> cases;
    std::vector<u32> case_to;
    std::vector<int> preds;
    bool likely_slot = false;
    bool resumable = false, anyone = false;
    bool shared = false;
    bool elsewhere = false;
    int syscall = -1;
    bool dead = false;
    bool gone = false;
    u32 charge = 0;
};

struct Function {
    u32 start = 0, end = 0;
    std::vector<Block> blocks;
    std::vector<u32> entries;
    bool pointed_at = false, odd_jump = false;
    u64 preserved = ~0ull, given_back = 0;
    u64 narrow_in = 0, narrow_out = 0;
    u64 words = 0;
    Items use, kill, exit;
};

struct Table { u32 at = 0, count = 0; std::vector<u32> targets; u32 load = 0; };

class Translator {
public:
    Translator(const Image &image, Program &program) : image_(image), p_(program) {}
    std::map<u32, std::string> hooks;
    std::unordered_map<u32, unsigned long long> seen;
    unsigned long long often_from = 1000;
    std::map<u32, std::string> within;
    std::vector<u32> never_returns;
    bool keep_all = false, trace = false, mark_stale = false;
    std::unordered_set<u32> anywhere;
    std::string out;

    void run() {
        find_tables();
        find_functions();
        build_blocks();
        find_charges();
        find_preserved();
        narrow_at_.assign((p_.end - p_.base) >> 2, 0);
        find_words();
        find_narrow();
        find_uses();
        find_exits();
        if (const char *at = std::getenv("EEFAST_BLAME")) {
            const unsigned item = static_cast<unsigned>(std::atoi(at));
            for (const Function &f : f_) {
                if (!f.use[item]) continue;
                std::string from;
                bool own = false;
                const std::vector<Items> in = liveness(f, Items());
                for (const Block &b : f.blocks) {
                    if (b.dead) continue;
                    for (const Insn &i : b.code) own |= fx(i).use[item];
                    if (b.has_slot) own |= fx(b.slot).use[item];
                    if (b.end == End::JumpPointer || (b.end == End::Return && b.elsewhere)) own = true;
                    for (const u32 to : {b.end == End::Call || b.taken < 0 ? b.taken_to : 0u, b.next < 0 && !b.gone ? b.next_to : 0u}) {
                        if (!to) continue;
                        const int g = code(to) ? function_at(to) : -1;
                        if (g < 0) own = true, from += std::format(" ?{:X}", to);
                        else if (f_[static_cast<std::size_t>(g)].use[item]) from += std::format(" {:X}", to);
                    }
                }
                std::fprintf(stderr, "blame %08X %s%s\n", f.start, own ? "OWN" : "", from.substr(0, 60).c_str());
            }
        }
        if (const char *at = std::getenv("EEFAST_SHOW"))
            for (char *end = nullptr; *at; at = end) {
                const u32 a = static_cast<u32>(std::strtoul(at, &end, 16));
                if (end == at) break;
                if (const int g = function_at(a); g >= 0) {
                    const Function &f = f_[static_cast<std::size_t>(g)];
                    std::fprintf(stderr, "%08X..%08X pointed %d\n  use %s\n  exit %s\n  kill %s\n  preserved %016llX back %016llX narrow in %llX out %llX\n", f.start, f.end, f.pointed_at, show(f.use).c_str(), show(f.exit).c_str(),
                                 show(f.kill).c_str(), static_cast<unsigned long long>(f.preserved), static_cast<unsigned long long>(f.given_back), static_cast<unsigned long long>(f.narrow_in), static_cast<unsigned long long>(f.narrow_out));
                }
            }
        write();
    }

private:
    const Image &image_;
    Program &p_;
    std::vector<Function> f_;
    std::map<u32, Table> tables_;
    std::unordered_map<u32, u32> table_load_;
    std::unordered_set<u32> pointers_;
    std::unordered_map<u32, u32> charge_, charge_after_;
    std::vector<bool> saves_;
    std::vector<u64> narrow_at_;
    u64 narrow_any_out_ = 0;
    std::unordered_map<u32, Items> middle_;
    const Items use_any_ = argument_set(), kill_any_ = lost_set();
    Items exit_any_;
    static constexpr u64 kKept = 0x70FF0000ull | 0xFFF00000ull << 32;
    const u64 preserved_any_ = kKept;
    static Items argument_set() {
        Items u;
        for (unsigned k = 4; k <= 11; ++k) u.set(kL + k), u.set(kH + k);
        for (unsigned k : {28u, 29u, 31u}) u.set(kL + k);
        for (unsigned k = 12; k <= 19; ++k) u.set(kF + k);
        return u;
    }
    static Items lost_set() {
        Items u;
        u.set();
        for (unsigned k = 0; k < 32; ++k) {
            if (kKept >> k & 1) u.reset(kL + k), u.reset(kH + k), u.reset(kU + k);
            if (kKept >> (32 + k) & 1) u.reset(kF + k);
        }
        return u;
    }

    Insn at(u32 a) const { return decode(*image_.word(a), a); }
    bool code(u32 a) const { return p_.is_code(a); }
    int function_at(u32 a) const {
        const auto it = std::lower_bound(f_.begin(), f_.end(), a, [](const Function &f, u32 x) { return f.start < x; });
        return it != f_.end() && it->start == a ? static_cast<int>(it - f_.begin()) : -1;
    }

    bool constant_before(u32 pc, unsigned reg, u32 &v, int depth = 0) const {
        if (depth > 4) return false;
        for (u32 a = pc - 4, n = 0; n < 400 && code(a); a -= 4, ++n) {
            const Insn i = at(a);
            const Fx e = fx(i);
            if (flow(i.op) == Flow::JumpRegister && i.rs() == 31 && n > 2) return false;
            if (!e.def[kL + reg]) {
                if ((i.op == Jal || i.op == Jalr) && reg < 16) return false;
                continue;
            }
            if (i.op == Lui) { v = i.uimm() << 16; return true; }
            if (i.op == Addiu || i.op == Ori) {
                u32 b = 0;
                if (i.rs() && !constant_before(a, i.rs(), b, depth + 1)) return false;
                v = i.op == Addiu ? b + static_cast<u32>(i.simm()) : b | i.uimm();
                return true;
            }
            if (i.op == Daddu && !i.rt()) return constant_before(a, i.rs(), v, depth + 1);
            return false;
        }
        return false;
    }
    void find_tables() {
        unsigned jumps = 0;
        for (u32 pc = p_.base; pc < p_.end; pc += 4) {
            if (!code(pc)) continue;
            const Insn jr = at(pc);
            if (jr.op != Jr || jr.rs() == 31) continue;
            ++jumps;
            Table t;
            for (u32 a = pc - 4, n = 0; n < 16 && code(a); a -= 4, ++n) {
                const Insn lw = at(a);
                if (!fx(lw).def[kL + jr.rs()]) continue;
                if (lw.op != Lw) break;
                for (u32 b = a - 4, m = 0; m < 24 && code(b); b -= 4, ++m) {
                    const Insn add = at(b);
                    if (!fx(add).def[kL + lw.rs()]) continue;
                    if (add.op != Addu) break;
                    u32 base = 0;
                    if (!constant_before(b, add.rs(), base) && !constant_before(b, add.rt(), base)) break;
                    t.at = base + static_cast<u32>(lw.simm());
                    t.load = a;
                    break;
                }
                break;
            }
            if (!t.at || (t.at & 3)) continue;
            u32 most = 1024;
            for (u32 a = pc - 4, n = 0; n < 32 && code(a); a -= 4, ++n)
                if (const Insn i = at(a); i.op == Sltiu && i.simm() > 0) { most = static_cast<u32>(i.simm()); break; }
            for (u32 k = 0; k < most; ++k) {
                const auto w = image_.word(t.at + k * 4);
                if (!w || (*w & 3) || !code(*w) || *w + 0x20000 < pc || *w > pc + 0x20000) break;
                t.targets.push_back(*w);
            }
            t.count = static_cast<u32>(t.targets.size());
            if (t.count < 2) continue;
            table_load_[t.load] = pc;
            tables_[pc] = std::move(t);
        }
        std::printf("%u jumps through a register, %zu of them tables\n", jumps, tables_.size());
        if (std::getenv("EEFAST_WHY"))
            for (u32 pc = p_.base; pc < p_.end; pc += 4) if (code(pc) && at(pc).op == Jr && at(pc).rs() != 31 && !tables_.count(pc)) std::fprintf(stderr, "jump not understood at %08X\n", pc);
    }

    void find_functions() {
        std::unordered_set<u32> in_table;
        for (const auto &[pc, t] : tables_) for (u32 k = 0; k < t.count; ++k) in_table.insert(t.at + k * 4);
        for (const auto &s : image_.segments())
            for (std::size_t k = 0; k + 4 <= s.bytes.size(); k += 4) {
                const u32 a = s.address + static_cast<u32>(k), w = *image_.word(a);
                if (code(a)) continue;
                if (!in_table.count(a) && (w & 3) == 0 && code(w)) pointers_.insert(w);
            }
        for (u32 pc = p_.base; pc < p_.end; pc += 4) {
            if (!code(pc)) continue;
            const Insn lui = at(pc);
            if (lui.op != Lui) continue;
            for (u32 a = pc + 4; a < pc + 1024 && code(a); a += 4) {
                const Insn i = at(a);
                if ((i.op == Addiu || i.op == Ori) && i.rs() == lui.rt()) {
                    const u32 v = i.op == Addiu ? (lui.uimm() << 16) + static_cast<u32>(i.simm()) : (lui.uimm() << 16) | i.uimm();
                    if ((v & 3) == 0 && code(v)) pointers_.insert(v);
                }
                if (i.op == Lui && i.rt() == lui.rt()) break;
            }
        }
        std::set<u32> called, starts;
        called.insert(image_.entry());
        for (u32 pc = p_.base; pc < p_.end; pc += 4)
            if (code(pc) && at(pc).op == Jal && code(at(pc).jump_target())) called.insert(at(pc).jump_target());
        starts = called;
        const auto has_frame = [&](u32 a) {
            for (u32 b = a; b < a + 16 && code(b); b += 4) if (const Insn i = at(b); i.op == Addiu && i.rs() == 29 && i.rt() == 29) return i.simm() < 0;
            return false;
        };
        const auto after_end = [&](u32 a) {
            const auto leaves = [&](u32 b) { if (!image_.word(b)) return false; const Insn i = at(b); return i.op == Jr || i.op == J || (i.op == Beq && !i.rs() && !i.rt()); };
            for (u32 b = a - 4, n = 0; n < 6; b -= 4, ++n) {
                if (!code(b)) continue;
                if (n && leaves(b)) return true;
                if (at(b).word && !leaves(b - 4)) return false;
            }
            return !code(a - 4) || has_frame(a);
        };
        for (u32 a : p_.entries) if (code(a) && pointers_.count(a) && after_end(a)) starts.insert(a);
        for (u32 pc = p_.base; pc < p_.end; pc += 4)
            if (code(pc) && !code(pc - 4)) starts.insert(pc);
        const auto bind = [&](u32 from, u32 to) {
            const u32 a = std::min(from, to), b = std::max(from, to);
            for (auto it = starts.upper_bound(a); it != starts.end() && *it <= b;) {
                if (std::getenv("EEFAST_WHY") && !called.count(*it) && (after_end(*it) && has_frame(*it))) std::fprintf(stderr, "%08X is no function: %08X and %08X belong together\n", *it, from, to);
                it = called.count(*it) ? std::next(it) : starts.erase(it);
            }
        };
        for (u32 pc = p_.base; pc < p_.end; pc += 4) {
            if (!code(pc)) continue;
            const Insn i = at(pc);
            const Flow fl = flow(i.op);
            if ((fl == Flow::Branch || fl == Flow::BranchLikely) && code(i.branch_target())) bind(pc, i.branch_target());
            if (const auto t = tables_.find(pc); t != tables_.end()) for (u32 to : t->second.targets) bind(pc, to);
        }
        for (u32 pc = p_.base; pc < p_.end; pc += 4) {
            if (!code(pc) || at(pc).op != J) continue;
            const u32 t = at(pc).jump_target();
            if (code(t) && !starts.count(t)) {
                const auto mine = starts.upper_bound(pc);
                if (t < *std::prev(mine) || (mine != starts.end() && t >= *mine) || (after_end(t) && has_frame(t))) starts.insert(t);
            }
        }
        for (u32 s : starts) {
            Function f;
            f.start = s;
            const auto next = starts.upper_bound(s);
            const u32 limit = next == starts.end() ? p_.end : *next;
            f.end = limit;
            while (f.end > s + 4 && !code(f.end - 4)) f.end -= 4;
            f.pointed_at = pointers_.count(s) || s == image_.entry();
            f_.push_back(std::move(f));
        }
        std::printf("%zu functions, %zu of them pointed at\n", f_.size(), static_cast<std::size_t>(std::count_if(f_.begin(), f_.end(), [](const Function &f) { return f.pointed_at; })));
    }

    bool inside(const Function &f, u32 a) const { return a >= f.start && a < f.end; }
    void build_blocks() {
        for (const Function &f : f_)
            for (u32 a = f.start; a < f.end; a += 4) {
                if (!code(a)) continue;
                const Insn i = at(a);
                const Flow fl = flow(i.op);
                if (fl == Flow::Branch || fl == Flow::BranchLikely || fl == Flow::Jump)
                    if (const u32 t = i.branch_target_of(); code(t) && !inside(f, t)) p_.entries.insert(t);
            }
        std::size_t total = 0;
        for (Function &f : f_) {
            std::set<u32> leaders{f.start};
            for (auto it = p_.entries.lower_bound(f.start); it != p_.entries.end() && *it < f.end; ++it) leaders.insert(*it);
            for (u32 a = f.start; a < f.end; a += 4) {
                if (!code(a)) continue;
                if (!code(a - 4)) leaders.insert(a);
                const Insn i = at(a);
                const Flow fl = flow(i.op);
                if (fl == Flow::None) { if (i.op == Syscall) leaders.insert(a + 4); continue; }
                if (fl == Flow::Branch || fl == Flow::BranchLikely || fl == Flow::Jump) if (inside(f, i.branch_target_of())) leaders.insert(i.branch_target_of());
                if (const auto t = tables_.find(a); t != tables_.end()) for (u32 to : t->second.targets) leaders.insert(to);
                leaders.insert(a + 8);
            }
            std::map<u32, int> index;
            for (u32 a : leaders) {
                if (!inside(f, a) || !code(a)) continue;
                index[a] = static_cast<int>(f.blocks.size());
                Block b;
                b.at = a;
                b.resumable = p_.entries.count(a) && a != f.start;
                f.blocks.push_back(std::move(b));
            }
            const std::size_t plain = f.blocks.size();
            for (std::size_t k = 0; k < plain; ++k) {
                Block b = std::move(f.blocks[k]);
                u32 a = b.at;
                for (;; a += 4) {
                    if (!inside(f, a) || !code(a)) { b.end = End::Fall; b.next_to = a; break; }
                    if (a != b.at && index.count(a)) { b.next_to = a; break; }
                    const Insn i = at(a);
                    const Flow fl = flow(i.op);
                    if (fl == Flow::None) {
                        if (i.op == Syscall) { b.end = End::Syscall; b.branch = i; b.next_to = a + 4; break; }
                        b.code.push_back(i);
                        continue;
                    }
                    b.branch = i;
                    if (fl == Flow::Stop) { b.end = End::Stop; break; }
                    b.slot = code(a + 4) ? at(a + 4) : Insn{a + 4, 0, Invalid};
                    b.has_slot = true;
                    if (b.slot.op == Invalid || has_delay_slot(b.slot.op) || b.slot.op == Syscall) { b.end = End::Stop; break; }
                    switch (fl) {
                    case Flow::Branch: case Flow::BranchLikely:
                        b.end = End::Branch;
                        b.taken_to = i.branch_target();
                        b.next_to = a + 8;
                        if (i.op == Beq && !i.rs() && !i.rt()) b.end = End::Jump, b.next_to = 0;
                        break;
                    case Flow::Jump: b.end = End::Jump; b.taken_to = i.jump_target(); break;
                    case Flow::Call: b.end = i.op == Jal ? End::Call : End::Stop; b.taken_to = i.branch_target_of(); b.next_to = a + 8; break;
                    case Flow::CallRegister: b.end = End::CallPointer; b.next_to = a + 8; break;
                    case Flow::JumpRegister:
                        b.end = i.rs() == 31 ? End::Return : End::JumpPointer;
                        if (const auto t = tables_.find(a); t != tables_.end()) b.end = End::Table, b.case_to = t->second.targets;
                        break;
                    default: break;
                    }
                    break;
                }
                const auto block = [&](u32 t) { const auto it = index.find(t); return it == index.end() ? -1 : it->second; };
                if (b.next_to) b.next = block(b.next_to);
                if (b.end == End::Branch || b.end == End::Jump) b.taken = block(b.taken_to);
                for (u32 t : b.case_to) b.cases.push_back(block(t));
                if (b.end == End::Branch && flow(b.branch.op) == Flow::BranchLikely) {
                    Block s;
                    s.at = b.branch.pc;
                    s.likely_slot = true;
                    s.slot = b.slot;
                    s.has_slot = true;
                    s.branch = b.branch;
                    s.end = End::Jump;
                    s.taken = b.taken;
                    s.taken_to = b.taken_to;
                    b.has_slot = false;
                    b.taken = static_cast<int>(f.blocks.size());
                    f.blocks.push_back(std::move(s));
                }
                f.blocks[k] = std::move(b);
            }
            total += f.blocks.size();
        }
        find_gone();
        drop_unused();
        spread_anywhere();
        for (Function &f : f_) {
            for (const Block &b : f.blocks) if (b.end == End::JumpPointer) f.odd_jump = true;
            std::vector<int> places;
            for (std::size_t k = 0; f.odd_jump && k < f.blocks.size(); ++k)
                if (Block &b = f.blocks[k]; !b.likely_slot && b.at != f.start && pointers_.count(b.at)) b.anyone = true, places.push_back(static_cast<int>(k));
            for (Block &b : f.blocks) if (b.end == End::JumpPointer) b.cases = places;
            for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                const Block &b = f.blocks[k];
                const auto link = [&](int to) { if (to >= 0) { auto &v = f.blocks[static_cast<std::size_t>(to)].preds; if (std::find(v.begin(), v.end(), static_cast<int>(k)) == v.end()) v.push_back(static_cast<int>(k)); } };
                link(b.taken);
                link(b.next);
                for (int c : b.cases) link(c);
            }
        }
        for (Function &f : f_)
            for (const Block &b : f.blocks)
                for (u32 t : {b.taken_to, b.gone ? 0u : b.next_to})
                    if (t && code(t) && !inside(f, t) && function_at(t) < 0) {
                        Function &g = *std::prev(std::upper_bound(f_.begin(), f_.end(), t, [](u32 x, const Function &y) { return x < y.start; }));
                        for (Block &c : g.blocks) if (c.at == t && !c.likely_slot) c.shared = true;
                    }
        for (Function &f : f_) {
            std::vector<int> work{0};
            for (Block &b : f.blocks) b.dead = true;
            f.blocks[0].dead = false;
            for (std::size_t k = 1; k < f.blocks.size(); ++k) if (f.blocks[k].anyone || f.blocks[k].shared) f.blocks[k].dead = false, work.push_back(static_cast<int>(k));
            while (!work.empty()) {
                const Block &b = f.blocks[static_cast<std::size_t>(work.back())];
                work.pop_back();
                const auto reach = [&](int to) { if (to >= 0 && f.blocks[static_cast<std::size_t>(to)].dead) f.blocks[static_cast<std::size_t>(to)].dead = false, work.push_back(to); };
                reach(b.taken);
                reach(b.next);
                for (int c : b.cases) reach(c);
            }
            for (Block &b : f.blocks) {
                std::erase_if(b.preds, [&](int p) { return f.blocks[static_cast<std::size_t>(p)].dead; });
                if (b.dead) b.preds.clear();
                else if (b.resumable && !b.likely_slot) f.entries.push_back(b.at);
            }
        }
        std::printf("%zu blocks\n", total);
    }

    void spread_anywhere() {
        const auto each = [](const Function &f, const auto &see) {
            for (const Block &b : f.blocks) {
                for (const Insn &i : b.code) see(i);
                if (b.has_slot) see(b.slot);
            }
        };
        const auto memory = [](Op o) {
            switch (o) {
            case Lb: case Lbu: case Lh: case Lhu: case Lw: case Lwu: case Ld: case Lq: case Lwc1: case Lqc2: case Sb: case Sh: case Sw: case Sd: case Sq: case Swc1: case Sqc2: return true;
            default: return false;
            }
        };
        std::size_t n = 0;
        for (const Function &f : f_) {
            u32 through = 0;
            each(f, [&](const Insn &i) { if (memory(i.op) && anywhere.count(i.pc)) through |= 1u << i.rs(); });
            if (through) each(f, [&](const Insn &i) { if (memory(i.op) && (through >> i.rs() & 1)) anywhere.insert(i.pc), ++n; });
        }
        if (n) std::printf("%zu instructions may reach devices through pointers\n", n);
    }

    void drop_unused() {
        std::vector<bool> used(f_.size(), false);
        std::vector<std::size_t> work;
        for (std::size_t k = 0; k < f_.size(); ++k) if (f_[k].pointed_at) used[k] = true, work.push_back(k);
        const auto reach = [&](u32 a) {
            if (!code(a)) return;
            const std::size_t g = static_cast<std::size_t>(std::upper_bound(f_.begin(), f_.end(), a, [](u32 x, const Function &y) { return x < y.start; }) - f_.begin()) - 1;
            if (!used[g]) used[g] = true, work.push_back(g);
        };
        while (!work.empty()) {
            const Function &f = f_[work.back()];
            work.pop_back();
            for (const Block &b : f.blocks) {
                if (b.taken_to && !inside(f, b.taken_to)) reach(b.taken_to);
                if (b.next_to && !b.gone && !inside(f, b.next_to)) reach(b.next_to);
            }
        }
        std::size_t n = 0, words = 0;
        for (std::size_t k = 0; k < f_.size(); ++k) if (!used[k]) ++n, words += (f_[k].end - f_[k].start) / 4;
        std::vector<Function> kept;
        for (std::size_t k = 0; k < f_.size(); ++k) if (used[k]) kept.push_back(std::move(f_[k]));
        f_ = std::move(kept);
        std::printf("%zu functions with %zu instructions that nothing uses left out\n", n, words);
    }
    void find_gone() {
        std::set<u32> never(never_returns.begin(), never_returns.end());
        const auto runs_off = [&](const Function &f, const Block &b) {
            int n = b.next;
            u32 to = b.next_to;
            for (int k = 0; n >= 0 && k < 4; ++k) {
                const Block &o = f.blocks[static_cast<std::size_t>(n)];
                for (const Insn &i : o.code) {
                    if (i.op == Addiu && i.rs() == 29 && i.rt() == 29 && i.simm() < 0) return true;
                    if (i.word) break;
                }
                if (o.end != End::Fall || std::any_of(o.code.begin(), o.code.end(), [](const Insn &i) { return i.word; })) return false;
                n = o.next;
                to = o.next_to;
            }
            if (n >= 0) return false;
            for (int k = 0; k < 4 && (!code(to) || !at(to).word); ++k) to += 4;
            if (!code(to) || function_at(to) < 0) return false;
            const Insn i = at(to);
            return i.op == Addiu && i.rs() == 29 && i.rt() == 29 && i.simm() < 0;
        };
        unsigned sites = 0;
        for (bool changed = true; changed;) {
            changed = false;
            for (Function &f : f_)
                for (Block &b : f.blocks) {
                    if (b.gone || (b.end != End::Call && b.end != End::CallPointer)) continue;
                    const bool known = b.end == End::Call && never.count(b.taken_to);
                    if (!known && !runs_off(f, b)) continue;
                    if (b.end == End::Call) never.insert(b.taken_to);
                    b.gone = changed = true;
                    b.next = -1;
                    ++sites;
                }
        }
        std::printf("%zu functions that never return, called in %u places:", never.size(), sites);
        for (u32 a : never) std::printf(" %06X", a);
        std::printf("\n");
    }

    void find_charges() {
        constexpr u32 kUnit = 1u << 14;
        const u32 origin = p_.base & ~(kUnit - 1);
        for (u32 base = origin; base < p_.end; base += kUnit) {
            const auto in_unit = [&](u32 a) { return a >= base && a < base + kUnit; };
            std::set<u32> labels;
            for (auto it = p_.entries.lower_bound(base); it != p_.entries.end() && *it < base + kUnit; ++it) if (code(*it)) labels.insert(*it);
            for (u32 a = base; a < base + kUnit; a += 4) {
                if (!code(a)) continue;
                const Flow fl = flow(at(a).op);
                if (fl == Flow::Branch || fl == Flow::BranchLikely || fl == Flow::Jump) { const u32 t = at(a).branch_target_of(); if (in_unit(t) && code(t)) labels.insert(t); }
            }
            for (u32 a = base; a < base + kUnit; a += 4) if (code(a) && has_delay_slot(at(a).op) && labels.count(a + 4) && in_unit(a + 8)) labels.insert(a + 8);
            u32 pending = 0, last = 0;
            bool falls = false, skip = false;
            const auto flush_after = [&](u32 a) { if (pending) charge_after_[a] += pending; pending = 0; };
            for (u32 a = base; a < base + kUnit; a += 4) {
                if (!code(a)) {
                    if (falls) flush_after(last);
                    falls = skip = false;
                    continue;
                }
                const bool labelled = labels.count(a);
                if (skip && !labelled) { skip = false; continue; }
                skip = false;
                const Insn i = at(a);
                const Flow fl = flow(i.op);
                last = a;
                if (fl == Flow::None) {
                    if (i.op == Syscall) { charge_[a] = pending; pending = 0; }
                    ++pending;
                    falls = true;
                } else if (fl == Flow::Stop) {
                    charge_[a] = pending;
                    pending = 0;
                    falls = false;
                } else {
                    const u32 t = i.branch_target_of();
                    const bool ahead = (fl == Flow::Branch || fl == Flow::BranchLikely) && t > a && in_unit(t) && code(t) && pending < 64;
                    if (ahead) pending += 2;
                    else charge_[a] = pending + 2, pending = 0;
                    falls = fl != Flow::Jump && fl != Flow::JumpRegister;
                    skip = true;
                    if (falls && (labels.count(a + 4) || !in_unit(a + 4))) {
                        if (!(in_unit(a + 8) && labels.count(a + 8) && code(a + 8))) flush_after(a);
                        falls = false;
                    }
                }
            }
            if (falls) flush_after(last);
        }
    }
    u32 charge(u32 a) const { const auto it = charge_.find(a); return it == charge_.end() ? 0 : it->second; }
    u32 charge_after(u32 a) const { const auto it = charge_after_.find(a); return it == charge_after_.end() ? 0 : it->second; }

    u64 callee_preserves(const Block &b) const {
        if (b.end == End::Call) { const int g = function_at(b.taken_to); return g >= 0 ? f_[static_cast<std::size_t>(g)].preserved : preserved_any_; }
        return preserved_any_;
    }
    std::vector<Facts> facts(const Function &f) const {
        std::vector<Facts> in(f.blocks.size());
        std::vector<int> work;
        in[0] = Facts::at_start();
        in[0].narrow |= f.narrow_in;
        work.push_back(0);
        for (std::size_t k = 0; k < f.blocks.size(); ++k)
            if (f.blocks[k].shared && in[k].merge(Facts::at_start())) work.push_back(static_cast<int>(k));
        const auto drain = [&] {
            while (!work.empty()) {
                const int k = work.back();
                work.pop_back();
                const Block &b = f.blocks[static_cast<std::size_t>(k)];
                Facts t = in[static_cast<std::size_t>(k)];
                for (const Insn &i : b.code) step(t, i);
                leave(b, t);
                const auto flow_to = [&](int to) { if (to >= 0 && in[static_cast<std::size_t>(to)].merge(t)) work.push_back(to); };
                flow_to(b.taken);
                flow_to(b.next);
                for (int c : b.cases) flow_to(c);
            }
        };
        drain();
        return in;
    }
    void leave(const Block &b, Facts &t) const {
        if (b.has_slot) step(t, b.slot);
        leave_call(b, t);
    }
    void leave_call(const Block &b, Facts &t) const {
        if (b.end == End::Call) t.call(callee_preserves(b), 31, b.next_to, callee_narrow(b));
        else if (b.end == End::CallPointer) t.call(preserved_any_, b.branch.rd(), b.next_to, narrow_any_out_);
        else if (b.end == End::Syscall) t.call(0xF0FF0000ull | 0xFFFFFFFFull << 32, 0, 0, 0);
    }

    void find_preserved() {
        saves_.assign((p_.end - p_.base) >> 2, false);
        int rounds = 0;
        unsigned odd_returns = 0, moved = 0;
        for (bool changed = true; changed && rounds < 40; ++rounds) {
            changed = false;
            odd_returns = moved = 0;
            for (Function &f : f_) {
                const std::vector<Facts> in = facts(f);
                f.given_back = 0;
                u64 keep = ~0ull;
                for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                    const Block &b = f.blocks[k];
                    if (b.dead) continue;
                    Facts t = in[k];
                    for (const Insn &i : b.code) note_save(f, t, i), step(t, i);
                    if (b.has_slot) note_save(f, t, b.slot), step(t, b.slot);
                    const auto through = [&](u32 to) {
                        const int g = function_at(to);
                        keep &= t.intact & (g >= 0 ? f_[static_cast<std::size_t>(g)].preserved : preserved_any_);
                    };
                    if (b.end == End::JumpPointer && (t.from[b.branch.rs()] == 31)) f.blocks[k].end = End::Return, changed = true;
                    if (b.end == End::Return) {
                        const Facts before = t;
                        f.blocks[k].elsewhere = before.from[b.branch.rs()] != 31;
                        if (b.elsewhere) ++odd_returns;
                        if (!(before.frame >> 29 & 1) || before.place[29]) ++moved;
                        keep &= t.intact;
                    }
                    if (b.end == End::JumpPointer) keep &= t.intact & preserved_any_;
                    if ((b.end == End::Jump || b.end == End::Branch) && b.taken < 0) through(b.taken_to);
                    if (b.end == End::Table) for (std::size_t c = 0; c < b.cases.size(); ++c) if (b.cases[c] < 0) through(b.case_to[c]);
                    if ((b.end == End::Fall || b.end == End::Branch || b.end == End::Call || b.end == End::CallPointer || b.end == End::Syscall) && b.next < 0 && b.next_to && !b.gone) {
                        leave_call(b, t);
                        through(b.next_to);
                    }
                }
                keep = (keep & ~(1ull << 31)) | 1ull << 29;
                if (keep != f.preserved) {
                    if ((keep & kKept) != kKept && (f.preserved & kKept) == kKept && rounds < 2 && std::getenv("EEFAST_WHY")) std::fprintf(stderr, "first lost in round %d: %08X %016llX\n", rounds, f.start, static_cast<unsigned long long>(keep & kKept));
                    f.preserved = keep, changed = true;
                }
            }
        }
        if (std::getenv("EEFAST_WHY")) why();
        std::printf("registers kept by calls: %d rounds; %u returns not to the caller, %u with the stack elsewhere\n", rounds, odd_returns, moved);
    }
    u64 callee_narrow(const Block &b) const {
        const int g = code(b.taken_to) ? function_at(b.taken_to) : -1;
        return g >= 0 ? f_[static_cast<std::size_t>(g)].narrow_out : 0;
    }
    void find_words() {
        std::size_t n = 0;
        for (Function &f : f_) {
            const std::vector<Facts> start = facts(f);
            u64 address = 0, word = 0, wide = 0;
            for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                const Block &b = f.blocks[k];
                if (b.dead) continue;
                Facts t = start[k];
                const auto see = [&](const Insn &i) {
                    const auto mark = [&](u64 &set, unsigned r) { if (r < 32 && t.from[r] >= 4 && t.from[r] < 12) set |= 1ull << t.from[r]; };
                    switch (i.op) {
                    case Lb: case Lbu: case Lh: case Lhu: case Lw: case Lwu: case Ld: case Lq: case Lwc1: case Lqc2: case Sb: case Sh: case Sw: case Sq: case Swc1: case Sqc2:
                    case Lwl: case Lwr: case Ldl: case Ldr: case Swl: case Swr: case Sdl: case Sdr: mark(address, i.rs()); break;
                    case Sd: mark(address, i.rs()); if (!(t.frame >> i.rs() & 1)) mark(wide, i.rt()); break;
                    case Addu: case Subu: case Mult: case Multu: case Div: case Divu: mark(word, i.rs()), mark(word, i.rt()); break;
                    case Addiu: mark(word, i.rs()); break;
                    case Sll: case Sra: mark(i.sa() ? word : wide, i.rt()); break;
                    case Dsll: case Dsrl: case Dsra: case Dsll32: case Dsrl32: case Dsra32: case Dsllv: case Dsrlv: case Dsrav: mark(wide, i.rt()); break;
                    case Daddu: case Dsubu: if (i.rs() && i.rt()) mark(wide, i.rs()), mark(wide, i.rt()); break;
                    case Daddiu: if (i.rs() && i.simm()) mark(wide, i.rs()); break;
                    case Qmtc2: mark(wide, i.rt()); break;
                    default: if (is_mmi(i.op)) mark(wide, i.rs()), mark(wide, i.rt()); break;
                    }
                    step(t, i);
                };
                for (const Insn &i : b.code) see(i);
                if (b.has_slot) see(b.slot);
            }
            f.words = address | (word & ~wide);
            n += static_cast<std::size_t>(std::popcount(f.words));
        }
        std::printf("%zu arguments are plain words by their use\n", n);
    }
    void find_narrow() {
        constexpr u64 kAll = (1ull << kRegs) - 1, kAlways = 1ull | 1ull << 28 | 1ull << 29 | 1ull << 31, kArguments = 0xFF0ull;
        for (Function &f : f_) f.narrow_in = f.narrow_out = kAll;
        u64 any_in = kArguments;
        narrow_any_out_ = kAll;
        int rounds = 0;
        for (bool changed = true; changed && rounds < 200; ++rounds) {
            changed = false;
            std::vector<u64> in(f_.size(), kAll), out(f_.size(), kAll);
            std::vector<bool> called(f_.size(), false);
            u64 now_in = kArguments, now_out = kAll;
            for (std::size_t n = 0; n < f_.size(); ++n) {
                const Function &f = f_[n];
                const std::vector<Facts> start = facts(f);
                for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                    const Block &b = f.blocks[k];
                    if (b.dead) continue;
                    Facts t = start[k];
                    for (const Insn &i : b.code) step(t, i);
                    if (b.has_slot) step(t, b.slot);
                    const auto enter = [&](u32 to) {
                        const int g = code(to) ? function_at(to) : -1;
                        if (g >= 0) in[static_cast<std::size_t>(g)] &= t.narrow, called[static_cast<std::size_t>(g)] = true;
                        return g;
                    };
                    const auto through = [&](u32 to) { const int g = enter(to); out[n] &= g >= 0 ? f_[static_cast<std::size_t>(g)].narrow_out : 0; };
                    if (b.end == End::Call) enter(b.taken_to);
                    if (b.end == End::CallPointer || b.end == End::JumpPointer) now_in &= t.narrow;
                    if (b.end == End::Return) out[n] &= t.narrow;
                    if (b.end == End::JumpPointer) out[n] = 0;
                    if ((b.end == End::Jump || b.end == End::Branch) && b.taken < 0) through(b.taken_to);
                    if (b.end == End::Table) for (std::size_t c = 0; c < b.cases.size(); ++c) if (b.cases[c] < 0) through(b.case_to[c]);
                    if ((b.end == End::Fall || b.end == End::Branch || b.end == End::Call || b.end == End::CallPointer || b.end == End::Syscall) && b.next < 0 && b.next_to && !b.gone) {
                        leave_call(b, t);
                        through(b.next_to);
                    }
                }
                if (f.pointed_at) now_out &= out[n];
            }
            for (std::size_t n = 0; n < f_.size(); ++n) {
                Function &f = f_[n];
                if (f.pointed_at) in[n] &= any_in;
                if (!called[n] && !f.pointed_at) in[n] = 0;
                if (f.start == image_.entry()) in[n] = 0;
                in[n] |= kAlways | f.words;
                if (in[n] != f.narrow_in || out[n] != f.narrow_out) f.narrow_in = in[n], f.narrow_out = out[n], changed = true;
            }
            if (now_in != any_in || now_out != narrow_any_out_) any_in = now_in, narrow_any_out_ = now_out, changed = true;
        }
        for (u64 &x : narrow_at_) x = ~0ull;
        for (Function &f : f_) {
            const std::vector<Facts> start = facts(f);
            for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                Block &b = f.blocks[k];
                if (b.dead) continue;
                Facts t = start[k];
                const auto note = [&](const Insn &i) { narrow_at_[(i.pc - p_.base) >> 2] &= t.narrow; };
                for (const Insn &i : b.code) note(i), step(t, i);
                if (b.end != End::Fall) note(b.branch);
                if (b.has_slot) note(b.slot);
                if (b.end == End::Syscall && t.constant(3)) b.syscall = std::abs(static_cast<s32>(t.value[3]));
            }
        }
        std::size_t args = 0, args_narrow = 0;
        for (const Function &f : f_) for (unsigned r = 4; r < 8; ++r) ++args, args_narrow += f.narrow_in >> r & 1;
        std::printf("plain words: %d rounds; %zu of %zu first arguments; through pointers in %llX out %llX\n", rounds, args_narrow, args, static_cast<unsigned long long>(any_in), static_cast<unsigned long long>(narrow_any_out_));
    }
    void why() const {
        const u64 should = 0x40FF0000ull | 0xFFF00000ull << 32;
        for (const Function &f : f_) {
            const std::vector<Facts> in = facts(f);
            unsigned odd = 0, moved = 0, jumps = 0;
            for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                const Block &b = f.blocks[k];
                if (b.dead) continue;
                Facts t = in[k];
                for (const Insn &i : b.code) step(t, i);
                if (b.has_slot) step(t, b.slot);
                if (b.end == End::Return && !(t.from[b.branch.rs()] == 31)) ++odd;
                if (b.end == End::Return && (!(t.frame >> 29 & 1) || t.place[29])) ++moved;
                if (b.end == End::JumpPointer) ++jumps;
            }
            unsigned any = 0;
            for (const Block &b : f.blocks) any += b.anyone;
            std::string blame;
            for (const Block &b : f.blocks)
                if (!b.dead && (b.end == End::Call || ((b.end == End::Jump || b.end == End::Branch) && b.taken < 0))) { const int g = function_at(b.taken_to); if (g < 0 || (f_[static_cast<std::size_t>(g)].preserved & kKept) != kKept) blame += std::format(" {:X}", b.taken_to); }
            if (odd || moved || (f.preserved & should) != should)
                std::fprintf(stderr, "%08X..%08X pointed %d blocks %zu odd %u moved %u jumps %u open %u keeps %016llX %s%s\n", f.start, f.end, f.pointed_at, f.blocks.size(), odd, moved, jumps, any,
                             static_cast<unsigned long long>(f.preserved), blame.empty() ? "ROOT" : "because of", blame.substr(0, 60).c_str());
        }
    }
    void note_save(Function &f, const Facts &t, const Insn &i) {
        bool save = false;
        if ((i.op == Sd || i.op == Sq) && (t.frame >> i.rs() & 1) && i.rt() && (t.intact >> i.rt() & 1)) save = true;
        if (i.op == Swc1 && (t.frame >> i.rs() & 1) && (t.intact >> (32 + i.ft()) & 1)) save = true;
        saves_[(i.pc - p_.base) >> 2] = save;
        if ((i.op == Ld || i.op == Lq) && (t.frame >> i.rs() & 1) && t.slot[i.rt()] == t.place[i.rs()] + i.simm()) f.given_back |= 1ull << i.rt();
        if (i.op == Lwc1 && (t.frame >> i.rs() & 1) && t.slot[32 + i.ft()] == t.place[i.rs()] + i.simm()) f.given_back |= 1ull << (32 + i.ft());
    }
    Items uses(const Function &f, const Insn &i, const Items &exit, const Items &after) const {
        const Fx e = fx(i);
        Items u = e.use;
        if (e.more.any() && (upper(e.def) & upper(after))) u |= e.more;
        u &= ~upper_items(narrow_at_[(i.pc - p_.base) >> 2]);
        set_aside(f, i, exit, u);
        return u;
    }
    void set_aside(const Function &f, const Insn &i, const Items &exit, Items &u) const {
        if (!saves_[(i.pc - p_.base) >> 2]) return;
        const u64 aside = f.preserved & f.given_back & kKept;
        if (i.op == Swc1) { if ((aside >> (32 + i.ft()) & 1) && !exit[kF + i.ft()]) u.reset(kF + i.ft()); }
        else if ((aside >> i.rt() & 1) && !exit[kL + i.rt()]) u.reset(kL + i.rt()), u.reset(kH + i.rt()), u.reset(kU + i.rt());
    }

    static Items all() { return Items().set(); }
    static Items anything(u32 pc) {
        if (pc >= 0x0058A280u && pc < 0x0058B400u) return all();
        static const Items u = [] {
            Items x = returned_set();
            x |= argument_set();
            for (unsigned r = 4; r < 12; ++r) x.set(kU + r);
            return x;
        }();
        return u;
    }
    static Items returned_set() {
        Items x;
        for (unsigned r = 0; r < 32; ++r) {
            if ((kKept >> r & 1) || r == 2 || r == 3 || r == 29 || r == 31) x.set(kL + r), x.set(kH + r), x.set(kU + r);
            if ((kKept >> (32 + r) & 1) || r < 2) x.set(kF + r);
        }
        for (unsigned k = kFcr; k <= kVclip; ++k) x.set(k);
        return x;
    }
    Items after_jump(const Function &f, const Items &exit, u32 to) const {
        const int g = code(to) ? function_at(to) : -1;
        if (g < 0) {
            const auto m = middle_.find(to);
            return m == middle_.end() ? anything(f.start) : m->second | exit;
        }
        const Function &o = f_[static_cast<std::size_t>(g)];
        return o.use | (exit & ~o.kill);
    }
    Items before_call(const Block &b, const Items &after) const {
        if (b.end == End::Call) {
            const int g = function_at(b.taken_to);
            if (g < 0) return anything(b.branch.pc);
            const Function &o = f_[static_cast<std::size_t>(g)];
            return o.use | (after & ~o.kill);
        }
        return use_any_ | (after & ~kill_any_);
    }
    static Items syscall_uses(int number) {
        static const std::map<int, int> arguments = {
            {0x14, 1}, {0x15, 1}, {0x16, 1}, {0x17, 1}, {0x1A, 1}, {0x1B, 1}, {0x1C, 1}, {0x1D, 1}, {0x20, 1}, {0x21, 1}, {0x22, 2}, {0x23, 0}, {0x24, 0},
            {0x25, 1}, {0x26, 1}, {0x29, 2}, {0x2A, 2}, {0x2B, 1}, {0x2C, 1}, {0x2D, 1}, {0x2E, 1}, {0x2F, 0}, {0x30, 2}, {0x31, 2}, {0x32, 0}, {0x33, 1}, {0x34, 1},
            {0x35, 1}, {0x36, 1}, {0x37, 1}, {0x38, 1}, {0x39, 1}, {0x3A, 1}, {0x3E, 0}, {0x40, 1}, {0x41, 1}, {0x42, 1}, {0x43, 1}, {0x44, 1}, {0x45, 1}, {0x46, 1}, {0x47, 2}, {0x48, 2}};
        const auto it = arguments.find(number);
        const unsigned count = it == arguments.end() ? 8 : static_cast<unsigned>(it->second);
        Items u;
        for (unsigned r : {3u, 28u, 29u, 31u}) u.set(kL + r), u.set(kH + r);
        for (unsigned r = 4; r < 4 + count; ++r) u.set(kL + r), u.set(kH + r);
        return u;
    }
    Items at_end(const Function &f, const Block &b, const std::vector<Items> &in, const Items &exit) const {
        const auto to = [&](int k, u32 a) { return k >= 0 ? in[static_cast<std::size_t>(k)] : after_jump(f, exit, a); };
        Items n;
        switch (b.end) {
        case End::Fall: n = to(b.next, b.next_to); break;
        case End::Branch: n = to(b.taken, b.taken_to) | to(b.next, b.next_to); break;
        case End::Jump: n = to(b.taken, b.taken_to); break;
        case End::Call: case End::CallPointer: n = before_call(b, b.gone ? Items() : to(b.next, b.next_to)); n.reset(kL + 31); break;
        case End::Return: n = b.elsewhere ? anything(b.branch.pc) : exit; n.set(kL + 31); break;
        case End::JumpPointer: n = anything(b.branch.pc); for (const int c : b.cases) n |= in[static_cast<std::size_t>(c)]; break;
        case End::Table: for (std::size_t c = 0; c < b.cases.size(); ++c) n |= to(b.cases[c], b.case_to[c]); n.set(kL + 31); break;
        case End::Syscall: n = syscall_uses(b.syscall) | to(b.next, b.next_to); break;
        case End::Stop: break;
        }
        return n;
    }
    Items through_slot(const Function &f, const Block &b, Items n, const Items &exit) const {
        if (b.has_slot) n = (n & ~fx(b.slot).def) | uses(f, b.slot, exit, n);
        if (b.end != End::Fall && b.end != End::Syscall) n |= uses(f, b.branch, exit, {});
        return n;
    }
    std::vector<Items> liveness(const Function &f, const Items &exit) const {
        struct Sum { Items gen, def; std::array<u64, kRegs> from; };
        static const Items kUpper = upper_items((1ull << kRegs) - 1);
        std::vector<Items> in(f.blocks.size());
        std::vector<Sum> sum(f.blocks.size());
        for (std::size_t k = 0; k < f.blocks.size(); ++k) {
            Sum &m = sum[k];
            for (unsigned r = 0; r < kRegs; ++r) m.from[r] = 1ull << r;
            for (auto it = f.blocks[k].code.rbegin(); it != f.blocks[k].code.rend(); ++it) {
                const Fx e = fx(*it);
                const u64 written = upper(e.def), narrow = narrow_at_[(it->pc - p_.base) >> 2];
                Items u = e.use;
                if (e.more.any() && (written & upper(m.gen))) u |= e.more;
                u &= ~upper_items(narrow);
                set_aside(f, *it, exit, u);
                m.gen = (m.gen & ~e.def) | u;
                m.def |= e.def;
                if (written) {
                    const u64 source = upper(e.more) & ~narrow;
                    for (u64 &x : m.from) if (x & written) x = (x & ~written) | source;
                }
            }
        }
        std::vector<int> work;
        std::vector<bool> queued(f.blocks.size(), true);
        for (std::size_t k = 0; k < f.blocks.size(); ++k) work.push_back(static_cast<int>(k));
        while (!work.empty()) {
            const std::size_t k = static_cast<std::size_t>(work.back());
            work.pop_back();
            queued[k] = false;
            Items n = through_slot(f, f.blocks[k], at_end(f, f.blocks[k], in, exit), exit);
            u64 up = 0;
            for (u64 m = upper(n); m; m &= m - 1) up |= sum[k].from[static_cast<unsigned>(std::countr_zero(m))];
            n = sum[k].gen | (n & ~sum[k].def & ~kUpper) | upper_items(up);
            if (n == in[k]) continue;
            in[k] = n;
            for (int p : f.blocks[k].preds) if (!queued[static_cast<std::size_t>(p)]) queued[static_cast<std::size_t>(p)] = true, work.push_back(p);
        }
        return in;
    }
    void find_uses() {
        for (Function &f : f_) f.kill = all();
        int rounds = 0;
        for (bool changed = true; changed && rounds < 100; ++rounds) {
            changed = false;
            for (Function &f : f_) {
                std::vector<Items> out(f.blocks.size(), all());
                Items kill = all();
                std::vector<int> work;
                for (std::size_t k = f.blocks.size(); k-- > 0;) work.push_back(static_cast<int>(k));
                std::vector<Items> in(f.blocks.size(), all());
                in[0].reset();
                for (std::size_t k = 0; k < f.blocks.size(); ++k) if (f.blocks[k].anyone || f.blocks[k].shared) in[k].reset();
                while (!work.empty()) {
                    const std::size_t k = static_cast<std::size_t>(work.back());
                    work.pop_back();
                    const Block &b = f.blocks[k];
                    Items d = in[k];
                    for (const Insn &i : b.code) d |= fx(i).def;
                    if (b.has_slot) d |= fx(b.slot).def;
                    if (b.end == End::Call) { const int g = function_at(b.taken_to); d |= g >= 0 ? f_[static_cast<std::size_t>(g)].kill : Items(); }
                    if (b.end == End::CallPointer) d |= kill_any_;
                    out[k] = d;
                    const auto to = [&](int s) {
                        if (s < 0) return;
                        const Items n = in[static_cast<std::size_t>(s)] & d;
                        if (n != in[static_cast<std::size_t>(s)]) in[static_cast<std::size_t>(s)] = n, work.push_back(s);
                    };
                    to(b.taken);
                    to(b.next);
                    for (int c : b.cases) to(c);
                }
                for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                    const Block &b = f.blocks[k];
                    if (b.dead) continue;
                    const auto through = [&](u32 to) { const int g = function_at(to); kill &= out[k] | (g >= 0 ? f_[static_cast<std::size_t>(g)].kill : Items()); };
                    if (b.end == End::Return) kill &= out[k];
                    if (b.end == End::JumpPointer) kill &= out[k];
                    if ((b.end == End::Jump || b.end == End::Branch) && b.taken < 0) through(b.taken_to);
                    if ((b.end == End::Fall || b.end == End::Branch || b.end == End::Call || b.end == End::CallPointer || b.end == End::Syscall) && b.next < 0 && b.next_to && !b.gone) through(b.next_to);
                    for (std::size_t c = 0; c < b.cases.size(); ++c) if (b.cases[c] < 0) through(b.case_to[c]);
                }
                for (unsigned r = 0; r < 32; ++r) {
                    if (f.preserved >> r & 1) kill.reset(kL + r), kill.reset(kH + r), kill.reset(kU + r);
                    if (f.preserved >> (32 + r) & 1) kill.reset(kF + r);
                }
                const std::vector<Items> live = liveness(f, Items());
                if (live[0] != f.use || kill != f.kill) f.use = live[0], f.kill = kill, changed = true;
                for (std::size_t k = 0; k < f.blocks.size(); ++k)
                    if (f.blocks[k].shared) if (Items &m = middle_[f.blocks[k].at]; m != live[k]) m = live[k], changed = true;
            }
        }
        std::printf("needed by functions: %d rounds\n", rounds);
        if (std::getenv("EEFAST_WHY"))
            for (const Function &f : f_) {
                Items more = f.use & ~use_any_;
                for (unsigned k = 0; k < 32; ++k) {
                    if (f.preserved >> k & 1) more.reset(kL + k), more.reset(kH + k), more.reset(kU + k);
                    if (f.preserved >> (32 + k) & 1) more.reset(kF + k);
                }
                if (f.pointed_at && more.any()) std::fprintf(stderr, "%08X..%08X reads more than its arguments: %s\n", f.start, f.end, show(more).substr(0, 300).c_str());
            }
    }
    void find_exits() {
        int rounds = 0;
        Items outside;
        outside.set(kL + 2);
        for (Function &f : f_) if (f.pointed_at) f.exit |= outside;
        for (bool changed = true; changed && rounds < 100; ++rounds) {
            changed = false;
            for (Function &f : f_) {
                if (f.pointed_at && (f.exit | exit_any_) != f.exit) f.exit |= exit_any_, changed = true;
                const std::vector<Items> in = liveness(f, f.exit);
                const auto pass = [&](u32 to, const Items &after) {
                    const int g = function_at(to);
                    if (g < 0) return;
                    Function &o = f_[static_cast<std::size_t>(g)];
                    if ((o.exit | after) != o.exit) o.exit |= after, changed = true;
                };
                for (const Block &b : f.blocks) {
                    if (b.dead) continue;
                    const auto after = [&] { return b.gone ? Items() : b.next >= 0 ? in[static_cast<std::size_t>(b.next)] : after_jump(f, f.exit, b.next_to); };
                    if (b.end == End::Call) pass(b.taken_to, after());
                    if (b.end == End::CallPointer) { const Items a = after() & returned_set(); if ((exit_any_ | a) != exit_any_) exit_any_ |= a, changed = true; }
                    if (b.end == End::JumpPointer) { const Items a = f.exit & returned_set(); if ((exit_any_ | a) != exit_any_) exit_any_ |= a, changed = true; }
                    if ((b.end == End::Jump || b.end == End::Branch) && b.taken < 0) pass(b.taken_to, f.exit);
                    if ((b.end == End::Fall || b.end == End::Branch || b.end == End::Call || b.end == End::CallPointer || b.end == End::Syscall) && b.next < 0 && b.next_to && !b.gone) pass(b.next_to, f.exit);
                    for (std::size_t c = 0; c < b.cases.size(); ++c) if (b.cases[c] < 0) pass(b.case_to[c], f.exit);
                }
            }
        }
        std::printf("needed after functions: %d rounds; after any function pointed at %s\n", rounds, show(exit_any_).c_str());
    }
    static std::string show(const Items &s) {
        std::string t;
        for (unsigned k = 0; k < kItems; ++k) {
            if (!s[k]) continue;
            if (k < 32) t += std::format("r{} ", k);
            else if (k < kU) t += std::format("hl{} ", k - 32);
            else if (k < kF) t += std::format("u{} ", k - kU);
            else if (k < kAcc) t += std::format("f{} ", k - kF);
            else if (k < kV) t += std::format("m{} ", k - kAcc);
            else if (k < kI) t += std::format("vf{} ", k - kV);
            else if (k < kVacc) t += std::format("vi{} ", k - kI);
            else if (k < kH) t += std::format("v{} ", k - kVacc);
            else t += std::format("h{} ", k - kH);
        }
        return t;
    }

    struct Held {
        u64 l = 0, ld = 0;
        u32 q = 0, qd = 0;
        u32 f = 0, fd = 0;
        u32 p = 0;
        u32 m = 0, md = 0;
        bool passed = false;
        bool operator==(const Held &) const = default;
    };
    struct Job {
        const Function *f = nullptr;
        std::vector<Facts> facts;
        std::vector<Items> live, need;
        std::vector<u32> need_p;
        std::vector<Held> in, out;
        std::vector<bool> known_out;
        std::set<std::string> variables;
        std::set<int> resumes;
    };
    Job *j_ = nullptr;
    Held c_;
    Facts t_;
    std::string text_;
    bool dry_ = true;
    u32 bail_pc_ = 0;
    bool aside_ = false;
    Items bail_live_;

    template <typename... A>
    void put(std::format_string<A...> f, A &&...a) {
        if (dry_) return;
        text_ += "    ";
        std::format_to(std::back_inserter(text_), f, std::forward<A>(a)...);
        text_ += "\n";
    }
    std::string var(char kind, unsigned r) {
        std::string v = std::format("{}{}", kind, r);
        if (!dry_) j_->variables.insert(v);
        return v;
    }
    static std::string mem(unsigned r) {
        switch (r) {
        case kLo: return "CPU.lo.w";
        case kHi: return "CPU.hi.w";
        case kLo1: return "(CPU.lo.w + 2)";
        case kHi1: return "(CPU.hi.w + 2)";
        default: return std::format("CPU.r[{}].w", r);
        }
    }
    static u64 bit(unsigned r) { return 1ull << r; }

    void store_l(unsigned r, const Facts &t, bool upper = true) {
        if (r == 29) return;
        if (!upper && !keep_all) put("STL({}, {});", mem(r), var('r', r));
        else if (t.is(r)) put("STN({}, {});", mem(r), var('r', r));
        else put("STD({}, {}, {});", mem(r), var('r', r), var('h', r));
    }
    void store_q(unsigned r) {
        put("CPU.r[{}].ub16 = {};", r, var('q', r));
        if (mark_stale) put("FRESH(CPU.r[{}].w);", r);
    }
    void store_f(unsigned r) { put("CPU.f[{}] = BITS({});", r, var('f', r)); }
    void store_m(unsigned k) {
        if (k == 0) put("CPU.facc = BITS({});", (dry_ ? "" : (j_->variables.insert("facc"), "facc")));
        if (k == 1) put("STCC({});", (dry_ ? "" : (j_->variables.insert("cc"), "cc")));
        if (k == 2) put("CPU.sa = {};", (dry_ ? "" : (j_->variables.insert("sa"), "sa")));
    }
    void load_l(unsigned r, const Facts &t) {
        put("{} = LDL{}({});", var('r', r), mark_stale && aside_ ? "_ASIDE" : "", mem(r));
        if (!t.is(r)) put("{} = LDH({});", var('h', r), mem(r));
    }
    void load_f(unsigned r) { put("{} = ASF(CPU.f[{}]);", var('f', r), r); }
    void load_m(unsigned k) {
        if (dry_) return;
        if (k == 0) j_->variables.insert("facc"), put("facc = ASF(CPU.facc);");
        if (k == 1) j_->variables.insert("cc"), put("cc = LDCC();");
        if (k == 2) j_->variables.insert("sa"), put("sa = CPU.sa;");
    }
    void spill(const Held &c, const Facts &t, Items live, bool link) {
        if (dry_) return;
        if (keep_all) live.set();
        for (unsigned r = 1; r < kRegs; ++r) {
            if (r == 29 || (r == 31 && !link)) continue;
            if ((c.ld >> r & 1) && live[kL + r]) store_l(r, t, live[kH + r]);
            else if ((c.ld >> r & 1) && mark_stale) put("STALE({});", mem(r));
        }
        for (unsigned r = 1; r < 32; ++r) if ((c.qd >> r & 1) && (live[kL + r] || live[kU + r])) store_q(r);
        for (unsigned r = 0; r < 32; ++r) if ((c.fd >> r & 1) && live[kF + r]) store_f(r);
        for (unsigned k = 0; k < 3; ++k) if ((c.md >> k & 1) && live[kAcc + k]) store_m(k);
    }

    bool cached(unsigned r) const { return c_.l >> r & 1; }
    void need_l(unsigned r) {
        if (cached(r)) return;
        if (r < 32 && (c_.q >> r & 1)) {
            if (c_.qd >> r & 1) store_q(r), c_.qd &= ~(1u << r);
        }
        load_l(r, t_);
        c_.l |= bit(r);
        c_.ld &= ~bit(r);
    }
    std::string lo(unsigned r) {
        if (!r) return "0u";
        if (r < 32 && t_.constant(r) && r != 29) return std::format("0x{:X}u", t_.value[r]);
        if (r == 29) return "SP";
        need_l(r);
        return var('r', r);
    }
    std::string slo(unsigned r) { return "(s32)" + lo(r); }
    std::string hi(unsigned r) {
        if (!r || r == 29) return "0u";
        if (t_.is(r)) return "SX(" + lo(r) + ")";
        need_l(r);
        return var('h', r);
    }
    std::string wide(unsigned r) { return r ? "PAIR(" + lo(r) + ", " + hi(r) + ")" : "0ull"; }
    void wrote_l(unsigned r, u32 keep_p = 0) {
        if (r < 32 && (c_.q >> r & 1)) {
            if (c_.qd >> r & 1) store_q(r);
            c_.q &= ~(1u << r), c_.qd &= ~(1u << r);
        }
        c_.l |= bit(r), c_.ld |= bit(r);
        if (r < 32) c_.p = (c_.p & ~(1u << r)) | keep_p;
        if (r == 31) c_.passed = false;
    }
    void before_l(unsigned r) {
        if (r < 32 && (c_.qd >> r & 1)) store_q(r), c_.qd &= ~(1u << r);
    }
    void set_w(unsigned r, const std::string &v, u32 keep_p = 0) {
        if (!r) return;
        if (r == 29) { put("SETSP({});", v); return; }
        before_l(r);
        put("{} = {};", var('r', r), v);
        wrote_l(r, keep_p);
    }
    void set_d(unsigned r, const std::string &v) {
        if (!r) return;
        if (r == 29) { put("SETSP((u32)({}));", v); return; }
        before_l(r);
        put("{{ const u64 v = {}; {} = (u32)v; {} = (u32)(v >> 32); }}", v, var('r', r), var('h', r));
        wrote_l(r);
    }
    void set_two(unsigned r, const std::string &low, const std::string &high, bool narrow) {
        if (!r) return;
        if (r == 29) { put("SETSP({});", low); return; }
        before_l(r);
        if (narrow) put("{} = {};", var('r', r), low);
        else put("{{ const u32 a = {}, b = {}; {} = a; {} = b; }}", low, high, var('r', r), var('h', r));
        wrote_l(r);
    }
    std::string fl(unsigned r) {
        if (!(c_.f >> r & 1)) load_f(r), c_.f |= 1u << r, c_.fd &= ~(1u << r);
        return var('f', r);
    }
    void set_f(unsigned r, const std::string &v) {
        put("{} = {};", var('f', r), v);
        c_.f |= 1u << r, c_.fd |= 1u << r;
    }
    std::string misc(unsigned k) {
        static const char *const names[] = {"facc", "cc", "sa"};
        if (!(c_.m >> k & 1)) load_m(k), c_.m |= 1u << k, c_.md &= ~(1u << k);
        if (!dry_) j_->variables.insert(names[k]);
        return names[k];
    }
    void set_misc(unsigned k, const std::string &v) {
        static const char *const names[] = {"facc", "cc", "sa"};
        if (!dry_) j_->variables.insert(names[k]);
        put("{} = {};", names[k], v);
        c_.m |= 1u << k, c_.md |= 1u << k;
    }
    void to_memory_l(unsigned r) {
        if (c_.ld >> r & 1) store_l(r, t_), c_.ld &= ~bit(r);
        if (r < 32 && (c_.qd >> r & 1)) store_q(r), c_.qd &= ~(1u << r);
    }
    void drop(unsigned r) {
        c_.l &= ~bit(r), c_.ld &= ~bit(r);
        if (r < 32) c_.q &= ~(1u << r), c_.qd &= ~(1u << r), c_.p &= ~(1u << r);
        if (r == 31) c_.passed = false;
    }
    std::string quad(unsigned r) {
        if (!r) return "QZERO";
        if (r == 29) { put("STN(CPU.r[29].w, SP);"); return "CPU.r[29].ub16"; }
        if (!(c_.q >> r & 1)) {
            to_memory_l(r);
            if (mark_stale) put("USED(CPU.r[{}].w);", r);
            put("{} = CPU.r[{}].ub16;", var('q', r), r);
            c_.q |= 1u << r;
        }
        return var('q', r);
    }
    void set_q(unsigned r, const std::string &v) {
        if (!r) return;
        if (r == 29) { put("CPU.r[29].ub16 = {}; SETSP(LDL(CPU.r[29].w));", v); return; }
        put("{} = {};", var('q', r), v);
        c_.l &= ~bit(r), c_.ld &= ~bit(r);
        c_.p &= ~(1u << r);
        c_.q |= 1u << r, c_.qd |= 1u << r;
        if (r == 31) c_.passed = false;
    }

    static constexpr u32 kRam = 0x02000000u;
    enum class Where { ram, scratch, device };
    static Where region(u32 a) {
        if (a < kRam) return Where::ram;
        if ((a >> 14) == (0x70000000u >> 14)) return Where::scratch;
        if ((a >> 28 == 2 || a >> 28 == 3) && (a & 0x0FFFFFFFu) < kRam) return Where::ram;
        return Where::device;
    }
    void map(unsigned b) {
        const std::string r = lo(b);
        if (!dry_) pointer(r, var('p', b), bail_pc_, c_, t_, bail_live_);
        c_.p |= 1u << b;
    }
    static bool library(u32 pc) { return pc >= 0x00548000u; }
    void pointer(const std::string &r, const std::string &p, u32 pc, const Held &c, const Facts &t, const Items &live) {
        if (!library(pc)) {
            text_ += std::format("    if ({} < RAMSIZE) [[likely]] {} = RAM + {}; else {} = ANY_POINTER({});\n", r, p, r, p, r);
            return;
        }
        text_ += std::format("    if ({} < RAMSIZE) [[likely]] {} = RAM + {}; else if (!({} = FAR_POINTER({}))) [[unlikely]] {{\n", r, p, r, p, r);
        spill(c, t, live, true);
        u32 plain = 0;
        for (unsigned k = 1; k < 32; ++k) if (live[kL + k] && t.is(k)) plain |= 1u << k;
        text_ += std::format("    return BAIL(0x{:08X}u, 0x{:X}u); }}\n", pc, plain);
    }
    std::string host(const Insn &i, std::string &address) {
        const unsigned b = i.rs();
        const s32 off = i.simm();
        if (anywhere.count(i.pc)) { address = off ? std::format("({} + {}u)", lo(b), static_cast<u32>(off)) : lo(b); return ""; }
        const auto plus = [&](const std::string &p) { return off ? std::format("({} {} {})", p, off < 0 ? '-' : '+', off < 0 ? -static_cast<long>(off) : static_cast<long>(off)) : p; };
        if (b == 29) return plus("HSP");
        if (t_.constant(b)) {
            const u32 a = t_.value[b] + static_cast<u32>(off);
            const Where w = region(a);
            if (w == Where::device) { address = std::format("0x{:08X}u", a); return ""; }
            if (!b) return w == Where::ram ? std::format("(RAM + 0x{:X}u)", a & 0x0FFFFFFFu) : std::format("(SPR + 0x{:X}u)", a & 0x3FFFu);
            if (!(c_.p >> b & 1)) {
                if (w == Where::ram) put("{} = FIXED(RAM + (u32)0x{:X}u);", var('p', b), t_.value[b] >> 28 >= 2 ? t_.value[b] & 0x0FFFFFFFu : t_.value[b]);
                else put("{} = FIXED(SPR + (s32){});", var('p', b), static_cast<s32>(t_.value[b] - 0x70000000u));
                c_.p |= 1u << b;
            }
            return plus(var('p', b));
        }
        if (!(c_.p >> b & 1)) map(b);
        return plus(var('p', b));
    }

    void load(const Insn &i) {
        const unsigned rt = i.rt();
        std::string a;
        if (const auto t = table_load_.find(i.pc); t != table_load_.end()) {
            if (!dry_) j_->variables.insert("jt");
            put("jt = ({} + {}u) >> 2;", lo(i.rs()), static_cast<u32>(i.simm()) - tables_.at(t->second).at);
        }
        const std::string p = host(i, a);
        if (p.empty()) {
            switch (i.op) {
            case Lb: set_w(rt, "(u32)(s32)(s8)DEV8(" + a + ")"); break;
            case Lbu: set_w(rt, "DEV8(" + a + ")"); break;
            case Lh: set_w(rt, "(u32)(s32)(s16)DEV16(" + a + ")"); break;
            case Lhu: set_w(rt, "DEV16(" + a + ")"); break;
            case Lw: set_w(rt, "DEV32(" + a + ")"); break;
            case Lwu: set_two(rt, "DEV32(" + a + ")", "0u", false); break;
            case Ld: set_d(rt, "DEV64(" + a + ")"); break;
            case Lwc1: set_f(i.ft(), "ASF(DEV32(" + a + "))"); break;
            case Lq: set_q(rt, "DEV128(" + a + ")"); break;
            case Lqc2: if (i.ft()) put("CPU.vu0.vf[{}].ub16 = DEV128({});", i.ft(), a); break;
            default: put("STOP(0x{:08X}u, \"odd device access\"); return 1;", i.pc); break;
            }
            if (!rt && i.op != Lwc1 && i.op != Lqc2) put("(void)DEV32({});", a);
            return;
        }
        switch (i.op) {
        case Lb: set_w(rt, "(u32)(s32)LDS8(" + p + ")"); break;
        case Lbu: set_w(rt, "LD8(" + p + ")"); break;
        case Lh: set_w(rt, "(u32)(s32)LDS16(" + p + ")"); break;
        case Lhu: set_w(rt, "LD16(" + p + ")"); break;
        case Lw: set_w(rt, "LD32(" + p + ")"); break;
        case Lwu: set_two(rt, "LD32(" + p + ")", "0u", false); break;
        case Ld: set_d(rt, "LD64(" + p + ")"); break;
        case Lwc1: set_f(i.ft(), "LDF(" + p + ")"); break;
        case Lq: set_q(rt, "LDQ(" + p + ")"); break;
        case Lqc2: if (i.ft()) put("CPU.vu0.vf[{}].ub16 = LDQ({});", i.ft(), p); break;
        default: break;
        }
    }
    void store(const Insn &i) {
        const unsigned rt = i.rt();
        std::string a;
        const std::string p = host(i, a);
        const bool device = p.empty();
        const std::string to = device ? a : p, pre = device ? "DEVST" : i.rs() == 29 ? "SS" : "ST";
        switch (i.op) {
        case Sb: put("{}8({}, {});", pre, to, lo(rt)); break;
        case Sh: put("{}16({}, {});", pre, to, lo(rt)); break;
        case Sw: put("{}32({}, {});", pre, to, lo(rt)); break;
        case Sd: {
            aside_ = saves_[(i.pc - p_.base) >> 2];
            if (const int want = wanted_back(i); want < 2) {
                if (want) put("SS32({}, {});", to, lo(rt));
                aside_ = false;
                break;
            }
            const std::string l = lo(rt), h = hi(rt);
            aside_ = false;
            put("{}64({}, {}, {});", pre, to, l, h);
            break;
        }
        case Swc1: if (!wanted_back(i)) break; if (device) put("DEVST32({}, BITS({}));", to, fl(i.ft())); else put("{}F({}, {});", pre, to, fl(i.ft())); break;
        case Sq: put("{}Q({}, {});", pre, to, quad(rt)); break;
        case Sqc2: put("{}Q({}, CPU.vu0.vf[{}].ub16);", pre, to, i.ft()); break;
        default: break;
        }
    }
    int wanted_back(const Insn &i) const {
        if (keep_all || mark_stale || !saves_[(i.pc - p_.base) >> 2]) return 2;
        const Function &f = *j_->f;
        const u64 aside = f.preserved & f.given_back & kKept;
        if (i.op == Swc1) return (aside >> (32 + i.ft()) & 1) && !f.exit[kF + i.ft()] ? 0 : 2;
        if (i.rt() == 31) return 1;
        if (!(aside >> i.rt() & 1)) return 2;
        return !f.exit[kL + i.rt()] ? 0 : f.exit[kH + i.rt()] ? 2 : 1;
    }
    void unaligned(const Insn &i) {
        const unsigned rt = i.rt();
        std::string a;
        const std::string p = host(i, a);
        if (p.empty()) { put("STOP(0x{:08X}u, \"odd device access\"); return 1;", i.pc); return; }
        switch (i.op) {
        case Lwl: set_w(rt, std::format("LWL({}, {})", lo(rt), p)); break;
        case Lwr: if (rt) { const std::string old = lo(rt), up = hi(rt); set_d(rt, std::format("LWR({}, {}, {})", old, up, p)); } break;
        case Ldl: if (rt) set_d(rt, std::format("LDLEFT({}, {})", wide(rt), p)); break;
        case Ldr: if (rt) set_d(rt, std::format("LDRIGHT({}, {})", wide(rt), p)); break;
        case Swl: put("SWL({}, {});", lo(rt), p); break;
        case Swr: put("SWR({}, {});", lo(rt), p); break;
        case Sdl: put("SDL({}, {});", wide(rt), p); break;
        case Sdr: put("SDR({}, {});", wide(rt), p); break;
        default: break;
        }
    }
    bool pair(const std::vector<Insn> &code, std::size_t k, std::set<std::size_t> &done) {
        const Insn &i = code[k];
        Op other;
        s32 apart;
        switch (i.op) {
        case Lwl: other = Lwr, apart = -3; break;
        case Lwr: other = Lwl, apart = 3; break;
        case Ldl: other = Ldr, apart = -7; break;
        case Ldr: other = Ldl, apart = 7; break;
        case Swl: other = Swr, apart = -3; break;
        case Swr: other = Swl, apart = 3; break;
        case Sdl: other = Sdr, apart = -7; break;
        case Sdr: other = Sdl, apart = 7; break;
        default: return false;
        }
        const bool is_load = i.op == Lwl || i.op == Lwr || i.op == Ldl || i.op == Ldr;
        if (is_load && i.rs() == i.rt()) return false;
        for (std::size_t n = k + 1; n < code.size() && n < k + 6; ++n) {
            const Insn &o = code[n];
            const Fx e = fx(o);
            if (o.op == other && o.rs() == i.rs() && o.rt() == i.rt() && o.simm() == i.simm() + apart) {
                Insn first = i;
                first.word = (i.word & 0xFFFF0000u) | (static_cast<u32>(std::min(i.simm(), o.simm())) & 0xFFFFu);
                std::string a;
                const std::string p = host(first, a);
                if (p.empty()) return false;
                const unsigned rt = i.rt();
                switch (i.op) {
                case Lwl: case Lwr: set_w(rt, "LDU32(" + p + ")"); break;
                case Ldl: case Ldr: set_d(rt, "LDU64(" + p + ")"); break;
                case Swl: case Swr: put("STU32({}, {});", p, lo(rt)); break;
                default: put("STU64({}, {});", p, wide(rt)); break;
                }
                done.insert(n);
                return true;
            }
            if (e.use[kL + i.rt()] || e.def[kL + i.rt()] || e.def[kL + i.rs()]) return false;
            const bool writes = o.op == Sb || o.op == Sh || o.op == Sw || o.op == Sd || o.op == Sq || o.op == Swc1 || o.op == Sqc2 || o.op == Swl || o.op == Swr || o.op == Sdl || o.op == Sdr;
            const bool reads = o.op == Lb || o.op == Lbu || o.op == Lh || o.op == Lhu || o.op == Lw || o.op == Lwu || o.op == Ld || o.op == Lq || o.op == Lwc1 || o.op == Lqc2 || o.op == Lwl || o.op == Lwr || o.op == Ldl || o.op == Ldr;
            if (writes || (reads && !is_load)) return false;
        }
        return false;
    }
    u32 pointer_after_add(unsigned rd, unsigned rs, unsigned rt) {
        if (!rd || rd == 29) return 0;
        for (const auto &[a, b] : {std::pair{rs, rt}, std::pair{rt, rs}}) {
            if (a == 29 || b == 29) continue;
            if (t_.constant(a) && a && !t_.constant(b) && t_.value[a] >= 0x00100000u && t_.value[a] < kRam) {
                put("{} = RAM + ({} + {});", var('p', rd), lo(a), lo(b));
                return 1u << rd;
            }
            if ((c_.p >> a & 1) && t_.constant(b) && t_.value[b] + 0x100000u < 0x200000u) {
                put("{} = {} + (s32){};", var('p', rd), var('p', a), static_cast<s32>(t_.value[b]));
                return 1u << rd;
            }
        }
        return 0;
    }
    void mmi(const Insn &i) {
        const unsigned rs = i.rs(), rt = i.rt(), rd = i.rd();
        if (i.op == Por && (!rs || !rt)) { set_q(rd, quad(rs ? rs : rt)); return; }
        for (unsigned r : {rs, rt, rd}) if (r) to_memory_l(r);
        if (rs == 29 || rt == 29) put("STN(CPU.r[29].w, SP);");
        const bool hilo = with_hilo(i.op);
        if (hilo) for (unsigned r = kLo; r <= kHi1; ++r) to_memory_l(r);
        if (i.op == Qfsrv && (c_.md & 4)) store_m(2), c_.md &= ~4u;
        const std::string d = rd ? std::format("CPU.r[{}]", rd) : "scratch", s = std::format("CPU.r[{}]", rs), t = std::format("CPU.r[{}]", rt);
        std::string n = name(i.op);
        for (char &ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::string call;
        switch (i.op) {
        case Plzcw: call = std::format("mmi::plzcw({}, {});", d, s); break;
        case Pmfhl: call = std::format("mmi::pmfhl(CPU, {}, {}u);", d, i.sa()); break;
        case Pmthl: call = std::format("mmi::pmthl(CPU, {});", s); break;
        case Psllh: case Psrlh: case Psrah: case Psllw: case Psrlw: case Psraw: call = std::format("mmi::{}({}, {}, {}u);", n, d, t, i.sa()); break;
        case Pext5: case Ppac5: case Pabsw: case Pabsh: case Pexeh: case Prevh: case Pexew: case Prot3w: case Pexch: case Pcpyh: case Pexcw: call = std::format("mmi::{}({}, {});", n, d, t); break;
        case Qfsrv: call = std::format("mmi::qfsrv({}, {}, {}, CPU.sa);", d, s, t); break;
        case Pmaddw: case Pmsubw: call = std::format("mmi::pmaddw(CPU, {}, {}, {}, {});", d, s, t, i.op == Pmsubw ? "true" : "false"); break;
        case Pmadduw: case Pmultw: case Pmultuw: call = std::format("mmi::{}(CPU, {}, {}, {});", n, d, s, t); break;
        case Pmulth: case Pmaddh: case Pmsubh: call = std::format("mmi::pmulth(CPU, {}, {}, {}, {});", d, s, t, i.op == Pmulth ? 0 : i.op == Pmaddh ? 1 : 2); break;
        case Phmadh: case Phmsbh: call = std::format("mmi::phmadh(CPU, {}, {}, {}, {});", d, s, t, i.op == Phmsbh ? "true" : "false"); break;
        case Pdivw: case Pdivuw: case Pdivbw: call = std::format("mmi::{}(CPU, {}, {});", n, s, t); break;
        case Pmfhi: call = d + " = CPU.hi;"; break;
        case Pmflo: call = d + " = CPU.lo;"; break;
        case Pmthi: call = "CPU.hi = " + s + ";"; break;
        case Pmtlo: call = "CPU.lo = " + s + ";"; break;
        default: call = std::format("mmi::{}({}, {}, {});", n, d, s, t); break;
        }
        if (mark_stale) for (unsigned r : {rs, rt}) if (r) put("USED(CPU.r[{}].w);", r);
        put("{{ [[maybe_unused]] Reg128 scratch; {} }}", call);
        if (mark_stale && rd) put("FRESH(CPU.r[{}].w);", rd);
        if (rd == 29) put("SETSP(LDL(CPU.r[29].w));");
        else if (rd) drop(rd);
        if (hilo) for (unsigned r = kLo; r <= kHi1; ++r) drop(r);
    }
    void vu(const Insn &i) {
        const unsigned fsf = (i.word >> 21) & 3u, ftf = (i.word >> 23) & 3u;
        const auto vf = [](unsigned r) { return std::format("CPU.vu0.vf[{}]", r); };
        const auto vi = [](unsigned r) { return std::format("CPU.vu0.vi[{}]", r); };
        const auto bc = [&] { return std::format("PS2_VU0_LANE({}, {})", i.ft(), i.bc()); };
        const auto three = [&](const char *op) { put("vu::{}(CPU.vu0, {}u, {}u, {}u, {}u);", op, i.dest(), i.fd(), i.fs(), i.ft()); };
        const auto with = [&](const char *op, const std::string &t) { put("vu::{}(CPU.vu0, {}u, {}u, {}u, {});", op, i.dest(), i.fd(), i.fs(), t); };
        const auto acc = [&](const char *op) { put("vu::{}(CPU.vu0, {}u, {}u, {}u);", op, i.dest(), i.fs(), i.ft()); };
        const auto accw = [&](const char *op, const std::string &t) { put("vu::{}(CPU.vu0, {}u, {}u, {});", op, i.dest(), i.fs(), t); };
        const char *const q = "CPU.vu0.q", *const im = "CPU.vu0.i";
        switch (i.op) {
        case Vaddbc: with("addbc", bc()); break;
        case Vsubbc: with("subbc", bc()); break;
        case Vmaddbc: with("maddbc", bc()); break;
        case Vmsubbc: with("msubbc", bc()); break;
        case Vmaxbc: with("maxbc", bc()); break;
        case Vminibc: with("minibc", bc()); break;
        case Vmulbc: with("mulbc", bc()); break;
        case Vmulq: with("mulbc", q); break;
        case Vmaxi: with("maxbc", im); break;
        case Vmuli: with("mulbc", im); break;
        case Vminii: with("minibc", im); break;
        case Vaddq: with("addbc", q); break;
        case Vmaddq: with("maddbc", q); break;
        case Vaddi: with("addbc", im); break;
        case Vmaddi: with("maddbc", im); break;
        case Vsubq: with("subbc", q); break;
        case Vmsubq: with("msubbc", q); break;
        case Vsubi: with("subbc", im); break;
        case Vmsubi: with("msubbc", im); break;
        case Vadd: three("add"); break;
        case Vmadd: three("madd"); break;
        case Vmul: three("mul"); break;
        case Vmax: three("max"); break;
        case Vsub: three("sub"); break;
        case Vmsub: three("msub"); break;
        case Vmini: three("mini"); break;
        case Vopmsub: put("vu::opmsub(CPU.vu0, {}u, {}u, {}u);", i.fd(), i.fs(), i.ft()); break;
        case Viadd: put("vu::set_vi(CPU.vu0, {}u, {} + {});", i.fd(), vi(i.fs()), vi(i.ft())); break;
        case Visub: put("vu::set_vi(CPU.vu0, {}u, {} - {});", i.fd(), vi(i.fs()), vi(i.ft())); break;
        case Viaddi: put("vu::set_vi(CPU.vu0, {}u, {} + {});", i.ft(), vi(i.fs()), i.imm5()); break;
        case Viand: put("vu::set_vi(CPU.vu0, {}u, {} & {});", i.fd(), vi(i.fs()), vi(i.ft())); break;
        case Vior: put("vu::set_vi(CPU.vu0, {}u, {} | {});", i.fd(), vi(i.fs()), vi(i.ft())); break;
        case Vcallms: put("CALLMS({}u);", i.imm15() * 8u); break;
        case Vcallmsr: put("CALLMS(CPU.vu0.cmsar0 * 8u);"); break;
        case Vaddabc: accw("addabc", bc()); break;
        case Vsubabc: accw("subabc", bc()); break;
        case Vmaddabc: accw("maddabc", bc()); break;
        case Vmsubabc: accw("msubabc", bc()); break;
        case Vmulabc: accw("mulabc", bc()); break;
        case Vmulaq: accw("mulabc", q); break;
        case Vmulai: accw("mulabc", im); break;
        case Vaddaq: accw("addabc", q); break;
        case Vmaddaq: accw("maddabc", q); break;
        case Vaddai: accw("addabc", im); break;
        case Vmaddai: accw("maddabc", im); break;
        case Vsubaq: accw("subabc", q); break;
        case Vmsubaq: accw("msubabc", q); break;
        case Vsubai: accw("subabc", im); break;
        case Vmsubai: accw("msubabc", im); break;
        case Vadda: acc("adda"); break;
        case Vmadda: acc("madda"); break;
        case Vmula: acc("mula"); break;
        case Vsuba: acc("suba"); break;
        case Vmsuba: acc("msuba"); break;
        case Vopmula: put("vu::opmula(CPU.vu0, {}u, {}u);", i.fs(), i.ft()); break;
        case Vitof0: case Vitof4: case Vitof12: case Vitof15: put("vu::itof(CPU.vu0, {}u, {}u, {}u, {});", i.dest(), i.ft(), i.fs(), i.op == Vitof0 ? 0 : i.op == Vitof4 ? 4 : i.op == Vitof12 ? 12 : 15); break;
        case Vftoi0: case Vftoi4: case Vftoi12: case Vftoi15: put("vu::ftoi(CPU.vu0, {}u, {}u, {}u, {});", i.dest(), i.ft(), i.fs(), i.op == Vftoi0 ? 0 : i.op == Vftoi4 ? 4 : i.op == Vftoi12 ? 12 : 15); break;
        case Vabs: put("vu::abs(CPU.vu0, {}u, {}u, {}u);", i.dest(), i.ft(), i.fs()); break;
        case Vmove: put("vu::move(CPU.vu0, {}u, {}u, {}u);", i.dest(), i.ft(), i.fs()); break;
        case Vmr32: put("vu::mr32(CPU.vu0, {}u, {}u, {}u);", i.dest(), i.ft(), i.fs()); break;
        case Vclip: put("vu::clip(CPU.vu0, {}u, {}u);", i.fs(), i.ft()); break;
        case Vnop: case Vwaitq: break;
        case Vlqi: put("lqc2_vu(CPU, {}u, {}u, {}); vu::set_vi(CPU.vu0, {}u, {} + 1u);", i.dest(), i.ft(), vi(i.fs()), i.fs(), vi(i.fs())); break;
        case Vsqi: put("sqc2_vu(CPU, {}u, {}u, {}); vu::set_vi(CPU.vu0, {}u, {} + 1u);", i.dest(), i.fs(), vi(i.ft()), i.ft(), vi(i.ft())); break;
        case Vlqd: put("vu::set_vi(CPU.vu0, {}u, {} - 1u); lqc2_vu(CPU, {}u, {}u, {});", i.fs(), vi(i.fs()), i.dest(), i.ft(), vi(i.fs())); break;
        case Vsqd: put("vu::set_vi(CPU.vu0, {}u, {} - 1u); sqc2_vu(CPU, {}u, {}u, {});", i.ft(), vi(i.ft()), i.dest(), i.fs(), vi(i.ft())); break;
        case Vdiv: put("vu::div(CPU.vu0, {}.w[{}], {}.w[{}]);", vf(i.fs()), fsf, vf(i.ft()), ftf); break;
        case Vsqrt: put("vu::sqrt(CPU.vu0, {}.w[{}]);", vf(i.ft()), ftf); break;
        case Vrsqrt: put("vu::rsqrt(CPU.vu0, {}.w[{}], {}.w[{}]);", vf(i.fs()), fsf, vf(i.ft()), ftf); break;
        case Vmtir: put("vu::set_vi(CPU.vu0, {}u, {}.w[{}]);", i.ft(), vf(i.fs()), fsf); break;
        case Vmfir: put("vu::mfir(CPU.vu0, {}u, {}u, {}u);", i.dest(), i.ft(), i.fs()); break;
        case Vilwr: put("{{ std::uint16_t v; __builtin_memcpy(&v, vu0_data() + vu0_addr({}) + 4u * {}u, 2); vu::set_vi(CPU.vu0, {}u, v); }}", vi(i.fs()), __builtin_clz(i.dest() << 28 | 1u << 27), i.ft()); break;
        case Viswr: put("for (int k = 0; k < 4; ++k) if (vu::lane({}u, k)) {{ const u32 v = {}; __builtin_memcpy(vu0_data() + vu0_addr({}) + 4u * k, &v, 4); }}", i.dest(), vi(i.ft()), vi(i.fs())); break;
        case Vrnext: put("CPU.vu0.r = vu::rand_next(CPU.vu0.r); vu::apply(CPU.vu0, {}u, {}u, [&](int) {{ return CPU.vu0.r | fp::kOne; }});", i.dest(), i.ft()); break;
        case Vrget: put("vu::apply(CPU.vu0, {}u, {}u, [&](int) {{ return CPU.vu0.r | fp::kOne; }});", i.dest(), i.ft()); break;
        case Vrinit: put("CPU.vu0.r = {}.w[{}] & 0x7FFFFFu;", vf(i.fs()), fsf); break;
        case Vrxor: put("CPU.vu0.r = (CPU.vu0.r ^ {}.w[{}]) & 0x7FFFFFu;", vf(i.fs()), fsf); break;
        default: put("STOP(0x{:08X}u, \"{}\"); return 1;", i.pc, name(i.op)); break;
        }
    }
    std::string both(const char *op, unsigned a, unsigned b, bool high) { return high ? hi(a) + op + hi(b) : lo(a) + op + lo(b); }

    void simple(const Insn &i) {
        const unsigned rs = i.rs(), rt = i.rt(), rd = i.rd(), sa = i.sa();
        const auto n = [&](unsigned r) { return t_.is(r); };
        if (t_.constant(29)) t_.known &= ~(1u << 29);
        {
            Facts after = t_;
            step(after, i);
            const Items d = fx(i).def;
            for (const unsigned r : {rt, rd})
                if (r && r != 29 && r < 32 && d[kL + r] && !d[kU + r] && after.constant(r) && i.op != Lw && i.op != Ld && i.op != Mult && i.op != Multu) {
                    u32 keep = 0;
                    if (i.op == Addiu && rs && rs != 29 && (c_.p >> rs & 1) && region(t_.value[rs]) == region(after.value[r]) && region(after.value[r]) != Where::device) {
                        put("{} = {} + (s32){};", var('p', r), var('p', rs), i.simm());
                        keep = 1u << r;
                    }
                    set_w(r, std::format("0x{:X}u", after.value[r]), keep);
                    return;
                }
        }
        switch (i.op) {
        case Sll: if (i.word) set_w(rd, std::format("{} << {}", lo(rt), sa)); break;
        case Srl: set_w(rd, std::format("{} >> {}", lo(rt), sa)); break;
        case Sra: set_w(rd, std::format("(u32)({} >> {})", slo(rt), sa)); break;
        case Sllv: set_w(rd, std::format("{} << ({} & 31u)", lo(rt), lo(rs))); break;
        case Srlv: set_w(rd, std::format("{} >> ({} & 31u)", lo(rt), lo(rs))); break;
        case Srav: set_w(rd, std::format("(u32)({} >> ({} & 31u))", slo(rt), lo(rs))); break;
        case Movz: case Movn: {
            if (!rd) break;
            const std::string c = n(rt) ? lo(rt) : "(" + lo(rt) + " | " + hi(rt) + ")", v = lo(rs);
            const bool out = n(rd) && n(rs);
            lo(rd);
            if (rd == 29) { put("if ({} {} 0) SETSP({});", c, i.op == Movz ? "==" : "!=", v); break; }
            if (t_.constant(rd)) put("{} = 0x{:X}u;", var('r', rd), t_.value[rd]);
            const std::string high = out ? "" : hi(rs);
            if (!out) put("{} = {};", var('h', rd), hi(rd));
            before_l(rd);
            put("if ({} {} 0) {{ {} = {}; {} }}", c, i.op == Movz ? "==" : "!=", var('r', rd), v, out ? "" : std::format("{} = {};", var('h', rd), high));
            wrote_l(rd);
            break;
        }
        case Break: put("breakpoint(CPU, 0x{:08X}u);", i.pc); break;
        case Sync: case Cache: case Pref: break;
        case Mfhi: set_two(rd, lo(kHi), hi(kHi), n(kHi)); break;
        case Mflo: set_two(rd, lo(kLo), hi(kLo), n(kLo)); break;
        case Mfhi1: set_two(rd, lo(kHi1), hi(kHi1), n(kHi1)); break;
        case Mflo1: set_two(rd, lo(kLo1), hi(kLo1), n(kLo1)); break;
        case Mthi: set_two(kHi, lo(rs), hi(rs), n(rs)); break;
        case Mtlo: set_two(kLo, lo(rs), hi(rs), n(rs)); break;
        case Mthi1: set_two(kHi1, lo(rs), hi(rs), n(rs)); break;
        case Mtlo1: set_two(kLo1, lo(rs), hi(rs), n(rs)); break;
        case Dsllv: set_d(rd, std::format("{} << ({} & 63u)", wide(rt), lo(rs))); break;
        case Dsrlv: set_d(rd, std::format("{} >> ({} & 63u)", wide(rt), lo(rs))); break;
        case Dsrav: set_d(rd, std::format("(u64)((s64){} >> ({} & 63u))", wide(rt), lo(rs))); break;
        case Mult: case Multu: case Mult1: case Multu1: case Madd: case Maddu: case Madd1: case Maddu1: {
            const bool one = i.op == Mult1 || i.op == Multu1 || i.op == Madd1 || i.op == Maddu1, sign = i.op == Mult || i.op == Mult1 || i.op == Madd || i.op == Madd1;
            const bool add = i.op == Madd || i.op == Maddu || i.op == Madd1 || i.op == Maddu1;
            const unsigned l = one ? kLo1 : kLo, h = one ? kHi1 : kHi;
            const std::string product = sign ? std::format("(u64)((s64)(s32){} * (s32){})", lo(rs), lo(rt)) : std::format("((u64){} * {})", lo(rs), lo(rt));
            const std::string sum = add ? std::format(" + PAIR({}, {})", lo(l), lo(h)) : "";
            put("{{ const u64 v = {}{}; {} = (u32)v; {} = (u32)(v >> 32); }}", product, sum, var('r', l), var('r', h));
            wrote_l(l);
            wrote_l(h);
            if (rd && rd != 29) { before_l(rd); put("{} = {};", var('r', rd), var('r', l)); wrote_l(rd); }
            break;
        }
        case Div: case Divu: case Div1: case Divu1: {
            const bool one = i.op == Div1 || i.op == Divu1;
            const unsigned l = one ? kLo1 : kLo, h = one ? kHi1 : kHi;
            put("{}({}, {}, {}, {});", i.op == Div || i.op == Div1 ? "DIVIDE" : "DIVIDEU", lo(rs), lo(rt), var('r', l), var('r', h));
            wrote_l(l);
            wrote_l(h);
            break;
        }
        case Add: case Addu: { const std::string a = lo(rs), b = lo(rt); const u32 keep = pointer_after_add(rd, rs, rt); set_w(rd, a + " + " + b, keep); break; }
        case Sub: case Subu: set_w(rd, both(" - ", rs, rt, false)); break;
        case And: { const bool out = (n(rs) && n(rt)) || (t_.constant(rs) && !(t_.value[rs] >> 31)) || (t_.constant(rt) && !(t_.value[rt] >> 31)); set_two(rd, both(" & ", rs, rt, false), out ? "" : both(" & ", rs, rt, true), out); break; }
        case Or:
            if (!rs || !rt) { move(rd, rs ? rs : rt); break; }
            set_two(rd, both(" | ", rs, rt, false), n(rs) && n(rt) ? "" : both(" | ", rs, rt, true), n(rs) && n(rt));
            break;
        case Xor: set_two(rd, both(" ^ ", rs, rt, false), n(rs) && n(rt) ? "" : both(" ^ ", rs, rt, true), n(rs) && n(rt)); break;
        case Nor: set_two(rd, "~(" + both(" | ", rs, rt, false) + ")", n(rs) && n(rt) ? "" : "~(" + both(" | ", rs, rt, true) + ")", n(rs) && n(rt)); break;
        case Mfsa: set_w(rd, misc(2)); break;
        case Mtsa: set_misc(2, lo(rs) + " & 15u"); break;
        case Mtsab: set_misc(2, std::format("({} ^ {}u) & 15u", lo(rs), i.uimm())); break;
        case Mtsah: set_misc(2, std::format("(({} ^ {}u) & 7u) * 2u", lo(rs), i.uimm())); break;
        case Slt: set_w(rd, n(rs) && n(rt) ? std::format("{} < {} ? 1u : 0u", slo(rs), slo(rt)) : std::format("(s64){} < (s64){} ? 1u : 0u", wide(rs), wide(rt))); break;
        case Sltu: set_w(rd, n(rs) && n(rt) ? std::format("{} < {} ? 1u : 0u", lo(rs), lo(rt)) : std::format("{} < {} ? 1u : 0u", wide(rs), wide(rt))); break;
        case Dadd: case Daddu: if (!rs || !rt) move(rd, rs ? rs : rt); else set_d(rd, wide(rs) + " + " + wide(rt)); break;
        case Dsub: case Dsubu: set_d(rd, wide(rs) + " - " + wide(rt)); break;
        case Tge: case Tgeu: case Tlt: case Tltu: case Teq: case Tne: {
            const char *const op = i.op == Tge || i.op == Tgeu ? ">=" : i.op == Tlt || i.op == Tltu ? "<" : i.op == Teq ? "==" : "!=";
            const char *const type = i.op == Tge || i.op == Tlt ? "(s64)" : "(u64)";
            put("if ({}{} {} {}{}) trap(CPU, 0x{:08X}u);", type, wide(rs), op, type, wide(rt), i.pc);
            break;
        }
        case Tgei: case Tgeiu: case Tlti: case Tltiu: case Teqi: case Tnei: {
            const char *const op = i.op == Tgei || i.op == Tgeiu ? ">=" : i.op == Tlti || i.op == Tltiu ? "<" : i.op == Teqi ? "==" : "!=";
            const char *const type = i.op == Tgei || i.op == Tlti ? "(s64)" : "(u64)";
            put("if ({}{} {} {}{}ll) trap(CPU, 0x{:08X}u);", type, wide(rs), op, type, i.simm(), i.pc);
            break;
        }
        case Dsll: set_d(rd, std::format("{} << {}", wide(rt), sa)); break;
        case Dsrl: set_d(rd, std::format("{} >> {}", wide(rt), sa)); break;
        case Dsra: set_d(rd, std::format("(u64)((s64){} >> {})", wide(rt), sa)); break;
        case Dsll32: set_two(rd, "0u", sa ? std::format("{} << {}", lo(rt), sa) : lo(rt), false); break;
        case Dsrl32: set_two(rd, sa ? std::format("{} >> {}", hi(rt), sa) : hi(rt), "0u", sa != 0); break;
        case Dsra32: set_w(rd, sa ? std::format("(u32)((s32){} >> {})", hi(rt), sa) : hi(rt)); break;
        case Addi: case Addiu: {
            const std::string v = i.simm() ? std::format("{} + {}u", lo(rs), static_cast<u32>(i.simm())) : lo(rs);
            u32 keep = 0;
            if (rt && rt != 29 && rs && rs != 29 && (c_.p >> rs & 1)) put("{} = {} + (s32){};", var('p', rt), var('p', rs), i.simm()), keep = 1u << rt;
            else if (rt && rt != 29 && rs == 29) put("{} = HSP + (s32){};", var('p', rt), i.simm()), keep = 1u << rt;
            if (rs == 29 && rt == 29) { if (i.simm()) put("HSP += (s32){};", i.simm()); break; }
            set_w(rt, v, keep);
            break;
        }
        case Slti: set_w(rt, n(rs) ? std::format("{} < {} ? 1u : 0u", slo(rs), i.simm()) : std::format("(s64){} < {}ll ? 1u : 0u", wide(rs), i.simm())); break;
        case Sltiu: set_w(rt, n(rs) ? std::format("{} < {}u ? 1u : 0u", lo(rs), static_cast<u32>(i.simm())) : std::format("{} < (u64){}ll ? 1u : 0u", wide(rs), i.simm())); break;
        case Andi: set_w(rt, std::format("{} & {}u", lo(rs), i.uimm())); break;
        case Ori: set_two(rt, std::format("{} | {}u", lo(rs), i.uimm()), n(rs) ? "" : hi(rs), n(rs)); break;
        case Xori: set_two(rt, std::format("{} ^ {}u", lo(rs), i.uimm()), n(rs) ? "" : hi(rs), n(rs)); break;
        case Lui: set_w(rt, std::format("0x{:X}u", i.uimm() << 16)); break;
        case Daddi: case Daddiu: if (!i.simm()) move(rt, rs); else set_d(rt, std::format("{} + (u64){}ll", wide(rs), i.simm())); break;
        case Lb: case Lbu: case Lh: case Lhu: case Lw: case Lwu: case Ld: case Lq: case Lwc1: case Lqc2: load(i); break;
        case Sb: case Sh: case Sw: case Sd: case Sq: case Swc1: case Sqc2: store(i); break;
        case Lwl: case Lwr: case Ldl: case Ldr: case Swl: case Swr: case Sdl: case Sdr: unaligned(i); break;
        case Mfc0: set_w(rt, std::format("MFC0({}u, {}u)", rd, i.word & 7u)); break;
        case Mtc0: put("MTC0({}u, {});", rd, lo(rt)); break;
        case Ei: put("INTERRUPTS(true);"); break;
        case Di: put("INTERRUPTS(false);"); break;
        case Mfc1: set_w(rt, "BITS(" + fl(i.fs()) + ")"); break;
        case Mtc1: set_f(i.fs(), "ASF(" + lo(rt) + ")"); break;
        case Cfc1: if (c_.md & 2) store_m(1), c_.md &= ~2u; set_w(rt, std::format("cfc1(CPU, {}u)", i.fs())); break;
        case Ctc1: put("ctc1(CPU, {}u, {});", i.fs(), lo(rt)); c_.m &= ~2u, c_.md &= ~2u; break;
        case AddS: set_f(i.fd(), std::format("FADD({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case SubS: set_f(i.fd(), std::format("FSUB({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case MulS: set_f(i.fd(), std::format("FMUL({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case DivS: set_f(i.fd(), std::format("FDIV({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case SqrtS: set_f(i.fd(), std::format("FSQRT({})", fl(i.ft()))); break;
        case RsqrtS: set_f(i.fd(), std::format("FRSQRT({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case AbsS: set_f(i.fd(), std::format("FABS({})", fl(i.fs()))); break;
        case MovS: set_f(i.fd(), fl(i.fs())); break;
        case NegS: set_f(i.fd(), std::format("FNEG({})", fl(i.fs()))); break;
        case AddaS: set_misc(0, std::format("FADD({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case SubaS: set_misc(0, std::format("FSUB({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case MulaS: set_misc(0, std::format("FMUL({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case MaddS: set_f(i.fd(), std::format("FADD({}, FMUL({}, {}))", misc(0), fl(i.fs()), fl(i.ft()))); break;
        case MsubS: set_f(i.fd(), std::format("FSUB({}, FMUL({}, {}))", misc(0), fl(i.fs()), fl(i.ft()))); break;
        case MaddaS: set_misc(0, std::format("FADD({}, FMUL({}, {}))", misc(0), fl(i.fs()), fl(i.ft()))); break;
        case MsubaS: set_misc(0, std::format("FSUB({}, FMUL({}, {}))", misc(0), fl(i.fs()), fl(i.ft()))); break;
        case CvtWS: set_f(i.fd(), std::format("FTOI({})", fl(i.fs()))); break;
        case CvtSW: set_f(i.fd(), std::format("ITOF({})", fl(i.fs()))); break;
        case MaxS: set_f(i.fd(), std::format("FMAX({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case MinS: set_f(i.fd(), std::format("FMIN({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case CF: set_misc(1, "false"); break;
        case CEq: set_misc(1, std::format("FEQ({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case CLt: set_misc(1, std::format("FLT({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case CLe: set_misc(1, std::format("FLE({}, {})", fl(i.fs()), fl(i.ft()))); break;
        case Qmfc2: set_q(rt, std::format("CPU.vu0.vf[{}].ub16", i.fs())); break;
        case Qmtc2: if (i.fs()) put("CPU.vu0.vf[{}].ub16 = {};", i.fs(), quad(rt)); break;
        case Cfc2: set_w(rt, i.fs() < 16 ? std::format("CPU.vu0.vi[{}]", i.fs()) : std::format("cfc2(CPU, {}u)", i.fs())); break;
        case Ctc2:
            if (i.fs() < 16) put("vu::set_vi(CPU.vu0, {}u, {});", i.fs(), lo(rt));
            else put("ctc2(CPU, {}u, {});", i.fs(), lo(rt));
            break;
        default:
            if (is_mmi(i.op)) mmi(i);
            else if (is_vu(i.op)) vu(i);
            else put("STOP(0x{:08X}u, \"{}\"); return 1;", i.pc, name(i.op));
            break;
        }
    }
    void move(unsigned rd, unsigned rs) {
        if (!rd) return;
        if (!rs) { set_w(rd, "0u"); return; }
        if (rd == rs) return;
        u32 keep = 0;
        if (rd != 29 && rs != 29 && (c_.p >> rs & 1)) put("{} = {};", var('p', rd), var('p', rs)), keep = 1u << rd;
        else if (rd != 29 && rs == 29) put("{} = HSP;", var('p', rd)), keep = 1u << rd;
        const bool narrow = t_.is(rs);
        if (rd == 29) { put("SETSP({});", lo(rs)); return; }
        const std::string l = lo(rs), h = narrow ? "" : hi(rs);
        before_l(rd);
        put("{} = {};", var('r', rd), l);
        if (!narrow) put("{} = {};", var('h', rd), h);
        wrote_l(rd, keep);
    }
    std::string condition(const Insn &i) {
        const unsigned rs = i.rs(), rt = i.rt();
        const auto n = [&](unsigned r) { return t_.is(r); };
        switch (i.op) {
        case Beq: case Beql: case Bne: case Bnel: {
            const char *const op = i.op == Beq || i.op == Beql ? " == " : " != ";
            if (n(rs) && n(rt)) return lo(rs) + op + lo(rt);
            if (!rt || !rs) { const unsigned r = rs ? rs : rt; return "(" + lo(r) + " | " + hi(r) + ")" + op + "0u"; }
            return wide(rs) + op + wide(rt);
        }
        case Bltz: case Bltzl: return (n(rs) ? "(s32)" + lo(rs) : "(s32)" + hi(rs)) + " < 0";
        case Bgez: case Bgezl: return (n(rs) ? "(s32)" + lo(rs) : "(s32)" + hi(rs)) + " >= 0";
        case Blez: case Blezl: return n(rs) ? slo(rs) + " <= 0" : "(s64)" + wide(rs) + " <= 0";
        case Bgtz: case Bgtzl: return n(rs) ? slo(rs) + " > 0" : "(s64)" + wide(rs) + " > 0";
        case Bc0f: case Bc0fl: return "!cpcond0(CPU)";
        case Bc0t: case Bc0tl: return "cpcond0(CPU)";
        case Bc1f: case Bc1fl: return "!" + misc(1);
        case Bc1t: case Bc1tl: return misc(1);
        case Bc2f: case Bc2fl: return "true";
        default: return "false";
        }
    }

    void fix(const Held &from, const Facts &t, int to) {
        const std::size_t k = static_cast<std::size_t>(to);
        const Held &want = j_->in[k];
        const Facts &there = j_->facts[k];
        const Items &live = j_->live[k];
        if (dry_) return;
        Items keep = live;
        if (keep_all) keep.set();
        for (unsigned r = 1; r < kRegs; ++r) {
            const bool q_dirty = r < 32 && (from.qd >> r & 1);
            if ((from.ld >> r & 1) && !(want.l >> r & 1) && keep[kL + r]) store_l(r, t, keep[kH + r]);
            else if ((from.ld >> r & 1) && !(want.l >> r & 1) && mark_stale) put("STALE({});", mem(r));
            if (q_dirty && !(want.q >> r & 1) && (keep[kL + r] || keep[kU + r])) store_q(r);
        }
        for (unsigned r = 0; r < 32; ++r) if ((from.fd >> r & 1) && !(want.f >> r & 1) && keep[kF + r]) store_f(r);
        for (unsigned m = 0; m < 3; ++m) if ((from.md >> m & 1) && !(want.m >> m & 1) && keep[kAcc + m]) store_m(m);
        for (unsigned r = 1; r < kRegs; ++r) {
            if (!(want.l >> r & 1)) continue;
            if (!(from.l >> r & 1)) load_l(r, there);
            else if (t.is(r) && !there.is(r)) put("{} = SX({});", var('h', r), var('r', r));
        }
        for (unsigned r = 1; r < 32; ++r) if ((want.q >> r & 1) && !(from.q >> r & 1)) put("{} = CPU.r[{}].ub16;", var('q', r), r);
        for (unsigned r = 0; r < 32; ++r) if ((want.f >> r & 1) && !(from.f >> r & 1)) load_f(r);
        for (unsigned m = 0; m < 3; ++m) if ((want.m >> m & 1) && !(from.m >> m & 1)) load_m(m);
        for (unsigned r = 1; r < 32; ++r) {
            if (!(want.p >> r & 1) || (from.p >> r & 1)) continue;
            const std::string p = var('p', r), v = var('r', r);
            if (!(want.l >> r & 1) && !(from.l >> r & 1)) load_l(r, there);
            pointer(v, p, j_->f->blocks[k].at, want, there, live);
        }
    }
    void time_check(const Held &c, const Facts &t, const Items &live, u32 to) {
        if (dry_) return;
        text_ += "    if (BUDGET < 0) [[unlikely]] { if (TIMEUP()) {\n";
        spill(c, t, live, true);
        text_ += std::format("    return UNWIND(0x{:08X}u); }} }}\n", to);
    }
    void go(int to, u32 address, u32 from) {
        if (dry_) return;
        if (to >= 0) {
            const std::size_t k = static_cast<std::size_t>(to);
            fix(c_, t_, to);
            const Block &b = j_->f->blocks[k];
            if (address && address <= from && !b.likely_slot) time_check(j_->in[k], j_->facts[k], j_->live[k], address);
            put("goto {};", label(to));
            return;
        }
        const Items live = after_jump(*j_->f, j_->f->exit, address);
        const int g = code(address) ? function_at(address) : -1;
        spill(c_, t_, live, !c_.passed);
        if (g >= 0) {
            const std::string ra = return_address();
            if (address <= from) {
                text_ += "    if (BUDGET < 0) [[unlikely]] { if (TIMEUP()) {\n";
                text_ += std::format("    STN(CPU.r[31].w, {});\n", ra);
                text_ += std::format("    return UNWIND(0x{:08X}u); }} }}\n", address);
            }
            put("TAIL return f_{:08X}({});", address, ra);
        } else {
            put("STN(CPU.r[31].w, {});", return_address());
            if (address <= from) put("if (BUDGET < 0) [[unlikely]] {{ if (TIMEUP()) return UNWIND(0x{:08X}u); }}", address);
            if (const std::string way = into_function(address); !way.empty()) put("TAIL return {};", way);
            else put("return JUMP(0x{:08X}u);", address);
        }
    }
    std::string into_function(u32 a) const {
        const auto it = std::upper_bound(f_.begin(), f_.end(), a, [](u32 x, const Function &y) { return x < y.start; });
        if (it == f_.begin() || !code(a) || !inside(*std::prev(it), a)) return "";
        const Function &g = *std::prev(it);
        const auto e = std::find(g.entries.begin(), g.entries.end(), a);
        return e == g.entries.end() ? "" : std::format("f_{:08X}({}u)", g.start, (e - g.entries.begin()) * 2 + 1);
    }
    std::string return_address() { return t_.constant(31) ? std::format("0x{:X}u", t_.value[31]) : cached(31) ? var('r', 31) : "LDL(CPU.r[31].w)"; }
    std::string label(int k) const {
        const Block &b = j_->f->blocks[static_cast<std::size_t>(k)];
        return std::format("{}_{:08X}", b.likely_slot ? "S" : "L", b.at);
    }

    void ready_slot(const Block &b) {
        if (!b.has_slot) return;
        switch (b.slot.op) {
        case Lb: case Lbu: case Lh: case Lhu: case Lw: case Lwu: case Ld: case Lq: case Lwc1: case Lqc2: case Sb: case Sh: case Sw: case Sd: case Sq: case Swc1: case Sqc2:
        case Lwl: case Lwr: case Ldl: case Ldr: case Swl: case Swr: case Sdl: case Sdr: {
            std::string a;
            host(b.slot, a);
            break;
        }
        default: break;
        }
    }

    Held run(std::size_t k, const Held &c, bool dry) {
        const Function &f = *j_->f;
        const Block &b = f.blocks[k];
        dry_ = dry;
        c_ = c;
        t_ = j_->facts[k];
        Items end = at_end(f, b, j_->live, f.exit);
        Items before_slot = through_slot(f, b, end, f.exit);
        std::vector<Items> live(b.code.size() + 1);
        live[b.code.size()] = before_slot;
        for (std::size_t n = b.code.size(); n-- > 0;) live[n] = (live[n + 1] & ~fx(b.code[n]).def) | uses(f, b.code[n], f.exit, live[n + 1]);
        if (!dry) {
            text_ += std::format("{}:", label(static_cast<int>(k)));
            if (seen.empty()) text_ += std::format(" SEEN(0x{:08X}u)\n", b.at);
            else text_ += !unused_ && !seen.contains(b.at) ? " EE_COLD\n" : "\n";
        }
        std::set<std::size_t> done;
        for (std::size_t n = 0; n < b.code.size(); ++n) {
            const Insn &i = b.code[n];
            bail_pc_ = i.pc;
            bail_live_ = live[n];
            if (!done.count(n) && !pair(b.code, n, done)) simple(i);
            step(t_, i);
            if (const u32 m = charge_after(i.pc)) put("CHARGE({});", m);
        }
        bail_pc_ = b.branch.pc;
        bail_live_ = before_slot;
        ready_slot(b);
        const u32 cost = b.end == End::Fall || b.likely_slot ? 0 : charge(b.branch.pc);
        const auto slot = [&] { if (b.has_slot) simple(b.slot), step(t_, b.slot); };
        switch (b.end) {
        case End::Fall: go(b.next, b.next_to, 0); break;
        case End::Jump:
            if (cost) put("CHARGE({});", cost);
            slot();
            go(b.taken, b.taken_to, b.branch.pc);
            break;
        case End::Branch: {
            if (cost) put("CHARGE({});", cost);
            const std::string test = condition(b.branch);
            put("{{ const bool t = {};", test);
            slot();
            put("if (t) {{");
            go(b.taken, b.taken >= 0 && f.blocks[static_cast<std::size_t>(b.taken)].likely_slot ? 0 : b.taken_to, b.branch.pc);
            put("}} }}");
            if (const u32 m = charge_after(b.branch.pc)) put("CHARGE({});", m);
            go(b.next, b.next_to, 0);
            break;
        }
        case End::Call: case End::CallPointer: {
            if (cost) put("CHARGE({});", cost);
            std::string target;
            if (b.end == End::CallPointer) { target = lo(b.branch.rs()); put("{{ const u32 t = {};", target); }
            const unsigned link = b.end == End::Call ? 31 : b.branch.rd();
            if (link) {
                if (!dry_) j_->variables.insert(std::format("r{}", link));
                c_.l &= ~bit(link), c_.ld &= ~bit(link);
                if (link < 32) c_.q &= ~(1u << link), c_.qd &= ~(1u << link), c_.p &= ~(1u << link);
                c_.passed = false;
                t_.set_known(link, b.next_to);
                t_.intact &= ~bit(link);
            }
            slot();
            spill(c_, t_, end, false);
            const int g = b.end == End::Call && code(b.taken_to) ? function_at(b.taken_to) : -1;
            if (trace) put("TRACE({});", b.end == End::CallPointer ? "t" : std::format("0x{:08X}u", b.taken_to));
            if (b.end == End::CallPointer) put("if (CALL(t, 0x{:08X}u)) [[unlikely]] return 1; }}", b.next_to);
            else if (g >= 0) put("if (f_{:08X}(0x{:08X}u)) [[unlikely]] return 1;", b.taken_to, b.next_to);
            else put("if (CALL(0x{:08X}u, 0x{:08X}u)) [[unlikely]] return 1;", b.taken_to, b.next_to);
            if (b.gone) {
                put("return UNWIND(0x{:08X}u);", b.next_to);
                c_ = Held{};
                break;
            }
            const u64 preserved = b.end == End::Call ? callee_preserves(b) : preserved_any_;
            t_.call(preserved, link, b.next_to, b.end == End::Call ? callee_narrow(b) : narrow_any_out_);
            after_call();
            if (link && (b.next >= 0 ? j_->live[static_cast<std::size_t>(b.next)] : all())[kL + link]) {
                put("{} = 0x{:X}u;", var('r', link), b.next_to);
                c_.l |= bit(link), c_.ld |= bit(link);
            }
            if (const u32 m = charge_after(b.branch.pc)) put("CHARGE({});", m);
            go(b.next, b.next_to, 0);
            break;
        }
        case End::Return: {
            if (cost) put("CHARGE({});", cost);
            const unsigned by = b.branch.rs();
            const bool normal = t_.from[by] == 31;
            if (!normal) put("{{ const u32 t = {};", lo(by));
            else if (by != 31) put("{{ const u32 t = {};", lo(by));
            slot();
            if (normal) {
                Items back = f.exit;
                for (unsigned r : {2u, 3u}) if (back[kL + r]) back.set(kH + r);
                spill(c_, t_, back, false);
                if (by != 31) put("STN(CPU.r[31].w, t); }}");
                else if ((c_.ld >> 31 & 1) && !c_.passed) store_l(31, t_);
                put("return 0;");
            } else {
                spill(c_, t_, all(), true);
                put("return UNWIND(t); }}");
            }
            break;
        }
        case End::JumpPointer: {
            if (cost) put("CHARGE({});", cost);
            put("{{ const u32 t = {};", lo(b.branch.rs()));
            slot();
            spill(c_, t_, all(), true);
            if (!dry_) {
                std::string cases;
                for (std::size_t n = 0; n < f.blocks.size(); ++n)
                    if (f.blocks[n].anyone) {
                        text_ += std::format("    if (t == 0x{:08X}u) {{\n", f.blocks[n].at);
                        fix(Held{}, j_->facts[n], static_cast<int>(n));
                        put("goto {}; }}", label(static_cast<int>(n)));
                    }
            }
            put("return JUMP(t); }}");
            break;
        }
        case End::Table: {
            if (cost) put("CHARGE({});", cost);
            put("{{ const u32 t = {};", lo(b.branch.rs()));
            slot();
            if (!dry_) {
                std::map<u32, std::size_t> first;
                for (std::size_t n = 0; n < b.case_to.size(); ++n) first.emplace(b.case_to[n], n);
                put("switch (jt) {{");
                for (const auto &[to, n] : first) {
                    std::string cases;
                    for (std::size_t k = 0; k < b.case_to.size(); ++k) if (b.case_to[k] == to) cases += std::format("case {}: ", k);
                    put("{}goto C_{:08X}_{};", cases, b.branch.pc, n);
                }
                put("}}");
                const Held here = c_;
                spill(c_, t_, all(), true);
                put("return JUMP(t);");
                for (const auto &[to, n] : first) {
                    text_ += std::format("C_{:08X}_{}:\n", b.branch.pc, n);
                    c_ = here;
                    go(b.cases[n], to, b.branch.pc);
                }
                c_ = here;
                put("}}");
            }
            break;
        }
        case End::Syscall:
            if (cost) put("CHARGE({});", cost);
            spill(c_, t_, end, true);
            put("if (SYSCALL(0x{:08X}u)) return 1;", b.branch.pc);
            leave(b, t_);
            c_ = Held{};
            go(b.next, b.next_to, 0);
            break;
        case End::Stop:
            if (cost) put("CHARGE({});", cost);
            put("return STOP(0x{:08X}u, \"{}\");", b.branch.pc, name(b.branch.op));
            break;
        }
        return c_;
    }
    void after_call() { c_ = Held{}; }

    void find_need() {
        const Function &f = *j_->f;
        const std::size_t n = f.blocks.size();
        j_->need.assign(n, {});
        j_->need_p.assign(n, 0);
        std::vector<Items> gen(n), def(n);
        std::vector<u32> gen_p(n), def_p(n);
        for (std::size_t k = 0; k < n; ++k) {
            const Block &b = f.blocks[k];
            Facts t = j_->facts[k];
            const auto see = [&](const Insn &i) {
                const Fx e = fx(i);
                Items u = e.use;
                if (i.op == Sq || i.op == Qmtc2) u.reset(kL + i.rt());
                else if (is_mmi(i.op)) for (unsigned r = 0; r < 32; ++r) u.reset(kL + r);
                gen[k] |= u & ~def[k];
                switch (i.op) {
                case Lb: case Lbu: case Lh: case Lhu: case Lw: case Lwu: case Ld: case Lq: case Lwc1: case Lqc2: case Sb: case Sh: case Sw: case Sd: case Sq: case Swc1: case Sqc2:
                case Lwl: case Lwr: case Ldl: case Ldr: case Swl: case Swr: case Sdl: case Sdr:
                    if (i.rs() && i.rs() != 29 && !t.constant(i.rs()) && !(def_p[k] >> i.rs() & 1) && !anywhere.count(i.pc)) gen_p[k] |= 1u << i.rs();
                    break;
                default: break;
                }
                def[k] |= e.def;
                for (unsigned r = 1; r < 32; ++r) if (e.def[kL + r] && !(i.op == Addiu && i.rs() == r)) def_p[k] |= 1u << r;
                step(t, i);
            };
            for (const Insn &i : b.code) see(i);
            if (b.end != End::Fall && b.end != End::Syscall && !b.likely_slot) gen[k] |= fx(b.branch).use & ~def[k];
            if (b.has_slot) see(b.slot);
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (std::size_t k = n; k-- > 0;) {
                const Block &b = f.blocks[k];
                Items out;
                u32 out_p = 0;
                const auto from = [&](int s) { if (s >= 0) out |= j_->need[static_cast<std::size_t>(s)], out_p |= j_->need_p[static_cast<std::size_t>(s)]; };
                if (b.end == End::Fall || b.end == End::Branch) from(b.next);
                if (b.end == End::Branch || b.end == End::Jump) from(b.taken);
                for (int s : b.cases) from(s);
                const Items in = gen[k] | (out & ~def[k]);
                const u32 in_p = gen_p[k] | (out_p & ~def_p[k]);
                if (in != j_->need[k] || in_p != j_->need_p[k]) j_->need[k] = in, j_->need_p[k] = in_p, changed = true;
            }
        }
    }
    Held merge(std::size_t k, bool first) const {
        const Block &b = j_->f->blocks[k];
        Held all_of, any_of, r;
        bool some = false, open = false;
        const auto take = [&](const Held &o) {
            if (!some) all_of = any_of = o;
            else {
                all_of.l &= o.l, all_of.q &= o.q, all_of.f &= o.f, all_of.p &= o.p, all_of.m &= o.m;
                any_of.l |= o.l, any_of.f |= o.f, any_of.p |= o.p, any_of.m |= o.m;
                any_of.ld |= o.ld, any_of.qd |= o.qd, any_of.fd |= o.fd, any_of.md |= o.md;
                all_of.passed &= o.passed;
            }
            some = true;
        };
        if (!k) { Held start; start.l = start.ld = bit(31); start.passed = true; take(start); }
        for (int p : b.preds) {
            if (j_->known_out[static_cast<std::size_t>(p)]) take(j_->out[static_cast<std::size_t>(p)]);
            else open = true;
        }
        if (!some && !open) return r;
        const Items &live = j_->live[k], &need = j_->need[k];
        u64 live_l = 0, need_l = 0;
        u32 live_f = 0, need_f = 0, live_m = 0, need_m = 0, live_q = 0;
        for (unsigned x = 1; x < kRegs; ++x) live_l |= static_cast<u64>(live[kL + x]) << x, need_l |= static_cast<u64>(need[kL + x]) << x;
        for (unsigned x = 0; x < 32; ++x) live_f |= static_cast<u32>(live[kF + x]) << x, need_f |= static_cast<u32>(need[kF + x]) << x, live_q |= static_cast<u32>(live[kL + x] || live[kU + x]) << x;
        for (unsigned x = 0; x < 3; ++x) live_m |= static_cast<u32>(live[kAcc + x]) << x, need_m |= static_cast<u32>(need[kAcc + x]) << x;
        live_l |= all_of.l & bit(31);
        need_l &= ~(bit(29));
        const Facts &t = j_->facts[k];
        need_l &= ~static_cast<u64>(t.known);
        if (first && open) any_of.l |= need_l, any_of.f |= need_f, any_of.m |= need_m, any_of.p |= j_->need_p[k];
        r.l = (all_of.l & live_l) | (any_of.l & need_l);
        r.q = all_of.q & live_q & static_cast<u32>(~r.l);
        r.f = (all_of.f & live_f) | (any_of.f & need_f);
        r.m = (all_of.m & live_m) | (any_of.m & need_m);
        r.p = (all_of.p & static_cast<u32>(live_l)) | (any_of.p & j_->need_p[k] & static_cast<u32>(r.l));
        r.ld = any_of.ld & r.l, r.qd = any_of.qd & r.q, r.fd = any_of.fd & r.f, r.md = any_of.md & r.m;
        r.passed = all_of.passed && (r.l >> 31 & 1);
        return r;
    }
    void solve() {
        const std::size_t n = j_->f->blocks.size();
        j_->in.assign(n, {});
        j_->out.assign(n, {});
        j_->known_out.assign(n, false);
        std::vector<std::size_t> order;
        std::vector<char> state(n, 0);
        const auto visit = [&](std::size_t root) {
            std::vector<std::pair<std::size_t, std::size_t>> stack{{root, 0}};
            if (state[root]) return;
            state[root] = 1;
            while (!stack.empty()) {
                auto &[k, next] = stack.back();
                const Block &b = j_->f->blocks[k];
                std::vector<int> to;
                if (b.taken >= 0) to.push_back(b.taken);
                for (int c : b.cases) if (c >= 0) to.push_back(c);
                if (b.next >= 0) to.push_back(b.next);
                if (next < to.size()) {
                    const std::size_t s = static_cast<std::size_t>(to[next++]);
                    if (!state[s]) state[s] = 1, stack.push_back({s, 0});
                } else {
                    order.push_back(k);
                    stack.pop_back();
                }
            }
        };
        for (std::size_t k = n; k-- > 0;) if (k && (j_->f->blocks[k].anyone || j_->f->blocks[k].shared)) visit(k);
        visit(0);
        std::reverse(order.begin(), order.end());
        for (std::size_t k : order) {
            j_->in[k] = merge(k, true);
            j_->out[k] = run(k, j_->in[k], true);
            j_->known_out[k] = true;
        }
        for (int round = 0;; ++round) {
            bool changed = false;
            for (std::size_t k : order) {
                Held now = merge(k, false);
                const Held &was = j_->in[k];
                now.l &= was.l, now.q &= was.q, now.f &= was.f, now.p &= was.p, now.m &= was.m;
                now.ld = (now.ld | was.ld) & now.l, now.qd = (now.qd | was.qd) & now.q, now.fd = (now.fd | was.fd) & now.f, now.md = (now.md | was.md) & now.m;
                now.passed = now.passed && was.passed;
                if (now == was) continue;
                j_->in[k] = now;
                j_->out[k] = run(k, now, true);
                changed = true;
            }
            if (!changed) break;
            if (round > 200) { std::fprintf(stderr, "no end in %08X\n", j_->f->start); std::exit(1); }
        }
    }

    bool unused_ = false;
    unsigned long long runs(const Function &f) const {
        unsigned long long n = 0;
        for (const Block &b : f.blocks)
            if (const auto i = seen.find(b.at); i != seen.end() && !b.likely_slot) n += i->second;
        return n;
    }
    bool often(const Function &f) const { return !seen.empty() && runs(f) >= often_from; }
    std::string write_function(const Function &f) {
        unused_ = !seen.empty() && !runs(f);
        Job job;
        job.f = &f;
        j_ = &job;
        job.facts = facts(f);
        job.live = liveness(f, f.exit);
        find_need();
        solve();
        text_.clear();
        for (std::size_t k = 0; k < f.blocks.size(); ++k) if (!f.blocks[k].dead) run(k, job.in[k], false);
        std::string body = std::move(text_);
        text_.clear();
        dry_ = false;
        std::string head;
        Held start;
        start.l = start.ld = bit(31);
        start.passed = true;
        t_ = Facts::at_start();
        job.variables.insert("r31");
        fix(start, t_, 0);
        head = std::move(text_);
        text_.clear();
        for (std::size_t e = 0; e < f.entries.size(); ++e) {
            for (std::size_t k = 0; k < f.blocks.size(); ++k) {
                if (f.blocks[k].at != f.entries[e] || f.blocks[k].likely_slot) continue;
                text_ += std::format("    case {}u:\n", e);
                fix(Held{}, job.facts[k], static_cast<int>(k));
                put("goto {};", label(static_cast<int>(k)));
                break;
            }
        }
        const std::string resume = std::move(text_);
        text_.clear();
        std::string s = std::format("{}u32 f_{:08X}(u32 e) {{\n", unused_ ? "EE_UNUSED " : often(f) ? "EE_OFTEN " : "", f.start);
        std::string u, fl, p, q;
        for (const std::string &v : job.variables) {
            if (v == "facc") fl += ", facc";
            else if (v == "cc") s += "    bool cc;\n";
            else if (v[0] == 'r' || v[0] == 'h' || v == "sa" || v == "jt") u += ", " + v;
            else if (v[0] == 'f') fl += ", " + v;
            else if (v[0] == 'p') p += ", *" + v;
            else if (v[0] == 'q') q += ", " + v;
        }
        if (!u.empty()) s += "    u32 " + u.substr(2) + ";\n";
        if (!fl.empty()) s += "    F " + fl.substr(2) + ";\n";
        if (!p.empty()) s += "    u8 " + p.substr(2) + ";\n";
        if (!q.empty()) s += "    u8x16 " + q.substr(2) + ";\n";
        if (!f.entries.empty()) s += "    if (e & 1u) [[unlikely]] goto resume;\n";
        if (const auto h = hooks.find(f.start); h != hooks.end()) s += std::format("    if ({}) return 0;\n", h->second);
        for (auto it = within.lower_bound(f.start); it != within.end() && it->first < f.end; ++it) {
            const std::string at = std::format("\nL_{:08X}:", it->first);
            const std::size_t k = body.find(at);
            if (k == std::string::npos) std::fprintf(stderr, "no label at %08X\n", it->first), std::exit(1);
            body.insert(body.find('\n', k + at.size()) + 1, "    " + it->second + "\n");
        }
        s += "    r31 = e;\n" + head + std::format("    goto {};\n", label(0)) + fewer_notes(body);
        if (!f.entries.empty()) s += "resume:\n    switch (e >> 1) {\n" + resume + "    default: return STOP(" + std::format("0x{:08X}u", f.start) + ", \"bad entry\");\n    }\n";
        s += "}\n";
        j_ = nullptr;
        return s;
    }

    static std::string fewer_notes(const std::string &body) {
        struct Line { std::string_view text; int store = 0; long at = 0; int size = 0; std::string_view base; };
        constexpr long kReach = 256;
        std::vector<Line> lines;
        for (std::size_t from = 0; from < body.size();) {
            const std::size_t to = std::min(body.find('\n', from), body.size() - 1) + 1;
            Line l;
            l.text = std::string_view(body).substr(from, to - from);
            from = to;
            static constexpr std::pair<std::string_view, int> kinds[] = {{"8(", 1}, {"16(", 2}, {"32(", 4}, {"64(", 8}, {"Q(", 16}, {"F(", 4}};
            if (l.text.starts_with("    ST"))
                for (const auto &[kind, size] : kinds) {
                    if (!l.text.substr(6).starts_with(kind)) continue;
                    std::string_view p = l.text.substr(6 + kind.size());
                    const bool sum = p.starts_with("(");
                    if (sum) p.remove_prefix(1);
                    const std::size_t end = p.find_first_of(sum ? " " : ",");
                    if (end == p.npos) break;
                    l.base = p.substr(0, end);
                    if (l.base != "RAM" && !(l.base.size() >= 2 && l.base[0] == 'p' && l.base.find_first_not_of("0123456789", 1) == l.base.npos)) break;
                    if (sum) {
                        char *stop = nullptr;
                        l.at = std::strtol(p.data() + end + 3, &stop, 0);
                        if (p[end + 1] == '-') l.at = -l.at;
                        while (*stop == 'u') ++stop;
                        if (*stop != ')') break;
                    } else if (l.base == "RAM") break;
                    l.store = static_cast<int>(6 + kind.size()), l.size = size;
                    break;
                }
            lines.push_back(l);
        }
        const auto ends = [](std::string_view t) {
            return !t.starts_with("    ") || t.find("f_") != t.npos || t.find("CALL(") != t.npos || t.find("JUMP(") != t.npos || t.find("TIMEUP") != t.npos || t.find("BAIL(") != t.npos || t.find("DEV") != t.npos;
        };
        std::string out;
        out.reserve(body.size() + body.size() / 16);
        for (std::size_t k = 0; k < lines.size(); ++k) {
            Line &l = lines[k];
            if (!l.store) { out += l.text; continue; }
            if (l.size > 0) {
                const std::string changes = std::string(l.base) + " = ";
                std::vector<std::pair<long, int>> all;
                for (std::size_t n = k; n < lines.size(); ++n) {
                    Line &m = lines[n];
                    if (m.store && m.base == l.base && m.size > 0) all.emplace_back(m.at, m.size), m.size = -m.size;
                    else if (!m.store && (ends(m.text) || m.text.find(changes) != m.text.npos)) break;
                }
                std::sort(all.begin(), all.end());
                long until = std::numeric_limits<long>::min();
                for (const auto &[at, size] : all) {
                    if (at + size <= until) continue;
                    out += at ? std::format("    NOTE({} {} {});\n", l.base, at < 0 ? '-' : '+', at < 0 ? -at : at) : std::format("    NOTE({});\n", l.base);
                    until = at + kReach;
                }
            }
            out += "    SS";
            out += l.text.substr(6);
        }
        return out;
    }

    void write() {
        namespace fs = std::filesystem;
        fs::create_directories(out);
        constexpr u32 kPart = 14;
        std::map<u32, std::string> parts;
        std::size_t done = 0;
        for (const Function &f : f_) {
            parts[f.start >> kPart] += write_function(f) + "\n";
            if (++done % 2000 == 0) std::printf("%zu functions written\n", done), std::fflush(stdout);
        }
        const auto save = [&](const fs::path &path, const std::string &text) {
            std::ifstream in(path, std::ios::binary);
            if (in && std::string((std::istreambuf_iterator<char>(in)), {}) == text) return;
            std::ofstream(path, std::ios::binary) << text;
        };
        std::set<std::string> kept;
        for (const auto &[n, text] : parts) {
            const std::string file = std::format("part_{:04X}.cpp", n);
            kept.insert(file);
            save(fs::path(out) / file, "#include \"functions.hpp\"\n\nnamespace gen {\n\n" + text + "}\n");
        }
        std::string head = "#pragma once\n#include \"ps2/ee.hpp\"\n\nnamespace gen {\nusing namespace ps2;\nusing namespace ps2::ee;\n", table = "#include \"functions.hpp\"\n\nnamespace gen {\n\n";
        std::string list, entries;
        std::size_t count = 0;
        for (const Function &f : f_) {
            head += std::format("u32 f_{:08X}(u32 e);\n", f.start);
            list += std::format("    {{0x{:08X}u, &f_{:08X}, {}u, {}u}},\n", f.start, f.start, count, f.entries.size());
            for (u32 a : f.entries) entries += std::format("{},{}", (a - f.start) >> 2, ++count % 24 ? " " : "\n    ");
        }
        head += "}\n";
        table += "const u16 kEntries[] = {\n    " + entries + "0};\n\nconst Function kFunctions[] = {\n" + list + "};\n\n}\n\n";
        table += std::format("void register_generated_code() {{ ps2::ee::register_functions(gen::kFunctions, {}u, gen::kEntries); }}\n", f_.size());
        save(fs::path(out) / "functions.hpp", head);
        save(fs::path(out) / "table.cpp", table);
        kept.insert("table.cpp");
        for (const auto &e : fs::directory_iterator(out)) if (e.path().extension() == ".cpp" && !kept.contains(e.path().filename().string())) fs::remove(e.path());
        std::printf("%zu functions with %zu entries in %zu parts\n", f_.size(), count, parts.size());
    }
};

}

int main(int argc, char **argv) {
    if (argc < 3) return std::fprintf(stderr, "eefast core.elf OUTDIR [--hook ADDRESS NAME]... [--keep-all]\n"), 2;
    const Image image = Image::load(argv[1]);
    Program program = analyse(image, {});
    Translator t(image, program);
    t.out = argv[2];
    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--hook" && i + 2 < argc) t.hooks[static_cast<u32>(std::strtoul(argv[i + 1], nullptr, 16))] = argv[i + 2], i += 2;
        else if (a == "--inside" && i + 2 < argc) t.within[static_cast<u32>(std::strtoul(argv[i + 1], nullptr, 16))] = argv[i + 2], i += 2;
        else if (a == "--keep-all") t.keep_all = true;
        else if (a == "--trace") t.trace = true;
        else if (a == "--mark-stale") t.mark_stale = true;
        else if (a == "--anywhere" && i + 1 < argc) {
            std::ifstream in(argv[++i]);
            for (std::string line; std::getline(in, line);) if (const u32 at = static_cast<u32>(std::strtoul(line.c_str(), nullptr, 16))) t.anywhere.insert(at);
        }
        else if (a == "--often" && i + 1 < argc) t.often_from = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--seen" && i + 1 < argc) {
            std::ifstream in(argv[++i]);
            std::string at;
            for (unsigned long long count; in >> at >> count;) t.seen[static_cast<u32>(std::strtoul(at.c_str(), nullptr, 16))] = count;
            if (t.seen.empty()) return std::fprintf(stderr, "nothing in %s\n", argv[i]), 1;
        }
        else if (a == "--never-returns" && i + 1 < argc) t.never_returns.push_back(static_cast<u32>(std::strtoul(argv[++i], nullptr, 16)));
    }
    t.run();
    return 0;
}
