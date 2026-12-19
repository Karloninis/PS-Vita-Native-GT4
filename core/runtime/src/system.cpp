#include "timeline.hpp"
#include "beside.hpp"
#include "side.hpp"
#include "dmac.hpp"
#ifdef PS2_HW
#include "gs/fast.hpp"
#include "gs/between.hpp"
#endif
#include "gs/gif.hpp"
#include "vif.hpp"
#include "vu_micro.hpp"
#include "gs/gs.hpp"
#ifdef PS2_GPU_VU
#include "gs/gpu_vu.hpp"
#endif
#include "gs/queue.hpp"
#ifdef PS2_HW
#include "gs/models.hpp"
#include "gs/strips.hpp"
#endif
#include "hw.hpp"
#include "spans.hpp"
#include "iop/aside.hpp"
#include "iop/iop.hpp"
#include "iop/sif.hpp"
#include "iop/sio2.hpp"
#include "iop/spu2.hpp"
#include "ipu/ipu.hpp"
#include "ps2/disc.hpp"
#include "kernel.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/state_request.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"
#include "ps2/vu.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <stdexcept>

namespace ps2 {

#ifdef __EMSCRIPTEN__
Cpu g_cpu;
#else
extern "C" { struct alignas(256) { std::uint8_t before[64]; Cpu cpu; } ps2_cpu_room; }
__asm__(".globl _ZN3ps25g_cpuE\n.set _ZN3ps25g_cpuE, ps2_cpu_room + 64\n");
#endif
Options g_options;

namespace {

constexpr std::int64_t kMaxSlice = 20000;

struct Event {
    int id;
    std::uint64_t at;
    std::function<void()> action;
};

std::uint64_t g_base = 0;
std::int64_t g_given = 0;
std::vector<Event> g_events;
bool g_halted = false;
std::string g_halt_reason;
std::uint64_t g_frames = 0;
bool g_state_request = false;
bool g_resumed = false;
std::atomic<int> g_state_operation{0};
std::mutex g_state_mutex;
std::string g_state_path;
void (*g_state_complete)(bool, bool) = nullptr;

std::atomic<std::uint32_t> g_video_options{0};

std::uint64_t next_event_time() {
    std::uint64_t t = UINT64_MAX;
    for (const Event &e : g_events) t = std::min(t, e.at);
    return t;
}

bool run_due_events(bool resting = false) {
#ifdef PS2_GPU_VU
    dmac::take_news();
#endif
    const bool news = iop::aside::reach(now(), resting);
    for (;;) {
        const std::uint64_t t = now();
        auto it = std::min_element(g_events.begin(), g_events.end(), [](const Event &a, const Event &b) { return a.at < b.at; });
        if (it == g_events.end() || it->at > t) return news;
        auto action = std::move(it->action);
        g_events.erase(it);
        action();
    }
}

void refill(Cpu &c) {
    const std::uint64_t t = now(), next = next_event_time();
    std::int64_t slice = kMaxSlice;
    if (next != UINT64_MAX) slice = std::clamp<std::int64_t>(static_cast<std::int64_t>(next - std::min(next, t)), 1, kMaxSlice);
    set_budget(c, slice);
}

std::uint64_t frame_cycles() { return kEeClock / (g_options.pal ? 50u : 60u); }

void dump_frame() {
    std::vector<std::uint32_t> rgba;
    std::uint32_t w = 0, h = 0;
    if (!gs::display(rgba, w, h)) return;
    char name[512];
    std::snprintf(name, sizeof name, "%s/frame_%05llu.ppm", g_options.frames_dir.c_str(), static_cast<unsigned long long>(g_frames));
    std::FILE *f = std::fopen(name, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (std::uint32_t p : rgba) {
        const std::uint8_t px[3] = {static_cast<std::uint8_t>(p), static_cast<std::uint8_t>(p >> 8), static_cast<std::uint8_t>(p >> 16)};
        std::fwrite(px, 1, 3, f);
    }
    std::fclose(f);
}

void apply_presses() {
    std::uint64_t last = 0;
    for (const Press &p : g_options.presses) last = std::max<std::uint64_t>(last, p.frame + p.frames);
    if (!g_options.presses.empty() && g_frames <= last) {
        std::uint16_t mask = 0;
        std::uint8_t stick = 0;
        for (const Press &p : g_options.presses)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) {
                mask |= p.buttons;
                stick |= p.stick;
            }
        iop::sio2::set_buttons(0, mask);
        iop::sio2::set_axis(0, 2, (stick & 4u) ? 0x00 : (stick & 8u) ? 0xFF : 0x80);
        iop::sio2::set_axis(0, 3, (stick & 1u) ? 0x00 : (stick & 2u) ? 0xFF : 0x80);
    }
    if (!g_options.axis_presses.empty()) {
        std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};
        for (const AxisPress &p : g_options.axis_presses)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) axes[p.axis] = p.value;
        for (int a = 0; a < 4; ++a) iop::sio2::set_axis(0, a, axes[a]);
    }
}

