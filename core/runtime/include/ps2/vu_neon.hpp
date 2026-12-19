#pragma once

#include "vu_ops.hpp"

#include <arm_neon.h>

namespace ps2::vun {

using V = float32x4_t;
inline constexpr float kHuge = 3.40282347e+38f;

PS2_HOT V vl(const Reg128 &r) { return (V)r.f4; }
PS2_HOT void vs(Reg128 &r, V v) { r.f4 = (f32x4)v; }
PS2_HOT float *at(std::uint8_t *mem, std::uint32_t index) { return reinterpret_cast<float *>(mem + (index & 1023u) * 16u); }
PS2_HOT float *at0(std::uint8_t *mem, std::uint32_t index) { return reinterpret_cast<float *>(mem + (index & 255u) * 16u); }
PS2_HOT V ld(const float *p) { return vld1q_f32(p); }

template <unsigned D>
PS2_HOT V sel(V now, V old) {
    constexpr uint32x4_t mask = {(D & 8u) ? ~0u : 0u, (D & 4u) ? ~0u : 0u, (D & 2u) ? ~0u : 0u, (D & 1u) ? ~0u : 0u};
    return vbslq_f32(mask, now, old);
}
template <unsigned D>
PS2_HOT void st(float *p, V v) {
    if constexpr (D == 15u) vst1q_f32(p, v);
    else {
        if constexpr ((D & 12u) == 12u) vst1_f32(p, vget_low_f32(v));
        else {
            if constexpr (D & 8u) vst1q_lane_f32(p, v, 0);
            if constexpr (D & 4u) vst1q_lane_f32(p + 1, v, 1);
        }
        if constexpr ((D & 3u) == 3u) vst1_f32(p + 2, vget_high_f32(v));
        else {
            if constexpr (D & 2u) vst1q_lane_f32(p + 2, v, 2);
            if constexpr (D & 1u) vst1q_lane_f32(p + 3, v, 3);
        }
    }
}

template <int N> PS2_HOT float32x2_t half(V v) { if constexpr (N < 2) return vget_low_f32(v); else return vget_high_f32(v); }
template <int N> PS2_HOT V dup(V v) { return vdupq_lane_f32(half<N>(v), N & 1); }
template <int N> PS2_HOT V mul(V a, V b) { return vmulq_lane_f32(a, half<N>(b), N & 1); }
template <int N> PS2_HOT V mla(V c, V a, V b) { return vmlaq_lane_f32(c, a, half<N>(b), N & 1); }
template <int N> PS2_HOT V mls(V c, V a, V b) { return vmlsq_lane_f32(c, a, half<N>(b), N & 1); }
PS2_HOT V yzx(V a) { return (V)__builtin_shufflevector((u32x4)a, (u32x4)a, 1, 2, 0, 3); }
PS2_HOT V zxy(V a) { return (V)__builtin_shufflevector((u32x4)a, (u32x4)a, 2, 0, 1, 3); }
PS2_HOT V next(V a) { return vextq_f32(a, a, 1); }
PS2_HOT V real(V v) {
    const int32x4_t s = vminq_s32(vreinterpretq_s32_f32(v), vdupq_n_s32(0x7F7FFFFF));
    return vreinterpretq_f32_u32(vminq_u32(vreinterpretq_u32_s32(s), vdupq_n_u32(0xFF7FFFFFu)));
}
PS2_HOT V larger(V a, V b) { return vmaxq_f32(real(a), real(b)); }
PS2_HOT V smaller(V a, V b) { return vminq_f32(real(a), real(b)); }
template <int F> PS2_HOT V ftoi(V a) { if constexpr (F == 0) return vreinterpretq_f32_s32(vcvtq_s32_f32(a)); else return vreinterpretq_f32_s32(vcvtq_n_s32_f32(a, F)); }
template <int F> PS2_HOT V itof(V a) { if constexpr (F == 0) return vcvtq_f32_s32(vreinterpretq_s32_f32(a)); else return vcvtq_n_f32_s32(vreinterpretq_s32_f32(a), F); }
PS2_HOT float fl_(std::uint32_t v) { return std::bit_cast<float>(v); }
PS2_HOT std::uint32_t bits(float v) { return std::bit_cast<std::uint32_t>(v); }
template <int N> PS2_HOT float lane(V v) { return vgetq_lane_f32(v, N); }
PS2_HOT V word(std::uint32_t v) { return vreinterpretq_f32_u32(vdupq_n_u32(v)); }

PS2_HOT V limited(float v) {
    const float32x2_t x = vmin_f32(vmax_f32(vdup_n_f32(v), vdup_n_f32(-kHuge)), vdup_n_f32(kHuge));
    return vcombine_f32(x, x);
}
PS2_HOT V quot(float a, float b) { return limited(a / b); }
PS2_HOT V root(float a) { return vdupq_n_f32(__builtin_sqrtf(__builtin_fabsf(a))); }
PS2_HOT V rroot(float a, float b) { return limited(a / __builtin_sqrtf(__builtin_fabsf(b))); }

PS2_HOT std::uint32_t clip(std::uint32_t old, V s, V t) {
    const V w = vabsq_f32(dup<3>(t));
    const uint32x4_t over = vandq_u32(vcgtq_f32(s, w), uint32x4_t{1u, 4u, 16u, 0u}), under = vandq_u32(vcltq_f32(s, vnegq_f32(w)), uint32x4_t{2u, 8u, 32u, 0u});
    const uint32x4_t both = vorrq_u32(over, under);
    const uint32x2_t pair = vorr_u32(vget_low_u32(both), vget_high_u32(both));
    return ((old << 6) | vget_lane_u32(vpadd_u32(pair, pair), 0)) & 0xFFFFFFu;
}

}
