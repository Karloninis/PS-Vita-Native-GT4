#include "timeline.hpp"
#include "font.h"
#include "note.hpp"
#include "console.hpp"
#include "fast_gxm.hpp"
#include "profile.hpp"
#include "stretch.hpp"

#include "beside.hpp"
#include "dmac.hpp"
#include "side.hpp"
#include "gs/between.hpp"
#include "gs/fast.hpp"
#include "gs/models.hpp"
#include "gs/planner.hpp"
#include "gs/queue.hpp"
#include "spans.hpp"
#include "ps2/disc.hpp"
#include "ps2/fast_float.hpp"
#include "ps2/memory.hpp"
#include "ps2/generated.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <arm_neon.h>
#include <psp2/apputil.h>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/system_param.h>
#include <vita2d.h>
#include <zlib.h>

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <reent.h>
#include <stdexcept>
#include <string>
#include <vector>

int _newlib_heap_size_user = 96 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 1024 * 1024;

void register_generated_code();
void register_generated_vu();
void register_generated_vu0();
void register_iop_code() __attribute__((weak));
extern "C" std::uint32_t ps2_lost[3];

namespace {

char g_log_text[256 << 10];
std::uint32_t g_log_to = 0, g_log_from = 0;
std::atomic_flag g_log_busy = ATOMIC_FLAG_INIT;
std::atomic<bool> g_log_thread{false};
SceUID g_log_wake = -1, g_log_file = -1;

struct LogHold {
    LogHold() {
        for (int k = 0; g_log_busy.test_and_set(std::memory_order_acquire); ++k)
            if (k > 200) sceKernelDelayThread(50);
    }
    ~LogHold() { g_log_busy.clear(std::memory_order_release); }
};

void write_log() {
    static std::atomic_flag writing = ATOMIC_FLAG_INIT;
    if (writing.test_and_set(std::memory_order_acquire)) return;
    static char part[16 << 10];
    for (bool some = false;;) {
        std::uint32_t n;
        {
            const LogHold hold;
            n = std::min<std::uint32_t>(g_log_to - g_log_from, sizeof part);
            for (std::uint32_t k = 0; k < n; ++k) part[k] = g_log_text[(g_log_from + k) % sizeof g_log_text];
            g_log_from += n;
        }
        if (!n) {
            if (some && g_log_file >= 0) sceIoSyncByFd(g_log_file, 0);
            break;
        }
        if (g_log_file >= 0) sceIoWrite(g_log_file, part, n);
        some = true;
    }
    writing.clear(std::memory_order_release);
}

void say(const char *what, std::size_t bytes) {
    {
        const LogHold hold;
        for (std::size_t k = 0; k < bytes; ++k) g_log_text[(g_log_to + k) % sizeof g_log_text] = what[k];
        g_log_to += bytes;
        if (g_log_to - g_log_from > sizeof g_log_text) g_log_from = g_log_to - sizeof g_log_text;
    }
    if (g_log_thread.load()) sceKernelSignalSema(g_log_wake, 1);
    else write_log();
}

}

extern "C" _ssize_t __real__write_r(struct _reent *r, int file, const void *data, std::size_t bytes);
extern "C" _ssize_t __wrap__write_r(struct _reent *r, int file, const void *data, std::size_t bytes) {
    if (file != 1 && file != 2) return __real__write_r(r, file, data, bytes);
    say(static_cast<const char *>(data), bytes);
    return static_cast<_ssize_t>(bytes);
}

void note(const char *format, ...) {
    char line[900];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(line, sizeof line - 1, format, args);
    va_end(args);
    std::size_t bytes = static_cast<std::size_t>(std::clamp<int>(n, 0, sizeof line - 2));
    line[bytes++] = '\n';
    say(line, bytes);
}

double now_ms() { return static_cast<double>(sceKernelGetProcessTimeWide()) / 1000.0; }

namespace {

constexpr const char *kFolder = "ux0:data/gt4vita";

std::atomic<bool> g_quit{false};
std::atomic<bool> g_overlay{false};
std::atomic<std::uint64_t> g_frames{0};
std::atomic<float> g_speed{0};
float g_busy[3] = {};
float g_rate = 0;
float g_rate_extra = 0;
bool g_fast = false;
bool g_split = false;
bool g_leave_out = true;
std::atomic<std::uint32_t> g_pictures{0};
std::atomic<std::uint32_t> g_extra{0};
std::atomic<bool> g_between{false};
std::atomic<bool> g_between_wanted{true};
std::atomic<double> g_extra_ms{0};
std::atomic<double> g_showing{0};
std::atomic<float> g_cost[2];
std::atomic<int> g_rate_chosen{1};
std::atomic<float> g_estimate{0};
std::string g_message;

std::string find_iso() {
    std::string found;
    const SceUID dir = sceIoDopen(kFolder);
    if (dir < 0) return found;
    SceIoDirent e{};
    while (sceIoDread(dir, &e) > 0) {
        std::string name = e.d_name;
        if (name.size() > 4) {
            std::string end = name.substr(name.size() - 4);
            for (char &c : end) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (end == ".iso" && (found.empty() || name < found)) found = name;
        }
        e = {};
    }
    sceIoDclose(dir);
    return found;
}

constexpr std::uint64_t kPiece = 52428800;
bool open_pieces() {
    static std::vector<SceUID> files;
    std::uint64_t size = 0;
    for (unsigned i = 0;; ++i) {
        char path[96];
        std::snprintf(path, sizeof path, "%s/pieces/%03u.bin", kFolder, i);
        const SceUID file = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (file < 0) break;
        const SceOff length = sceIoLseek(file, 0, SCE_SEEK_END);
        files.push_back(file);
        size += static_cast<std::uint64_t>(length);
        if (length != static_cast<SceOff>(kPiece)) break;
    }
    if (files.empty()) return false;
    note("disc in %u pieces, %llu bytes", static_cast<unsigned>(files.size()), static_cast<unsigned long long>(size));
    return ps2::disc::open("pieces", size, [size](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        std::size_t done = 0;
        while (done < bytes && offset + done < size) {
            const std::uint64_t at = offset + done, within = at % kPiece;
            const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(bytes - done, kPiece - within));
            const int got = sceIoPread(files[static_cast<std::size_t>(at / kPiece)], static_cast<char *>(out) + done, static_cast<SceSize>(want), static_cast<SceOff>(within));
            if (got <= 0) break;
            done += static_cast<std::size_t>(got);
        }
        return done;
    });
}

bool open_disc(const std::string &name) {
    const std::string path = std::string(kFolder) + "/" + name;
    const SceUID file = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (file < 0) return false;
    const SceOff size = sceIoLseek(file, 0, SCE_SEEK_END);
    if (size <= 0) return false;
    return ps2::disc::open(name, static_cast<std::uint64_t>(size), [file](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        const int got = sceIoPread(file, out, static_cast<SceSize>(bytes), static_cast<SceOff>(offset));
        return got > 0 ? static_cast<std::size_t>(got) : 0;
    });
}

std::vector<std::uint8_t> disc_file(const char *path) {
    const auto entry = ps2::disc::find(path);
    if (!entry || entry->directory) return {};
    std::vector<std::uint8_t> data((entry->size + 2047u) / 2048u * 2048u);
    if (!ps2::disc::read(entry->sector, static_cast<std::uint32_t>(data.size() / 2048u), data.data())) return {};
    data.resize(entry->size);
    return data;
}

bool load_core(std::uint32_t &entry) {
    const std::vector<std::uint8_t> packed = disc_file("CORE.GT4");
    note("CORE.GT4: %u bytes", static_cast<unsigned>(packed.size()));
    if (packed.size() < 64) return false;
    std::uint32_t size;
    std::memcpy(&size, packed.data() + 2, 4);
    if (size > 32u << 20) return false;
    std::vector<std::uint8_t> image(size);
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return false;
    z.next_in = const_cast<Bytef *>(packed.data() + 6);
    z.avail_in = static_cast<uInt>(packed.size() - 6);
    z.next_out = image.data();
    z.avail_out = size;
    inflate(&z, Z_FINISH);
    const bool whole = z.total_out == size;
    note("unpacked to %u of %u bytes", static_cast<unsigned>(z.total_out), static_cast<unsigned>(size));
    inflateEnd(&z);
    if (!whole) return false;
    std::size_t at = 0;
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, image.data() + o, 2); return v; };
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, image.data() + o, 4); return v; };
    for (int i = 0; i < 2; ++i) at += 2u + u16(at);
    const std::uint32_t count = u32(at);
    entry = u32(at + 4);
    at += 8;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t address = u32(at), bytes = u32(at + 4);
        if (at + 8 + bytes > image.size() || (address & 0x1FFFFFFFu) + bytes > 32u << 20) return false;
        std::memcpy(ps2::g_ram + (address & 0x1FFFFFFFu), image.data() + at + 8, bytes);
        at += 8u + bytes;
    }
    return true;
}

constexpr std::uint32_t kRing = 16384;
std::int16_t g_ring[kRing * 2];
std::atomic<std::uint32_t> g_written{0}, g_played{0};