void time_frames() {
    static const char *spec = std::getenv("PS2_TIME");
    if (!spec) return;
    static const std::uint64_t from = (spec[0] == '+' ? g_frames : 0) + std::strtoull(spec + (spec[0] == '+'), nullptr, 10);
    static const std::uint64_t count = std::strchr(spec, ',') ? std::strtoull(std::strchr(spec, ',') + 1, nullptr, 10) : 500;
    static std::chrono::steady_clock::time_point start;
    if (g_frames == from) {
        gs::flush_and_wait();
        start = std::chrono::steady_clock::now();
    } else if (g_frames == from + count) {
        gs::flush_and_wait();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::fprintf(stderr, "[time] frames %llu-%llu: %.2f ms per frame\n", static_cast<unsigned long long>(from), static_cast<unsigned long long>(from + count), ms / static_cast<double>(count));
    }
}

void apply_patches(bool boot) {
    for (const Patch &p : g_options.patches) {
        if (boot ? p.place == 1 : p.place == 0) continue;
        switch (p.bytes) {
        case 1: st8(p.address, static_cast<std::uint8_t>(p.value)); break;
        case 2: st16(p.address, static_cast<std::uint16_t>(p.value)); break;
        case 4: st32(p.address, static_cast<std::uint32_t>(p.value)); break;
        default: st64(p.address, p.value); break;
        }
    }
}

void vblank() {
    if (side::g_sounds) side::join();
    timeline::blank();
    ++g_frames;
    kernel::count_busy();
    time_frames();
    apply_presses();
    apply_patches(false);
    PS2_SPAN_NEXT(g_main, 61);
    if (g_options.on_vblank) g_options.on_vblank();
    timeline::mark(timeline::kGame, timeline::kAwake);
    if (iop::sio2::card_changed()) {
        const iop::aside::Hold hold;
        iop::sio2::flush_cards();
    }
    if (g_options.trace_iop_modules && g_frames % 25 == 0) std::fprintf(stderr, "[frame] %llu prims %llu\n", static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(gs::primitives_drawn()));
    if (!g_options.frames_dir.empty() && g_options.frame_every && g_frames % g_options.frame_every == 0) dump_frame();
    hw::vblank_start();
    iop::aside::send(iop::aside::kBlank);
    schedule(hw::kEventVblankEnd + 100, now() + hblank_cycles() * 22u, [] { iop::aside::send(iop::aside::kBlankOver); });
    kernel::trace("the blank", 0);
    kernel::on_vblank_start();
    if (g_options.max_frames && g_frames >= g_options.max_frames) halt("frame limit reached");
    if (g_options.save_state_frame && g_frames == g_options.save_state_frame) g_state_request = true;
    schedule(hw::kEventVblank, now() + frame_cycles(), vblank);
}

void idle(Cpu &c) {
#ifdef PS2_GPU_VU
    if (dmac::awaited()) {
        dmac::wait_for_news();
        return;
    }
#endif
    const bool apart = iop::aside::apart() || (in_a_hurry && iop::aside::apart_at_need() && in_a_hurry());
    if (run_due_events(!apart)) return;
    std::uint64_t next = next_event_time();
    if (next == UINT64_MAX && iop::idle()) {
        halt("deadlock: every thread waits and no event is pending");
        return;
    }
    if (!apart) next = std::min(next, now() + kEeClock / 2000);
    g_base = std::max(now(), next);
    g_given = 0;
    c.budget = 0;
    run_due_events(!apart);
}

}

