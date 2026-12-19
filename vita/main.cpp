#include "console.hpp"
#include "expected.h"
#include "font.h"
#include "gpu.hpp"
#include "note.hpp"

#include "gs/gpu_vu.hpp"
#include "gs/queue.hpp"
#include "gs/vita_gs.hpp"
#include "ps2/fast_float.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2test/ps2test_host.hpp"

#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <vita2d.h>

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

int _newlib_heap_size_user = 96 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 1024 * 1024;

void register_generated_code();
void register_generated_vu();

void note(const char *format, ...) {
    char line[320];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    sceClibPrintf("%s\n", line);
    std::fprintf(stderr, "%s\n", line);
    std::fflush(stderr);
    fsync(fileno(stderr));
}

double now_ms() { return static_cast<double>(sceKernelGetProcessTimeWide()) / 1000.0; }

namespace {

constexpr const char *kFolder = "ux0:data/ps2speedtest";
constexpr float kPs2Frame = 1000.0f / 60.0f;

namespace vgs = ps2::gs::vita;
namespace queue = ps2::gs::queue;
namespace gpu_vu = ps2::gpu_vu;

struct SceneResult {
    float fps = 0, ee = 0, vu = 0, draw = 0;
    unsigned vertices = 0, runs = 0;
};

struct Results {
    bool math_ok = true;
    std::string math_note;
    float cpu[5] = {};
    SceneResult scene[4];
    float gpu_ms = 0;
    float mhz = 0, mhz_after = 0;
};

enum class Stage { Title, Running, Done };
std::atomic<Stage> g_stage{Stage::Title};
std::atomic<int> g_step{0};
std::atomic<bool> g_start{false}, g_quit{false}, g_save{false};
std::atomic<int> g_time_gpu{0};
Results g_results;
std::atomic<float> g_live_fps{0};
std::atomic<int> g_cars{6}, g_view{0};
std::atomic<bool> g_on_gpu{true};
std::atomic<double> g_blocked_ms{0};
bool g_hidden = false;
gpu::Shaders g_shaders = gpu::Shaders::Ready;

constexpr const char *kSteps[] = {"Checking the math", "Main CPU: game logic", "Main CPU: car physics", "Main CPU: matrix math", "Main CPU: drawing lists",
                                  "3D on the GPU: 1 car", "3D on the GPU: 6 cars", "3D on the GPU: as much as a GT4 race", "The same with the old way, on the CPU"};
constexpr int kStepCount = 9;

class Sequence {
public:
    void vblank() {
        volatile Mailbox &mb = mailbox();
        if (!mb.ready) return;
        if (g_stage.load() != Stage::Running) {
            if (g_start.exchange(false)) {
                g_results = Results{};
                console::fastest_clocks();
                g_results.mhz = console::measured_mhz();
                g_step = 0;
                g_stage = Stage::Running;
                begin_check(1);
                return;
            }
            path(g_on_gpu.load());
            if (mb.mode != 0) set(0, g_cars.load(), g_view.load());
            mb.cars = static_cast<std::uint32_t>(g_cars.load());
            mb.view = static_cast<std::uint32_t>(g_view.load());
            return;
        }
        if (mb.started != mb.run) return;
        const int step = g_step.load();
        if (step == 0) check(mb);
        else if (step <= 4) cpu(step);
        else scene(mb, step - 5);
    }
    bool presenting() const { return g_stage.load() != Stage::Running || g_step.load() >= 5; }

private:
    void path(bool on_gpu) {
        if (gpu_vu::active() == on_gpu) return;
        ps2::flush_vu_thread();
        gpu_vu::set_active(on_gpu);
    }
    void set(unsigned mode, int cars, int view, unsigned limit = 0) {
        volatile Mailbox &mb = mailbox();
        mb.mode = mode;
        mb.cars = static_cast<std::uint32_t>(cars);
        mb.view = static_cast<std::uint32_t>(view);
        mb.limit = limit;
        mb.run = mb.run + 1;
        settle_ = -1;
    }
    void begin_check(unsigned mode) { set(mode, 6, 0, kCheckRounds); }
    void check(volatile Mailbox &mb) {
        const unsigned mode = mb.mode;
        if (mb.iterations < kCheckRounds) return;
        const std::uint32_t got = mb.checksum[mode], want = kExpected[mode];
        if (got != want && got == kNearest[mode]) g_results.math_note += " (this CPU ignores the rounding mode, as emulators do)";
        else if (got != want) {
            char text[64];
            std::snprintf(text, sizeof text, "%s%u: %08X not %08X", g_results.math_ok ? "" : ", ", mode, static_cast<unsigned>(got), static_cast<unsigned>(want));
            g_results.math_ok = false;
            g_results.math_note += text;
        }
        if (mode < 4) begin_check(mode + 1);
        else next(1);
    }
    void next(int step) {
        g_step = step;
        if (step <= 4) set(static_cast<unsigned>(step), 6, 0);
        else if (step < kStepCount) {
            static const int cars[4] = {1, 6, 32, 32}, views[4] = {0, 0, 2, 2};
            path(step < 8);
            set(0, cars[step - 5], views[step - 5]);
        } else {
            g_results.mhz_after = console::measured_mhz();
            g_stage = Stage::Done;
            g_save = true;
            path(g_on_gpu.load());
            set(0, g_cars.load(), g_view.load());
        }
    }
    void cpu(int step) {
        if (settle_ < 10) {
            if (++settle_ == 10) {
                start_ = now_ms();
                frames_ = 0;
            }
            return;
        }
        ++frames_;
        const double ms = now_ms() - start_;
        if (ms < 1500.0) return;
        g_results.cpu[step] = static_cast<float>(100.0 * kPs2Frame * frames_ / ms);
        next(step + 1);
    }
    void scene(volatile Mailbox &mb, int which) {
        if (g_time_gpu.load() == 1) return;
        if (g_time_gpu.load() == 2) {
            g_time_gpu = 0;
            next(5 + which + 1);
            return;
        }
        if (settle_ < 20) {
            if (++settle_ == 20) {
                start_ = now_ms();
                first_frame_ = mb.frame;
                for (int r = 0; r < 3; ++r) waited_[r] = queue::waited_ms(static_cast<queue::Role>(r));
                blocked_ = g_blocked_ms.load();
                gpu_vu::take_stats();
            }
            return;
        }
        const double ms = now_ms() - start_;
        if (ms < 3000.0) return;
        const double frames = std::max(1u, static_cast<unsigned>(mb.frame - first_frame_));
        SceneResult &r = g_results.scene[which];
        r.fps = static_cast<float>(1000.0 * frames / ms);
        float *const busy[3] = {&r.ee, &r.vu, &r.draw};
        for (int k = 0; k < 3; ++k) *busy[k] = static_cast<float>((ms - (queue::waited_ms(static_cast<queue::Role>(k)) - waited_[k]) - (k == 2 ? g_blocked_ms.load() - blocked_ : 0.0)) / frames);
        r.vertices = mb.vertices;
        r.runs = static_cast<unsigned>(gpu_vu::take_stats().runs / frames);
        if (which == 2) g_time_gpu = 1;
        else next(5 + which + 1);
    }

