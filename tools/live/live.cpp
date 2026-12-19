#ifndef LIVE_NO_GL
#include "../gsreplay/gl_backend.hpp"
#endif
#include "timeline.hpp"
#include "side.hpp"
#include "beside.hpp"
#include "dmac.hpp"
#include "gs/between.hpp"
#include "gs/fast.hpp"
#include "gs/models.hpp"
#include "gs/models_check.hpp"
#include "gs/gs.hpp"
#include "gs/planner.hpp"
#include "gs/queue.hpp"
#include "ps2/disc.hpp"
#include "ps2/fast_float.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <signal.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef LIVE_PROBE
namespace ps2 { void probe_reset(); void probe_report(double frames); }
#endif
#ifdef LIVE_CALLGRIND
#include <valgrind/callgrind.h>
#else
#define CALLGRIND_START_INSTRUMENTATION
#define CALLGRIND_STOP_INSTRUMENTATION
#endif
extern "C" {
__attribute__((weak)) void memhist_on();
__attribute__((weak)) void memhist_off();
__attribute__((noinline)) void cost_begin() { __asm__ volatile("" ::: "memory"); CALLGRIND_START_INSTRUMENTATION; if (memhist_on) memhist_on(); }
__attribute__((noinline)) void cost_end() { if (memhist_off) memhist_off(); CALLGRIND_STOP_INSTRUMENTATION; __asm__ volatile("" ::: "memory"); }
__attribute__((noinline)) void cost_frame() { __asm__ volatile("" ::: "memory"); }
}

void register_generated_code();
void register_generated_vu();
void register_generated_vu0();
void register_iop_code() __attribute__((weak));

#ifdef PS2_CHECK_REFS
namespace ps2::dmac { void refs_report(); }
namespace ps2::gif { void refs_report(); }
#endif

#ifdef LIVE_NO_GL
struct Shown {
    std::vector<std::uint32_t> rgba;
    std::uint32_t width = 0, height = 0;
};
std::unique_ptr<ps2::gs::fast::Backend> make_gl_backend(Shown *) { return nullptr; }
#endif

void drive();

namespace {

using namespace ps2::gs::fast;

struct Nothing : Backend {
    std::vector<GpuVertex> v = std::vector<GpuVertex>(400000);
    std::vector<std::uint16_t> i = std::vector<std::uint16_t>(1200000);
    std::uint32_t v_used = 0, i_used = 0, next = 1;
    GpuVertex *vertices(std::uint32_t n, std::uint32_t &first) override { if (v_used + n > v.size()) return nullptr; first = v_used; v_used += n; return &v[first]; }
    std::uint16_t *indices(std::uint32_t n, std::uint32_t &first) override { if (i_used + n > i.size()) return nullptr; first = i_used; i_used += n; return &i[first]; }
    Handle texture(Format, std::uint32_t, std::uint32_t, const void *, std::uint32_t, bool) override { return next++; }
    std::uint32_t *palette(std::uint32_t n, const std::uint32_t *) override { return new std::uint32_t[n]; }
    void free_texture(Handle, bool) override {}
    void free_palette(std::uint32_t *p, std::uint32_t) override { delete[] p; }
    Handle target(std::uint32_t, std::uint32_t, bool, std::uint32_t) override { return next++; }
    void free_target(Handle) override {}
    void bind(Handle, Handle, unsigned) override {}
    Handle part(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override { return next++; }
    void together(std::uint32_t, std::uint32_t, std::uint32_t, bool) override {}
    void draw(const Draw &) override {}
    void write(Handle, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint32_t *) override {}
    void read(Handle, std::uint32_t, std::uint32_t, std::uint32_t w, std::uint32_t h, std::uint32_t *p, bool) override { std::memset(p, 0, static_cast<std::size_t>(w) * h * 4); }
    std::vector<std::uint8_t> film_memory;
    ps2::ipu::film::Room film_room() override { film_memory.resize(6 * 640 * 448 * 4); return {film_memory.data(), 6, 640 * 448 * 4}; }
    Handle film(const std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t) override { return next++; }
    void tone(const std::uint32_t *) override {}
    void present(Handle, float, float, float, float) override {}
    std::uint32_t number = 0;
    std::vector<GpuVertex> strip_vertices = std::vector<GpuVertex>(131072);
    std::vector<std::uint16_t> strip_indices = std::vector<std::uint16_t>(524288);
    Stream stream() override { return std::getenv("PS2_NO_STRIPS") ? Stream{} : Stream{strip_vertices.data(), strip_indices.data(), 131072, 524288}; }
    std::vector<std::uint8_t> model_memory = std::vector<std::uint8_t>(std::getenv("PS2_MODELS_MB") ? static_cast<std::size_t>(std::atoi(std::getenv("PS2_MODELS_MB"))) << 20 : 24u << 20);
    Models models() override { return {model_memory.data(), static_cast<std::uint32_t>(model_memory.size()), (1u << kLooks) - 1, !std::getenv("PS2_NO_CUTS")}; }
    std::uint32_t next_frame() override { v_used = i_used = 0; return ++number; }
    std::uint32_t finished() override { return number; }
};

void save(const std::string &path, const Shown &s) {
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const bool twice = s.height <= 288;
    std::fprintf(f, "P6\n%u %u\n255\n", s.width, twice ? s.height * 2 : s.height);
    for (std::uint32_t y = 0; y < (twice ? s.height * 2 : s.height); ++y)
        for (std::uint32_t x = 0; x < s.width; ++x) std::fwrite(&s.rgba[static_cast<std::size_t>(twice ? y / 2 : y) * s.width + x], 1, 3, f);
    std::fclose(f);
}

double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::atomic<bool> g_done{false};
std::uint64_t g_last = 0, g_first = 0;
bool g_leave_out = false;

bool g_like_vita = false;
int g_vita_left_out = 0;
std::uint64_t g_vita_asked = 0;
bool behind() { return g_vita_left_out < 5 && ps2::pictures_waiting(1); }
bool build_picture() {
    g_vita_asked = ps2::frame_count();
    const bool build = !behind();
    g_vita_left_out = build ? 0 : g_vita_left_out + 1;
    return build;
}
void jitter() {
    static const int most = std::getenv("PS2_JITTER") ? std::atoi(std::getenv("PS2_JITTER")) : 0;
    thread_local std::uint32_t seed = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&seed) >> 4) | 1u;
    if (!most) return;
    seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
    if (seed % 3 == 0) std::this_thread::sleep_for(std::chrono::microseconds(seed / 7 % static_cast<std::uint32_t>(most * 1000)));
}

