#pragma once
#include <cstdint>

namespace ps2::exact {

struct Pair {
    std::uint32_t sum, carry;
};
constexpr Pair add(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    const std::uint32_t u = a ^ b;
    return {u ^ c, ((u & c) | (a & b)) << 1};
}

struct Row {
    std::uint32_t bits, negative;
};
constexpr Row row(std::uint32_t a, std::uint32_t b, int n) {
    const std::uint32_t digit = (n ? b >> (n * 2 - 1) : b << 1) & 7u, one = 1u << (n * 2);
    if (digit == 0 || digit == 7) return {0, 0};
    std::uint32_t v = a << (n * 2);
    if (digit == 3 || digit == 4) v += v;
    if (digit < 4) return {v, 0};
    return {v ^ (0u - one), one};
}
constexpr std::uint64_t multiply(std::uint32_t a, std::uint32_t b) {
    Row r[8]{};
    for (int n = 0; n < 8; ++n) r[n] = row(a, b, n);
    const Pair t0 = add(r[1].bits, r[2].bits, r[3].bits);
    Pair t1 = add(r[4].bits & ~0x7FFu, r[5].bits & ~0xFFFu, r[6].bits);
    t1.carry |= r[6].negative | (r[5].bits & 0x800u);
    r[7].bits |= (r[5].bits & 0x400u) + r[5].negative;
    const Pair t2 = add(r[0].bits, t0.sum, t0.carry), t3 = add(r[7].bits, t1.sum, t1.carry);
    const Pair t4 = add(t2.carry, t3.sum, t3.carry);
    const Pair t5 = add(t2.sum, t4.sum, t4.carry);
    const std::uint32_t low = (t5.sum & ~0x7FFFu) + ((t5.carry + r[7].negative) & ~0x7FFFu);
    const std::uint64_t all = static_cast<std::uint64_t>(a) * b;
    return all - ((low ^ static_cast<std::uint32_t>(all)) & 0x8000u);
}

constexpr int digit(Pair left) {
    constexpr std::uint32_t kFraction = (1u << 24) - 1;
    const auto v = static_cast<std::int32_t>(((left.sum & ~kFraction) + left.carry) | (left.sum & kFraction));
    return v >= 1 << 23 ? 1 : v < -(1 << 24) ? -1 : 0;
}
constexpr std::uint32_t divide(std::uint32_t a, std::uint32_t b) {
    Pair left{a << 2, 0};
    b <<= 2;
    std::uint32_t quotient = 0;
    int q = 1;
    for (int n = 0; n < 25; ++n) {
        quotient = (quotient << 1) + static_cast<std::uint32_t>(q);
        left.carry += q > 0;
        const Pair next = add(left.sum, left.carry, q > 0 ? ~b : q < 0 ? b : 0u);
        q = digit(q ? next : left);
        left = {next.sum << 1, next.carry << 1};
    }
    return quotient;
}

constexpr std::uint32_t kLargest = 0x7FFFFFFFu;
constexpr std::uint32_t put(std::uint32_t sign, int exponent, std::uint32_t mantissa) {
    if (exponent > 255) return sign | kLargest;
    return exponent <= 0 ? sign : sign | static_cast<std::uint32_t>(exponent) << 23 | (mantissa & 0x7FFFFFu);
}
constexpr int exponent(std::uint32_t x) { return static_cast<int>(x >> 23 & 255u); }
constexpr std::uint32_t mantissa(std::uint32_t x) { return (x & 0x7FFFFFu) | 0x800000u; }

constexpr std::uint32_t mul(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t sign = (a ^ b) & 0x80000000u;
    if (!exponent(a) || !exponent(b)) return sign;
    std::uint64_t m = multiply(mantissa(a), mantissa(b));
    int e = exponent(a) + exponent(b) - 127;
    if (m >> 47) m >>= 1, ++e;
    return put(sign, e, static_cast<std::uint32_t>(m >> 23));
}
constexpr std::uint32_t div(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t sign = (a ^ b) & 0x80000000u;
    if (!exponent(b)) return sign | kLargest;
    if (!exponent(a)) return sign;
    std::uint32_t m = divide(mantissa(a), mantissa(b));
    int e = exponent(a) - exponent(b) + 126;
    if (m >> 24) m >>= 1, ++e;
    return put(sign, e, m);
}
static_assert(mul(0x3E800000u, 0x40490FDBu) == 0x3F490FDAu);

}
