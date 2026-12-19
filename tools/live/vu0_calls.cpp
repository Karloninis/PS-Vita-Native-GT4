#include VU0
#include "ps2/fast_float.hpp"
#include <cstdio>
#include <cstring>
#include <map>
namespace ps2::vu {
const Unit0Program *g_programs; unsigned g_count;
void register_unit0(const Unit0Program *p, std::uint32_t n, std::uint64_t) { g_programs = p, g_count = n; }
void interpret(int, std::uint32_t) {}
}
int main(int argc, char **argv) {
    register_generated_vu0();
    ps2::fast_float_mode();
    constexpr std::size_t kRegs = 596, kStored = 608;
    struct Sum { unsigned calls = 0, off = 0, lanes = 0, odd = 0; };
    std::map<unsigned, Sum> sums;
    for (int a = 1; a < argc; ++a) {
        std::FILE *const f = std::fopen(argv[a], "rb");
        if (!f) return 1;
        static std::uint8_t in[kStored], out[kStored];
        alignas(16) static std::uint8_t mem[4096], after[4096];
        std::uint32_t at;
        while (std::fread(&at, 4, 1, f) == 1 && std::fread(in, kStored, 1, f) == 1 && std::fread(mem, 4096, 1, f) == 1 && std::fread(out, kStored, 1, f) == 1 && std::fread(after, 4096, 1, f) == 1) {
            static ps2::Vu0Regs r;
            std::memcpy(static_cast<void *>(&r), in, kRegs);
            Sum &s = sums[at];
            bool ran = false, off = false, odd = false;
            for (unsigned k = 0; k < ps2::vu::g_count; ++k)
                if (ps2::vu::g_programs[k].entry == at) ps2::vu::g_programs[k].function(r, mem), ran = true;
            if (!ran) continue;
            ++s.calls;
            const auto look = [&](const char *what, unsigned n, const std::uint8_t *is, const std::uint8_t *should, const std::uint8_t *was) {
                std::uint32_t x, y, w;
                std::memcpy(&x, is, 4), std::memcpy(&y, should, 4), std::memcpy(&w, was, 4);
                if (x == y) return;
                const auto real = [](std::uint32_t v) { return (v >> 23 & 255u) && (v >> 23 & 255u) != 255u; };
                float p, q;
                std::memcpy(&p, &x, 4), std::memcpy(&q, &y, 4);
                const int i = static_cast<int>(x), j = static_cast<int>(y);
                if (std::abs(static_cast<long long>(i) - j) <= 2) return;
                if (real(x) && real(y) && std::abs(p - q) <= 2e-4f * std::max(std::abs(p), std::abs(q))) return;
                if ((real(x) || !(x << 1)) && (real(y) || !(y << 1)) && std::abs(p - q) < 1e-4f) return;
                const bool mad = (x >> 23 & 255u) == 255u && (y >> 23 & 255u) != 255u;
                ++s.lanes, off = true, odd |= mad;
                static std::map<unsigned, unsigned> said;
                if (said[at]++ < 3) std::printf("  %03X call %u, %s %u lane %u: %08X (%g), should be %08X (%g), was %08X\n", at, s.calls, what, n / 4, n % 4, x, static_cast<double>(p), y, static_cast<double>(q), w);
            };
            for (unsigned k = 0; k < 33 * 4; ++k) look("register", k, reinterpret_cast<std::uint8_t *>(&r) + k * 4, out + k * 4, in + k * 4);
            for (unsigned k = 0; k < 1024; ++k) look("memory", k, mem + k * 4, after + k * 4, mem + k * 4);
            s.off += off, s.odd += odd;
        }
        std::fclose(f);
    }
    for (const auto &[at, s] : sums) std::printf("program %03X: %u calls, %u with something else (%u lanes), %u with no number where there should be one\n", at, s.calls, s.off, s.lanes, s.odd);
}