double g_vu_clock = 0;
clockid_t g_vu_thread_clock{};
std::atomic<bool> g_vu_known{false};
double cpu_ms(clockid_t clock) {
    timespec t{};
    clock_gettime(clock, &t);
    return static_cast<double>(t.tv_sec) * 1000.0 + static_cast<double>(t.tv_nsec) / 1e6;
}
const bool g_times = std::getenv("PS2_FRAME_TIMES");
void note_frame() {
    if (static const char *const at = std::getenv("PS2_TELL"); at) {
        static const std::uint32_t place = static_cast<std::uint32_t>(std::strtoul(at, nullptr, 16));
        static std::uint32_t was = 0;
        std::uint32_t is;
        std::memcpy(&is, ps2::g_ram + place, 4);
        if (is != was) std::fprintf(stderr, "[tell] frame %llu: %08X is %X\n", static_cast<unsigned long long>(ps2::frame_count() - g_first), place, is);
        was = is;
    }
    static double ee = 0, vu = 0;
    const double a = cpu_ms(CLOCK_THREAD_CPUTIME_ID), b = g_vu_known.load() ? cpu_ms(g_vu_thread_clock) : 0;
    std::fprintf(stderr, "[ee] %llu %.2f %.2f\n", static_cast<unsigned long long>(ps2::frame_count() - g_first), a - ee, b - vu);
    ee = a, vu = b;
}
void note_picture(std::uint64_t frame) {
    static double gs = 0;
    const double a = cpu_ms(CLOCK_THREAD_CPUTIME_ID);
    const ps2::gs::fast::Stats s = ps2::gs::fast::take_stats();
    std::fprintf(stderr, "[gs] %llu %.2f textures %u palettes %u uploads %u targets %u\n", static_cast<unsigned long long>(frame), a - gs, s.textures_made, s.palettes_made, s.uploads, s.targets);
    gs = a;
}

struct Sampler {
    static constexpr std::size_t kMost = 1u << 18;
    static inline std::uintptr_t at[kMost];
    static inline volatile std::size_t count = 0;
    timer_t timer{};
    bool on = false;
    static void note(int, siginfo_t *, void *context) {
#ifdef __x86_64__
        if (count < kMost) at[count] = static_cast<std::uintptr_t>(static_cast<ucontext_t *>(context)->uc_mcontext.gregs[REG_RIP]), count = count + 1;
#endif
    }
    void set(bool yes) {
        if (yes == on) return;
        if (!timer) {
            struct sigaction a{};
            a.sa_sigaction = note, a.sa_flags = SA_SIGINFO | SA_RESTART;
            sigaction(SIGPROF, &a, nullptr);
            sigevent e{};
            e.sigev_notify = SIGEV_THREAD_ID, e.sigev_signo = SIGPROF, e._sigev_un._tid = static_cast<pid_t>(syscall(SYS_gettid));
            timer_create(std::getenv("PS2_SAMPLE_VU") ? CLOCK_MONOTONIC : CLOCK_THREAD_CPUTIME_ID, &e, &timer);
        }
        itimerspec t{};
        if (yes) t.it_interval.tv_nsec = t.it_value.tv_nsec = 50'000;
        timer_settime(timer, 0, &t, nullptr);
        on = yes;
    }
};
void sample() {
    static const char *const spec = std::getenv("PS2_SAMPLE");
    if (!spec) return;
    static std::vector<std::uint64_t> from;
    static std::uint64_t many = 0;
    static std::string file;
    static Sampler s;
    if (from.empty()) {
        const char *p = spec;
        for (char *end;; p = end + 1) {
            from.push_back(std::strtoull(p, &end, 10));
            if (*end != ',') { many = std::strtoull(end, &end, 10), file = end + 1; break; }
        }
    }
    const std::uint64_t n = ps2::frame_count() - g_first;
    bool yes = false;
    for (const std::uint64_t f : from) yes |= n + 1 >= f && n + 1 < f + many;
    s.set(yes);
    if (n > from.back() + many && !file.empty()) {
        std::FILE *const f = std::fopen(file.c_str(), "w");
        for (std::size_t k = 0; f && k < Sampler::count; ++k) std::fprintf(f, "%llx\n", static_cast<unsigned long long>(Sampler::at[k]));
        if (f) std::fclose(f);
        file.clear();
    }
}

