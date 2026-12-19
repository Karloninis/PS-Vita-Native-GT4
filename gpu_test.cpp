#include "gs/gpu_vu.hpp"
#include "gs/gs.hpp"
#include "gs/queue.hpp"
#include "gs/raster.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2test/ps2test_host.hpp"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>
void register_generated_code();
void register_generated_vu();

typedef float float3 __attribute__((ext_vector_type(3)));
typedef float float4 __attribute__((ext_vector_type(4)));
#define FLOAT3(x, y, z) (float3{x, y, z})
static float3 max(float3 a, float3 b) { for (int i = 0; i < 3; ++i) a[i] = a[i] > b[i] ? a[i] : b[i]; return a; }
static float3 min(float3 a, float3 b) { for (int i = 0; i < 3; ++i) a[i] = a[i] < b[i] ? a[i] : b[i]; return a; }

static void car_vertex(float3 position, float4 normal, float4 paint, const float4 *c, float4 window_scale, float4 window_offset, float4 &o_position, float4 &o_color) {
#include "vita/shaders/car_v.inl"
}

static float4 g_c[64];
static std::uint64_t g_runs, g_triangles;

static void draw_run(const ps2::gpu_vu::Run &run, const float *constants) {
    using namespace ps2;
    if (run.changed) std::memcpy(g_c, constants, run.shape->constants * 16);
    ++g_runs;
    gs::State &s = gs::g_state;
    const gs::Context &x = s.ctx[0];
    const float ox = static_cast<float>(static_cast<std::uint32_t>(x.xyoffset) & 0xFFFFu) / 16.0f, oy = static_cast<float>(static_cast<std::uint32_t>(x.xyoffset >> 32) & 0xFFFFu) / 16.0f;
    const float4 scale = {2.0f / 640.0f, -2.0f / 448.0f, -2.0f / 16777216.0f, 0}, offset = {-ox * 2.0f / 640.0f - 1.0f, oy * 2.0f / 448.0f + 1.0f, 1.0f, 0};
    std::uint64_t tag;
    std::memcpy(&tag, &g_c[run.shape->prim_at], 8);
    const std::uint64_t prim = s.prim;
    s.prim = (static_cast<std::uint32_t>(tag >> 47) & 0x7F8u) | 3u;
    const gpu_vu::Chunk &k = gpu_vu::chunk(run.chunk);
    for (std::uint32_t i = 0; i < run.indices; i += 3) {
        gs::Vertex v[3]{};
        bool drop = false;
        for (int j = 0; j < 3; ++j) {
            const gpu_vu::Vertex &m = k.vertices[k.indices[run.first_index + i + static_cast<std::uint32_t>(j)]];
            float4 p, color;
            car_vertex(float3{m.x, m.y, m.z}, float4{float(m.normal[0]), float(m.normal[1]), float(m.normal[2]), 0}, float4{float(m.color[0]), float(m.color[1]), float(m.color[2]), 255}, g_c, scale, offset, p, color);
            const float4 clip = g_c[0] * m.x + g_c[1] * m.y + g_c[2] * m.z + g_c[3], guard = g_c[17];
            for (int a = 0; a < 3; ++a) drop |= std::fabs(clip[a] * guard[a]) > std::fabs(clip.w);
            v[j].x = static_cast<std::uint32_t>(static_cast<std::int32_t>(((p.x / p.w - offset.x) / scale.x + 0.0f) * 16.0f)) & 0xFFFFu;
            v[j].y = static_cast<std::uint32_t>(static_cast<std::int32_t>(((p.y / p.w - offset.y) / scale.y) * 16.0f)) & 0xFFFFu;
            v[j].z = static_cast<std::uint32_t>(std::fmax(0.0f, (p.z / p.w - offset.z) / scale.z));
            v[j].r = static_cast<std::uint8_t>(color.x * 255.0f + 0.001f), v[j].g = static_cast<std::uint8_t>(color.y * 255.0f + 0.001f), v[j].b = static_cast<std::uint8_t>(color.z * 255.0f + 0.001f), v[j].a = 128;
            v[j].q = 1.0f;
        }
        if (drop) continue;
        ++g_triangles;
        gs::raster::draw(s, v, 3);
    }
    s.prim = prim;
}

int main(int argc, char **argv) {
    const unsigned cars = std::atoi(argv[2]), frames = std::atoi(argv[3]), view = std::atoi(argv[4]);
    const std::string dir = argc > 5 ? argv[5] : "";
    const bool gpu = !std::getenv("GPUVU") || std::atoi(std::getenv("GPUVU"));
    ps2::gpu_vu::enable([](std::uint32_t bytes) -> void * { return std::malloc(bytes); }, draw_run);
    ps2::gs::queue::role() = ps2::gs::queue::Role::Render;
    ps2::init_graphics();
    ps2::start_render_thread();
    ps2::start_vu_thread();
    std::atomic<bool> done{false};
    std::thread([] { ps2::run_vu_thread(); }).detach();
    std::thread([&] {
        register_generated_code();
        register_generated_vu();
        std::uint32_t entry = 0;
        if (!ps2::load_elf(argv[1], entry)) std::exit(1);
        ps2::boot(entry, {"ps2test.elf"});
        volatile Mailbox &mb = mailbox();
        mb.mode = 0; mb.cars = cars; mb.view = view; mb.freeze = 0; mb.limit = 0; mb.wide = 1;
        ps2::gpu_vu::set_active(gpu);
        ps2::g_options.on_vblank = [&] {
            ps2::post_present();
            if (mb.ready && mb.frame >= frames + 2) { done = true; ps2::halt("done"); }
        };
        ps2::run();
    }).detach();
    unsigned shown = 0;
    std::vector<std::uint32_t> last; std::uint32_t lw = 0, lh = 0;
    while (!done) {
        const auto state = ps2::render_pending(false, [&](const std::uint32_t *rgba, std::uint32_t w, std::uint32_t h) { last.assign(rgba, rgba + w * h); lw = w; lh = h; ++shown; }, {}, 100.0);
        if (state == ps2::Rendered::idle) ps2::wait_render_work(5);
    }
    const ps2::gpu_vu::Stats s = ps2::gpu_vu::take_stats();
    std::printf("cars %u view %u %s: %u pictures, %u packets, %u built, %u runs, %u constant sets, %u vertices, %u left to the CPU; drew %llu triangles\n", cars, view, gpu ? "GPU path" : "CPU path", shown, s.packets, s.built, s.runs, s.constants, s.vertices, s.missed,
                static_cast<unsigned long long>(g_triangles));
    if (!dir.empty() && lw) {
        std::FILE *f = std::fopen(dir.c_str(), "wb");
        std::fprintf(f, "P6\n%u %u\n255\n", lw, lh);
        for (std::uint32_t p : last) { const unsigned char c[3] = {(unsigned char)p, (unsigned char)(p >> 8), (unsigned char)(p >> 16)}; std::fwrite(c, 1, 3, f); }
        std::fclose(f);
    }
    std::fflush(stdout);
    std::_Exit(0);
}
