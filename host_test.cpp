#include "ps2/fast_float.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2test/ps2test_host.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
void register_generated_code();
void register_generated_vu();
int main(int argc, char **argv) {
    const unsigned mode = argc > 2 ? std::atoi(argv[2]) : 0, cars = argc > 3 ? std::atoi(argv[3]) : 6, frames = argc > 4 ? std::atoi(argv[4]) : 60, view = argc > 5 ? std::atoi(argv[5]) : 0;
    if (!std::getenv("NEAREST")) ps2::fast_float_mode();
    register_generated_code();
    register_generated_vu();
    ps2::g_options.pal = false;
    if (argc > 6) { ps2::g_options.frames_dir = argv[6]; ps2::g_options.frame_every = std::getenv("EVERY") ? std::atoi(std::getenv("EVERY")) : frames / 3 ? frames / 3 : 1; }
    if (const char *d = std::getenv("VU_REC")) ps2::g_options.vu_record_dir = d;
    std::uint32_t entry = 0;
    if (!ps2::load_elf(argv[1], entry)) return 1;
    ps2::boot(entry, {"ps2test.elf"});
    volatile Mailbox &mb = mailbox();
    mb.mode = 0; mb.cars = cars; mb.view = view; mb.freeze = 0;
    mb.wide = std::getenv("WIDE") ? 1 : 0;
    mb.limit = std::getenv("LIMIT") ? std::strtoul(std::getenv("LIMIT"), nullptr, 10) : 0;
    std::uint64_t start_frame = 0, cycles = 0; std::uint32_t it0 = 0;
    std::chrono::steady_clock::time_point t0;
    ps2::g_options.on_vblank = [&] {
        const std::uint64_t f = ps2::frame_count();
        if (!mb.ready) return;
        if (!start_frame) { start_frame = f + 2; mb.mode = mode; return; }
        if (f == start_frame) { t0 = std::chrono::steady_clock::now(); cycles = ps2::now(); it0 = mb.iterations; }
        if (f == start_frame + frames) {
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::printf("mode %u: %u frames, %.3f ms per PS2 frame, %.1f%% of PS2 speed, iterations %u\n", mode, frames, ms / frames, 100.0 * (1000.0 / 60.0) * frames / ms, mb.iterations - it0);
            std::printf("checksums %08X %08X %08X %08X %08X vertices %u strips %u frame %u\n", mb.checksum[0], mb.checksum[1], mb.checksum[2], mb.checksum[3], mb.checksum[4], mb.vertices, mb.strips, mb.frame);
            if (const char *at = std::getenv("CARS_AT"))
                for (std::uint32_t i = 0, a = std::strtoul(at, nullptr, 16); i < cars; ++i) {
                    float v[4];
                    std::memcpy(v, ps2::g_ram + a + i * 176u, 16);
                    std::printf("car %u at %.4f %.4f %.4f\n", i, v[0], v[1], v[2]);
                }
            ps2::halt("done");
        }
    };
    return ps2::run();
}