void frame_over() {
    if (static const char *const vu = std::getenv("PS2_SAMPLE_VU"); vu) {
        static const std::uint64_t last = std::strtoull(std::getenv("PS2_SAMPLE_UNTIL"), nullptr, 10);
        if (ps2::frame_count() - g_first == 8) Sampler::count = 0;
        if (ps2::frame_count() - g_first == last) {
            const std::size_t n = Sampler::count;
            std::FILE *const f = std::fopen(vu, "w");
            for (std::size_t k = 0; f && k < n; ++k) std::fprintf(f, "%llx\n", static_cast<unsigned long long>(Sampler::at[k]));
            if (f) std::fclose(f);
        }
    }
    if (g_times) note_frame();
    sample();
    drive();
    if (static const char *const driver = std::getenv("PS2_DRIVER"); driver) ps2::name_driver(driver);
    if (static bool first = std::getenv("PS2_FIRST"); first) {
        std::uint16_t buttons;
        if ((first = ps2::first_start(buttons) != ps2::First::over)) ps2::set_pad_buttons(buttons);
    }
    if (static const char *const at = std::getenv("PS2_TIMELINE"); at) {
        if (ps2::frame_count() - g_first == std::strtoull(at, nullptr, 10)) ps2::timeline::record(4);
        ps2::timeline::read([](const std::string &line) { std::fprintf(stderr, "%s\n", line.c_str()); });
    }
#ifdef PS2_GPU_VU
    if (static const char *const often = std::getenv("PS2_WAYS"); often && ps2::frame_count() % std::strtoull(often, nullptr, 10) == 0)
        std::fprintf(stderr, "[ways] until frame %llu: %u beside the game, %u by the game\n", static_cast<unsigned long long>(ps2::frame_count()), std::exchange(ps2::dmac::g_ways[0], 0u), std::exchange(ps2::dmac::g_ways[1], 0u));
#endif
    cost_frame();
    static const char *const from = std::getenv("PS2_COST_FROM"), *const count_frames = std::getenv("PS2_COST_FRAMES");
    if (from) {
        static const std::uint64_t a = std::strtoull(from, nullptr, 10), b = a + std::strtoull(count_frames ? count_frames : "10", nullptr, 10);
        if (ps2::frame_count() - g_first == a) cost_begin();
#ifdef LIVE_PROBE
        if (ps2::frame_count() - g_first == a) ps2::probe_reset();
        if (ps2::frame_count() - g_first == b) ps2::probe_report(static_cast<double>(b - a));
#endif
        if (ps2::frame_count() - g_first == b) cost_end(), ps2::halt("counted");
    }
    static bool drawn = true;
    static int left_out = 0;
    ps2::post_present(drawn);
    jitter();
    if (const char *const at = std::getenv("PS2_DUMP_RAM")) {
        static const std::uint64_t when = std::strtoull(at, nullptr, 10);
        if (ps2::frame_count() - g_first == when) {
            std::FILE *const f = std::fopen(std::strchr(at, ' ') + 1, "wb");
            std::fwrite(ps2::g_ram, 1, ps2::kRamSize, f);
            std::fclose(f);
        }
    }
    if (static const char *const to = std::getenv("PS2_SUMS"); to) {
        static std::FILE *const f = std::fopen(to, "wb");
        std::uint64_t sums[ps2::kRamSize >> 16];
        for (std::uint32_t k = 0; k < ps2::kRamSize >> 16; ++k) {
            const auto *const w = reinterpret_cast<const std::uint64_t *>(ps2::g_ram + (k << 16));
            std::uint64_t a = k, b = 0;
            for (int i = 0; i < 8192; ++i) a += w[i], b = (b << 1 | b >> 63) ^ w[i];
            sums[k] = a * 0x9E3779B97F4A7C15ull ^ b;
        }
        std::fwrite(sums, 8, ps2::kRamSize >> 16, f);
    }
    if (ps2::frame_count() >= g_last) ps2::halt("enough");
    bool draw = !g_leave_out || left_out >= 5 || !ps2::scene() || !ps2::pictures_waiting(1);
    if (g_like_vita) {
        const bool asks = ps2::frame_count() - g_vita_asked <= 3;
        draw = asks || !ps2::scene() || !behind();
        if (!asks) g_vita_left_out = draw ? 0 : g_vita_left_out + 1;
    }
    left_out = draw ? 0 : left_out + 1;
    if (draw != drawn) ps2::begin_frame(draw);
    drawn = draw;
    static const bool count = std::getenv("PS2_COUNT_PICTURES");
    static unsigned frames = 0, pictures = 0;
    static ps2::Waits before;
    pictures += draw;
    if (count && ++frames % 100 == 0) {
        const ps2::Waits w = ps2::waits();
        std::fprintf(stderr, "[count] frame %llu: %u of 100 drawn; main thread waited per frame:", static_cast<unsigned long long>(ps2::frame_count()), pictures);
        static const char *const names[] = {"picture", "list", "vector unit", "pixels"};
        for (int k = 0; k < 4; ++k) std::fprintf(stderr, "  %s %.1f ms (%.2f times)", names[k], (w.ms[k] - before.ms[k]) / 100, (w.times[k] - before.times[k]) / 100.0);
        std::fprintf(stderr, "\n");
        before = w;
        pictures = 0;
    }
}

}