    int settle_ = -1;
    unsigned frames_ = 0, first_frame_ = 0;
    double start_ = 0, waited_[3] = {}, blocked_ = 0;
};

Sequence g_sequence;

void place(int core, int priority) {
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x10000 << core);
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100 + priority);
}

void *ps2_thread(void *) {
    place(0, -10);
    ps2::fast_float_mode();
    register_generated_code();
    register_generated_vu();
    ps2::g_options.pal = false;
    ps2::g_options.on_vblank = [] {
        g_sequence.vblank();
        if (g_sequence.presenting()) ps2::post_present();
        if (g_quit.load()) ps2::halt("closed");
    };
    std::uint32_t entry = 0;
    if (!ps2::load_elf("app0:ps2test.elf", entry)) {
        note("cannot load ps2test.elf");
        return nullptr;
    }
    ps2::boot(entry, {"ps2test.elf"});
    mailbox().mode = 0;
    mailbox().cars = 6;
    mailbox().view = 0;
    mailbox().freeze = 0;
    mailbox().limit = 0;
    mailbox().run = 1;
    mailbox().wide = 1;
    ps2::run();
    return nullptr;
}

void *vu_thread(void *) {
    place(1, -10);
    ps2::run_vu_thread();
    return nullptr;
}

bool start(void *(*entry)(void *), std::size_t stack) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
    pthread_t id;
    return pthread_create(&id, &attr, entry, nullptr) == 0;
}

constexpr int kFrames = 4;
vgs::Frame g_frames[kFrames];
vgs::Frame *g_complete = nullptr, *g_shown = nullptr, *g_shown_before = nullptr;

vgs::Frame *next_frame(vgs::Frame *done) {
    if (done && !done->empty()) {
        if (done->overflow) note("geometry did not fit: %u points", static_cast<unsigned>(done->point_count));
        g_complete = done;
    }
    for (vgs::Frame &f : g_frames)
        if (&f != g_complete && &f != g_shown && &f != g_shown_before) {
            f.clear();
            return &f;
        }
    return nullptr;
}