void hear(const std::int16_t *samples, std::size_t frames) {
    std::uint32_t at = g_written.load(std::memory_order_relaxed);
    if (at + frames - g_played.load(std::memory_order_acquire) > kRing - stretch::Player::kKept) return;
    for (std::size_t i = 0; i < frames; ++i, ++at) {
        g_ring[(at % kRing) * 2] = samples[i * 2];
        g_ring[(at % kRing) * 2 + 1] = samples[i * 2 + 1];
    }
    g_written.store(at, std::memory_order_release);
}

std::atomic<std::uint32_t> g_repeated{0}, g_skipped{0}, g_silent{0};

void note_stack(const char *name);
int sound_thread(SceSize, void *) {
    note_stack("sound");
    constexpr std::uint32_t kGrain = 512;
    const int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, kGrain, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) return 0;
    static std::int16_t grain[2][kGrain * 2];
    static stretch::Player player;
    for (int turn = 0; !g_quit.load(); turn ^= 1) {
        std::uint32_t at = g_played.load(std::memory_order_relaxed);
        player.play(g_ring, kRing, at, g_written.load(std::memory_order_acquire), grain[turn], kGrain);
        g_played.store(at, std::memory_order_release);
        g_repeated.store(player.counts.repeated);
        g_skipped.store(player.counts.left_out);
        g_silent.store(player.counts.silent);
        sceAudioOutOutput(port, grain[turn]);
    }
    sceAudioOutReleasePort(port);
    return 0;
}

std::atomic<int> g_first{-1};
void read_pad(const SceCtrlData &pad) {
    if (g_first.load() >= 0) return;
    static const struct { unsigned vita; int ps2; } kMap[] = {
        {SCE_CTRL_SELECT, 0}, {SCE_CTRL_START, 3}, {SCE_CTRL_UP, 4}, {SCE_CTRL_RIGHT, 5}, {SCE_CTRL_DOWN, 6}, {SCE_CTRL_LEFT, 7},
        {SCE_CTRL_LTRIGGER, 10}, {SCE_CTRL_RTRIGGER, 11}, {SCE_CTRL_TRIANGLE, 12}, {SCE_CTRL_CIRCLE, 13}, {SCE_CTRL_CROSS, 14}, {SCE_CTRL_SQUARE, 15}};
    std::uint16_t buttons = 0;
    for (const auto &m : kMap)
        if (pad.buttons & m.vita) buttons |= static_cast<std::uint16_t>(1u << m.ps2);
    ps2::set_pad_buttons(buttons);
    ps2::set_pad_axis(0, pad.rx);
    ps2::set_pad_axis(1, pad.ry);
    ps2::set_pad_axis(2, pad.lx);
    ps2::set_pad_axis(3, pad.ly);
}

void place(int core, int priority) {
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x10000 << core);
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100 + priority);
}

struct Known {
    const char *name;
    SceUID id;
    std::uint64_t us;
    std::uint32_t by_system, by_threads, moved;
} g_known[16];
std::atomic<int> g_known_many{0};
void note_stack(const char *name) { note("%s: thread %08X, its stack from %p down", name, static_cast<unsigned>(sceKernelGetThreadId()), __builtin_frame_address(0)); }
void known(const char *name) {
    const int k = g_known_many.fetch_add(1);
    if (k < 16) g_known[k] = {name, sceKernelGetThreadId(), 0, 0, 0, 0};
}
void note_threads(double frames) {
    char line[860];
    int n = 0;
    for (int k = 0; k < std::min(g_known_many.load(), 16) && n < 780; ++k) {
        Known &t = g_known[k];
        if (!t.name) continue;
        SceKernelThreadInfo info{};
        info.size = sizeof info;
        if (sceKernelGetThreadInfo(t.id, &info) < 0) continue;
        n += std::snprintf(line + n, sizeof line - n, "%s%s %.1f (%.1f, %.1f, %.1f)", n ? ", " : "", t.name, static_cast<double>(info.runClocks - t.us) / 1000.0 / frames, static_cast<double>(info.threadPreemptCount - t.by_threads) / frames, static_cast<double>(info.intrPreemptCount - t.by_system) / frames, static_cast<double>(info.changeCpuCount - t.moved) / frames);
        t.us = info.runClocks, t.by_system = info.intrPreemptCount, t.by_threads = info.threadPreemptCount, t.moved = info.changeCpuCount;
    }
    if (n) note("  threads, ms per frame (times: room for another one, for an interrupt, to another processor): %s", line);
}
int g_side = 1;
bool g_beside = false;
void place_aside(int priority) {
    place(g_side, priority);
    if (g_beside && g_side == 3) sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x20000 | 0x40000);
}
std::atomic<int> g_cars_core{1};
std::atomic<std::uint32_t> g_rests_until{0};
std::atomic<std::uint32_t> g_room_found[2][5];
void find_room(ps2::gs::queue::Role role) {
    using ps2::gs::queue::Role;
    const bool chip = role == Role::Sound;
    const auto works = [](Role r) { return ps2::gs::queue::g_at_work[static_cast<int>(r)].load(std::memory_order_relaxed); };
    const auto room = [&](int core) {
        switch (core) {
        case 0: return !works(Role::Emulation) || static_cast<std::int32_t>(g_rests_until.load(std::memory_order_relaxed) - sceKernelGetProcessTimeLow()) > (chip ? 2200 : 900);
        case 1: return !works(Role::Vu) && !(g_cars_core.load(std::memory_order_relaxed) == 1 && works(Role::Side));
        default: return !works(Role::Beside) && !works(Role::Film) && !(g_cars_core.load(std::memory_order_relaxed) == 3 && works(Role::Side));
        }
    };
    static constexpr int kOrder[3] = {0, 3, 1};
    static int where[2] = {-1, -1};
    int core = 0;
    bool found = false;
    for (const int c : kOrder)
        if (room(c)) {
            core = c, found = true;
            break;
        }
    g_room_found[chip][found ? core : 4].fetch_add(1, std::memory_order_relaxed);
    if (where[chip] == core) return;
    where[chip] = core;
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x10000 << core);
}
SceUID g_cars_thread = -1;
std::atomic<unsigned> g_cars_moved{0}, g_cars_aside{0};
void place_cars(double now) {
    static double from = 0, was[2] = {};
    const double waited[2] = {ps2::thread_waited_ms(static_cast<int>(ps2::gs::queue::Role::Vu)), ps2::thread_waited_ms(static_cast<int>(ps2::gs::queue::Role::Beside))};
    const double took = now - from;
    if (from > 0 && took > 100 && took < 2000 && g_cars_thread >= 0 && g_beside && g_side == 3) {
        const double vu = 1.0 - (waited[0] - was[0]) / took, beside = 1.0 - (waited[1] - was[1]) / took;
        const int core = g_cars_core.load();
        const int better = core == 1 ? (vu > 0.78 && beside + 0.2 < vu ? 3 : 1) : (vu < 0.5 || (beside > 0.85 && vu + 0.15 < beside) ? 1 : 3);
        if (better != core && sceKernelChangeThreadCpuAffinityMask(g_cars_thread, 0x10000 << better) >= 0) g_cars_core.store(better), g_cars_moved.fetch_add(1);
    }
    from = now;
    for (int k = 0; k < 2; ++k) was[k] = waited[k];
}
int core_now() {
    SceKernelThreadInfo info{};
    info.size = sizeof info;
    return sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0 ? -1 : info.currentCpuId;
}

int g_left_out = 0;
int g_every = 1;
unsigned g_eighths = 8;
std::uint64_t g_asked = 0;
double g_next_due = 0;
double g_behind = 0;
unsigned g_gaps = 0;
std::atomic<unsigned> g_gaps_seen{0};
std::atomic<unsigned> g_flips_sent{0}, g_flips_done{0};
std::atomic<bool> g_flip_waited{false};
std::atomic<std::uint32_t> g_frame_seen{0};
std::atomic<unsigned> g_too_far{0};
std::atomic<unsigned> g_drew_less{0};
std::atomic<bool> g_racing{false};
unsigned g_late = 0, g_turns = 0;
bool g_built = true;

bool line_full() { return g_flips_sent.load() - g_flips_done.load() >= 3 && g_flip_waited.load(); }

bool behind() {
    if (!g_fast || !g_leave_out || g_left_out >= 5) return false;
    if (g_left_out + 1 < g_every) return true;
    ++g_turns;
    const bool race = ps2::beside::build_ms() > 0;
    if (g_every == 1 && !g_left_out && g_behind > 5.0 && race) return ++g_gaps, true;
    if (race && g_between.load() && g_left_out >= g_every && g_behind < 8.0) return false;
    if (line_full()) return false;
    const auto ahead = static_cast<std::int32_t>(static_cast<std::uint32_t>(ps2::frame_count()) - g_frame_seen.load());
    const bool far = race && g_every == 1 && ahead < 30 && (ahead >= 6 || (ahead >= 4 && !g_flip_waited.load()));
    if (!far && !ps2::pictures_waiting(1)) return false;
    if (far) g_too_far.fetch_add(1, std::memory_order_relaxed);
    ++g_late;
    if (g_every == 1 && race) ++g_gaps;
    return true;
}

bool build_picture() {
    g_asked = ps2::frame_count();
    const bool build = !behind();
    g_left_out = build ? 0 : g_left_out + 1;
    g_built = build;
    return build;
}