namespace ps2::vu { void write_profile(); }
namespace ps2::fp { void odd_report(); }
#ifdef PS2_SEEN
extern "C" { std::uint32_t ps2_seen[0x600000 / 4]; }
#endif

int main(int argc, char **argv) {
    if (argc < 8) return 2;
    const std::string elf = argv[1], prefix = argv[5];
    const std::uint64_t frames = std::strtoull(argv[4], nullptr, 10), every = std::strtoull(argv[6], nullptr, 10);
    const bool gl = !std::strcmp(argv[7], "gl");
    g_leave_out = std::getenv("PS2_LEAVE_OUT");
    if (std::getenv("PS2_PICTURE_EVERY")) ps2::decide_picture = [] {
        static const unsigned n = std::strtoul(std::getenv("PS2_PICTURE_EVERY"), nullptr, 10);
        static unsigned count = 0;
        return count++ % n == 0;
    };
    if (std::getenv("PS2_RHYTHM")) ps2::decide_picture = [] {
        static std::uint32_t seed = static_cast<std::uint32_t>(std::atoi(std::getenv("PS2_RHYTHM"))) * 2654435761u | 1u;
        static unsigned left = 0;
        if (left) return --left, false;
        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
        left = seed % 8 ? 1 : seed / 8 % 4;
        return true;
    };
    if (std::getenv("PS2_HURRY")) ps2::in_a_hurry = [] { return ps2::scene(); };
    if (std::getenv("PS2_DUE")) ps2::blank_is_due = [] {
        static const double most = std::atof(std::getenv("PS2_DUE"));
        static double began = 0;
        static std::uint64_t frame = 0;
        const double now = cpu_ms(CLOCK_THREAD_CPUTIME_ID);
        if (frame != ps2::frame_count()) {
            frame = ps2::frame_count(), began = now;
            std::fprintf(stderr, "[loads] %llu\n", static_cast<unsigned long long>(frame - g_first));
        }
        return now - began > most;
    };
    if (std::getenv("PS2_LIKE_VITA")) g_like_vita = true, ps2::decide_picture = build_picture;
    ps2::g_options.pal = false;
    ps2::g_options.rate_forced = true;
    ps2::g_options.interpret = true;
    ps2::g_options.disc_path = argv[2];
    ps2::g_options.memcard_path = std::getenv("PS2_CARD") ? std::getenv("PS2_CARD") : "/tmp/live_card.ps2";
    if (static const char *const ready = std::getenv("PS2_NEW_CARD"); ready)
        ps2::g_options.new_card = [](std::uint8_t *card, std::size_t bytes) {
            std::FILE *const f = std::fopen(ready, "rb");
            const bool good = f && std::fread(card, 1, bytes, f) == bytes;
            if (f) std::fclose(f);
            return good;
        };
    ps2::g_options.on_vblank = frame_over;
    ps2::g_options.trace_io = std::getenv("PS2_TRACE_IO");
    ps2::g_options.trace_syscalls = std::getenv("PS2_TRACE_SYS");
    if (const char *const t = std::getenv("PS2_TRACE_IOP")) ps2::g_options.trace_iop_modules = true, ps2::g_options.trace_iop_hle = std::atoi(t) > 1;
    if (const char *const m = std::getenv("PS2_MISSES")) ps2::g_options.misses_path = m;
    if (const char *const at = std::getenv("PS2_SAVE_AT")) {
        ps2::g_options.save_state_frame = std::strtoull(at, nullptr, 10);
        ps2::g_options.save_state_path = std::strchr(at, ':') + 1;
    }
    ps2::fast_float_mode();
    ps2::gs::queue::role() = ps2::gs::queue::Role::Render;
    ps2::init_graphics();
    Shown shown;
    std::unique_ptr<Backend> backend;
    const bool exact = !std::strcmp(argv[7], "exact");
    if (gl) backend = make_gl_backend(&shown);
    else backend = std::make_unique<Nothing>();
    if (gl && std::getenv("PS2_CHECK_MODELS")) {
        const ps2::models::Checked c = ps2::models::check(*backend);
        std::fprintf(stderr, "models on this GPU: looks %X, sides %d, depth %d, any triangle %d; not right: %s\n", c.looks, c.sides, c.depth, c.cuts, c.failed.c_str());
    }
#ifndef LIVE_NO_GL
    if (gl && std::getenv("PS2_CHECK_PIXELS")) {
        const ps2::models::Pixels c = ps2::models::check_pixels(*backend, gl_exactly);
        std::fprintf(stderr, "quick pixel programs on this GPU: %u of %u are not like the exact ones%s\n", c.wrong, c.kinds, c.text.c_str());
    }
#endif
    if (!exact) ps2::gs::fast::start(backend.get());
    if (!exact) ps2::ipu::film::start(backend->film_room());
    if (std::getenv("PS2_LESS")) ps2::models::draw_less(true);
    if (const char *const level = std::getenv("PS2_REST")) ps2::gs::fast::rest_small(static_cast<std::uint32_t>(std::atoi(level)));
    if (const char *const eighths = std::getenv("PS2_LINES")) ps2::gs::fast::draw_lines(static_cast<std::uint32_t>(std::atoi(eighths)));
    std::thread film(ps2::ipu::film::run_thread);
    if (std::getenv("PS2_IOP_THREAD")) std::thread(ps2::run_iop_thread).detach();
    if (std::getenv("PS2_SOUND_THREAD")) std::thread(ps2::run_sound_thread).detach();
    if (const char *const how = std::getenv("PS2_SIDE"); how && std::atoi(how) == 1) std::thread([] { ps2::fast_float_mode(); ps2::run_side_thread(); }).detach();
    if (std::getenv("PS2_BESIDE")) {
        void *memory[2];
        for (int k = 0; k < 2; ++k) memory[k] = std::aligned_alloc(4096, ps2::beside::kMemoryNeeded[k]);
        ps2::beside::start(memory[0], memory[1]);
        std::thread([] { ps2::fast_float_mode(); ps2::run_beside_thread(); }).detach();
    }
    if (std::getenv("PS2_DISC_THREAD")) std::thread(ps2::disc::run_thread).detach();
    ps2::start_render_thread();
    if (!std::getenv("PS2_NO_VU_THREAD")) ps2::start_vu_thread();
    std::thread vu([] {
        pthread_getcpuclockid(pthread_self(), &g_vu_thread_clock);
        g_vu_known = true;
        static Sampler s;
        if (std::getenv("PS2_SAMPLE_VU")) s.set(true);
        if (!std::getenv("PS2_NO_VU_THREAD")) ps2::run_vu_thread();
    });
    std::thread ee([&] {
        register_generated_code();
        register_generated_vu();
        register_generated_vu0();
        if (register_iop_code) register_iop_code();
        std::uint32_t entry = 0;
        if (!ps2::load_elf(elf, entry)) std::fprintf(stderr, "cannot load %s\n", elf.c_str()), std::exit(1);
#ifdef PS2_FAST_FLOAT
        ps2::real_constants();
#endif
        ps2::boot(entry, {"cdrom0:\\SCUS_973.28;1"});
        if (std::strcmp(argv[3], "-") && !ps2::load_state(std::string(argv[3]))) std::exit(1);
        g_first = ps2::frame_count();
        g_last = g_first + frames;
        for (int i = 8; i < argc; ++i) {
            ps2::Press p;
            if (ps2::parse_press(argv[i], p)) p.frame += g_first, ps2::g_options.presses.push_back(p);
        }
        ps2::run();
        std::fprintf(stderr, "stopped at frame %llu: %s\n", static_cast<unsigned long long>(ps2::frame_count()), ps2::halt_reason().c_str());
        g_done = true;
    });
    const double from = now_ms();
    unsigned pictures = 0, in_between = 0;
    const bool between = std::getenv("PS2_BETWEEN");
    ps2::gs::fast::keep_pictures(between);
    while (!g_done) {
        const ps2::Rendered state = ps2::gs::render_pending([&](const ps2::gs::DisplayRegs &r) {
            if (exact) ps2::gs::copy_frame(r, shown.rgba, shown.width, shown.height);
            static const std::uint64_t from = std::getenv("PS2_DUMP_FROM") ? std::strtoull(std::getenv("PS2_DUMP_FROM"), nullptr, 10) : 0;
            static std::uint64_t next = from;
            const std::uint64_t at = r.frame - g_first;
            if (g_times) note_picture(at);
            jitter();
            static const bool watch = std::getenv("PS2_WATCH");
            if (watch && gl && !shown.rgba.empty()) {
                std::uint64_t sum = 0, black = 0;
                for (const std::uint32_t c : shown.rgba) {
                    const std::uint32_t b = (c & 255u) + (c >> 8 & 255u) + (c >> 16 & 255u);
                    sum += b;
                    black += b < 12;
                }
                const double mean = static_cast<double>(sum) / static_cast<double>(shown.rgba.size()) / 3, dark = 100.0 * static_cast<double>(black) / static_cast<double>(shown.rgba.size());
                static double before = mean;
                static unsigned saved = 0;
                if (mean < before * 0.7 || std::getenv("PS2_WATCH_ALL")) {
                    std::fprintf(stderr, "[watch] frame %llu: brightness %.1f after %.1f, %.0f%% black\n", static_cast<unsigned long long>(at), mean, before, dark);
                    if (saved++ < 12 && mean < before * 0.7) {
                        char name[40];
                        std::snprintf(name, sizeof name, "_dark_%05llu.ppm", static_cast<unsigned long long>(at));
                        save(prefix + name, shown);
                    }
                }
                before = before * 0.8 + mean * 0.2;
            }
            if ((gl || exact) && every && at >= next) {
                char name[32];
                std::snprintf(name, sizeof name, "_%05llu.ppm", static_cast<unsigned long long>(at));
                if (std::getenv("PS2_FIELDS")) std::fprintf(stderr, "[field] %05llu odd %llu smode2 %llX\n", static_cast<unsigned long long>(at), static_cast<unsigned long long>(r.odd), static_cast<unsigned long long>(r.smode2));
                save(prefix + name, shown);
                next = (at / every + 1) * every;
            }
            ++pictures;
            static const unsigned later = std::getenv("PS2_BETWEEN_LATER") ? static_cast<unsigned>(std::atoi(std::getenv("PS2_BETWEEN_LATER"))) : 1;
            if (between && ps2::gs::fast::once_more(later, later > 1)) {
                char name[32];
                std::snprintf(name, sizeof name, later == 1 ? "_%05llu.ppm" : "_x%05llu.ppm", static_cast<unsigned long long>(at + later));
                if (gl && every && at >= from) save(prefix + name, shown);
                ++in_between;
            }
        }, 1000.0);
        if (state == ps2::Rendered::idle) ps2::wait_render_work(4);
    }
#ifdef PS2_CHECK_REFS
    ps2::dmac::refs_report();
    ps2::gif::refs_report();
#endif
    const auto s = ps2::gs::fast::take_stats();
    const double n = std::max<double>(1, pictures);
    {
        const ps2::models::Counts c = ps2::models::take_counts();
        const double n = std::max<double>(1, pictures);
        std::fprintf(stderr, "models per picture: %.0f by the GPU, %.0f out of sight, %.0f turned away, %.0f too small, %.0f too close, %.0f with other programs, %.1f new, %.2f changed, %.0f views; %u known, %u KB; emptied %u times\n", c.drawn / n, c.unseen / n, c.turned / n, c.little / n, c.close / n, c.others / n, c.kept / n, c.changed / n, c.views / n, c.known, c.kb, c.emptied);
        ps2::models::report();
    }
    std::printf("%u pictures in %.1f s; per picture: waited ee %.1f vu %.1f gs %.1f ms of %.1f; batches %.0f vertices %.0f uploads %.0f (%.0f done) textures %.2f\n", pictures, (now_ms() - from) / 1000, ps2::thread_waited_ms(0) / n, ps2::thread_waited_ms(1) / n, ps2::thread_waited_ms(2) / n,
                (now_ms() - from) / n, s.batches / n, s.vertices / n, s.uploads / n, s.uploads_done / n, s.textures_made / n);
    std::printf("through the queues: %.1f MB to the drawing thread, %.1f MB to the vector unit's\n", ps2::gs::queue::render().position() / 1048576.0, ps2::gs::queue::vu().position() / 1048576.0);
    if (std::getenv("PS2_BESIDE")) {
        const ps2::beside::Counts c = ps2::beside::take_counts();
        std::printf("beside the game: %u pictures, %u of them finished by it; per picture: %.1f KB carried over, %.1f words changed, %.1f by both; %.2f ms to build, the game waited %.2f, handing over %.2f\n", c.pictures, c.back, static_cast<double>(c.carried) / std::max(1u, c.pictures),
                    static_cast<double>(c.changed) / std::max(1u, c.pictures), static_cast<double>(c.both) / std::max(1u, c.pictures), c.build_ms / std::max(1u, c.pictures), c.waited_ms / std::max(1u, c.pictures), c.over_ms / std::max(1u, c.pictures));
        const double p = std::max(1u, c.pictures);
        std::printf("handing over, ms: changes %.3f, deciding %.3f, carrying %.3f of %.0f KB, waiting for others with it %.3f, registers %.3f; others did %.0f%%; by who helps: nobody %.3f (%u), the pictures' thread %.3f (%u), the cars' %.3f (%u), both %.3f (%u)\n", c.stage_ms[0] / p, c.stage_ms[1] / p, c.stage_ms[2] / p, c.looked / p, c.stage_ms[3] / p, c.stage_ms[4] / p, c.looked ? 100.0 * c.helped / c.looked : 0.0,
                    c.ways_ms[0] / std::max(1u, c.ways[0]), c.ways[0], c.ways_ms[1] / std::max(1u, c.ways[1]), c.ways[1], c.ways_ms[2] / std::max(1u, c.ways[2]), c.ways[2], c.ways_ms[3] / std::max(1u, c.ways[3]), c.ways[3]);
    }
    if (std::getenv("PS2_SIDE")) {
        const ps2::side::Counts c = ps2::side::take_counts();
        const double f = static_cast<double>(std::strtoul(argv[4], nullptr, 10));
        std::printf("cars side by side, per frame: %.2f groups of steps, %.1f times a car through one, %.1f of them by the second thread; ms %.3f %.3f %.3f, of that waiting for it %.3f; it worked %.3f and took %.3f to come; %u stopped; the cars' sounds %.2f times, %.3f ms, waited for them %.3f, %u times without it\n", c.times / f, c.cars / f, c.helped / f, c.ms[0] / f, c.ms[1] / f, c.ms[2] / f, c.waited_ms / f, c.help_ms / f, c.came_ms / f, c.stopped, c.sounds / f, c.sounds_ms / f, c.sounds_waited_ms / f, c.sounds_here);
    }
    if (std::getenv("PS2_IOP_THREAD")) {
        const ps2::IopCounts c = ps2::iop_counts();
        const double f = static_cast<double>(std::strtoul(argv[4], nullptr, 10));
        std::fprintf(stderr, "second processor, per frame: %.1f times beside the game, %.1f in place; held %.2f times, waited for %.2f times, %.3f ms\n", c.beside / f, c.in_place / f, c.held / f, c.waits / f, c.waited_ms / f);
    }
    if (const ps2::gs::between::Counts c = ps2::gs::between::take_counts(); between)
        std::printf("pictures in between: %u; not: no eye fits %u, no next one %u, jumped %u, spoilt %u, elsewhere %u; views %.1f, of cars %.1f, corners %.1f; %u cars, %u of them lost\n", in_between, c.no_eye, c.no_next, c.jumped, c.spoilt, c.elsewhere, c.views / std::max(1.0, 1.0 * c.pictures), c.moving / std::max(1.0, 1.0 * c.pictures), c.strips / std::max(1.0, 1.0 * c.pictures), c.cars, c.lost);
    if (const ps2::gs::fast::Planned p = ps2::gs::fast::take_planned(); p.scenes) std::printf("planned per picture: %.2f scenes, %.1f times to another place, %.1f wheels at once, %.1f left out, %.1f sunk, %.1f went on\n", p.scenes / n, p.moved / n, p.smeared / n, p.left_out / n, p.sunk / n, p.went_on / n);
#ifdef PS2_GPU_VU
    std::printf("lists of pictures: %u followed beside the game, %u by the game\n", ps2::dmac::g_ways[0], ps2::dmac::g_ways[1]);
#endif
    std::printf("per picture: %.0f KB put into GS memory, %.0f pixels taken over into targets (%.1f times), %.2f targets made, %.0f pixels read back\n", s.stored / n / 1024, s.refreshed / n, s.refreshes / n, s.targets / n, s.read_back / n);
    ps2::vu::write_profile();
#ifdef PS2_SEEN
    if (const char *const to = std::getenv("PS2_SEEN_TO")) {
        std::FILE *f = std::fopen(to, "r");
        unsigned at;
        unsigned long long n;
        static unsigned long long all[0x600000 / 4];
        while (f && std::fscanf(f, "%x %llu", &at, &n) == 2) all[(at - 0x100000u) >> 2] = n;
        if (f) std::fclose(f);
        f = std::fopen(to, "w");
        for (unsigned k = 0; k < 0x600000 / 4; ++k)
            if (all[k] += ps2_seen[k]) std::fprintf(f, "%X %llu\n", 0x100000u + k * 4, all[k]);
        std::fclose(f);
    }
#endif
    std::fflush(stdout);
#ifdef PS2_FIND_ODD
    ps2::fp::odd_report();
#endif
    std::_Exit(0);
}

