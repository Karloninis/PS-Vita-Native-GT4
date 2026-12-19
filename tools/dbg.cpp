#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2test/ps2test_host.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
void register_generated_code();
void register_generated_vu();
static float f(std::uint32_t a) { float v; std::memcpy(&v, ps2::g_ram + a, 4); return v; }
int main(int argc, char **argv) {
    register_generated_code(); register_generated_vu();
    ps2::g_options.pal = false;
    std::uint32_t entry = 0;
    ps2::load_elf(argv[1], entry);
    ps2::boot(entry, {"x"});
    mailbox().cars = 1;
    ps2::g_options.on_vblank = [&] {
        if (ps2::frame_count() != 12) return;
        for (int m = 2; m < argc; ++m) {
            const std::uint32_t a = std::strtoul(argv[m], nullptr, 16);
            for (int i = 0; i < 8; ++i) std::printf("%12.4f %12.4f %12.4f %12.4f\n", f(a + i * 16), f(a + i * 16 + 4), f(a + i * 16 + 8), f(a + i * 16 + 12));
            std::puts("");
        }
        ps2::halt("done");
    };
    ps2::run();
}