vita2d_texture *g_font[2];

void load_fonts() {
    const unsigned char *const data[2] = {font_small_pixels, font_big_pixels};
    const FontSheet *const sheet[2] = {&font_small, &font_big};
    for (int i = 0; i < 2; ++i) {
        g_font[i] = vita2d_create_empty_texture_format(static_cast<unsigned>(sheet[i]->width), static_cast<unsigned>(sheet[i]->height), SCE_GXM_TEXTURE_FORMAT_U8_R111);
        auto *to = static_cast<unsigned char *>(vita2d_texture_get_datap(g_font[i]));
        const unsigned stride = vita2d_texture_get_stride(g_font[i]);
        for (int y = 0; y < sheet[i]->height; ++y) std::memcpy(to + static_cast<unsigned>(y) * stride, data[i] + y * sheet[i]->width, static_cast<std::size_t>(sheet[i]->width));
    }
}

int text_width(int font, const char *s) {
    const FontSheet &f = font ? font_big : font_small;
    int w = 0;
    for (; *s; ++s) w += f.glyph[static_cast<unsigned char>(*s) < 32 || static_cast<unsigned char>(*s) > 126 ? 0 : *s - 32].advance;
    return w;
}

void text(int font, int x, int y, unsigned color, const char *format, ...) {
    char buffer[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    const FontSheet &f = font ? font_big : font_small;
    for (const char *s = buffer; *s; ++s) {
        const unsigned char ch = static_cast<unsigned char>(*s);
        const Glyph &g = f.glyph[ch < 32 || ch > 126 ? 0 : ch - 32];
        if (g.w) vita2d_draw_texture_tint_part(g_font[font], static_cast<float>(x + g.left), static_cast<float>(y + g.top), g.x, g.y, g.w, g.h, color);
        x += g.advance;
    }
}

void right(int font, int x, int y, unsigned color, const char *format, ...) {
    char buffer[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    text(font, x - text_width(font, buffer), y, color, "%s", buffer);
}

constexpr unsigned kWhite = 0xFFFFFFFF, kSoft = 0xFFC8C0B8, kAccent = 0xFF3C9CFF, kPanel = 0xD8201814, kGood = 0xFF78D070, kBad = 0xFF5050F0, kLine = 0x40FFFFFF;

void bar(float x, float y, float w, float part, unsigned color) {
    vita2d_draw_rectangle(x, y, w, 8, 0x30FFFFFF);
    vita2d_draw_rectangle(x, y, w * std::min(1.0f, std::max(0.0f, part)), 8, color);
}

void draw_shader_warning(int y) {
    if (g_shaders == gpu::Shaders::Ready) return;
    vita2d_draw_rectangle(40, static_cast<float>(y), 720, 64, kPanel);
    text(0, 64, y + 8, kBad, "%s", g_shaders == gpu::Shaders::NoCompiler ? "No shader compiler (libshacccg.suprx): the cars are not lit." : "The shader did not compile: the cars are not lit.");
    text(0, 64, y + 34, kSoft, "%.70s", gpu::shader_report().c_str());
}

void draw_fps() { right(0, 936, 508, kWhite, "%.0f fps, 3D on the %s", static_cast<double>(g_live_fps.load()), g_on_gpu.load() ? "GPU" : "CPU"); }

void draw_panel() {
    const Stage stage = g_stage.load();
    if (stage == Stage::Title) {
        vita2d_draw_rectangle(40, 36, 560, 188, kPanel);
        text(1, 64, 52, kWhite, "PS2 recompiler speed test 2");
        text(0, 64, 98, kSoft, "PS2 machine code running natively on your Vita,");
        text(0, 64, 124, kSoft, "now with the PS2's vector programs on the GPU.");
        text(0, 64, 168, kWhite, "Press X to start. Takes about 25 seconds.");
        draw_shader_warning(240);
        draw_fps();
        return;
    }
    if (stage == Stage::Running) {
        const int step = std::min(g_step.load(), kStepCount - 1);
        vita2d_draw_rectangle(40, 36, 520, 112, kPanel);
        text(1, 64, 50, kWhite, "Testing %d of %d", step + 1, kStepCount);
        text(0, 64, 92, kSoft, "%s", kSteps[step]);
        bar(64, 124, 472, static_cast<float>(step + 1) / kStepCount, kAccent);
        return;
    }
    draw_fps();
    if (g_hidden) return;
    const Results &r = g_results;
    vita2d_draw_rectangle(24, 16, 600, 512, kPanel);
    text(1, 48, 26, kWhite, "Results");
    if (r.mhz < 1000.0f) right(0, 600, 34, kSoft, "CPU measured at %.0f MHz", static_cast<double>(r.mhz));
    else right(0, 600, 34, kSoft, "running in an emulator");
    text(0, 48, 68, kSoft, "Results are correct");
    right(0, 600, 68, r.math_ok ? kGood : kBad, "%s", r.math_ok ? "yes" : "NO");
    vita2d_draw_rectangle(48, 97, 552, 1, kLine);
    text(0, 48, 104, kWhite, "PS2 main CPU, 100%% = real PS2");
    static const char *const names[5] = {"", "Game logic", "Car physics", "Matrix math", "Drawing lists"};
    for (int i = 1; i <= 4; ++i) {
        const int y = 108 + i * 25;
        text(0, 48, y, kSoft, "%s", names[i]);
        bar(230, static_cast<float>(y + 8), 280, r.cpu[i] / 100.0f, kAccent);
        right(0, 600, y, kWhite, "%.0f%%", static_cast<double>(r.cpu[i]));
    }
    vita2d_draw_rectangle(48, 240, 552, 1, kLine);
    text(0, 48, 248, kWhite, "3D on the GPU");
    right(0, 340, 248, kSoft, "fps");
    right(0, 600, 248, kSoft, "ms: CPU / vector / draw");
    static const char *const scenes[4] = {"1 car", "6 cars", "GT4-sized", "same, old way"};
    for (int i = 0; i < 4; ++i) {
        const int y = 276 + i * 26;
        const SceneResult &s = r.scene[i];
        text(0, 48, y, kSoft, "%s", scenes[i]);
        right(0, 340, y, kWhite, "%.1f", static_cast<double>(s.fps));
        right(0, 600, y, kSoft, "%.1f / %.1f / %.1f", static_cast<double>(s.ee), static_cast<double>(s.vu), static_cast<double>(s.draw));
    }
    text(0, 48, 382, kSoft, "GPU time for the GT4-sized scene");
    right(0, 600, 382, kWhite, "%.1f ms", static_cast<double>(r.gpu_ms));
    vita2d_draw_rectangle(48, 412, 552, 1, kLine);
    text(0, 48, 418, kSoft, "Saved to ux0:data/ps2speedtest/results.txt");
    text(0, 48, 444, kWhite, "Left/Right: cars (%d)   Triangle: camera", g_cars.load());
    text(0, 48, 470, kWhite, "Circle: 3D on GPU or CPU   Square: hide this");
    text(0, 48, 496, kWhite, "X: run again   Start: quit");
}

void save_results() {
    std::FILE *f = std::fopen("ux0:data/ps2speedtest/results.txt", "w");
    if (!f) return;
    const Results &r = g_results;
    std::fprintf(f, "PS2 recompiler speed test, version 2\n");
    std::fprintf(f, "cpu clock: measured %.1f MHz, %.1f at the end; system says %d\n", static_cast<double>(r.mhz), static_cast<double>(r.mhz_after), scePowerGetArmClockFrequency());
    console::report(f);
    std::fprintf(f, "math: %s %s\n", r.math_ok ? "ok" : "WRONG", r.math_note.c_str());
    std::fprintf(f, "cpu%%: logic %.1f physics %.1f matrix %.1f lists %.1f\n", static_cast<double>(r.cpu[1]), static_cast<double>(r.cpu[2]), static_cast<double>(r.cpu[3]), static_cast<double>(r.cpu[4]));
    std::fprintf(f, "shaders: %s %s\n", g_shaders == gpu::Shaders::Ready ? "ready" : g_shaders == gpu::Shaders::NoCompiler ? "no compiler" : "failed", gpu::shader_report().c_str());
    for (int i = 0; i < 4; ++i) {
        const SceneResult &s = r.scene[i];
        std::fprintf(f, "%s: %u vertices, %.2f fps, ms per frame: ee %.2f vu %.2f draw %.2f, %u runs\n", i < 3 ? "gpu scene" : "cpu scene", s.vertices, static_cast<double>(s.fps), static_cast<double>(s.ee), static_cast<double>(s.vu), static_cast<double>(s.draw), s.runs);
    }
    std::fprintf(f, "gpu: %.2f ms for the largest scene\n", static_cast<double>(r.gpu_ms));
    gpu::dump_shaders(f);
    std::fclose(f);
}

float time_gpu() {
    if (!g_shown) return 0;
    vita2d_set_vblank_wait(0);
    double spent = 0;
    for (int i = 0; i < 30; ++i) {
        vita2d_start_drawing();
        vita2d_clear_screen();
        gpu::draw(*g_shown);
        vita2d_end_drawing();
        const double from = now_ms();
        vita2d_wait_rendering_done();
        spent += now_ms() - from;
        vita2d_swap_buffers();
    }
    return static_cast<float>(spent / 30.0);
}

}

int main() {
    console::fastest_clocks();
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(kFolder, 0777);
    std::freopen("ux0:data/ps2speedtest/log.txt", "w", stderr);
    std::setvbuf(stderr, nullptr, _IOLBF, 1024);
    note("version 2, %.1f MHz", static_cast<double>(console::measured_mhz()));
    vita2d_init_advanced(4 * 1024 * 1024);
    vita2d_set_clear_color(0xFF000000);
    load_fonts();
    for (int i = 0; i < 3; ++i) {
        vita2d_start_drawing();
        vita2d_clear_screen();
        text(1, 64, 220, kWhite, "PS2 recompiler speed test 2");
        text(0, 64, 270, kSoft, "Measuring the memory and preparing the shaders. A few seconds.");
        vita2d_end_drawing();
        vita2d_swap_buffers();
    }
    vita2d_wait_rendering_done();
    console::measure_memory();
    note("memory measured");
    console::measure_sharing();
    note("sharing measured");
    g_shaders = gpu::make_shaders(kFolder);
    note("shaders: %d %s", static_cast<int>(g_shaders), gpu::shader_report().c_str());
    for (vgs::Frame &f : g_frames) {
        f.point_room = 110000;
        f.index_room = 330000;
        f.points = static_cast<vgs::Point *>(gpu::shared_memory(f.point_room * sizeof(vgs::Point)));
        f.indices = static_cast<std::uint16_t *>(gpu::shared_memory(f.index_room * 2));
        if (!f.points || !f.indices) {
            note("no memory for geometry");
            f.point_room = f.index_room = 0;
        }
    }
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x10000 << 2);

    queue::role() = queue::Role::Render;
    ps2::init_graphics();
    ps2::start_render_thread();
    ps2::start_vu_thread();
    vgs::start(next_frame, 960.0f, 544.0f);
    gpu_vu::enable(gpu::video_memory, vgs::add_run);
    gpu_vu::set_active(true);
    if (!start(vu_thread, 512 * 1024) || !start(ps2_thread, 4 * 1024 * 1024)) note("cannot start the threads");

    unsigned before = 0;
    double last_present = now_ms(), fps_start = now_ms();
    int fps_frames = 0;
    const auto present = [&] {
        g_shown_before = g_shown;
        if (g_complete) {
            g_shown = g_complete;
            g_complete = nullptr;
            ++fps_frames;
        }
        vita2d_set_vblank_wait(g_stage.load() != Stage::Running);
        vita2d_start_drawing();
        vita2d_clear_screen();
        if (g_shown) gpu::draw(*g_shown);
        draw_panel();
        vita2d_end_drawing();
        const double from = now_ms();
        vita2d_swap_buffers();
        last_present = now_ms();
        g_blocked_ms = g_blocked_ms.load() + last_present - from;
        if (last_present - fps_start > 500.0) {
            g_live_fps = static_cast<float>(1000.0 * fps_frames / (last_present - fps_start));
            fps_start = last_present;
            fps_frames = 0;
        }
    };

    while (!g_quit.load()) {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        const unsigned pressed = pad.buttons & ~before;
        before = pad.buttons;
        const Stage stage = g_stage.load();
        if (stage != Stage::Running) {
            if (pressed & SCE_CTRL_CROSS) g_start = true;
            if (pressed & SCE_CTRL_START) g_quit = true;
            if (pressed & SCE_CTRL_RIGHT) g_cars = std::min(32, g_cars.load() + 1);
            if (pressed & SCE_CTRL_LEFT) g_cars = std::max(1, g_cars.load() - 1);
            if (pressed & SCE_CTRL_CIRCLE) g_on_gpu = !g_on_gpu.load();
            if (stage == Stage::Done && (pressed & SCE_CTRL_SQUARE)) g_hidden = !g_hidden;
            if (pressed & SCE_CTRL_TRIANGLE) g_view = (g_view.load() + 1) % 3;
        }
        if (g_time_gpu.load() == 1) {
            g_results.gpu_ms = time_gpu();
            g_time_gpu = 2;
        }
        if (g_save.exchange(false)) save_results();
        const ps2::Rendered state = ps2::render_pending(false, {}, present, 100.0);
        if (state == ps2::Rendered::idle) {
            if (now_ms() - last_present > 100.0) present();
            ps2::wait_render_work(4);
        }
    }
    sceKernelExitProcess(0);
    return 0;
}