#ifdef LIVE_PROBE
#include <algorithm>
#include <unordered_map>

namespace ps2 {
namespace {
struct Cost { std::uint64_t with = 0, own = 0; std::uint32_t calls = 0, active = 0; std::unordered_map<std::uint32_t, std::uint64_t> from; };
struct Open { std::uint32_t function; std::uint64_t at, inner; };
std::unordered_map<std::uint32_t, Cost> g_costs;
std::vector<Open> g_open_calls;
}
void probe_enter(std::uint32_t f, std::uint64_t at) {
    ++g_costs[f].active;
    g_open_calls.push_back({f, at, 0});
}
void probe_leave(std::uint64_t at) {
    const Open o = g_open_calls.back();
    g_open_calls.pop_back();
    Cost &c = g_costs[o.function];
    const std::uint64_t all = at - o.at;
    ++c.calls;
    c.own += all - std::min(all, o.inner);
    const std::uint32_t caller = g_open_calls.empty() ? 0 : g_open_calls.back().function;
    c.from[caller] += all;
    if (!--c.active) c.with += all;
    if (!g_open_calls.empty()) g_open_calls.back().inner += all;
}
void probe_reset() { for (auto &[f, c] : g_costs) c.with = c.own = c.calls = 0, c.from.clear(); }
void probe_report(double frames) {
    std::FILE *const f = std::fopen(std::getenv("PS2_PROBE"), "w");
    for (const auto &[a, c] : g_costs) {
        if (!c.calls) continue;
        std::fprintf(f, "%08X %.0f %.0f %.2f", a, c.with / frames, c.own / frames, c.calls / frames);
        std::vector<std::pair<std::uint64_t, std::uint32_t>> from;
        for (const auto &[g, n] : c.from) from.emplace_back(n, g);
        std::sort(from.rbegin(), from.rend());
        for (std::size_t i = 0; i < from.size() && i < 4; ++i) std::fprintf(f, " %08X:%.0f", from[i].second, from[i].first / frames);
        std::fprintf(f, "\n");
    }
    std::fclose(f);
}
}
#endif