#ifdef PS2_EE_STALE
}
#include <array>
#include <map>
extern "C" bool ps2_stale[160];
namespace ps2 {
static std::map<const void *, std::array<bool, 160>> g_stale_of;
static void stale_saved(const void *t) { std::copy(ps2_stale, ps2_stale + 160, g_stale_of[t].begin()); g_stale_of[t][4] = false; }
static void stale_loaded(const void *t) {
    const auto it = g_stale_of.find(t);
    if (it == g_stale_of.end()) std::fill(ps2_stale, ps2_stale + 160, false);
    else std::copy(it->second.begin(), it->second.end(), ps2_stale);
}
void stale_arguments() { for (const unsigned r : {2u, 4u, 5u, 6u, 7u, 28u, 29u, 31u}) ps2_stale[2 * r] = ps2_stale[2 * r + 1] = false; }
void stale_new(const void *t) { g_stale_of.erase(t); }
#else
static void stale_saved(const void *) {}
static void stale_loaded(const void *) {}
#endif

void save_context(const Cpu &c, ThreadContext &t) {
    stale_saved(&t);
    std::memcpy(t.r, c.r, sizeof t.r);
    t.hi = c.hi;
    t.lo = c.lo;
    t.sa = c.sa;
    t.pc = c.pc & ~kUnwind;
    std::memcpy(t.f, c.f, sizeof t.f);
    t.facc = c.facc;
    t.fcr31 = c.fcr31;
}

void load_context(Cpu &c, const ThreadContext &t) {
    stale_loaded(&t);
    std::memcpy(c.r, t.r, sizeof t.r);
    c.hi = t.hi;
    c.lo = t.lo;
    c.sa = t.sa;
    c.pc = t.pc;
    std::memcpy(c.f, t.f, sizeof t.f);
    c.facc = t.facc;
    c.fcr31 = t.fcr31;
}

std::uint64_t now() { return g_base + static_cast<std::uint64_t>(g_given - g_cpu.budget); }

std::uint64_t hblank_cycles() { return frame_cycles() * 2u / (g_options.pal ? 625u : 525u); }

void set_budget(Cpu &c, std::int64_t cycles) {
    g_base = now();
    g_given = cycles;
    c.budget = static_cast<std::int32_t>(cycles);
}

void schedule(int event, std::uint64_t at, std::function<void()> action) {
    g_events.erase(std::remove_if(g_events.begin(), g_events.end(), [&](const Event &e) { return e.id == event; }), g_events.end());
    g_events.push_back({event, at, std::move(action)});
}

std::uint64_t scheduled_at(int event) {
    for (const Event &e : g_events)
        if (e.id == event) return e.at;
    return UINT64_MAX;
}

const bool g_trace_time = std::getenv("PS2_TRACE_TIME");

namespace {
void on_to_the_blank(Cpu &c) {
    for (const std::uint64_t frame = g_frames; frame == g_frames && !g_halted && !kernel::must_unwind();) {
        g_base = std::max(now(), std::min(next_event_time(), now() + kEeClock / 1000));
        g_given = 0;
        c.budget = 0;
        run_due_events();
    }
}
}

bool preempt(Cpu &c) {
    if (&c != &g_cpu) return side::is(c) ? side::more_time(c) : beside::more_time(c);
    if (g_trace_time) std::fprintf(stderr, "[time] %llu: looked at, budget %d\n", static_cast<unsigned long long>(now()), static_cast<int>(c.budget));
    run_due_events();
    if (blank_is_due && kernel::in_no_hurry()) {
        constexpr unsigned kLeast = 64;
        static std::uint64_t frame = 0;
        static unsigned had = 0;
        if (frame != g_frames) frame = g_frames, had = 0;
        if (blank_is_due() && ++had >= kLeast) on_to_the_blank(c);
        else ++had;
    }
    refill(c);
    return g_halted || g_state_request || g_state_operation.load(std::memory_order_relaxed) || kernel::must_unwind();
}

void halt(const std::string &reason) {
    if (!g_halted) std::fprintf(stderr, "[ee] halted: %s\n", reason.c_str());
    g_halted = true;
    g_halt_reason = reason;
}

bool halted() { return g_halted; }
const std::string &halt_reason() { return g_halt_reason; }

bool request_state_operation(bool loading, const char *path, void (*complete)(bool, bool)) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (g_state_operation.load(std::memory_order_acquire)) return false;
    g_state_path = path;
    g_state_complete = complete;
    g_state_operation.store(loading ? 2 : 1, std::memory_order_release);
    return true;
}

void set_video_options(std::uint32_t options) { g_video_options.store(options, std::memory_order_relaxed); }
std::uint32_t video_options() { return g_video_options.load(std::memory_order_relaxed); }

