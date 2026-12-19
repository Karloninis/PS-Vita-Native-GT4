#include "gl_backend.hpp"
#include "gs/gif.hpp"
#include "gs/gs.hpp"
#include "gs/fast.hpp"
#include "ps2/system.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::uint64_t g_frame;
namespace ps2 {
std::uint64_t frame_count() { return g_frame; }
Options g_options;
alignas(4096) std::uint8_t g_ram[1];
namespace hw { void intc_raise(std::uint32_t) {} }
}

static void save(const std::string &path, const std::vector<std::uint32_t> &rgba, std::uint32_t w, std::uint32_t h, bool twice) {
    std::FILE *f = std::fopen(path.c_str(), "wb");
    std::fprintf(f, "P6\n%u %u\n255\n", w, twice ? h * 2 : h);
    for (std::uint32_t y = 0; y < (twice ? h * 2 : h); ++y)
        for (std::uint32_t x = 0; x < w; ++x) std::fwrite(&rgba[static_cast<std::size_t>(twice ? y / 2 : y) * w + x], 1, 3, f);
    std::fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const bool hw = !std::strcmp(argv[2], "hw");
    const int repeat = argc > 4 ? std::atoi(argv[4]) : 1;
    std::vector<std::uint8_t> file;
    {
        std::FILE *f = std::fopen(argv[1], "rb");
        std::fseek(f, 0, SEEK_END);
        file.resize(static_cast<std::size_t>(std::ftell(f)));
        std::rewind(f);
        if (std::fread(file.data(), 1, file.size(), f) != file.size()) return 1;
        std::fclose(f);
    }
    ps2::g_options.pal = false;
    ps2::gs::init();
    Shown shown;
    std::unique_ptr<ps2::gs::fast::Backend> backend;
    int bad_reads = 0, shot = 0;
    for (int turn = 0; turn < repeat; ++turn) {
        ps2::gs::DisplayRegs regs{};
        std::size_t at = 4;
        auto from = std::chrono::steady_clock::now();
        while (at + 12 <= file.size()) {
            std::uint32_t head[3];
            std::memcpy(head, &file[at], 12);
            at += 12;
            const std::uint8_t *data = file.data() + at;
            at += head[2];
            switch (static_cast<char>(head[0])) {
            case 'S': if (!turn) std::memcpy(&ps2::gs::g_state, data, sizeof ps2::gs::g_state); g_frame = head[1]; break;
            case 'P': {
                std::uint64_t r[16];
                std::memcpy(r, data, sizeof r);
                regs = {r[0], r[2], {r[7], r[8]}, {r[9], r[10]}};
                break;
            }
            case 'M':
                if (turn) break;
                std::memcpy(ps2::gs::memory(), data, 4u << 20);
                if (hw) {
                    backend = make_gl_backend(&shown);
                    ps2::gs::fast::start(backend.get());
                }
                break;
            case 'G': ps2::gif::render(static_cast<int>(head[1]), data, head[2] / 16); break;
            case 'W': {
                std::uint64_t v;
                std::memcpy(&v, data, 8);
                switch (head[1] & 0x1FF0u) {
                case 0x00: regs.pmode = v; break;
                case 0x20: regs.smode2 = v; break;
                case 0x70: regs.dispfb[0] = v; break;
                case 0x80: regs.display[0] = v; break;
                case 0x90: regs.dispfb[1] = v; break;
                case 0xA0: regs.display[1] = v; break;
                default: break;
                }
                break;
            }
            case 'R': {
                std::vector<std::uint8_t> got(head[2]);
                ps2::gs::render_read_image(got.data(), head[1]);
                std::size_t wrong = 0;
                for (std::size_t i = 0; i < got.size(); ++i) wrong += std::abs(got[i] - data[i]) > 8;
                if (wrong) ++bad_reads, std::printf("read back: %zu of %zu bytes differ\n", wrong, got.size());
                break;
            }
            case 'V': {
                ps2::gs::DisplayRegs r;
                std::memcpy(&r, data, sizeof r);
                char name[64];
                std::snprintf(name, sizeof name, "%s_%03d.ppm", argv[3], shot++);
                const auto now = std::chrono::steady_clock::now();
                if (hw) {
                    ps2::gs::fast::present(r);
                    const auto s = ps2::gs::fast::take_stats();
                    std::printf("%s: %.1f ms, prims %u batches %u vertices %u binds %u textures made %u palettes %u uploads %u (%u done) tone %u skipped %u\n", name, std::chrono::duration<double, std::milli>(now - from).count(), s.draws, s.batches, s.vertices, s.binds, s.textures_made, s.palettes_made, s.uploads, s.uploads_done, s.tone_passes, s.skipped);
                    save(name, shown.rgba, shown.width, shown.height, shown.height <= 288);
                } else {
                    std::vector<std::uint32_t> rgba;
                    std::uint32_t w = 0, h = 0;
                    if (ps2::gs::display(r, rgba, w, h)) save(name, rgba, w, h, false);
                    std::printf("%s: %.1f ms\n", name, std::chrono::duration<double, std::milli>(now - from).count());
                }
                from = std::chrono::steady_clock::now();
                ++g_frame;
                break;
            }
            default: break;
            }
        }
    }
    if (bad_reads) std::printf("%d read-backs differ\n", bad_reads);
    ps2::gs::fast::start(nullptr);
    return 0;
}
