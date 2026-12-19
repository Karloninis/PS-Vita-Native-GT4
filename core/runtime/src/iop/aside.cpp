#include "aside.hpp"

#include "iop.hpp"
#include "kernel.hpp"
#include "sif.hpp"
#include "spu2.hpp"
#include "../gs/queue.hpp"

#include "ps2/fast_float.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace ps2::iop::aside {

std::uint64_t g_run = 0;

namespace {

enum Whose : std::uint32_t { kNobodys, kTheGames, kItsOwn };

constexpr std::uint64_t kStep = 20000, kStride = 80000;
constexpr std::uint64_t kAhead = 2400000;
constexpr std::uint64_t kPatience = 60000;
constexpr gs::queue::Type kMemory = gs::queue::kGif, kPacket = gs::queue::kGifRef;

std::atomic<bool> g_there{false};
std::atomic<std::uint32_t> g_whose{kNobodys};
std::atomic<std::uint64_t> g_goal{0};
std::atomic<std::uint64_t> g_seen{0};
alignas(64) std::atomic<std::uint32_t> g_begun{0};
alignas(64) std::atomic<std::uint32_t> g_progress{0};
std::atomic<bool> g_watched{false};
gs::queue::Ring g_to, g_back;
unsigned g_holds = 0;
std::uint64_t g_behind_until = 0;
Counts g_counts;
bool g_strict = false;

std::uint64_t clock_us() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void happens(What what, const std::uint8_t *data, std::uint32_t bytes) {
    switch (what) {
    case kCall: sif::call_arrives(data, bytes); break;
    case kBlank:
        spu2::frame_over();
        iop::vblank(true);
        break;
    case kBlankOver: iop::vblank(false); break;
    }
}

bool run_to(std::uint64_t time) {
    while (g_run < time || kernel::left_off()) {
        const std::uint64_t to = here() ? std::min(time, g_run + (g_watched.load(std::memory_order_relaxed) ? kStep : kStride)) : time;
        {
            PS2_SPAN_OF(track(), kInputOutput);
            iop::run(to > g_run ? to - g_run : 0);
        }
        if (to > g_run) g_run = to;
        if (kernel::left_off()) return false;
        g_seen.store(g_run, std::memory_order_release);
        if (here() && g_watched.load()) {
            g_progress.fetch_add(1);
            gs::queue::notify(g_progress);
        }
    }
    return true;
}

bool catch_up() {
    for (;;) {
        gs::queue::Header h;
        const std::uint8_t *data;
        if (g_to.active() && g_to.peek(h, data)) {
            if (!run_to(static_cast<std::uint64_t>(h.arg1) << 32 | h.arg0)) return false;
            std::uint32_t what, bytes;
            std::memcpy(&what, data, 4);
            std::memcpy(&bytes, data + 4, 4);
            happens(static_cast<What>(what), data + 16, bytes);
            g_to.pop(h);
            continue;
        }
        const std::uint64_t goal = g_goal.load();
        if (goal <= g_run && !kernel::left_off()) {
            g_seen.store(g_run);
            return true;
        }
        if (!run_to(goal)) return false;
    }
}

bool more() { return g_goal.load() > g_seen.load(std::memory_order_relaxed) || !g_to.empty(); }

void let_go() {
    g_whose.store(kNobodys);
    g_progress.fetch_add(1);
    if (g_watched.load()) gs::queue::notify(g_progress);
}

void work() {
    for (;;) {
        const bool done = catch_up();
        let_go();
        if (!done) return;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (!more()) return;
        std::uint32_t whose = kNobodys;
        if (!g_whose.compare_exchange_strong(whose, kItsOwn)) return;
    }
}

bool take_back() {
    gs::queue::Header h;
    const std::uint8_t *data;
    bool news = false;
    while (g_back.peek(h, data)) {
        if (h.type == kMemory) {
            about_to_write(h.arg0, h.arg1);
            std::memcpy(ps2::g_ram + h.arg0, data, h.arg1);
            watch_span(h.arg0, h.arg1, "iop");
        } else sif::packet_arrives(data, h.arg1);
        g_back.pop(h);
        news = true;
    }
    return news;
}

template <typename Done>
bool wait_until(Done done) {
    bool news = false;
    for (int k = 0; k < 400; ++k)
        if (done()) return news;
    const std::uint64_t from = clock_us();
    g_watched.store(true);
    for (;;) {
        const std::uint32_t seen = g_progress.load();
        if (done()) break;
        news |= take_back();
        gs::queue::wait(g_progress, seen, 2);
    }
    g_watched.store(false);
    ++g_counts.waits;
    g_counts.waited_us += clock_us() - from;
    return news;
}

bool take() {
    std::uint32_t whose = kNobodys;
    if (g_whose.compare_exchange_strong(whose, kTheGames)) return false;
    return wait_until([] {
        std::uint32_t w = kNobodys;
        return g_whose.load(std::memory_order_relaxed) == kNobodys && g_whose.compare_exchange_strong(w, kTheGames);
    });
}

bool g_apart = false;

bool in_place(std::uint64_t time) {
    PS2_SPAN(g_main, kInputOutput);
    if (time > g_goal.load(std::memory_order_relaxed)) g_goal.store(time);
    catch_up();
    g_seen.store(g_run, std::memory_order_relaxed);
    return take_back();
}

}

