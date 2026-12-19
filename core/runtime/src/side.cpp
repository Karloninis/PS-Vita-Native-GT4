#include "side.hpp"

#include "beside.hpp"
#include "gs/queue.hpp"
#include "kernel.hpp"
#include "timeline.hpp"
#include "ps2/ee.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2/vu.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef PS2_VITA
#include <psp2/kernel/threadmgr.h>
#endif

namespace ps2::side {

using timeline::mark;

bool g_on = false;
bool g_unfinished = false;
bool g_sounds = false, g_elsewhere = false;

void idle(unsigned turn) {
#ifdef PS2_VITA
    if (turn < 5000) __asm__ volatile("yield");
    else sceKernelDelayThread(20);
#else
    if (turn < 100) std::atomic_signal_fence(std::memory_order_seq_cst);
    else std::this_thread::yield();
#endif
}

namespace {

constexpr std::uint32_t kFirstCar = 26264, kCar = 4256;
constexpr std::uint32_t kStacks = 0x000C0000, kStack = 0x4000;
constexpr std::uint32_t kMost = 8;
constexpr std::int32_t kPlenty = 0x40000000;

struct Group { std::uint32_t back; int wait, apart, all; std::uint32_t at[24]; };
constexpr std::uint32_t kWhole = 0x0036C9F8;
constexpr Group kGroup[kGroups] = {
    {0x0034DFDC, 6, 9, 9, {0x00357700, 0x00349FD0, 0x0035D1D0, 0x003F7EA8, 0x00351778, 0x003F79A0, 0x003535B0, 0x003F38D8, 0x00350308}},
    {0x0034E1CC, 0, 19, 22, {0x003F28B8, 0x00344420, 0x00344458, 0x00369888, 0x0036A490, 0x0036A758, 0x0036B0C8, 0x0036BA88, 0x0036CEE8, 0x00353EE8, 0x00367148, 0x00350080, 0x00366718,
                          0x00345658, 0x00345A20, kWhole, 0x0035D350, 0x0035DE20, 0x00344040, 0x003668F0, 0x0034A668, 0x0034A788}},
    {0x0034E8A4, 0, 1, 1, {0x003F71C8}},
};
std::uint32_t (*g_run[kGroups][24])(std::uint32_t) = {};

struct alignas(256) Room {
    std::uint8_t before[64];
    Cpu cpu;
    std::uint32_t car;
} g_room[2];

struct Stopped { Cpu cpu; int step; } g_stays[kMost];

int g_group = 0;
std::uint32_t g_world = 0, g_first = 0, g_count = 0;
int g_from = 0, g_to = 0;
std::atomic<bool> g_more{false};
std::atomic<std::uint32_t> g_taken{~0u}, g_through{0}, g_stopped{0};
std::atomic<std::int32_t> g_used{0};

std::atomic<std::uint32_t> g_bell{0}, g_news{0}, g_answered{0};
std::atomic<bool> g_asleep{false};
std::atomic<const std::function<void()> *> g_request{nullptr};
std::atomic<bool> g_running{false};

std::atomic<std::uint32_t> g_times{0}, g_cars{0}, g_helped{0}, g_stops{0}, g_us[kGroups] = {}, g_wait_us{0}, g_help_us{0}, g_came_us{0}, g_called{0};

std::uint64_t clock_us() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

#ifdef PS2_VITA
constexpr int kHow = 1, kStopAfter = 0;
constexpr bool kWithoutSounds = false;
constexpr int kStopSounds = 0;
constexpr bool kPatient = false;
#else
const int kHow = std::getenv("PS2_SIDE") ? std::atoi(std::getenv("PS2_SIDE")) : 0;
const bool kWithoutSounds = std::getenv("PS2_SIDE_NO_SOUNDS") != nullptr;
const bool kPatient = std::getenv("PS2_SIDE_PATIENT") != nullptr;
const int kStopSounds = std::getenv("PS2_SOUNDS_STOP") ? std::atoi(std::getenv("PS2_SOUNDS_STOP")) : 0;
const int kStopAfter = std::getenv("PS2_SIDE_STOP") ? std::atoi(std::getenv("PS2_SIDE_STOP")) : 0;
#endif

struct Found { std::uint32_t at, (*run)(std::uint32_t); } g_found[64];
std::atomic<std::uint32_t> g_found_many{0};

std::uint32_t car_at(std::uint32_t k) { return g_world + kFirstCar + (g_first + k) * kCar; }

void ready(Cpu &c, std::uint32_t k, int step) {
    const Group &g = kGroup[g_group];
    const std::uint32_t car = car_at(k);
    c.r[4].sd[0] = static_cast<std::int32_t>(car);
    c.r[29].sd[0] = kStacks + (k + 1) * kStack - 64;
    c.r[31].sd[0] = static_cast<std::int32_t>(g.back);
    if (g.at[step] != kWhole) return;
    c.r[4].sd[0] += 272;
    c.r[5].sd[0] = static_cast<std::int32_t>(car + 284), c.r[6].sd[0] = static_cast<std::int32_t>(car + 296);
    for (int f = 0; f < 3; ++f) c.f[12 + f] = load<std::uint32_t>(g_ram + (car & (kRamSize - 1)) + 1644 + f * 4);
}

bool through(Room &r, std::uint32_t k, int from, int to) {
    Cpu &c = r.cpu;
    r.car = k;
    for (int s = from; s < to; ++s) {
        ready(c, k, s);
        const std::int32_t budget = kStopAfter ? kStopAfter : kPlenty;
        c.budget = budget;
        const bool back = ee::run_there(c, g_ram, g_run[g_group][s]);
        g_used.fetch_add(budget - c.budget, std::memory_order_relaxed);
        if (back) continue;
        g_stays[k] = {c, s};
        g_stops.fetch_add(1, std::memory_order_relaxed);
        g_stopped.fetch_or(1u << k, std::memory_order_release);
        return false;
    }
    return true;
}

std::uint32_t go_through(Room &r, bool backwards) {
    std::uint32_t n = 0;
    for (std::uint32_t left; (left = ~g_taken.load(std::memory_order_relaxed)) != 0;) {
        const std::uint32_t k = backwards ? 31u - static_cast<std::uint32_t>(__builtin_clz(left)) : static_cast<std::uint32_t>(__builtin_ctz(left));
        if (g_taken.fetch_or(1u << k, std::memory_order_acq_rel) >> k & 1u) continue;
        if (!n && &r == &g_room[1]) mark(timeline::kCars, timeline::kGroup);
        if (!n++ && &r == &g_room[1]) g_came_us.fetch_add(static_cast<std::uint32_t>(clock_us()) - g_called.load(std::memory_order_relaxed), std::memory_order_relaxed);
        if (through(r, k, g_from, g_to)) g_through.fetch_or(1u << k, std::memory_order_release);
    }
    if (n && &r == &g_room[1]) mark(timeline::kCars, timeline::kGroupDone);
    return n;
}

bool answer() {
    const auto *const what = g_request.load(std::memory_order_relaxed) ? g_request.exchange(nullptr, std::memory_order_acquire) : nullptr;
    if (!what) return false;
    (*what)();
    g_answered.fetch_add(1, std::memory_order_release);
    gs::queue::notify(g_answered);
    return true;
}

void wait_until_through() {
    const std::uint32_t all = (1u << g_count) - 1;
    const auto over = [all] { return ((g_through.load(std::memory_order_acquire) | g_stopped.load(std::memory_order_acquire)) & all) == all; };
    for (unsigned turns = 0; !over(); ++turns) {
        if (answer()) continue;
        if (turns < 5000) {
            idle(turns);
            continue;
        }
        const std::uint32_t news = g_news.load(std::memory_order_acquire);
        g_asleep.store(true);
        if (!over() && !g_request.load()) gs::queue::wait_for(Why::side, g_news, news);
        g_asleep.store(false);
    }
}
void tell() {
    if (!g_asleep.load()) return;
    g_news.fetch_add(1, std::memory_order_release);
    gs::queue::notify(g_news);
}

Cpu g_aside;
std::uint32_t g_car = 0;
int g_step = 0;
bool g_rest = false;

std::uint32_t enter(Cpu c, std::uint32_t pc) {
    const std::int32_t budget = g_cpu.budget;
    std::uint32_t cop0[32];
    std::memcpy(cop0, g_cpu.cop0, sizeof cop0);
    std::memcpy(static_cast<void *>(&g_cpu), &c, sizeof c);
    g_cpu.budget = budget;
    std::memcpy(g_cpu.cop0, cop0, sizeof cop0);
    return g_cpu.pc = pc | kUnwind;
}

void next() {
    const Group &g = kGroup[g_group];
    for (;;) {
        if (!g_rest) {
            if (g_car < g_count && g_stopped.load(std::memory_order_relaxed) >> g_car & 1u && ++g_step < g_to) break;
            while (++g_car < g_count && !(g_stopped.load(std::memory_order_relaxed) >> g_car & 1u)) {}
            if (g_car < g_count) {
                g_step = g_stays[g_car].step;
                enter(g_stays[g_car].cpu, g_stays[g_car].cpu.pc);
                return;
            }
            g_rest = true, g_car = 0, g_step = g_to - 1;
        }
        if (++g_step < g.all) break;
        g_step = g_to - 1;
        if (++g_car < g_count && g_to < g.all) continue;
        g_unfinished = false;
        Cpu c = g_aside;
        c.r[17].sd[0] = static_cast<std::int32_t>(g_first + g_count);
        enter(c, g.back);
        return;
    }
    Cpu c = g_cpu;
    ready(c, g_car, g_step);
    enter(c, g.at[g_step]);
}

}

void go_on() { next(); }

namespace {
constexpr std::uint32_t kSound = 0x003B5E80, kOthers = 0x00398B70;
constexpr std::uint32_t kSoundStack = kStacks + kMost * kStack;
enum : std::uint32_t { kNothing, kAsked, kTaken, kMade };
std::atomic<std::uint32_t> g_made{kNothing};
std::atomic<bool> g_joining{false};
std::uint32_t g_race = 0, g_camera = 0, g_its_cars = 0, g_sound_list = 0, g_sound_many = 0, g_sound_at = 0;
bool g_sound_stays = false;
std::uint32_t (*g_sound_run[2])(std::uint32_t) = {};
std::atomic<std::uint32_t> g_sounds_times{0}, g_sounds_here{0}, g_sounds_us{0}, g_sounds_wait_us{0};

std::uint32_t word(std::uint32_t a) { return load<std::uint32_t>(g_ram + (a & (kRamSize - 4))); }

void make_sounds(Room &r) {
    const std::uint64_t from = clock_us();
    Cpu &c = r.cpu;
    for (; g_sound_at <= g_sound_many; ++g_sound_at) {
        const bool car = g_sound_at < g_sound_many;
        c.r[4].sd[0] = static_cast<std::int32_t>(car ? word(g_sound_list + g_sound_at * 4) : g_race + 0xE170);
        c.r[5].sd[0] = static_cast<std::int32_t>(car ? g_camera : g_its_cars);
        c.r[6].sd[0] = word(g_race + 3272) != 0;
        c.r[29].sd[0] = kSoundStack + kStack - 64;
        c.r[31].sd[0] = static_cast<std::int32_t>(kHandlerReturn);
        const std::int32_t budget = kStopSounds ? kStopSounds : kPlenty;
        c.budget = budget;
        const bool back = ee::run_there(c, g_ram, g_sound_run[car ? 0 : 1]);
        g_used.fetch_add(budget - c.budget, std::memory_order_relaxed);
        if (back) continue;
        g_stays[0] = {c, 0};
        g_stops.fetch_add(1, std::memory_order_relaxed);
        g_sound_stays = true;
        break;
    }
    g_sounds_us.fetch_add(static_cast<std::uint32_t>(clock_us() - from), std::memory_order_relaxed);
}

void remember_found() {
#ifdef __arm__
    for (std::uint32_t n = std::min<std::uint32_t>(g_found_many.load(), 64); n--;) ee::know(g_found[n].at, g_found[n].run);
#endif
    g_found_many.store(0);
}
}

bool sounds(std::uint32_t race, std::uint32_t camera, std::uint32_t cars) {
    if (!kHow || kWithoutSounds || g_sounds || kernel::in_handler() || (kHow == 1 && !g_running.load(std::memory_order_relaxed))) return false;
    for (const std::uint32_t a : {race, camera, cars})
        if (a < 0x100000 || a >= kRamSize - 0x20000) return false;
    if (word(race + 3280) || word(race + 3396)) return false;
    if (static_cast<std::int32_t>(word(camera + 2488)) >= 2) return false;
    const std::uint32_t list = word(cars + 96);
    if (list < 0x100000 || list >= kRamSize - 16) return false;
    g_race = race, g_camera = camera, g_its_cars = cars, g_sound_many = word(list), g_sound_list = word(list + 8), g_sound_at = 0;
    if (!g_sound_many || g_sound_many > 16 || g_sound_list < 0x100000 || g_sound_list >= kRamSize - 64) return false;
    if (!g_sound_run[1] && (!(g_sound_run[0] = ee::run_of(kSound)) || !(g_sound_run[1] = ee::run_of(kOthers)))) return false;
#ifdef PS2_FAST_FLOAT
    vu::update_flags(g_cpu.vu0);
#endif
    for (Room &r : g_room) std::memcpy(static_cast<void *>(&r.cpu), &g_cpu, sizeof g_cpu);
    g_used.store(0, std::memory_order_relaxed);
    g_sound_stays = false;
    g_on = g_sounds = true;
    g_sounds_times.fetch_add(1, std::memory_order_relaxed);
    mark(timeline::kGame, timeline::kSounds);
    g_made.store(kAsked, std::memory_order_release);
    if (kHow == 1) {
        ring();
        while (kPatient && g_made.load(std::memory_order_acquire) == kAsked) std::this_thread::yield();
    } else if (kHow == 2) g_made.store(kTaken), make_sounds(g_room[0]), g_made.store(kMade);
    return true;
}

void join() {
    if (!g_sounds) return;
    mark(timeline::kGame, timeline::kJoin);
    std::uint32_t asked = kAsked;
    if (g_made.compare_exchange_strong(asked, kTaken)) {
        g_sounds_here.fetch_add(1, std::memory_order_relaxed);
        g_joining.store(true);
        make_sounds(g_room[0]);
    } else if (g_made.load(std::memory_order_acquire) != kMade) {
        const std::uint64_t from = clock_us();
        g_joining.store(true);
        for (unsigned turns = 0; g_made.load(std::memory_order_acquire) != kMade; ++turns) {
            if (answer()) continue;
            if (turns < 5000) {
                idle(turns);
                continue;
            }
            const std::uint32_t news = g_news.load(std::memory_order_acquire);
            g_asleep.store(true);
            if (g_made.load() != kMade && !g_request.load()) gs::queue::wait_for(Why::side, g_news, news);
            g_asleep.store(false);
        }
        g_sounds_wait_us.fetch_add(static_cast<std::uint32_t>(clock_us() - from), std::memory_order_relaxed);
    }
    while (g_sound_stays) {
        g_on = g_sounds = g_sound_stays = false;
        std::memcpy(static_cast<void *>(&g_room[0].cpu), &g_stays[0].cpu, sizeof(Cpu));
        kernel::run_on(g_room[0].cpu);
        g_on = g_sounds = true;
        ++g_sound_at;
        make_sounds(g_room[0]);
    }
    g_on = g_sounds = false;
    g_joining.store(false);
    g_made.store(kNothing, std::memory_order_relaxed);
    remember_found();
    g_cpu.budget -= g_used.load(std::memory_order_relaxed);
    mark(timeline::kGame, timeline::kJoined);
}

std::int32_t cars(int group, std::uint32_t world, std::uint32_t first, std::uint32_t count) {
    if (!kHow || first >= count || count - first < 2 || count - first > kMost || world >= kRamSize - 0x20000) return 0;
    if (kHow == 1 && !g_running.load(std::memory_order_relaxed)) return 0;
    if (g_sounds) join();
    const std::uint64_t from = clock_us();
    g_group = group, g_world = world, g_first = first, g_count = count - first;
    const Group &g = kGroup[group];
    if (!g_run[group][0])
        for (int s = 0; s < g.all; ++s)
            if (!(g_run[group][s] = ee::run_of(g.at[s]))) return g_run[group][0] = nullptr, 0;
#ifdef PS2_FAST_FLOAT
    vu::update_flags(g_cpu.vu0);
#endif
    for (Room &r : g_room) std::memcpy(static_cast<void *>(&r.cpu), &g_cpu, sizeof g_cpu);
    g_stopped.store(0, std::memory_order_relaxed), g_used.store(0, std::memory_order_relaxed);
    g_on = true;
    g_called.store(static_cast<std::uint32_t>(from), std::memory_order_relaxed);
    mark(timeline::kGame, timeline::kGroup);
    bool whole = true;
    for (int part = g.wait ? 0 : 1; whole && part < 2; ++part) {
        g_from = part ? g.wait : 0, g_to = part ? g.apart : g.wait;
        g_through.store(0, std::memory_order_relaxed);
        if (!part) g_more.store(true, std::memory_order_relaxed);
        g_taken.store(~0u << g_count, std::memory_order_release);
        if (part) g_more.store(false, std::memory_order_release);
        if (kHow == 1 && !g_from) ring();
        while (kPatient && kHow == 1 && g_taken.load(std::memory_order_acquire) == ~0u << g_count) std::this_thread::yield();
        go_through(g_room[0], kHow == 3);
        if (kHow == 1) {
            const std::uint64_t waits = clock_us();
            wait_until_through();
            g_wait_us.fetch_add(static_cast<std::uint32_t>(clock_us() - waits), std::memory_order_relaxed);
        }
        whole = !g_stopped.load(std::memory_order_acquire);
    }
    g_more.store(false, std::memory_order_release);
    std::uint32_t k = 0;
    if (whole) {
        g_through.store((1u << g_count) - 1, std::memory_order_relaxed);
        for (; whole && g.apart < g.all && k < g_count; ++k) whole = through(g_room[0], k, g.apart, g.all);
        if (!whole) g_rest = true, g_car = k - 1, g_step = g_stays[g_car].step;
    } else g_rest = false, g_car = ~0u;
    g_on = false;
    remember_found();
    mark(timeline::kGame, timeline::kGroupDone);
    g_times.fetch_add(1, std::memory_order_relaxed), g_cars.fetch_add(g_count, std::memory_order_relaxed);
    g_us[group].fetch_add(static_cast<std::uint32_t>(clock_us() - from), std::memory_order_relaxed);
    const std::int32_t used = std::max(g_used.load(std::memory_order_relaxed), 1);
    if (whole) return used;
    g_cpu.budget -= used;
    g_aside = g_cpu;
    g_unfinished = true;
    if (g_rest) enter(g_stays[g_car].cpu, g_stays[g_car].cpu.pc);
    else next();
    return -1;
}

void run_thread() {
    gs::queue::role() = gs::queue::Role::Side;
    g_running.store(true);
    for (std::uint32_t heard = g_bell.load(std::memory_order_acquire);;) {
        for (std::uint32_t now; (now = g_bell.load(std::memory_order_acquire)) == heard;) gs::queue::wait(g_bell, heard);
        heard = g_bell.load(std::memory_order_acquire);
        const std::uint64_t from = clock_us();
        beside::help(2);
        if (std::uint32_t wanted = kAsked; g_made.load(std::memory_order_relaxed) == kAsked && g_made.compare_exchange_strong(wanted, kTaken)) {
            mark(timeline::kCars, timeline::kSounds);
            make_sounds(g_room[1]);
            g_made.store(kMade);
            mark(timeline::kCars, timeline::kGroupDone);
            tell();
            continue;
        }
        std::uint32_t n = 0;
        unsigned turn = 0;
        for (bool more = true; more;) {
            const std::uint32_t some = go_through(g_room[1], true);
            if (some) tell();
            n += some;
            more = some || g_more.load(std::memory_order_acquire) || ~g_taken.load(std::memory_order_relaxed);
            if (!some) idle(turn++);
        }
        if (n) {
            g_helped.fetch_add(n, std::memory_order_relaxed);
            g_help_us.fetch_add(static_cast<std::uint32_t>(clock_us() - from), std::memory_order_relaxed);
        }
    }
}

void ring() {
    g_bell.fetch_add(1, std::memory_order_release);
    gs::queue::notify(g_bell);
}

void found(std::uint32_t at, std::uint32_t (*run)(std::uint32_t)) {
    if (const std::uint32_t n = g_found_many.fetch_add(1); n < 64) g_found[n] = {at, run};
}

bool running() { return g_running.load(std::memory_order_relaxed); }
bool is(const Cpu &c) { return &c == &g_room[0].cpu || &c == &g_room[1].cpu; }

bool alone(Cpu &c) {
    if (g_sounds) {
        for (unsigned turn = 0; !g_joining.load(std::memory_order_acquire) && kHow == 1; ++turn) idle(turn);
        return true;
    }
    const std::uint32_t before = (1u << (&c == &g_room[0].cpu ? g_room[0] : g_room[1]).car) - 1;
    if (kHow > 1) return !(g_stopped.load(std::memory_order_relaxed) & before);
    for (unsigned turn = 0;; ++turn) {
        if (g_stopped.load(std::memory_order_acquire) & before) return false;
        if ((g_through.load(std::memory_order_acquire) & before) == before) return true;
        idle(turn);
    }
}

std::uint32_t hand_back(Cpu &c, std::uint32_t pc) {
#ifndef PS2_VITA
    static std::atomic<unsigned> said{0};
    if (said++ < 60) std::fprintf(stderr, "[side] frame %llu: stopped at %08X (v1 %X, ra %08X)\n", static_cast<unsigned long long>(frame_count()), pc, c.r[3].w[0], c.r[31].w[0]);
#endif
    c.pc = pc | kUnwind;
    return 1;
}

bool more_time(Cpu &c) {
    if (kStopAfter || kStopSounds) return true;
    c.budget += kPlenty;
    return false;
}

void on_the_game(Cpu &c, const std::function<void()> &what) {
    if (&c == &g_room[0].cpu) return what();
    const std::uint32_t seen = g_answered.load(std::memory_order_acquire);
    g_request.store(&what);
    tell();
    while (g_answered.load(std::memory_order_acquire) == seen) gs::queue::wait(g_answered, seen);
}

Counts take_counts() {
    Counts c{};
    c.times = g_times.exchange(0), c.cars = g_cars.exchange(0), c.helped = g_helped.exchange(0), c.stopped = g_stops.exchange(0);
    for (int k = 0; k < kGroups; ++k) c.ms[k] = g_us[k].exchange(0) / 1000.0;
    c.sounds = g_sounds_times.exchange(0), c.sounds_here = g_sounds_here.exchange(0), c.sounds_ms = g_sounds_us.exchange(0) / 1000.0, c.sounds_waited_ms = g_sounds_wait_us.exchange(0) / 1000.0;
    c.waited_ms = g_wait_us.exchange(0) / 1000.0, c.help_ms = g_help_us.exchange(0) / 1000.0, c.came_ms = g_came_us.exchange(0) / 1000.0;
    return c;
}

}
