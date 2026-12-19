#include "../vita/stretch.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char **argv) {
    if (argc < 4) return 1;
    std::FILE *f = std::fopen(argv[1], "rb");
    if (!f) return 1;
    std::vector<std::int16_t> in;
    std::int16_t block[4096];
    for (std::size_t n; (n = std::fread(block, 2, 4096, f)) > 0;) in.insert(in.end(), block, block + n);
    std::fclose(f);
    const double speed = std::atof(argv[3]), hitch = argc > 5 ? std::atof(argv[4]) : 0, every = argc > 5 ? std::atof(argv[5]) : 1e9;
    constexpr std::uint32_t kRing = 16384, kGrain = 512;
    static std::int16_t ring[kRing * 2];
    std::uint32_t written = 0, at = 0;
    stretch::Player player;
    std::vector<std::int16_t> out;
    const double frame = 1000.0 / 59.94;
    double now = 0, next = 0, stop = every;
    double late = 0;
    const std::uint32_t all = static_cast<std::uint32_t>(in.size() / 2);
    double left = 0;
    while (written + 900 < all) {
        while (next <= now) {
            const double samples = 48000.0 / 59.94 + left;
            const auto n = static_cast<std::uint32_t>(samples);
            left = samples - n;
            if (written + n - at > kRing - stretch::Player::kKept) std::printf("dropped at %.0f ms\n", now);
            else for (std::uint32_t i = 0; i < n; ++i, ++written) {
                ring[(written % kRing) * 2] = in[written * 2];
                ring[(written % kRing) * 2 + 1] = in[written * 2 + 1];
            }
            double took = frame / speed;
            if (next >= stop) stop += every, took += hitch, late += hitch;
            if (late > 0 && took < frame * 1.01) {
                const double faster = std::min(late, frame * 0.25);
                took -= faster, late -= faster;
            }
            next += took;
        }
        std::int16_t grain[kGrain * 2];
        player.play(ring, kRing, at, written, grain, kGrain);
        out.insert(out.end(), grain, grain + kGrain * 2);
        now += kGrain / 48.0;
    }
    f = std::fopen(argv[2], "wb");
    std::fwrite(out.data(), 2, out.size(), f);
    std::fclose(f);
    std::printf("%.1f s of sound in %.1f s; repeated %.0f ms, left out %.0f ms, silent %.0f ms\n", written / 48000.0, out.size() / 96000.0, player.counts.repeated / 48.0, player.counts.left_out / 48.0, player.counts.silent / 48.0);
}