#ifdef PS2_VITA
static std::uint32_t g_its_thread = 0;
bool here() { return gs::queue::this_thread() == g_its_thread; }
#else
static thread_local bool g_here = false;
bool here() { return g_here; }
#endif

void run_thread() {
    gs::queue::role() = gs::queue::Role::Aside;
#ifdef PS2_VITA
    g_its_thread = gs::queue::this_thread();
    g_apart = true;
#else
    g_here = true;
    if (const char *const how = std::getenv("PS2_IOP_THREAD")) g_strict = std::atoi(how) == 2, g_apart = std::atoi(how) == 1;
#endif
    fast_float_mode();
    g_to.start(256u << 10);
    g_back.start(2u << 20);
    g_there.store(true);
    for (std::uint32_t seen = 0;;) {
        while (g_begun.load() == seen) gs::queue::wait(g_begun, seen);
        seen = g_begun.load();
        work();
        static std::uint32_t times = 0;
        if (++times % 16 == 0) PS2_SPAN_NEXT(g_aside, 61);
    }
}

bool apart() { return g_apart && g_there.load(std::memory_order_acquire) && !g_holds && !sif::answer_due(); }
bool apart_at_need() {
    if (!g_apart || !g_there.load(std::memory_order_acquire) || g_holds) return false;
    g_behind_until = now() + kAhead * 2;
    return true;
}

bool reach(std::uint64_t time, bool resting) {
    if (!g_there.load(std::memory_order_acquire)) {
        if (time > g_run || kernel::left_off()) {
            PS2_SPAN(g_main, kInputOutput);
            run_to(time);
        }
        sif::pump();
        return false;
    }
    bool news = take_back();
    if (g_holds) {
        news |= in_place(time);
    } else {
        if (time > g_goal.load(std::memory_order_relaxed)) g_goal.store(time);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        std::uint32_t whose = kNobodys;
        if (g_whose.compare_exchange_strong(whose, kTheGames)) {
            const std::uint64_t gone = time > g_run ? time - g_run : 0;
            const bool said = !g_to.empty();
            if (resting || kernel::left_off() || (!said && kernel::quiet(gone))) {
                if (said || !kernel::quiet(gone)) ++g_counts.in_place;
                news |= in_place(time);
                g_whose.store(kNobodys);
            } else if (!g_strict && !said && gone < kPatience) {
                g_whose.store(kNobodys);
            } else {
                ++g_counts.begun;
                g_whose.store(kItsOwn);
                g_begun.fetch_add(1);
                gs::queue::notify(g_begun);
            }
        } else if (resting) {
            news |= take();
            news |= in_place(time);
            g_whose.store(kNobodys);
        }
        if (g_strict && !resting) {
            news |= take();
            news |= in_place(time);
            g_whose.store(kNobodys);
        } else {
            const std::uint64_t ahead = time < g_behind_until ? kAhead * 3 : kAhead;
            if (time > g_seen.load(std::memory_order_acquire) + ahead) news |= wait_until([time, ahead] { return g_whose.load() != kItsOwn || time <= g_seen.load(std::memory_order_acquire) + ahead; });
        }
    }
    sif::pump();
    return news;
}

void send(What what, const void *data, std::uint32_t bytes) {
    const std::uint64_t time = now();
    if (!g_there.load(std::memory_order_acquire) || g_holds) {
        reach(time, true);
        happens(what, static_cast<const std::uint8_t *>(data), bytes);
        return;
    }
    static std::uint8_t message[16 + 4096 * 2];
    const std::uint32_t head[4] = {what, bytes, 0, 0};
    if (16 + bytes > sizeof message) {
        const Hold hold;
        happens(what, static_cast<const std::uint8_t *>(data), bytes);
        return;
    }
    std::memcpy(message, head, sizeof head);
    if (bytes) std::memcpy(message + 16, data, bytes);
    g_to.post(gs::queue::kVblank, static_cast<std::uint32_t>(time), static_cast<std::uint32_t>(time >> 32), message, 16 + bytes);
    reach(time, false);
}

Hold::Hold() {
    if (!g_there.load(std::memory_order_acquire)) {
        reach(now(), true);
        return;
    }
    counts_ = true;
    if (!g_holds++) {
        ++g_counts.held;
        take();
    }
    in_place(now());
    sif::pump();
}

Hold::~Hold() {
    if (counts_ && !--g_holds) g_whose.store(kNobodys);
}

void restart() {
    g_goal.store(g_run);
    g_seen.store(g_run);
}

void write(std::uint32_t at, const void *from, std::uint32_t bytes, const char *who) {
    at &= ps2::kRamSize - 1;
    bytes = std::min(bytes, ps2::kRamSize - at);
    if (!bytes) return;
    if (here()) {
        for (std::uint32_t done = 0; done < bytes;) {
            const std::uint32_t n = std::min(bytes - done, 64u << 10);
            g_back.post(kMemory, at + done, n, static_cast<const std::uint8_t *>(from) + done, n);
            done += n;
        }
        return;
    }
    about_to_write(at, bytes);
    std::memcpy(ps2::g_ram + at, from, bytes);
    watch_span(at, bytes, who);
}

void packet(const void *bytes, std::uint32_t size) {
    if (here()) g_back.post(kPacket, 0, size, bytes, size);
    else sif::packet_arrives(bytes, size);
}

Counts take_counts() {
    const Counts c = g_counts;
    g_counts = {};
    return c;
}

}