namespace {

constexpr char kStateMagic[8] = {'P', 'S', '2', 'S', 'T', 'A', 'T', 'E'};
constexpr std::uint32_t kStateVersion = 8;

std::function<void()> event_action(int id, std::uint64_t at) {
    if (id == hw::kEventVblank) return vblank;
    if (id == hw::kEventVblankEnd + 100) return [] { iop::aside::send(iop::aside::kBlankOver); };
    if (id >= hw::kEventCount) return kernel::alarm_action(id - hw::kEventCount);
    return hw::event_action(id, at);
}

std::atomic<std::uint32_t> g_vu_fence{0};

void sync_vu_thread() {
    if (!gs::queue::vu_active()) return;
    const std::uint32_t seen = g_vu_fence.load();
    gs::queue::vu().post(gs::queue::kVuFence, 0, 0, nullptr, 0);
    while (g_vu_fence.load() == seen) gs::queue::wait_for(Why::vector_unit, g_vu_fence, seen);
}

void machine_state(state::Stream &s) {
#ifdef PS2_GPU_VU
    dmac::all_sent();
#endif
    const iop::aside::Hold hold;
    char magic[8];
    std::memcpy(magic, kStateMagic, sizeof magic);
    s.bytes(magic, sizeof magic);
    std::uint32_t version = kStateVersion;
    s.pod(version);
    if (std::memcmp(magic, kStateMagic, sizeof magic) != 0) throw std::runtime_error("not a state file");
    if (version != kStateVersion && !(s.loading() && version >= 2 && version < kStateVersion)) throw std::runtime_error("state file from another version");
    s.set_version(version);
    s.tag("ee");
#ifdef PS2_FAST_FLOAT
    if (s.saving()) vu::update_flags(g_cpu.vu0);
    s.bytes(&g_cpu, offsetof(Cpu, vu0) + offsetof(Vu0Regs, flag_value));
    s.pod(g_cpu.cop0);
    g_cpu.vu0.flag_dest = 0;
#else
    s.pod(g_cpu);
#endif
    s.bytes(g_ram, kRamSize);
    if (s.loading()) wrote(g_ram, kRamSize);
    s.bytes(g_spr, kScratchpadSize);
    s.pod(g_base);
    s.pod(g_given);
    s.pod(g_frames);
    s.pod(iop::aside::g_run);
    if (s.loading()) iop::aside::restart();
    s.pod(g_options.pal);
    s.vec(g_events, [&s](Event &e) {
        s.pod(e.id);
        s.pod(e.at);
        if (s.loading()) e.action = event_action(e.id, e.at);
    });
    kernel::state(s);
    hw::state(s);
    dmac::state(s);
    sync_vu_thread();
    vif::state(s);
    vu::state(s);
    ipu::state(s);
    gs::state(s);
    gif::state(s);
    iop::state(s);
    sif::state(s);
    if (s.version() >= 8) {
        std::string program = active_program();
        s.str(program);
        if (s.loading() && !select_program(program)) throw std::runtime_error("state saved in " + program + ", which this build did not translate");
    } else if (s.loading()) {
        select_program("");
    }
    s.tag("end");
}

}

bool save_state(const std::string &path) {
    try {
        state::Writer w;
        machine_state(w);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(w.out.data()), static_cast<std::streamsize>(w.out.size()));
        if (!out) throw std::runtime_error("cannot write " + path);
        std::fprintf(stderr, "[state] saved frame %llu to %s (%zu KB)\n", static_cast<unsigned long long>(g_frames), path.c_str(), w.out.size() >> 10);
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot save: %s\n", e.what());
        return false;
    }
}

bool load_state(const std::uint8_t *data, std::size_t size) {
    state::Reader r(data, size);
    return load_state(r);
}

bool load_state(state::Stream &r) {
    try {
        machine_state(r);
        g_resumed = true;
        std::fprintf(stderr, "[state] loaded frame %llu\n", static_cast<unsigned long long>(g_frames));
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot load: %s\n", e.what());
        return false;
    }
}

bool load_state(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "[state] cannot open %s\n", path.c_str());
        return false;
    }
    const std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(in), {}};
    return load_state(data.data(), data.size());
}

std::uint64_t frame_count() { return g_frames; }

bool load_elf_data(const std::vector<std::uint8_t> &data, std::uint32_t &entry) {
    if (data.size() < 52 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0) return false;
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; };
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; };
    entry = u32(24);
    const std::uint32_t phoff = u32(28);
    for (std::uint32_t i = 0; i < u16(44); ++i) {
        const std::size_t ph = phoff + i * u16(42);
        if (u32(ph) != 1) continue;
        const std::uint32_t offset = u32(ph + 4), filesz = u32(ph + 16), memsz = u32(ph + 20);
        if (offset + filesz > data.size() || filesz > memsz) return false;
        if (const std::uint32_t at = u32(ph + 8); (at >> 14) == (kScratchpadBase >> 14)) {
            const std::uint32_t start = at & (kScratchpadSize - 1);
            if (start + memsz > kScratchpadSize) return false;
            std::memcpy(g_spr + start, data.data() + offset, filesz);
            std::memset(g_spr + start + filesz, 0, memsz - filesz);
            continue;
        }
        const std::uint32_t vaddr = physical(u32(ph + 8));
        if (vaddr + memsz > kRamSize) {
            if (!filesz) continue;
            return false;
        }
        std::memcpy(g_ram + vaddr, data.data() + offset, filesz);
        watch_span(vaddr, filesz, "boot:load_exec");
        std::memset(g_ram + vaddr + filesz, 0, memsz - filesz);
    }
    return true;
}