void choose_rate(double now, double busy, double lag) {
    static double cost[2] = {}, from = 0, waited[2] = {};
    static unsigned count[2] = {}, calm = 0;
    static std::uint32_t pictures = 0;
    static bool from_below = false;
    static float steady[2] = {12.0f, 18.0f};
    constexpr unsigned kPatience = 6, kMostPatience = 24;
    static unsigned patience = kPatience, since = 100, late = 0;
    static unsigned quiet = 0, hard = 0;
    const gxm::Work work = gxm::gpu_work();
    const float small = g_every == 1 ? work.small : work.small * 0.55f;
    const auto with = [&work, small](unsigned eighths) { return work.rest + small + work.large * gxm::Work::share(static_cast<float>(eighths) / 8.0f); };
    const float beside = ps2::beside::build_ms();
    const auto twice = [&work, &with](unsigned eighths) { return with(eighths) + work.rest + work.large * gxm::Work::share(static_cast<float>(eighths) / 8.0f) + 1.2f; };
    const auto fits = [&with, &twice, beside](int blanks) {
        if (blanks == 2 && beside > 0 && g_split)
            for (unsigned e = 8; e >= 5; --e)
                if (twice(e) < 2 * 16.68f - 2.4f) return e;
        for (unsigned e = 8; e >= 6; --e)
            if (with(e) < static_cast<float>(blanks) * 16.68f - 1.7f) return e;
        return 0u;
    };
    static struct { unsigned frames; double busy, worst; ps2::beside::Totals from; float each[24]; } trial{};
    if (g_every == 1 && beside > 0) {
        if (!trial.frames) trial.from = ps2::beside::totals();
        if (trial.frames < 24) trial.each[trial.frames] = static_cast<float>(busy);
        ++trial.frames, trial.busy += busy, trial.worst = std::max(trial.worst, busy);
        if (trial.frames == 3 && g_overlay.load()) ps2::timeline::record(4);
    } else if (trial.frames) {
        const ps2::beside::Totals t = ps2::beside::totals();
        const double n = std::max(1u, t.pictures - trial.from.pictures);
        if (trial.frames > 2 && g_overlay.load()) note("a picture for every frame of the race: %u frames like that, %.1f ms each for the game's thread, at most %.1f; of those waiting for the picture %.1f, handing over %.1f; a picture took %.1f; it was thought to take %.1f", trial.frames, trial.busy / trial.frames, trial.worst, (t.waited_ms - trial.from.waited_ms) / n, (t.over_ms - trial.from.over_ms) / n, static_cast<double>(beside), static_cast<double>(g_estimate.load()));
        if (trial.frames > 2 && g_overlay.load()) {
            std::string s;
            for (unsigned k = 0; k < std::min(trial.frames, 24u); ++k) s += " " + std::to_string(static_cast<int>(trial.each[k] * 10)).insert(trial.each[k] >= 1 ? std::to_string(static_cast<int>(trial.each[k] * 10)).size() - 1 : 0, ".");
            note("  its frames, ms:%s", s.c_str());
        }
        trial = {};
    }
    const bool race = beside > 0;
    g_racing.store(race);
    static int slow = 0;
    slow = g_every == 1 && race ? std::clamp(slow + (busy > 17.0 ? 1 : -1), 0, 60) : 0;
    if (slow >= 40 && lag > 30.0) {
        patience = since < 60 && from_below ? std::min(patience * 2, 8u) : 2;
        g_every = 2, calm = late = since = hard = 0, from_below = false, slow = 0;
        g_rate_chosen.store(g_every);
    }
    static unsigned frames = 0;
    if (race && ++frames % 15 == 0) place_cars(now);
    if (g_cars_core.load() == 3) g_cars_aside.fetch_add(1);
    const int kind = g_built;
    cost[kind] += std::min(busy, 60.0);
    ++count[kind];
    if (count[0] + count[1] < 30) return;
    static unsigned blocks = 0;
    if (beside > 0 && g_every > 1 && ++blocks % 50 == 12 && g_overlay.load()) ps2::timeline::record(4);
    for (int k = 0; k < 2; ++k)
        if (count[k]) steady[k] += (static_cast<float>(cost[k] / count[k]) - steady[k]) * 0.5f;
    if (steady[1] < steady[0]) steady[1] = steady[0];
    const double w[2] = {ps2::thread_waited_ms(1), ps2::thread_waited_ms(2) + (g_split ? g_extra_ms.load() : g_showing.load())};
    const std::uint32_t made = g_pictures.load() - pictures;
    int needed = 1;
    if (from > 0 && made >= 3) {
        for (int k = 0; k < 2; ++k) {
            const double each = (now - from - (w[k] - waited[k])) / made;
            while (needed < 4 && each > (race && needed == 1 ? 27.0 : needed * 15.8)) ++needed;
        }
        while (needed < 3 && (steady[1] + static_cast<float>(needed - 1) * steady[0]) / static_cast<float>(needed) > (race && needed == 1 ? 22.0f : 17.2f)) ++needed;
        while (needed < 4 && with(6) > static_cast<float>(needed) * 16.68f - 0.6f) ++needed;
        const bool often = race && g_every == 1 ? g_gaps * 9 > g_turns * 4 : g_late * 4 > g_turns;
        late = g_turns >= 4 && often && since >= 2 ? late + 1 : 0;
        if (late >= 2 && g_every == 1) needed = 2;
        const int fewer = g_every - 1;
        const float each_frame = fewer == 1 && beside > 0 ? std::max(std::max(steady[0], steady[1]) + 1.6f, beside + 1.5f) : (steady[1] + static_cast<float>(fewer - 1) * steady[0]) / static_cast<float>(std::max(fewer, 1));
        bool spare = fewer >= 1 && needed <= fewer && each_frame < (fewer != 1 ? 16.4f : race ? 17.5f : 14.5f) && fits(fewer);
        g_estimate.store(each_frame);
        double longest = 0;
        for (int k = 0; k < 2; ++k) longest = std::max(longest, (now - from - (w[k] - waited[k])) / made);
        spare &= longest < (race && fewer == 1 ? 23.0 : fewer * (fewer == 1 ? 13.8 : 15.4));
        const bool plenty = spare && fewer == 1 && each_frame < 13.2f && longest < 12.0 && with(8) < 12.5f;
        const bool tried = since < 60;
        ++since;
        static unsigned easy = 0;
        const bool less = ps2::models::draws_less();
        if (!race) easy = 0, ps2::models::draw_less(false);
        else if (!less && (g_every > 1 || g_gaps + g_late >= 2 || longest > 15.2)) easy = 0, ps2::models::draw_less(true);
        else if (less) {
            easy = g_every == 1 && !g_gaps && !g_late && longest < 12.2 ? easy + 1 : 0;
            if (easy >= 6) ps2::models::draw_less(false);
        }
        g_drew_less.fetch_add(ps2::models::draws_less());
        hard = needed > g_every ? hard + 1 : 0;
        if (hard >= (g_every == 1 ? 2u : 5u)) {
            patience = tried && from_below ? std::min(patience * 2, race ? 8u : kMostPatience) : g_every == 1 ? race ? 2 : kPatience : 3;
            ++g_every, calm = late = since = hard = 0, from_below = false;
        } else if (spare && ++calm >= (g_every > 2 ? 2u : plenty ? std::min(patience, 4u) : patience)) --g_every, calm = late = since = hard = 0, from_below = true;
        else if (!spare) calm = 0;
        const unsigned now_fits = std::max(fits(g_every), 6u - (g_every > 1));
        if (since == 0 || with(g_eighths) > static_cast<float>(g_every) * 16.68f - 0.8f) g_eighths = now_fits, quiet = 0;
        else if (now_fits <= g_eighths) quiet = 0;
        else if (++quiet >= 6) ++g_eighths, quiet = 0;
        ps2::gs::fast::draw_lines(g_side == 3 ? g_eighths : 4);
        ps2::gs::fast::rest_small(g_every == 1 ? 2 : 1);
    }
    static unsigned resting = 0, rests = 2, good = 0;
    static bool on = false;
    const bool behind_now = on && g_every == 2 && since >= 2 && g_turns >= 4 && g_late * 4 > g_turns;
    if (behind_now) resting = rests, rests = std::min(rests * 2, 6u), good = 0;
    else if (resting) --resting;
    else if (++good >= 20) rests = 2;
    on = g_between_wanted.load() && g_split && race && (g_every == 1 || (g_every == 2 && !resting && (g_side != 3 || twice(g_eighths) < 2 * 16.68f - (on ? 1.5f : 3.0f))));
    g_between.store(on);
    if (behind_now) note("pictures come late (%u of %u): none in between for %u half seconds", g_late, g_turns, resting);
    ps2::gs::fast::keep_pictures(g_between.load());
    g_cost[0].store(steady[0]);
    g_cost[1].store(steady[1]);
    g_rate_chosen.store(g_every);
    for (int k = 0; k < 2; ++k) cost[k] = 0, count[k] = 0, waited[k] = w[k];
    g_gaps_seen.fetch_add(g_gaps);
    g_late = g_turns = g_gaps = 0;
    pictures = g_pictures.load();
    from = now;
}

std::atomic<bool> g_card_waits{false};
char g_driver[11] = "Driver";

