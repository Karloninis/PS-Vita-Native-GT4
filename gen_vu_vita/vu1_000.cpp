#include "ps2/vu_neon.hpp"

namespace gen {

using namespace ps2;
using namespace ps2::vuops;
using namespace ps2::vun;

void vu1_4E646203BAA7FAE2(Vu0Regs &r, std::uint8_t *mem) {
    [[maybe_unused]] const V kZeroOne = {0.0f, 0.0f, 0.0f, 1.0f};
    bool pend = false, pendj = false, ending = false;
    std::uint32_t jpc = 0, exit_pc = 0, cf = r.clip;
    (void)pend; (void)pendj; (void)ending; (void)jpc;
    V q = word(r.q), qn = q, iv = word(r.i);
    bool qp = false;
    (void)qn; (void)qp; (void)iv;
    V f1 = kZeroOne;
    V f2 = kZeroOne;
    V f3 = kZeroOne;
    V f4 = kZeroOne;
    V f5 = kZeroOne;
    V f6 = kZeroOne;
    V f7 = kZeroOne;
    V f8 = kZeroOne;
    V f9 = kZeroOne;
    V f10 = kZeroOne;
    V f11 = kZeroOne;
    V f14 = kZeroOne;
    V f15 = kZeroOne;
    V f16 = kZeroOne;
    V f17 = kZeroOne;
    V f18 = kZeroOne;
    V f19 = kZeroOne;
    V f20 = kZeroOne;
    V f21 = kZeroOne;
    V f22 = kZeroOne;
    V f23 = kZeroOne;
    V f24 = kZeroOne;
    V f25 = kZeroOne;
    V f26 = kZeroOne;
    V f27 = kZeroOne;
    V f28 = kZeroOne;
    V f29 = kZeroOne;
    V f30 = kZeroOne;
    V f31 = kZeroOne;
    V acc = kZeroOne;
    std::uint16_t i1 = r.vi[1];
    std::uint16_t i2 = r.vi[2];
    std::uint16_t i3 = r.vi[3];
    std::uint16_t i4 = r.vi[4];
    std::uint16_t i5 = r.vi[5];
    std::uint16_t i6 = r.vi[6];
    std::uint16_t i7 = r.vi[7];
    std::uint16_t i14 = r.vi[14];
    goto L_0000;
L_0000: { set_vi(i14, vu::top(1)); }
L_0008: { f20 = ld(at(mem, 0u)); }
L_0010: { f21 = ld(at(mem, 0u + 1u)); }
L_0018: { f22 = ld(at(mem, 0u + 2u)); }
L_0020: { f23 = ld(at(mem, 0u + 3u)); }
L_0028: { f24 = ld(at(mem, 0u + 4u)); }
L_0030: { f25 = ld(at(mem, 0u + 5u)); }
L_0038: { f26 = ld(at(mem, 0u + 6u)); }
L_0040: { f27 = ld(at(mem, 0u + 7u)); }
L_0048: { f28 = ld(at(mem, 0u + 8u)); }
L_0050: { f29 = ld(at(mem, 0u + 9u)); }
L_0058: { f30 = ld(at(mem, 0u + 10u)); }
L_0060: { f31 = ld(at(mem, 0u + 11u)); }
L_0068: { f19 = ld(at(mem, 0u + 12u)); }
L_0070: { f18 = ld(at(mem, 0u + 13u)); }
L_0078: { f17 = ld(at(mem, 0u + 14u)); }
L_0080: { f15 = ld(at(mem, 0u + 15u)); }
L_0088: { f14 = ld(at(mem, 0u + 16u)); }
L_0090: { f16 = ld(at(mem, 0u + 17u)); }
L_0098: { const V uv = ftoi<0>(f17); { std::uint16_t v; std::memcpy(&v, at(mem, i14) + 0, 2); set_vi(i5, v); } f9 = uv; }
L_00A0: { set_vi(i2, i14 + 1u); }
L_00A8: { set_vi(i6, i5 + i5); }
L_00B0: { set_vi(i6, i6 + i5); }
L_00B8: { set_vi(i3, i2 + i6); }
L_00C0: { set_vi(i4, i3 + 0u); }
L_00C8: { set_vi(i7, i5 + 32767u); }
L_00D0: { set_vi(i7, i7 + 1u); }
L_00D8: { st<15>(at(mem, i3), f18); }
L_00E0: { { float *p = at(mem, i3); const std::uint32_t v = i7; std::memcpy(p + 0, &v, 4); } }
L_00E8: { set_vi(i3, i3 + 1u); }
L_00F0: { f1 = ld(at(mem, i2)); set_vi(i2, i2 + 1u); }
L_00F8: { f2 = ld(at(mem, i2)); set_vi(i2, i2 + 1u); }
L_0100: { f3 = ld(at(mem, i2)); set_vi(i2, i2 + 1u); }
L_0108: { const V uv = mul<0>(f20, f1); set_vi(i5, i5 - 1u); acc = uv; }
L_0110: { const V uv = mla<1>(acc, f21, f1); set_vi(i3, i3 + 3u); acc = uv; }
L_0118: { const V uv = mla<2>(acc, f22, f1); acc = uv; }
L_0120: { const V uv = vaddq_f32(acc, f23); f4 = uv; }
L_0128: { const V uv = itof<0>(f2); f2 = uv; }
L_0130: { const V uv = itof<0>(f3); f3 = uv; }
L_0138: { }
L_0140: { const V uv = vmulq_f32(f4, f16); if (qp) q = qn; qn = quot(1.0f, lane<3>(f4)); qp = true; f10 = uv; }
L_0148: { const V uv = mul<0>(f26, f2); acc = uv; }
L_0150: { const V uv = mla<1>(acc, f27, f2); acc = uv; }
L_0158: { const V uv = mla<2>(acc, f28, f2); f5 = uv; }
L_0160: { const std::uint32_t uclip = clip(cf, f10, f4); cf = uclip; }
L_0168: { const V uv = vmulq_f32(f2, f15); acc = uv; }
L_0170: { const V uv = vaddq_f32(acc, f14); f11 = uv; }
L_0178: { const V uv = vmaxq_f32(f5, vdupq_n_f32(0.0f)); f5 = uv; }
L_0180: { if (qp) { q = qn; qp = false; } const V uv = vmulq_f32(f4, q); if (qp) { q = qn; qp = false; } f7 = uv; }
L_0188: { if (qp) { q = qn; qp = false; } const V uv = vmulq_f32(f11, q); set_vi(i1, (cf & 262143u) ? 1u : 0u); f11 = uv; }
L_0190: { set_vi(i1, i1 + 32767u); }
L_0198: { const V uv = mul<0>(f29, f5); acc = uv; }
L_01A0: { const V uv = mla<1>(acc, f30, f5); acc = uv; }
L_01A8: { const V uv = mla<2>(acc, f31, f5); acc = uv; }
L_01B0: { const V uv = vaddq_f32(acc, f19); st<14>(at(mem, i3 + 4294967293u), f11); f6 = uv; }
L_01B8: { const V uv = vmulq_f32(f7, f24); acc = uv; }
L_01C0: { const V uv = vaddq_f32(acc, f25); f7 = uv; }
L_01C8: { }
L_01D0: { const V uv = vmulq_f32(f6, f3); f6 = uv; }
L_01D8: { }
L_01E0: { const V uv = ftoi<4>(f7); f8 = uv; }
L_01E8: { }
L_01F0: { const V uv = vminq_f32(f6, dup<0>(f17)); f6 = uv; }
L_01F8: { }
L_0200: { st<14>(at(mem, i3 + 4294967295u), f8); }
L_0208: { { float *p = at(mem, i3 + 4294967295u); const std::uint32_t v = i1; std::memcpy(p + 3, &v, 4); } }
L_0210: { const V uv = ftoi<0>(f6); f9 = sel<14>(uv, f9); }
L_0218: { pend = i5 != 0u; }
L_0220: { st<15>(at(mem, i3 + 4294967294u), f9); }
    if (pend) { pend = false; goto L_00F0; }
L_0228: { vu::kick(1, i4); }
L_0230: { ending = true; }
L_0238: { }
    if (ending) { exit_pc = 576u; goto finished; }
    exit_pc = 576u; goto interpret_rest;
finished:
    r.clip = cf; r.q = bits(lane<0>(qp ? qn : q)); r.i = bits(lane<0>(iv));
    r.vi[1] = i1; r.vi[2] = i2; r.vi[3] = i3; r.vi[4] = i4; r.vi[5] = i5; r.vi[6] = i6; r.vi[7] = i7; r.vi[14] = i14; r.tpc = exit_pc;
    return;
interpret_rest:
    vs(r.vf[1], f1);
    vs(r.vf[2], f2);
    vs(r.vf[3], f3);
    vs(r.vf[4], f4);
    vs(r.vf[5], f5);
    vs(r.vf[6], f6);
    vs(r.vf[7], f7);
    vs(r.vf[8], f8);
    vs(r.vf[9], f9);
    vs(r.vf[10], f10);
    vs(r.vf[11], f11);
    vs(r.vf[14], f14);
    vs(r.vf[15], f15);
    vs(r.vf[16], f16);
    vs(r.vf[17], f17);
    vs(r.vf[18], f18);
    vs(r.vf[19], f19);
    vs(r.vf[20], f20);
    vs(r.vf[21], f21);
    vs(r.vf[22], f22);
    vs(r.vf[23], f23);
    vs(r.vf[24], f24);
    vs(r.vf[25], f25);
    vs(r.vf[26], f26);
    vs(r.vf[27], f27);
    vs(r.vf[28], f28);
    vs(r.vf[29], f29);
    vs(r.vf[30], f30);
    vs(r.vf[31], f31);
    vs(r.acc, acc);
    r.clip = cf; r.q = bits(lane<0>(qp ? qn : q)); r.i = bits(lane<0>(iv));
    r.vi[1] = i1; r.vi[2] = i2; r.vi[3] = i3; r.vi[4] = i4; r.vi[5] = i5; r.vi[6] = i6; r.vi[7] = i7; r.vi[14] = i14; vu::interpret(1, exit_pc);
}

}
