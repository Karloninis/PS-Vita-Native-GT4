#include <arm_neon.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#ifdef __vita__
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#define OUT sceClibPrintf
#else
#define OUT printf
#endif
static std::uint32_t rng = 12345;
static std::uint32_t next() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static std::uint32_t value(int kind) {
    const std::uint32_t r = next();
    const std::uint32_t e = kind == 0 ? 120 + r % 14 : kind == 1 ? 60 + (r >> 8) % 130 : (r >> 8) % 254;
    return (r & 0x80000000u) | e << 23 | (next() & 0x7FFFFFu);
}
static std::uint32_t h, n_diff;
static void mix(std::uint32_t v) { h = (h ^ v) * 16777619u; }
static std::uint32_t bits(float f) { std::uint32_t v; __asm__("vmov %0, %1" : "=r"(v) : "t"(f)); return v; }
static float flt(std::uint32_t v) { float f; __asm__("vmov %0, %1" : "=t"(f) : "r"(v)); return f; }
template <class F> static void vfp(const char *name, F f, int kind) {
    h = 2166136261u; rng = 12345;
    for (int i = 0; i < 4000; ++i) { const float a = flt(value(kind)), b = flt(value(kind)), c = flt(value(kind)); mix(f(a, b, c)); }
    OUT("op %s.%d %08X\n", name, kind, (unsigned)h);
}
template <class F> static void neon(const char *name, F f, int kind) {
    h = 2166136261u; rng = 12345;
    for (int i = 0; i < 4000; ++i) {
        std::uint32_t v[12]; for (auto &x : v) x = value(kind);
        uint32x4_t r = f(vreinterpretq_f32_u32(vld1q_u32(v)), vreinterpretq_f32_u32(vld1q_u32(v + 4)), vreinterpretq_f32_u32(vld1q_u32(v + 8)));
        std::uint32_t o[4]; vst1q_u32(o, r); for (auto x : o) mix(x);
    }
    OUT("op %s.%d %08X\n", name, kind, (unsigned)h);
}
#define V2(op) [](float a, float b, float) { float r; __asm__ volatile(op " %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return bits(r); }
#define V1(op) [](float a, float, float) { float r; __asm__ volatile(op " %0, %1" : "=t"(r) : "t"(a)); return bits(r); }
#define VA(op) [](float a, float b, float c) { __asm__ volatile(op " %0, %1, %2" : "+t"(c) : "t"(a), "t"(b)); return bits(c); }
#define N2(op) [](float32x4_t a, float32x4_t b, float32x4_t) { uint32x4_t r; __asm__ volatile(op " %q0, %q1, %q2" : "=w"(r) : "w"(a), "w"(b)); return r; }
#define NA(op) [](float32x4_t a, float32x4_t b, float32x4_t c) { __asm__ volatile(op " %q0, %q1, %q2" : "+w"(c) : "w"(a), "w"(b)); return vreinterpretq_u32_f32(c); }
#define NL(op) [](float32x4_t a, float32x4_t b, float32x4_t c) { register float32x4_t bb __asm__("q1") = b; __asm__ volatile(op " %q0, %q1, d2[1]" : "+w"(c) : "w"(a), "w"(bb)); return vreinterpretq_u32_f32(c); }
#define N1(op) [](float32x4_t a, float32x4_t, float32x4_t) { uint32x4_t r; __asm__ volatile(op " %q0, %q1" : "=w"(r) : "w"(a)); return r; }
int main() {
    for (int mode = 0; mode < 2; ++mode) {
        std::uint32_t s; __asm__ volatile("vmrs %0, fpscr" : "=r"(s));
        s = (s & ~0x03C00000u) | (mode ? 3u << 22 | 1u << 24 : 0u);
        __asm__ volatile("vmsr fpscr, %0" : : "r"(s));
        OUT("op mode %d\n", mode);
        for (int k = 0; k < 3; ++k) {
            vfp("vadd", V2("vadd.f32"), k); vfp("vsub", V2("vsub.f32"), k); vfp("vmul", V2("vmul.f32"), k); vfp("vnmul", V2("vnmul.f32"), k); vfp("vdiv", V2("vdiv.f32"), k);
            vfp("vsqrt", [](float a, float, float) { float r; __asm__ volatile("vabs.f32 %0, %1\n\tvsqrt.f32 %0, %0" : "=&t"(r) : "t"(a)); return bits(r); }, k);
            vfp("vmla", VA("vmla.f32"), k); vfp("vmls", VA("vmls.f32"), k); vfp("vnmla", VA("vnmla.f32"), k); vfp("vnmls", VA("vnmls.f32"), k);
            vfp("cvt_si", V1("vcvt.s32.f32"), k); vfp("cvt_fi", V1("vcvt.f32.s32"), k); vfp("cvt_fu", V1("vcvt.f32.u32"), k); vfp("cvtr", V1("vcvtr.s32.f32"), k);
            neon("nadd", N2("vadd.f32"), k); neon("nsub", N2("vsub.f32"), k); neon("nmul", N2("vmul.f32"), k); neon("nmla", NA("vmla.f32"), k); neon("nmls", NA("vmls.f32"), k);
            neon("nmlal", NL("vmla.f32"), k); neon("nmax", N2("vmax.f32"), k); neon("nmin", N2("vmin.f32"), k); neon("ncgt", N2("vcgt.f32"), k); neon("ncge", N2("vcge.f32"), k); neon("nceq", N2("vceq.f32"), k);
            neon("ncvt_si", N1("vcvt.s32.f32"), k); neon("ncvt_fi", N1("vcvt.f32.s32"), k); neon("ncvt_fu", N1("vcvt.f32.u32"), k); neon("nrecpe", N1("vrecpe.f32"), k); neon("nrsqrte", N1("vrsqrte.f32"), k);
        }
    }
    OUT("op done\n");
#ifdef __vita__
    sceKernelExitProcess(0);
#endif
}