bool ready_card(std::uint8_t *card, std::size_t bytes) {
    const SceUID f = sceIoOpen("app0:card.ps2", SCE_O_RDONLY, 0);
    std::size_t got = 0;
    while (f >= 0 && got < bytes) {
        const int n = sceIoRead(f, card + got, std::min<std::size_t>(bytes - got, 256 << 10));
        if (n <= 0) break;
        got += static_cast<std::size_t>(n);
    }
    if (f >= 0) sceIoClose(f);
    if (got == bytes) {
        g_first.store(static_cast<int>(ps2::First::on_its_way));
        return true;
    }
    note("the empty memory card cannot be read: %u bytes", static_cast<unsigned>(got));
    std::memset(card, 0xFF, bytes);
    return false;
}
void find_driver() {
    SceAppUtilInitParam init{};
    SceAppUtilBootParam boot{};
    sceAppUtilInit(&init, &boot);
    SceChar8 name[SCE_SYSTEM_PARAM_USERNAME_MAXSIZE + 1] = {};
    if (sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, name, sizeof name - 1) < 0) return;
    char good[sizeof g_driver] = {};
    std::size_t n = 0;
    for (const SceChar8 *c = name; *c && n + 1 < sizeof good; ++c)
        if ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z')) good[n++] = static_cast<char>(*c);
    if (n) std::memcpy(g_driver, good, sizeof good);
}

void frame_over() {
    static bool drawn = true;
    static double due = 0, woke = 0, waited = 0;
    g_frames = ps2::frame_count();
    profile::mark(g_frames.load());
    ps2::post_present(drawn);
    if (g_quit.load()) ps2::halt("closed");
    ps2::name_driver(g_driver);
    if (g_first.load() >= 0) {
        std::uint16_t buttons = 0;
        const ps2::First first = ps2::first_start(buttons);
        ps2::set_pad_buttons(buttons);
        g_first.store(first == ps2::First::over ? -1 : static_cast<int>(first));
    }
    const double now = now_ms();
    {
        const ps2::Waits w = ps2::waits();
        const double all = w.ms[0] + w.ms[1] + w.ms[2] + w.ms[3];
        const double busy = now - woke - (all - waited);
        if (woke > 0) choose_rate(now, busy, now - due);
        waited = all;
    }
    if (due == 0 || now > due + 60.0) due = due == 0 ? now : now - 60.0;
    due += 1000.0 / 59.94;
    g_next_due = due + 1000.0 / 59.94;
    g_behind = std::max(0.0, now - due);
    if (due - now > 1.5) {
        PS2_SPAN(g_main, kResting);
        const auto rest = static_cast<SceUInt>((due - now - 0.5) * 1000.0);
        g_rests_until.store(sceKernelGetProcessTimeLow() + rest, std::memory_order_relaxed);
        sceKernelDelayThread(rest);
    }
    woke = now_ms();
    const bool asks = g_frames.load() - g_asked <= 3;
    const bool draw = asks || !ps2::scene() || !behind();
    if (!asks) g_left_out = draw ? 0 : g_left_out + 1, g_built = draw;
    if (g_fast && draw != drawn) ps2::begin_frame(draw);
    drawn = draw;
}

bool in_a_hurry() { return g_fast && ps2::frame_count() - g_asked <= 1 && now_ms() > g_next_due - 1.0; }
bool blank_is_due() { return g_fast && now_ms() > g_next_due - 0.5; }

void *ps2_thread(void *) {
    note_stack("game");
    place(0, -10);
    known("game");
    profile::here(0);
    ps2::fast_float_mode();
    register_generated_code();
    register_generated_vu();
    register_generated_vu0();
    if (register_iop_code) register_iop_code();
    ps2::decide_picture = build_picture;
    ps2::in_a_hurry = in_a_hurry;
    ps2::blank_is_due = blank_is_due;
    ps2::timeline::g_core = core_now;
    ps2::g_options.pal = false;
    ps2::g_options.interpret = true;
    ps2::g_options.memcard_path = std::string(kFolder) + "/card.ps2";
    ps2::g_options.new_card = ready_card;
    ps2::g_options.on_memcard_changed = [] {
        g_card_waits.store(true);
        sceKernelSignalSema(g_log_wake, 1);
    };
    find_driver();
    ps2::g_options.misses_path = std::string(kFolder) + "/misses.txt";
    ps2::g_options.on_vblank = frame_over;
    ps2::set_audio_sink(hear);
    std::uint32_t entry = 0;
#ifdef GAME_ELF
    if (!ps2::load_elf(GAME_ELF, entry)) g_message = "cannot load the program";
    const std::vector<std::string> args{"test.elf"};
#else
    const std::string iso = find_iso();
    const std::vector<std::string> args{"cdrom0:\\SCUS_973.28;1"};
    if (iso.empty() && !open_pieces()) g_message = "No .iso found. Put your GT4 .iso into ux0:data/gt4vita";
    else if (!iso.empty() && !open_disc(iso)) g_message = "Cannot open " + iso;
    else if (!load_core(entry)) g_message = iso + " has no readable CORE.GT4: is it Gran Turismo 4?";
#endif
    if (!g_message.empty()) {
        note("%s", g_message.c_str());
        return nullptr;
    }
    note("starting at %08X", static_cast<unsigned>(entry));
#ifndef GAME_ELF
    ps2::real_constants();
#endif
    ps2::boot(entry, args);
    ps2::run();
    g_message = "The game stopped: " + ps2::halt_reason();
    note("%s", g_message.c_str());
    return nullptr;
}

void *vu_thread(void *) {
    note_stack("vector unit");
    place(1, -10);
    known("vector unit");
    profile::here(1);
    ps2::run_vu_thread();
    return nullptr;
}

void *film_thread(void *) {
    note_stack("films");
    place(g_side, -12);
    ps2::ipu::film::run_thread();
    return nullptr;
}

void *disc_thread(void *) {
    note_stack("disc");
    place(g_side, -14);
    ps2::disc::run_thread();
    return nullptr;
}

void *second_thread(void *) {
    note_stack("second processor");
    place_aside(-15);
    known("second processor");
    ps2::run_iop_thread();
    return nullptr;
}

void *chip_thread(void *) {
    note_stack("sound chip");
    place_aside(-13);
    known("sound chip");
    ps2::run_sound_thread();
    return nullptr;
}

void *beside_thread(void *) {
    note_stack("pictures beside");
    place(g_side, -8);
    known("pictures beside");
    ps2::fast_float_mode();
    ps2::run_beside_thread();
    return nullptr;
}

void *side_thread(void *) {
    note_stack("cars");
    g_cars_thread = sceKernelGetThreadId();
    place(1, -16);
    known("cars");
    ps2::fast_float_mode();
    ps2::run_side_thread();
    return nullptr;
}

bool start(void *(*entry)(void *), std::size_t stack) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
    pthread_t id;
    return pthread_create(&id, &attr, entry, nullptr) == 0;
}

bool start_beside() {
    if (g_side != 3 && !console::emulated()) return false;
    SceUID ids[2];
    void *places[2] = {};
    for (int k = 0; k < 2; ++k) {
        ids[k] = sceKernelAllocMemBlock("beside", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, static_cast<SceSize>(ps2::beside::kMemoryNeeded[k]), nullptr);
        if (ids[k] >= 0 && sceKernelGetMemBlockBase(ids[k], &places[k]) >= 0) continue;
        note("no memory for pictures beside the game: %08X", static_cast<unsigned>(ids[k]));
        for (int i = 0; i <= k; ++i)
            if (ids[i] >= 0) sceKernelFreeMemBlock(ids[i]);
        return false;
    }
    ps2::beside::start(places[0], places[1]);
    return start(beside_thread, 1024 * 1024);
}

vita2d_texture *g_font, *g_picture[3];
int g_turn = 0;
std::uint32_t g_width = 0, g_height = 0;

void load_font() {
    g_font = vita2d_create_empty_texture_format(static_cast<unsigned>(font_small.width), static_cast<unsigned>(font_small.height), SCE_GXM_TEXTURE_FORMAT_U8_R111);
    auto *to = static_cast<unsigned char *>(vita2d_texture_get_datap(g_font));
    const unsigned stride = vita2d_texture_get_stride(g_font);
    for (int y = 0; y < font_small.height; ++y) std::memcpy(to + static_cast<unsigned>(y) * stride, font_small_pixels + y * font_small.width, static_cast<std::size_t>(font_small.width));
}

void text(int x, int y, unsigned color, const std::string &s) {
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        const Glyph &g = font_small.glyph[c < 32 || c > 126 ? 0 : c - 32];
        if (g.w) vita2d_draw_texture_tint_part(g_font, static_cast<float>(x + g.left), static_cast<float>(y + g.top), g.x, g.y, g.w, g.h, color);
        x += g.advance;
    }
}

void take_picture(const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height) {
    g_turn = (g_turn + 1) % 3;
    vita2d_texture *t = g_picture[g_turn];
    auto *to = static_cast<std::uint32_t *>(vita2d_texture_get_datap(t));
    const unsigned stride = vita2d_texture_get_stride(t) / 4;
    g_width = std::min(width, 720u);
    g_height = std::min(height, 576u);
    static std::uint32_t line[720];
    for (std::uint32_t y = 0; y < g_height; ++y) {
        for (std::uint32_t x = 0; x < g_width; ++x) line[x] = rgba[y * width + x] | 0xFF000000u;
        std::memcpy(to + y * stride, line, g_width * 4);
    }
}