#ifdef LIVE_TRACE
namespace ps2 {
std::uint64_t now();
static void note_call(std::uint32_t target) {
    static std::FILE *const f = std::fopen(std::getenv("PS2_TRACE") ? std::getenv("PS2_TRACE") : "/dev/null", "wb");
    static const std::uint64_t at = std::getenv("PS2_TRACE_AT") ? std::strtoull(std::getenv("PS2_TRACE_AT"), nullptr, 10) : ~0ull;
    static const std::uint64_t most = std::getenv("PS2_TRACE_MOST") ? std::strtoull(std::getenv("PS2_TRACE_MOST"), nullptr, 10) : 50'000'000ull;
    static std::uint64_t n = 0;
    Cpu c = g_cpu;
    c.r[31] = {};
    c.r[0] = {};
    c.pc = c.base = 0;
    if (n == at) {
        const std::string name = std::getenv("PS2_TRACE");
        std::FILE *const r = std::fopen((name + ".regs").c_str(), "w");
        std::fprintf(r, "call of %08X at %llu, frame %llu\n", target, static_cast<unsigned long long>(now()), static_cast<unsigned long long>(frame_count()));
        for (int k = 0; k < 32; ++k) std::fprintf(r, "r%d %08X %08X %08X %08X\n", k, c.r[k].w[3], c.r[k].w[2], c.r[k].w[1], c.r[k].w[0]);
        std::fprintf(r, "hi %08X %08X %08X %08X\nlo %08X %08X %08X %08X\nsa %X budget %d facc %08X fcr31 %08X\n", c.hi.w[3], c.hi.w[2], c.hi.w[1], c.hi.w[0], c.lo.w[3], c.lo.w[2], c.lo.w[1], c.lo.w[0], c.sa, c.budget, c.facc, c.fcr31);
        for (int k = 0; k < 32; ++k) std::fprintf(r, "f%d %08X\n", k, c.f[k]);
        for (int k = 0; k < 32; ++k) std::fprintf(r, "vf%d %08X %08X %08X %08X\n", k, c.vu0.vf[k].w[3], c.vu0.vf[k].w[2], c.vu0.vf[k].w[1], c.vu0.vf[k].w[0]);
        std::fclose(r);
        std::FILE *const m = std::fopen((name + ".ram").c_str(), "wb");
        std::fwrite(g_ram, 1, kRamSize, m);
        std::fwrite(g_spr, 1, 0x4000, m);
        std::fclose(m);
        std::fclose(f);
        std::_Exit(0);
    }
    if (n++ >= most) std::fclose(f), std::_Exit(0);
    std::uint64_t h = 1469598103934665603ull;
    const auto *const w = reinterpret_cast<const std::uint32_t *>(&c);
    for (std::size_t k = 0; k < sizeof c / 4; ++k) h = (h ^ w[k]) * 1099511628211ull;
    const struct { std::uint32_t target, pad; std::uint64_t at, hash; } record{target, static_cast<std::uint32_t>(frame_count()), now(), h};
    std::fwrite(&record, sizeof record, 1, f);
    if (n % 16 == 0 && std::getenv("PS2_TRACE_SAFE")) std::fflush(f);
}
void probe_enter(std::uint32_t f, std::uint64_t) { note_call(f); }
void probe_leave(std::uint64_t) {}
}
struct Ps2Here { ps2::Cpu *cpu; std::uint8_t *ram, *hsp; };
extern constinit thread_local Ps2Here ps2_here;
extern "C" void ps2_trace(std::uint32_t target) {
    ps2::g_cpu.r[29].sd[0] = static_cast<std::int32_t>(ps2_here.hsp - ps2_here.ram);
    ps2::note_call(target);
}
#endif

#ifdef PS2_EE_STALE
#include <map>
#include <string>
#include <tuple>
extern "C" bool ps2_stale[160] = {};
extern "C" void ps2_stale_read(const char *function, int line, unsigned at) {
    static std::map<std::tuple<std::string, int, unsigned>, unsigned> seen;
    if (++seen[{function, line, at}] == 1) std::fprintf(stderr, "[stale] %s line %d reads r%u%s (frame %llu)\n", function, line, at / 2, at & 1 ? " upper" : "", static_cast<unsigned long long>(ps2::frame_count()));
}
#endif