bool load_elf(const std::string &path, std::uint32_t &entry) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    return load_elf_data(std::vector<std::uint8_t>{std::istreambuf_iterator<char>(file), {}}, entry);
}

std::uint32_t write_args(const std::vector<std::string> &args) {
    std::uint32_t argv = 0x00000800u, payload = argv + 4u * static_cast<std::uint32_t>(args.size() + 1);
    for (std::size_t i = 0; i < args.size(); ++i) {
        store<std::uint32_t>(g_ram + argv + 4 * i, payload);
        std::memcpy(g_ram + payload, args[i].c_str(), args[i].size() + 1);
        payload += static_cast<std::uint32_t>(args[i].size() + 1);
    }
    store<std::uint32_t>(g_ram + argv + 4 * args.size(), 0);
    return argv;
}

bool load_exec(Cpu &c, const std::string &path, const std::vector<std::string> &args) {
    if (kernel::in_handler()) {
        std::fprintf(stderr, "[ee] LoadExecPS2 from an interrupt handler is not supported\n");
        return false;
    }
    std::string name = path.substr(path.find_last_of(":\\/") == std::string::npos ? 0 : path.find_last_of(":\\/") + 1);
    name = name.substr(0, name.find(';'));
    for (char &ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    const iop::aside::Hold hold;
    const auto file = disc::find(path);
    if (!file || file->directory) {
        std::fprintf(stderr, "[ee] LoadExecPS2: %s is not on the disc\n", path.c_str());
        return false;
    }
    if (!select_program(name)) {
        std::fprintf(stderr, "[ee] LoadExecPS2: this build has no translation of %s; port.sh translates every executable on the disc\n", name.c_str());
        return false;
    }
    std::vector<std::uint8_t> data(static_cast<std::size_t>(file->size + disc::kSector - 1) / disc::kSector * disc::kSector);
    if (!disc::read(file->sector, static_cast<std::uint32_t>(data.size() / disc::kSector), data.data())) {
        std::fprintf(stderr, "[ee] LoadExecPS2: cannot read %s\n", path.c_str());
        return false;
    }
    data.resize(file->size);
    kernel::reset();
    std::uint32_t entry = 0;
    if (!load_elf_data(data, entry)) {
        std::fprintf(stderr, "[ee] LoadExecPS2: %s is not an executable\n", path.c_str());
        return false;
    }
    std::vector<std::string> guest_args{path};
    guest_args.insert(guest_args.end(), args.begin(), args.end());
    const std::int64_t budget = c.budget;
    kernel::start_main_thread(entry, 0, static_cast<std::uint32_t>(guest_args.size()), write_args(guest_args));
    c.budget = budget;
    if (active_program().empty()) apply_patches(true);
    std::fprintf(stderr, "[ee] LoadExecPS2: running %s from 0x%08X\n", name.c_str(), entry);
    c.pc |= kUnwind;
    return true;
}

void request_iop_sync() {
    if (g_cpu.budget > 64) set_budget(g_cpu, 64);
}

void boot(std::uint32_t entry, const std::vector<std::string> &args) {
    init_watch();
    hw::reset();
    kernel::reset();
    if (!g_options.disc_path.empty() && !disc::open(g_options.disc_path))
        std::fprintf(stderr, "[ee] cannot open disc image %s\n", g_options.disc_path.c_str());
    iop::set_trace(g_options.trace_iop_modules, g_options.trace_iop_hle);
    iop::reset();
    std::vector<std::string> guest_args = args;
    if (!guest_args.empty() && guest_args[0].find(':') == std::string::npos) {
        std::string name = guest_args[0].substr(guest_args[0].find_last_of("/\\") + 1);
        for (char &ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        guest_args[0] = "cdrom0:\\" + name + ";1";
    }
    kernel::start_main_thread(entry, 0, static_cast<std::uint32_t>(guest_args.size()), write_args(guest_args));
    apply_patches(true);
    schedule(hw::kEventVblank, frame_cycles(), vblank);
}

int run() {
    Cpu &c = g_cpu;
    if (!g_resumed) set_budget(c, kMaxSlice);
    while (!g_halted) {
        if (const int operation = g_state_operation.load(std::memory_order_acquire)) {
            const bool loading = operation == 2;
            const bool success = loading ? load_state(g_state_path) : save_state(g_state_path);
            const auto complete = g_state_complete;
            g_state_operation.store(0, std::memory_order_release);
            if (complete) complete(loading, success);
            if (loading && !success) halt("Quick load failed. Reload the player to continue safely.");
            if (g_halted) break;
        }
        if (g_state_request) {
            g_state_request = false;
            save_state(g_options.save_state_path);
        }
        c.pc &= ~kUnwind;
        run_due_events();
        kernel::service(c);
        if (g_halted) break;
        if (c.pc == kIdle) {
            idle(c);
            continue;
        }
        if (g_trace_time) std::fprintf(stderr, "[time] %llu: on at %08X, budget %d\n", static_cast<unsigned long long>(now()), static_cast<unsigned>(c.pc), static_cast<int>(c.budget));
        if (c.budget <= 0) refill(c);
        dispatch(c, 0, 0);
    }
    const iop::aside::Hold hold;
    kernel::dump();
    iop::dump();
    sif::dump();
    if (const char *peek = std::getenv("PS2_PEEK")) {
        std::uint32_t at = 0, len = 0;
        if (std::sscanf(peek, "%x,%x", &at, &len) == 2)
            for (std::uint32_t i = 0; i < len; i += 16) {
                std::fprintf(stderr, "[peek] %08X:", at + i);
                for (std::uint32_t j = 0; j < 16 && i + j < len; j += 4) std::fprintf(stderr, " %08X", ld32(at + i + j));
                std::fprintf(stderr, "\n");
            }
    }
    if (const char *path = std::getenv("PS2_DUMP")) {
        if (std::FILE *f = std::fopen(path, "wb")) {
            std::fwrite(g_ram, 1, kRamSize, f);
            std::fwrite(iop::ram_ptr(0), 1, iop::kRamSize, f);
            std::fwrite(iop::spu2::ram(), 2, 1u << 20, f);
            std::fwrite(g_spr, 1, kScratchpadSize, f);
            std::fclose(f);
        }
    }
    gs::stats();
    ipu::stats();
    if (const char *path = std::getenv("PS2_DUMP_AUDIO")) iop::spu2::dump_audio(path);
    if (std::getenv("PS2_TRACE_SPU2")) iop::spu2::dump_voices();
    dmac::stats();
    gif::stats();
    vif::stats();
    std::fprintf(stderr, "[ee] stopped after %llu frames, %llu cycles: %s\n",
                 static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(now()), g_halt_reason.c_str());
    return 0;
}

bool display_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return gs::display(rgba, width, height); }
bool attach_window(const WindowTarget &t) { return gs::attach_window(static_cast<int>(t.kind), t.display, t.window, t.surface, t.selector, t.width, t.height); }
void resize_window(std::uint32_t width, std::uint32_t height) { gs::resize_window(width, height); }
bool present_frame() { return gs::present(); }
void init_graphics() { gs::init(); }
void start_render_thread() { gs::start_thread(); }
#ifdef PS2_VITA
void start_vu_thread() { gs::queue::vu().start(8u << 20); }
#else
void start_vu_thread() { gs::queue::vu().start(32u << 20); }
#endif

std::atomic<double> g_vu_idle_ms{0.0};

void flush_vu_thread() { sync_vu_thread(); }
double vu_thread_idle_ms() { return g_vu_idle_ms.load(); }
Waits waits() {
    Waits w;
    for (int i = 0; i < static_cast<int>(Why::count); ++i) {
        w.ms[i] = static_cast<double>(gs::queue::g_why_us[i].load(std::memory_order_relaxed)) / 1000.0;
        w.times[i] = gs::queue::g_why_times[i].load(std::memory_order_relaxed);
    }
    return w;
}
double thread_waited_ms(int role) { return gs::queue::waited_ms(static_cast<gs::queue::Role>(role)); }
std::uint64_t vu1_interpreted_calls() { return vu::interpreted_calls(); }

void run_vu_thread() {
    gs::queue::role() = gs::queue::Role::Vu;
    gs::queue::render().patient(32);
    gs::queue::Ring &in = gs::queue::vu();
    for (;;) {
        gs::queue::Header h;
        const std::uint8_t *payload = nullptr;
        while (in.peek(h, payload)) {
#ifdef PS2_GPU_VU
            if (h.type != gs::queue::kVif1Chain && h.type != gs::queue::kSendPicture) gpu_vu::flush();
#endif
            switch (h.type) {
            case gs::queue::kVif1: vif::transfer(1, payload, h.arg0); break;
#ifdef PS2_GPU_VU
            case gs::queue::kVif1Chain: dmac::walk_vif1_chain(payload); break;
            case gs::queue::kSendPicture: dmac::send_on(payload); break;
#endif
            case gs::queue::kVif1Write: vif::write(1, h.arg0, h.arg1); break;
            case gs::queue::kGif: gif::transfer(static_cast<int>(h.arg0), payload, h.arg1); break;
            case gs::queue::kPictureWanted: gs::queue::render().post(gs::queue::kPictureWanted, h.arg0, 0, nullptr, 0); break;
            case gs::queue::kGifRef: {
                std::uintptr_t at;
                std::memcpy(&at, payload, sizeof at);
                gif::transfer_image(static_cast<int>(h.arg0), reinterpret_cast<const std::uint8_t *>(at), h.arg1);
                break;
            }
            case gs::queue::kPath3Idle: gif::vif1_idle(); break;
            case gs::queue::kGifReset:
                gif::drop_held();
                gs::queue::render().post(gs::queue::kGifReset, h.arg0, h.arg1, payload, h.bytes);
                break;
            case gs::queue::kVuReset:
                vif::reset_vu_side();
                vu::reset();
                break;
            case gs::queue::kVuFence:
                g_vu_fence.fetch_add(1);
                gs::queue::notify(g_vu_fence);
                break;
            default:
                gs::queue::render().post(static_cast<gs::queue::Type>(h.type), h.arg0, h.arg1, payload, h.bytes);
                if (h.type == gs::queue::kPresent && h.arg0) {
#ifdef PS2_HW
                    gs::strips::picture_over();
                    models::picture_over();
#endif
                    PS2_SPAN_NEXT(g_vector, 31);
                }
                break;
            }
            in.pop(h);
        }
        gs::queue::render().announce();
        const auto start = std::chrono::steady_clock::now();
        in.wait_for_work(50);
        g_vu_idle_ms.store(g_vu_idle_ms.load() + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
}
void run_beside_thread() { beside::run_thread(); }
void run_side_thread() { side::run_thread(); }
static int g_painted = 0;
void run_sound_thread() { iop::spu2::run_thread(); }
void run_iop_thread() { iop::aside::run_thread(); }
IopCounts iop_counts() {
    const iop::aside::Counts c = iop::aside::take_counts();
    return {c.begun, c.in_place, c.held, c.waits, static_cast<double>(c.waited_us) / 1000.0};
}
void post_present(bool drawn) {
#ifdef PS2_HW
    if (g_painted && g_painted--) gs::look_again();
#endif
#ifdef PS2_GPU_VU
    if (dmac::empty_frame() || (beside::on_its_way() && !dmac::sent_some())) drawn = false;
    dmac::frame_over();
#endif
    gs::post_present(drawn);
}

Rendered render_pending(bool surface, const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> &copy,
                        const std::function<void()> &before_present, double budget_ms) {
    static std::vector<std::uint32_t> frame;
    return gs::render_pending([&](const gs::DisplayRegs &regs) {
        if (before_present) before_present();
        if (surface) {
            gs::present(regs);
            if (!copy) return;
        }
        std::uint32_t width = 0, height = 0;
        if (copy && gs::copy_frame(regs, frame, width, height)) copy(frame.data(), width, height);
    }, budget_ms);
}

#ifdef PS2_GPU_VU
void begin_frame(bool drawn) {
    dmac::picture_wanted(drawn);
    gs::queue::post(gs::queue::kPictureWanted, drawn, 0, nullptr, 0);
}
bool (*decide_picture)() = nullptr;
bool (*in_a_hurry)() = nullptr;
bool (*blank_is_due)() = nullptr;
void about_to_unpack(std::uint32_t object) {
    std::uint32_t from, to;
    std::memcpy(&from, g_ram + ((object + 28) & (kRamSize - 4)), 4);
    std::memcpy(&to, g_ram + ((object + 36) & (kRamSize - 4)), 4);
    if (to > from && to - from <= kRamSize) about_to_write(from, to - from);
}
void about_to_paint(const Cpu &c) {
    if (&c != &g_cpu) return beside::about_to_paint();
    g_painted = 5;
#ifdef PS2_HW
    gs::look_again();
#endif
}

void about_to_write([[maybe_unused]] std::uint32_t address, [[maybe_unused]] std::uint32_t bytes) {
#ifdef PS2_GPU_VU
    dmac::about_to_write(address, bytes);
#endif
}

bool leave_out_picture(const Cpu &c) {
    if (&c != &g_cpu) return false;
    bool yes = false;
    if (!beside::left_out_already(yes)) yes = decide_picture && !decide_picture();
    gs::between::decided(frame_count(), !yes);
    if (yes) dmac::leave_empty();
    else {
        if (side::g_sounds) side::join();
        beside::drawn_here();
    }
    return yes;
}
bool send_picture(std::uint32_t geometry, std::uint32_t textures) { return dmac::send_picture(geometry, textures); }
bool scene() { return dmac::scene(); }
bool pictures_waiting(std::uint32_t most) { return dmac::lists_waiting() > 1 || gs::presents_waiting() > most; }
#endif
void wait_render_work(int timeout_ms) { gs::queue::render().wait_for_work(timeout_ms); }
void write_memory_card() { iop::sio2::write_card(); }
void wake_render_thread() { gs::queue::render().wake(); }
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return gs::copy_frame(rgba, width, height); }

bool parse_press(const std::string &spec, Press &press) {
    static const char *const kNames[16] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                           "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
    const auto colon = spec.find(':');
    if (colon == std::string::npos) return false;
    press.frame = std::strtoull(spec.c_str(), nullptr, 10);
    std::string rest = spec.substr(colon + 1);
    press.frames = 6;
    const auto second = rest.find(':');
    if (second != std::string::npos) {
        press.frames = static_cast<std::uint32_t>(std::strtoul(rest.c_str() + second + 1, nullptr, 10));
        rest = rest.substr(0, second);
    }
    press.buttons = 0;
    press.stick = 0;
    static const char *const kStick[4] = {"lup", "ldown", "lleft", "lright"};
    std::size_t start = 0;
    while (start <= rest.size()) {
        const auto plus = rest.find('+', start);
        const std::string name = rest.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        int bit = -1;
        for (int i = 0; i < 16; ++i)
            if (name == kNames[i]) bit = i;
        int axis = -1;
        for (int i = 0; i < 4; ++i)
            if (name == kStick[i]) axis = i;
        if (bit < 0 && axis < 0) return false;
        if (bit >= 0) press.buttons |= static_cast<std::uint16_t>(1u << bit);
        else press.stick |= static_cast<std::uint8_t>(1u << axis);
        if (plus == std::string::npos) break;
        start = plus + 1;
    }
    return true;
}

bool load_patches(const std::string &path) {
    std::FILE *f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    unsigned place = 0, bytes = 0;
    unsigned long address = 0;
    unsigned long long value = 0;
    while (std::fscanf(f, "%u %lx %u %llx", &place, &address, &bytes, &value) == 4)
        g_options.patches.push_back({static_cast<std::uint8_t>(place), static_cast<std::uint8_t>(bytes), static_cast<std::uint32_t>(address), value});
    std::fclose(f);
    return true;
}

bool parse_axis(const std::string &spec, AxisPress &press) {
    static const char *const kNames[4] = {"rx", "ry", "lx", "ly"};
    std::size_t at = 0;
    const auto field = [&](std::string &out) {
        const auto colon = spec.find(':', at);
        if (colon == std::string::npos) return false;
        out = spec.substr(at, colon - at);
        at = colon + 1;
        return true;
    };
    std::string frame, axis, value;
    if (!field(frame) || !field(axis)) return false;
    const auto tail = spec.find(':', at);
    value = spec.substr(at, tail == std::string::npos ? std::string::npos : tail - at);
    press.frame = std::strtoull(frame.c_str(), nullptr, 10);
    press.axis = -1;
    for (int i = 0; i < 4; ++i)
        if (axis == kNames[i]) press.axis = i;
    if (press.axis < 0) return false;
    press.value = static_cast<std::uint8_t>(std::strtoul(value.c_str(), nullptr, 0));
    press.frames = 6;
    if (tail != std::string::npos) press.frames = static_cast<std::uint32_t>(std::strtoul(spec.c_str() + tail + 1, nullptr, 10));
    return press.frame || press.frames;
}

double gpu_busy_ms() { return gs::gpu_busy_ms(); }

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(void, ps2_browser_yield, (), {
    if (!Module.yieldPort) {
        const channel = new MessageChannel();
        Module.yieldWaiters = [];
        channel.port1.onmessage = () => Module.yieldWaiters.shift()();
        Module.yieldPort = channel.port2;
    }
    await new Promise((resolve) => { Module.yieldWaiters.push(resolve); Module.yieldPort.postMessage(0); });
});
void browser_yield() { ps2_browser_yield(); }
#else
void browser_yield() {}
#endif

std::uint64_t frames_run() { return g_frames; }
std::uint64_t primitives_drawn() { return gs::primitives_drawn(); }
void set_pad_buttons(std::uint16_t pressed, int pad) { iop::sio2::set_buttons(pad, pressed); }
void set_pad_axis(int axis, std::uint8_t value, int pad) { iop::sio2::set_axis(pad, axis, value); }
void set_pad_pressure(int button, std::uint8_t value, int pad) { iop::sio2::set_pressure(pad, button, value); }
void set_pad_connected(int pad, bool connected) { iop::sio2::set_connected(pad, connected); }
std::uint16_t pad_rumble(int pad) { return iop::sio2::rumble(pad); }
void set_audio_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { iop::spu2::set_sink(std::move(sink)); }

}