void begin_screen() {
    gxm::pause();
    vita2d_start_drawing();
    SceGxmContext *const gxm = vita2d_get_context();
    sceGxmSetDefaultRegionClipAndViewport(gxm, 959, 543);
    sceGxmSetFrontDepthFunc(gxm, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(gxm, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(gxm, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(gxm, SCE_GXM_DEPTH_WRITE_DISABLED);
    vita2d_clear_screen();
}

SceGxmDisplayQueueCallback *g_flip = nullptr;
struct Flip {
    std::uint64_t frame;
    bool extra;
    unsigned sooner;
} g_flips[8] = {};
std::atomic<std::int64_t> g_flip_shift{0};
std::atomic<std::uint32_t> g_one_less{0};
std::atomic<int> g_flip_late{0};
std::atomic<std::uint32_t> g_flip_gaps[3][5];
std::atomic<std::uint32_t> g_line[3];

void seen(bool extra) {
    static std::int64_t last = 0;
    static bool was_extra = false;
    const std::int64_t now = sceDisplayGetVcount();
    if (last) g_flip_gaps[was_extra ? 2 : extra][std::clamp<std::int64_t>(now - last, 0, 4)].fetch_add(1, std::memory_order_relaxed);
    last = now, was_extra = extra;
}
void flip_in_time(const void *data) {
    static unsigned n = 0;
    static std::int64_t shift = 0, last_extra = 0;
    static int early = 99, count = 0, full = 0, calm = 0, asked = 0;
    static double appeared = 0;
    const Flip it = g_flips[n++ % 8];
    const auto frame = static_cast<std::int64_t>(it.frame);
    const bool waited = now_ms() - appeared < 1.0;
    g_flip_waited.store(waited);
    if (it.sooner) shift -= it.sooner, asked = full = calm = 0;
    else if (asked && ++asked > 12) asked = 0;
    const auto wait = [](std::int64_t blanks) {
        for (; blanks > 0; --blanks) sceDisplayWaitVblankStart();
    };
    if (it.extra) {
        const std::int64_t ahead = frame + shift - sceDisplayGetVcount() - 1;
        if (ahead < 3) wait(ahead);
        last_extra = frame;
        g_flip(data);
    } else if (frame && frame == last_extra) {
        vita2d_set_vblank_wait(0);
        g_flip(data);
        vita2d_set_vblank_wait(1);
    } else if (frame) {
        const std::int64_t soonest = sceDisplayGetVcount() + 1;
        const bool every = g_rate_chosen.load() == 1;
        std::int64_t ahead = frame + shift - soonest;
        if (ahead < 0 || ahead > 4) {
            if (ahead < 0 && ahead > -60) g_flip_late.fetch_add(1);
            shift = soonest - frame;
            ahead = 0, early = 99, count = calm = 0;
        } else if (every && ahead && g_racing.load() && (ahead > 1 || g_flips_sent.load() != n)) {
            shift -= ahead;
            ahead = 0, early = 99, count = 0;
        } else {
            early = std::min<int>(early, static_cast<int>(ahead));
            if (++count >= 40) {
                if (early > 0) --shift, --ahead;
                early = 99, count = 0;
            }
        }
        wait(ahead);
        g_flip(data);
        const std::int64_t length = static_cast<std::int64_t>(g_frames.load()) - frame;
        const int most = every ? 5 : 6;
        if (length >= 0 && length < 60) {
            g_line[0].fetch_add(1, std::memory_order_relaxed), g_line[1].fetch_add(static_cast<std::uint32_t>(length), std::memory_order_relaxed);
            if (length > g_line[2].load(std::memory_order_relaxed)) g_line[2].store(static_cast<std::uint32_t>(length), std::memory_order_relaxed);
        }
        if (!asked) {
            full = waited && length >= most ? full + 1 : 0;
            calm = waited && length == most - 1 ? calm + 1 : 0;
            if (full >= 2 || calm >= 200) {
                asked = 1, full = calm = 0;
                g_one_less.store(static_cast<std::uint32_t>(now_ms()) + 150u);
            }
        }
    } else g_flip(data);
    seen(it.extra);
    if (frame) g_frame_seen.store(static_cast<std::uint32_t>(frame));
    g_flip_shift.store(shift);
    appeared = now_ms();
    g_flips_done.store(n);
}

unsigned g_sooner = 0;
std::atomic<unsigned> g_too_many[2] = {};
void swap(std::uint64_t frame = 0, bool extra = false) {
    const unsigned n = g_flips_sent.load(std::memory_order_relaxed);
    g_flips[n % 8] = {frame, extra, std::exchange(g_sooner, 0u)};
    g_flips_sent.store(n + 1);
    vita2d_swap_buffers();
}

bool too_many(std::uint64_t frame, bool extra) {
    if (const std::uint32_t until = g_one_less.exchange(0); until && static_cast<std::int32_t>(until - static_cast<std::uint32_t>(now_ms())) > 0) {
        ++g_sooner;
        return g_too_many[0].fetch_add(1), true;
    }
    if (!extra || static_cast<std::int64_t>(frame) + g_flip_shift.load() - g_sooner > sceDisplayGetVcount()) return false;
    return g_too_many[1].fetch_add(1), true;
}

std::uint64_t g_shown_frame = 0;
bool g_shown_extra = false;
float g_field = 0;

constexpr double kStays = 5000.0;
vita2d_texture *g_curtain = nullptr;
double g_curtain_since = 0, g_lifted = 0;
bool g_enough = false;
void draw_curtain(unsigned alpha) {
    if (g_curtain) vita2d_draw_texture_tint_scale(g_curtain, 0, 0, 960.0f / static_cast<float>(vita2d_texture_get_width(g_curtain)), 544.0f / static_cast<float>(vita2d_texture_get_height(g_curtain)), 0x00FFFFFFu | alpha << 24);
}
void loading(float there) {
    static double last = 0;
    const double now = now_ms();
    if (g_curtain_since == 0) g_curtain_since = now;
    if (now - last < 50.0 && there < 1.0f && last != 0) return;
    last = now;
    begin_screen();
    draw_curtain(255);
    if (now - g_curtain_since > 2000.0) {
        vita2d_draw_rectangle(280, 490, 400, 2, 0x40FFFFFF);
        vita2d_draw_rectangle(280, 490, 400 * std::clamp(there, 0.0f, 1.0f), 2, 0xFFFFFFFF);
        text(222, 500, 0xFFFFFFFF, "Preparing the graphics. It only takes this long the first time.");
    }
    vita2d_end_drawing();
    swap();
}

void show(bool news) {
    begin_screen();
    gxm::Picture p;
    const double now = now_ms();
    static bool there = false;
    there |= g_width != 0;
    if (g_fast && g_first.load() != static_cast<int>(ps2::First::hidden) && gxm::picture(p) && p.intact) {
        there |= news;
        static vita2d_texture t;
        std::memcpy(&t.gxm_tex, p.texture, sizeof t.gxm_tex);
        sceGxmTextureSetFormat(&t.gxm_tex, SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR);
        vita2d_draw_texture_part_scale(&t, 0, 0, p.x, p.y + g_field * p.lines, p.width, p.height, 960.0f / p.width, 544.0f / p.height);
    }
    if (g_width) vita2d_draw_texture_part_scale(g_picture[g_turn], 0, 0, 0, 0, static_cast<float>(g_width), static_cast<float>(g_height), 960.0f / static_cast<float>(g_width), 544.0f / static_cast<float>(g_height));
    if (static double first = 0; there && g_lifted == 0) {
        if (first == 0) first = now;
        if (g_enough || now - g_curtain_since >= kStays) g_lifted = now, note("the game had a picture after %.1f s, and is to be seen after %.1f", (first - g_curtain_since) / 1000, (now - g_curtain_since) / 1000);
    }
    if (constexpr double kGoes = 500.0; g_lifted == 0 || now - g_lifted < kGoes) draw_curtain(g_lifted == 0 ? 255u : static_cast<unsigned>(255.0 * (1.0 - (now - g_lifted) / kGoes)));
    if (!g_message.empty()) {
        vita2d_draw_rectangle(40, 230, 880, 80, 0xE0201814);
        text(64, 258, 0xFFFFFFFF, g_message);
    }
    if (g_overlay) {
        char s[128];
        char more[16] = "";
        if (g_rate_extra > 0.5f) std::snprintf(more, sizeof more, "+%.0f", static_cast<double>(g_rate_extra));
        std::snprintf(s, sizeof s, "speed %.0f%%   %.1f%s fps   cpu %.1f  vu %.1f  gs %.1f ms   %llu", static_cast<double>(g_speed.load()), static_cast<double>(g_rate), more,
                      static_cast<double>(g_busy[0]), static_cast<double>(g_busy[1]), static_cast<double>(g_busy[2]), static_cast<unsigned long long>(g_frames.load()));
        vita2d_draw_rectangle(8, 508, 560, 30, 0xB0000000);
        text(18, 512, 0xFFFFFFFF, s);
    }
    vita2d_end_drawing();
    swap(news ? g_shown_frame : 0, news && g_shown_extra);
}

void note_spans(const char *who, ps2::spans::Track &t, const char *per) {
    static const char *const names[ps2::spans::kKinds] = {"other", "waiting", "unpacking", "vector programs", "handing over", "strips", "state", "textures", "images", "palettes", "single shapes", "draws", "scene begins", "scene ends", "waiting for the GPU", "screen", "finding textures", "targets", "images over targets", "images into GS memory", "packets", "end of picture", "reading back", "sound", "IOP", "lists", "disc", "film", "macroblocks", "colours", "resting", "keeping"};
    if (!t.measured) return;
    const double n = t.measured;
    std::string s;
    char part[64];
    double all = 0;
    for (int k = 0; k < ps2::spans::kKinds; ++k) {
        const double ms = static_cast<double>(t.us[k]) / 1000.0 / n;
        all += ms;
        if (ms < 0.05) continue;
        std::snprintf(part, sizeof part, "%s%s %.1f (%.0f)", s.empty() ? "" : ", ", names[k], ms, t.times[k] / n);
        s += part;
    }
    note("  %s, ms per %s (times): %.1f = %s", who, per, all, s.c_str());
    for (auto &v : t.us) v = 0;
    for (auto &v : t.times) v = 0;
    t.measured = 0;
}

void note_programs(double pictures) {
    auto &all = ps2::spans::g_programs;
    std::string s;
    char part[64];
    for (int n = 0; n < 12; ++n) {
        ps2::spans::Program *most = nullptr;
        for (auto &p : all)
            if (p.runs && (!most || p.us > most->us)) most = &p;
        if (!most) break;
        std::snprintf(part, sizeof part, "%s%04X %.1f (%.0f)", s.empty() ? "" : ", ", static_cast<unsigned>(most->address), static_cast<double>(most->us) / 1000.0 / pictures, most->runs / pictures);
        s += part;
        most->runs = 0;
    }
    for (auto &p : all) p = {};
    if (!s.empty()) note("  programs, ms per picture (runs): %s", s.c_str());
}

struct Report {
    ps2::gs::fast::Stats stats;
    ps2::models::Counts models;
    ps2::gs::fast::Planned planned;
    ps2::gs::between::Counts between;
} g_report;
std::atomic<bool> g_report_there{false}, g_report_wanted{false};
void fill_report() {
    g_report = {ps2::gs::fast::take_stats(), ps2::models::take_counts(), ps2::gs::fast::take_planned(), ps2::gs::between::take_counts()};
    g_report_there.store(true, std::memory_order_release);
    sceKernelSignalSema(g_log_wake, 1);
}

float field_of(const ps2::gs::DisplayRegs &r) { return !(r.smode2 & 1u) ? 0.0f : r.odd ? -0.25f : 0.25f; }

void *picture_thread(void *) {
    note_stack("pictures");
    place(2, -10);
    known("drawing");
    ps2::usual_float_mode();
    while (true) {
        const ps2::Rendered state = ps2::gs::render_pending([](const ps2::gs::DisplayRegs &r) {
            gxm::show_after({r.frame, field_of(r), false});
            if (!g_between.load()) return;
            const double from = now_ms(), waited = ps2::thread_waited_ms(2);
            if (ps2::gs::fast::once_more(1)) gxm::show_after({r.frame + 1, field_of(r), true});
            g_extra_ms.store(g_extra_ms.load() + (now_ms() - from) - (ps2::thread_waited_ms(2) - waited));
        }, 1000.0);
        if (g_report_wanted.load() && !g_report_there.load()) g_report_wanted.store(false), fill_report();
        if (state == ps2::Rendered::idle) ps2::wait_render_work(20);
    }
    return nullptr;
}

void write_report(const Report &r) {
    note("frame %llu  speed %.1f%%  %.1f fps  cpu %.1f  vu %.1f  gs %.1f ms  and %.1f in between", static_cast<unsigned long long>(g_frames.load()), static_cast<double>(g_speed.load()), static_cast<double>(g_rate), static_cast<double>(g_busy[0]), static_cast<double>(g_busy[1]), static_cast<double>(g_busy[2]), static_cast<double>(g_rate_extra));
    const ps2::gs::fast::Stats &s = r.stats;
    static std::uint32_t pictures_then = 0;
    static std::uint64_t frames_then = 0, interpreted_then = 0;
    static ps2::Waits waits_then;
    const double n = std::max(1.0, static_cast<double>(g_pictures.load() - pictures_then)), m = std::max(1.0, static_cast<double>(g_frames.load() - frames_then));
    const ps2::Waits w = ps2::waits();
    const std::uint64_t interpreted = ps2::vu1_interpreted_calls();
    const auto per = [&](ps2::Why why) { return (w.ms[static_cast<int>(why)] - waits_then.ms[static_cast<int>(why)]) / m; };
    note("  main CPU waited per frame: for pictures %.1f, lists %.1f, vector unit %.1f, pixels %.1f ms; %.1f vector programs interpreted per picture; %d MHz", per(ps2::Why::picture), per(ps2::Why::list), per(ps2::Why::vector_unit), per(ps2::Why::pixels),
         static_cast<double>(interpreted - interpreted_then) / n, scePowerGetArmClockFrequency());
    static std::uint32_t sound_then[3] = {};
    const std::uint32_t sound_now[3] = {g_repeated.load(), g_skipped.load(), g_silent.load()};
    note("  a picture every %d blanks, %u of 8 parts of its lines; the game's thread: %.1f ms for a frame without one, %.1f with one, %.1f with more of them; of the sound %u ms played twice, %u left out, %u silent", g_rate_chosen.load(), g_eighths, static_cast<double>(g_cost[0].load()), static_cast<double>(g_cost[1].load()), static_cast<double>(g_estimate.load()),
         static_cast<unsigned>((sound_now[0] - sound_then[0]) / 48), static_cast<unsigned>((sound_now[1] - sound_then[1]) / 48), static_cast<unsigned>((sound_now[2] - sound_then[2]) / 48));
    for (int k = 0; k < 3; ++k) sound_then[k] = sound_now[k];
    pictures_then = g_pictures.load();
    frames_then = g_frames.load();
    waits_then = w;
    interpreted_then = interpreted;
    static double gpu = 0;
    const double gpu_now = gxm::waited_ms();
    static unsigned reports = 0, heap = 0;
    if (reports++ % 12 == 0) heap = static_cast<unsigned>(mallinfo().uordblks / 1024);
    note("  waited for the GPU %.1f ms per picture, heap %u KB, graphics %u KB", (gpu_now - gpu) / n, heap, static_cast<unsigned>(gxm::memory_used_kb()));
    {
        std::string gaps;
        static const char *const of[3] = {"real ones", "real ones before one in between", "ones in between"};
        for (int k = 0; k < 3; ++k) {
            std::uint32_t c[5], all = 0;
            for (int i = 0; i < 5; ++i) all += c[i] = g_flip_gaps[k][i].exchange(0);
            char part[120];
            if (all) std::snprintf(part, sizeof part, "; %s %u/%u/%u/%u/%u", of[k], static_cast<unsigned>(c[0]), static_cast<unsigned>(c[1]), static_cast<unsigned>(c[2]), static_cast<unsigned>(c[3]), static_cast<unsigned>(c[4])), gaps += part;
        }
        note("  %d pictures came too late for their blank, %u left out to catch up; to be seen for 0/1/2/3/more blanks%s", g_flip_late.exchange(0), g_gaps_seen.exchange(0), gaps.c_str());
        const std::uint32_t all = g_line[0].exchange(0), ahead = g_line[1].exchange(0), most = g_line[2].exchange(0);
        note("  on their way to the screen: %.1f frames, at most %u; %u not shown to make the line shorter, %u in between too late, %u not begun because of that", static_cast<double>(ahead) / std::max(1u, static_cast<unsigned>(all)), static_cast<unsigned>(most), g_too_many[0].exchange(0), g_too_many[1].exchange(0), g_too_far.exchange(0));
    }
    if (const std::string times = gxm::gpu_times(); !times.empty()) note("  the GPU, ms per scene (draws): %s", times.c_str());
    gpu = gpu_now;
    note_spans("main CPU", ps2::spans::g_main, "frame");
    const double looked_at = ps2::spans::g_vector.measured;
    note_spans("vector unit", ps2::spans::g_vector, "picture");
    if (looked_at > 0) note_programs(looked_at);
    note_spans("drawing", ps2::spans::g_drawing, "picture");
    if (g_split) note_spans("telling the GPU", ps2::spans::g_hands, "picture");
    note_spans("film", ps2::spans::g_film, "picture");
    note_spans("sound", ps2::spans::g_sound, "frame");
    note_spans("second processor", ps2::spans::g_aside, "16 turns");
    note_threads(m);
    if (const ps2::side::Counts c = ps2::side::take_counts(); c.times)
        note("  cars side by side, per frame: %.1f times a car through a group of steps, %.1f of them by the second thread; the game's thread %.2f + %.2f + %.2f ms, of that waiting for it %.2f; that one worked %.2f ms and took %.0f us to come; %u had to stop; the cars' sounds %.2f ms, the game waited for them %.2f, %u times without that thread", c.cars / m, c.helped / m, c.ms[0] / m, c.ms[1] / m, c.ms[2] / m, c.waited_ms / m, c.help_ms / m, c.came_ms * 1000.0 / c.times, static_cast<unsigned>(c.stopped), c.sounds_ms / m, c.sounds_waited_ms / m, static_cast<unsigned>(c.sounds_here));
    if (const ps2::beside::Counts b = ps2::beside::take_counts(); b.pictures) {
        const double p = b.pictures;
        note("  beside the game: %u pictures put together, %.1f ms each, the game waited %.1f, handing over %.1f; %.0f KB carried over, %.0f words changed, %.1f by both; %u finished by the game", static_cast<unsigned>(b.pictures), b.build_ms / p, b.waited_ms / p, b.over_ms / p, b.carried / p, b.changed / p, b.both / p, static_cast<unsigned>(b.back));
        note("  handing over, ms: changes %.2f, deciding %.2f, carrying %.2f of %.0f KB, waiting for others with it %.2f, registers %.2f; others did %.0f%%; by who helps: nobody %.2f (%u), the pictures' thread %.2f (%u), the cars' %.2f (%u), both %.2f (%u)", b.stage_ms[0] / p, b.stage_ms[1] / p, b.stage_ms[2] / p, b.looked / p, b.stage_ms[3] / p, b.stage_ms[4] / p, b.looked ? 100.0 * b.helped / b.looked : 0.0,
             b.ways_ms[0] / std::max(1u, b.ways[0]), static_cast<unsigned>(b.ways[0]), b.ways_ms[1] / std::max(1u, b.ways[1]), static_cast<unsigned>(b.ways[1]), b.ways_ms[2] / std::max(1u, b.ways[2]), static_cast<unsigned>(b.ways[2]), b.ways_ms[3] / std::max(1u, b.ways[3]), static_cast<unsigned>(b.ways[3]));
    }
    const ps2::IopCounts iop = ps2::iop_counts();
    note("  second processor, per frame: %.1f times beside the game, %.1f in its place, held %.2f times; the game waited %.2f times, %.2f ms", iop.beside / m, iop.in_place / m, iop.held / m, iop.waits / m, iop.waited_ms / m);
    if (ps2::gs::queue::g_woken) {
        std::uint32_t n[2][5];
        for (int k = 0; k < 2; ++k)
            for (int c = 0; c < 5; ++c) n[k][c] = g_room_found[k][c].exchange(0);
        note("  room for them on core 0/1/3, all taken: second processor %u/%u/%u, %u; sound chip %u/%u/%u, %u; the cars' helper went elsewhere %u times, %u frames on the fourth", static_cast<unsigned>(n[0][0]), static_cast<unsigned>(n[0][1]), static_cast<unsigned>(n[0][3]), static_cast<unsigned>(n[0][4]), static_cast<unsigned>(n[1][0]), static_cast<unsigned>(n[1][1]), static_cast<unsigned>(n[1][3]), static_cast<unsigned>(n[1][4]), g_cars_moved.exchange(0), g_cars_aside.exchange(0));
    }
    if (const ps2::gs::between::Counts &e = r.between; e.pictures || e.no_eye || e.no_next || e.jumped || e.spoilt || e.elsewhere)
        note("  pictures in between: %u; not: no eye fits %u, no next one %u, jumped %u, spoilt %u, elsewhere %u; of %.0f matrices %.0f belong to cars, %.0f corners; %u cars, %u of them lost", static_cast<unsigned>(e.pictures), static_cast<unsigned>(e.no_eye), static_cast<unsigned>(e.no_next), static_cast<unsigned>(e.jumped), static_cast<unsigned>(e.spoilt), static_cast<unsigned>(e.elsewhere), e.views / std::max(1.0, 1.0 * e.pictures), e.moving / std::max(1.0, 1.0 * e.pictures), e.strips / std::max(1.0, 1.0 * e.pictures), static_cast<unsigned>(e.cars), static_cast<unsigned>(e.lost));
    note("  lists of pictures: %u followed beside the game, %u by the game", static_cast<unsigned>(std::exchange(ps2::dmac::g_ways[0], 0u)), static_cast<unsigned>(std::exchange(ps2::dmac::g_ways[1], 0u)));
    static std::uint32_t lost_before = 0;
    if (ps2_lost[2] != lost_before) note("  addresses that lead nowhere: %u, the last %08X by %08X", static_cast<unsigned>(ps2_lost[2]), static_cast<unsigned>(ps2_lost[0]), static_cast<unsigned>(ps2_lost[1]));
    lost_before = ps2_lost[2];
    if (g_fast) note("  per picture: %.0f KB put into GS memory, %.0f pixels taken over into targets (%.1f times), %.2f targets made, %.2f moved, %.0f pixels read back", s.stored / n / 1024, s.refreshed / n, s.refreshes / n, s.targets / n, s.moved / n, s.read_back / n);
    const ps2::models::Counts &c = r.models;
    if (g_fast) note("  models per picture: %.0f by the GPU, %.0f out of sight, %.0f turned away, %.0f too small, %.0f too close, %.0f not for it, %.1f new, %.2f changed, %.0f views; %u known, %u KB; emptied %u times; less drawn in %u half seconds", c.drawn / n, c.unseen / n, c.turned / n, c.little / n, c.close / n, c.others / n, c.kept / n, c.changed / n, c.views / n, static_cast<unsigned>(c.known), static_cast<unsigned>(c.kb), static_cast<unsigned>(c.emptied), g_drew_less.exchange(0));
    const ps2::gs::fast::Planned &d = r.planned;
    if (g_fast) note("  planned per picture: %.1f scenes, %.1f times to another place, %.1f wheels at once; %.0f draws left out, %.0f halves joined, %.0f alpha tests not needed, %.0f blended by the unit, %.0f not at all; %.1f passes over everything saved, %.1f softened at once, %.1f not drawn again, %.1f lamps asked for at once; %.2f times the two buffers changed places, %.1f palettes sent in part; %.1f sunk into the world, %.1f went on", d.scenes / n, d.moved / n, d.smeared / n, d.left_out / n, d.joined / n, d.untested / n, d.by_unit / n, d.unblended / n, d.folded / n, d.softened / n, d.again / n, d.glimpses / n, s.trades / n, s.half_drawn / n, d.sunk / n, d.went_on / n);
    if (g_fast) note("  per picture: batches %.0f vertices %.0f scenes %.0f uploads %.0f (%.0f done) textures %.1f palettes %.1f; programs made %u", s.batches / n, s.vertices / n, s.binds / n, s.uploads / n, s.uploads_done / n, s.textures_made / n, s.palettes_made / n, static_cast<unsigned>(gxm::programs_made()));
}

int log_thread(SceSize, void *) {
    note_stack("log");
    while (true) {
        sceKernelWaitSema(g_log_wake, 1, nullptr);
        if (g_report_there.load(std::memory_order_acquire)) {
            write_report(g_report);
            g_report_there.store(false);
        }
        if (g_card_waits.exchange(false)) ps2::write_memory_card();
        write_log();
    }
    return 0;
}

void note_standstill() {
    const ps2::Cpu &c = ps2::g_cpu;
    const ps2::Waits w = ps2::waits();
    note("no new frame since %llu: pc %08X ra %08X sp %08X, waited for pictures %.0f lists %.0f vector unit %.0f pixels %.0f ms, lost %08X by %08X %u times", static_cast<unsigned long long>(g_frames.load()), static_cast<unsigned>(c.pc), static_cast<unsigned>(c.r[31].w[0]), static_cast<unsigned>(c.r[29].w[0]),
         w.ms[0], w.ms[1], w.ms[2], w.ms[3], static_cast<unsigned>(ps2_lost[0]), static_cast<unsigned>(ps2_lost[1]), static_cast<unsigned>(ps2_lost[2]));
    note("  the picture beside the game: %s", ps2::beside::state().c_str());
}

}

extern "C" int __real_sceGxmInitialize(const SceGxmInitializeParams *p);
extern "C" int __wrap_sceGxmInitialize(const SceGxmInitializeParams *p) {
    SceGxmInitializeParams mine = *p;
    g_flip = mine.displayQueueCallback;
    mine.displayQueueCallback = flip_in_time;
    return __real_sceGxmInitialize(&mine);
}

extern "C" int __real_sceGxmCreateContext(const SceGxmContextParams *p, SceGxmContext **context);
extern "C" int __wrap_sceGxmCreateContext(const SceGxmContextParams *p, SceGxmContext **context) {
    const auto memory = [](unsigned bytes) -> void * {
        void *at = nullptr;
        const SceUID id = sceKernelAllocMemBlock("gxm_ring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, nullptr);
        return id >= 0 && sceKernelGetMemBlockBase(id, &at) >= 0 ? at : nullptr;
    };
    const auto mapped = [&](unsigned bytes) -> void * {
        void *const at = memory(bytes);
        return at && sceGxmMapMemory(at, bytes, SCE_GXM_MEMORY_ATTRIB_READ) >= 0 ? at : nullptr;
    };
    SceGxmContextParams more = *p;
    unsigned offset = 0;
    if (void *const at = mapped(512 << 10)) more.vdmRingBufferMem = at, more.vdmRingBufferMemSize = 512 << 10;
    if (void *const at = mapped(4 << 20)) more.vertexRingBufferMem = at, more.vertexRingBufferMemSize = 4 << 20;
    if (void *const at = mapped(2 << 20)) more.fragmentRingBufferMem = at, more.fragmentRingBufferMemSize = 2 << 20;
    if (void *const at = memory(64 << 10); at && sceGxmMapFragmentUsseMemory(at, 64 << 10, &offset) >= 0)
        more.fragmentUsseRingBufferMem = at, more.fragmentUsseRingBufferMemSize = 64 << 10, more.fragmentUsseRingBufferOffset = offset;
    const int e = __real_sceGxmCreateContext(&more, context);
    note("the GPU's rings: %u, %u, %u, %u KB: %08X", more.vdmRingBufferMemSize >> 10, more.vertexRingBufferMemSize >> 10, more.fragmentRingBufferMemSize >> 10, more.fragmentUsseRingBufferMemSize >> 10, static_cast<unsigned>(e));
    return e >= 0 ? e : __real_sceGxmCreateContext(p, context);
}

int main() {
    console::fastest_clocks();
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(kFolder, 0777);
    g_log_file = sceIoOpen("ux0:data/gt4vita/log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    note("GT4-GXM, test 71");
    note("%.1f MHz", static_cast<double>(console::measured_mhz()));
    note_stack("main");
    vita2d_init_advanced(1024 * 1024);
    vita2d_set_clear_color(0xFF000000);
    load_font();
    g_curtain = vita2d_load_JPEG_file("app0:loading.jpg");
    loading(0);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x10000 << 2);

    ps2::gs::queue::role() = ps2::gs::queue::Role::Render;
    ps2::init_graphics();
    if (ps2::gs::fast::Backend *const backend = gxm::make_backend("ux0:data/gt4vita/shaders"); backend) {
        gxm::prepare_programs([](unsigned done, unsigned all) { loading(static_cast<float>(done) / static_cast<float>(all)); });
        ps2::gs::fast::start(backend);
        ps2::ipu::film::start(backend->film_room());
        g_fast = true;
    } else
        for (vita2d_texture *&t : g_picture) t = vita2d_create_empty_texture(720, 576);
    note("graphics: %s  %s", g_fast ? "GPU" : "software", gxm::report().c_str());
    console::tidy_up(kFolder);
    if (console::open_fourth_core(kFolder)) g_side = 3;
    if (g_fast) gxm::start_watching(g_side);
    ps2::start_render_thread();
    ps2::start_vu_thread();
    g_beside = g_fast && start_beside();
    note("pictures beside the game: %s", g_beside ? "yes" : "no");
    if (g_beside && g_side == 3) ps2::gs::queue::g_woken = find_room;
    note("cars side by side: %s", start(side_thread, 1024 * 1024) ? "yes" : "no");
    if (!start(disc_thread, 64 * 1024) || !start(chip_thread, 64 * 1024) || !start(second_thread, 512 * 1024) || !start(vu_thread, 512 * 1024) || !start(ps2_thread, 4 * 1024 * 1024) || (ps2::ipu::film::on() && !start(film_thread, 128 * 1024))) note("cannot start the threads");
    SceKernelFreeMemorySizeInfo free_memory{};
    free_memory.size = sizeof free_memory;
    sceKernelGetFreeMemorySize(&free_memory);
    note("free memory: user %d KB, video %d KB, contiguous %d KB", free_memory.size_user / 1024, free_memory.size_cdram / 1024, free_memory.size_phycont / 1024);
    g_log_wake = sceKernelCreateSema("log", 0, 0, 1, nullptr);
    const SceUID log = g_log_wake >= 0 ? sceKernelCreateThread("log", log_thread, 0x10000100 + 20, 64 * 1024, 0, 0x10000 << g_side, nullptr) : -1;
    if (log >= 0 && sceKernelStartThread(log, 0, nullptr) >= 0) g_log_thread.store(true);
    const SceUID sound = sceKernelCreateThread("sound", sound_thread, 0x10000100 - 20, 64 * 1024, 0, 0x10000 << g_side, nullptr);
    if (sound >= 0) sceKernelStartThread(sound, 0, nullptr);

    if (g_fast && (g_side == 3 || console::emulated()) && gxm::split()) {
        if (start(picture_thread, 1024 * 1024)) {
            g_split = true;
            known("telling the GPU");
            sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), g_side == 3 ? (g_beside ? 0x10000 | 0x40000 : 0) | 0x20000 | 0x80000 : 0x20000);
            sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100 - 5);
        } else note("cannot start the thread for pictures");
    }
    profile::here(2);
    note("profiler: %s", profile::start("ux0:data/gt4vita/profile.bin").c_str());

    double shown = 0, speed_from = now_ms();
    std::uint64_t speed_frame = 0;
    unsigned before = ~0u;
    unsigned not_for_it = 0;
    bool for_the_numbers = false;
    double kept = 0;
    while (!g_quit.load()) {
        ps2::Rendered state;
        if (g_split) {
            gxm::Tag tag;
            state = gxm::execute(4, tag) ? ps2::Rendered::presented : ps2::Rendered::busy;
            if (state == ps2::Rendered::presented) ++(tag.extra ? g_extra : g_pictures), g_shown_frame = tag.frame, g_shown_extra = tag.extra, g_field = tag.field;
        } else state = g_fast ? ps2::gs::render_pending([](const ps2::gs::DisplayRegs &r) { ++g_pictures, g_shown_frame = r.frame, g_field = field_of(r); }, 4.0) : ps2::render_pending(false, take_picture, {}, 30.0);
        if (state != ps2::Rendered::presented) {
            if (state == ps2::Rendered::idle) ps2::wait_render_work(4);
            if (now_ms() - kept < 4.0) continue;
        }
        ps2::spans::Track &track = g_split ? ps2::spans::g_hands : ps2::spans::g_drawing;
        PS2_SPAN_OF(track, kKeeping);
        kept = now_ms();
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        const unsigned pressed = pad.buttons & ~before;
        before = pad.buttons;
        if (constexpr unsigned kBoth = SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER; (pad.buttons & kBoth) == kBoth && (pressed & SCE_CTRL_TRIANGLE)) {
            const bool on = !g_overlay.load();
            g_overlay.store(on);
            ps2::spans::g_wanted.store(on);
            gxm::tell(on);
            note("the numbers are %s", on ? "on" : "off");
            for_the_numbers = true;
        }
        for_the_numbers &= (pad.buttons & SCE_CTRL_TRIANGLE) != 0;
        if (for_the_numbers) pad.buttons &= ~static_cast<unsigned>(SCE_CTRL_TRIANGLE);
        if (g_lifted == 0) g_enough |= pressed != 0, not_for_it = pad.buttons;
        else not_for_it &= pad.buttons;
        pad.buttons &= ~not_for_it;
        read_pad(pad);
        const double now = now_ms();
        gxm::Picture last;
        const bool still_there = !g_fast || !g_message.empty() || !gxm::picture(last) || last.intact;
        if (state == ps2::Rendered::presented && g_split && too_many(g_shown_frame, g_shown_extra)) {
        } else if (state == ps2::Rendered::presented || (now - shown > 100.0 && still_there)) {
            PS2_SPAN_OF(track, kShow);
            show(state == ps2::Rendered::presented);
            shown = now_ms();
            g_showing.store(g_showing.load() + shown - now);
        }
        if (now - speed_from > 1000.0 && (g_frames.load() - speed_frame >= 8 || now - speed_from > 8000.0)) {
            const std::uint64_t frames = g_frames.load() - speed_frame;
            g_speed = static_cast<float>(static_cast<double>(frames) * 100000.0 / 59.94 / (now - speed_from));
            static double waited[3] = {};
            static std::uint32_t pictures_before = 0;
            static std::uint32_t extra_before = 0;
            const std::uint32_t pictures = g_fast ? g_pictures.load() - pictures_before : static_cast<std::uint32_t>(frames), extra = g_extra.load() - extra_before;
            pictures_before = g_pictures.load(), extra_before = g_extra.load();
            g_rate = static_cast<float>(pictures * 1000.0 / (now - speed_from)), g_rate_extra = static_cast<float>(extra * 1000.0 / (now - speed_from));
            for (int k = 0; k < 3; ++k) {
                const double w = ps2::thread_waited_ms(k) + (k == 2 && !g_split ? g_showing.load() : 0.0);
                const std::uint64_t per = k ? pictures : frames;
                if (per) g_busy[k] = static_cast<float>((now - speed_from - (w - waited[k])) / static_cast<double>(per));
                waited[k] = w;
            }
            static int lines = 0;
            if (g_overlay.load() && ++lines % 5 == 0 && !g_report_there.load()) {
                if (g_split) g_report_wanted.store(true);
                else fill_report();
            }
            speed_from = now;
            speed_frame = g_frames.load();
        }
        if (ps2::timeline::ready()) {
            note("what the threads did until frame %llu, a picture every %d blanks; ms, + goes on, - waits:", static_cast<unsigned long long>(g_frames.load()), g_rate_chosen.load());
            ps2::timeline::read([](const std::string &line) { note("%s", line.c_str()); });
        }
        static std::uint64_t last_frame = 0;
        static double moved = 0;
        if (g_frames.load() != last_frame || moved == 0) last_frame = g_frames.load(), moved = now;
        else if (now - moved > 8000.0) note_standstill(), moved = now;
        static double ticked = 0;
        if (now - ticked > 1000.0) sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND), ticked = now;
    }
    profile::stop();
    console::close_fourth_core();
    write_log();
    sceKernelExitProcess(0);
    return 0;
}
