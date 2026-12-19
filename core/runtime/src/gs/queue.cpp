#include "queue.hpp"
#include "../spans.hpp"
#include "../timeline.hpp"
#ifdef PS2_GPU_VU
#include "gpu_vu.hpp"
#endif

#include "../copy.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/threading.h>
#elif defined(PS2_VITA)
#include <psp2/kernel/threadmgr.h>
#elif defined(__linux__)
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#else
#include <chrono>
#include <thread>
#endif

namespace ps2::gs::queue {

std::atomic<bool> g_at_work[static_cast<int>(Role::count)] = {};
void (*g_woken)(Role role) = nullptr;

namespace {

constexpr std::uint32_t align16(std::uint32_t n) { return (n + 15) & ~15u; }

PS2_HOT void copy(std::uint8_t *to, const void *data, std::uint32_t bytes) {
    if (reinterpret_cast<std::uintptr_t>(data) & 3u) std::memcpy(to, data, bytes);
    else copy_words(to, data, bytes);
}

Ring g_render, g_vu;
#ifndef PS2_VITA
thread_local Role g_role = Role::Emulation;
#endif
std::atomic<std::uint64_t> g_waited_us[static_cast<int>(Role::count)] = {};

int lane() {
    switch (static_cast<Role>(role())) {
    case Role::Emulation: return timeline::kGame;
    case Role::Vu: return timeline::kVector;
    case Role::Render: return timeline::kDrawing;
    case Role::Beside: return timeline::kPicture;
    case Role::Side: return timeline::kCars;
    case Role::Sound: return timeline::kSound;
    case Role::Aside: return timeline::kSecond;
    default: return -1;
    }
}
void in_timeline(timeline::What what) {
    if (!timeline::g_on.load(std::memory_order_relaxed)) [[likely]] return;
    if (const int l = lane(); l >= 0) timeline::add(static_cast<timeline::Lane>(l), what);
}

struct WaitTimer {
    WaitTimer() {
        g_at_work[static_cast<int>(static_cast<Role>(role()))].store(false, std::memory_order_relaxed);
        in_timeline(timeline::kWaits);
    }
#ifdef PS2_VITA
    static spans::Track &track() {
        switch (static_cast<Role>(role())) {
        case Role::Emulation: return spans::g_main;
        case Role::Vu: return spans::g_vector;
        case Role::Film: return spans::g_film;
        case Role::Disc: return spans::g_disc;
        case Role::Sound: return spans::g_sound;
        case Role::Aside: return spans::g_aside;
        case Role::Beside: return spans::g_beside;
        case Role::Side: return spans::g_side;
        default: return spans::g_drawing;
        }
    }
    const spans::Span span{track(), spans::kWaiting};
#endif
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~WaitTimer() {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        const Role own = role();
        g_waited_us[static_cast<int>(own)].fetch_add(static_cast<std::uint64_t>(us), std::memory_order_relaxed);
        g_at_work[static_cast<int>(own)].store(true, std::memory_order_relaxed);
        if (g_woken && (own == Role::Aside || own == Role::Sound)) g_woken(own);
        in_timeline(timeline::kWorks);
    }
};

#ifdef PS2_VITA
SceUID event_of(const std::atomic<std::uint32_t> &word) {
    constexpr unsigned kMost = 64;
    static const struct Events {
        SceUID id[kMost];
        Events() {
            for (SceUID &e : id) e = sceKernelCreateEventFlag("ps2_wait", SCE_EVENT_WAITMULTIPLE, 0, nullptr);
        }
    } events;
    static std::atomic<std::uintptr_t> words[kMost];
    const auto at = reinterpret_cast<std::uintptr_t>(&word);
    for (unsigned k = at >> 6, tries = 0; tries < kMost; ++k, ++tries) {
        std::uintptr_t there = words[k % kMost].load(std::memory_order_acquire);
        if (there == at || (!there && (words[k % kMost].compare_exchange_strong(there, at) || there == at))) return events.id[k % kMost];
    }
    return events.id[0];
}

void futex_wait(std::atomic<std::uint32_t> &word, std::uint32_t seen, int timeout_ms) {
    const SceUID event = event_of(word);
    unsigned left = timeout_ms < 0 ? ~0u : static_cast<unsigned>(timeout_ms) * 1000u;
    while (word.load() == seen && left) {
        SceUInt32 slice = left < 2000u ? left : 2000u;
        const unsigned asked = slice;
        unsigned bits = 0;
        sceKernelWaitEventFlag(event, 1, SCE_EVENT_WAITOR | SCE_EVENT_WAITCLEAR, &bits, &slice);
        if (timeout_ms >= 0) left -= asked;
    }
}

void futex_wake(std::atomic<std::uint32_t> &word) { sceKernelSetEventFlag(event_of(word), 1); }
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
void futex_wait(std::atomic<std::uint32_t> &word, std::uint32_t seen, int timeout_ms) {
    timespec limit{timeout_ms / 1000, static_cast<long>(timeout_ms % 1000) * 1000000L};
    syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAIT_PRIVATE, seen, timeout_ms < 0 ? nullptr : &limit, nullptr, 0);
}

void futex_wake(std::atomic<std::uint32_t> &word) { syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0); }
#endif

}

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(void, ps2_wait_async, (std::atomic<std::uint32_t> *word, std::uint32_t seen, int timeout_ms), {
    const result = Atomics.waitAsync(HEAP32, word >> 2, seen, timeout_ms);
    if (result.async) await result.value;
});
#endif

void add_waited(Role role, std::uint64_t us) { g_waited_us[static_cast<int>(role)].fetch_add(us, std::memory_order_relaxed); }
double waited_ms(Role role) { return static_cast<double>(g_waited_us[static_cast<int>(role)].load(std::memory_order_relaxed)) / 1000.0; }

void wait(std::atomic<std::uint32_t> &value, std::uint32_t seen, int timeout_ms) {
    const WaitTimer timer;
#ifdef __EMSCRIPTEN__
    emscripten_futex_wait(&value, seen, timeout_ms < 0 ? INFINITY : timeout_ms);
#elif defined(__linux__) || defined(PS2_VITA)
    futex_wait(value, seen, timeout_ms);
#else
    value.wait(seen);
#endif
}

std::atomic<std::uint64_t> g_why_us[static_cast<int>(Why::count)] = {};
std::atomic<std::uint32_t> g_why_times[static_cast<int>(Why::count)] = {};

void wait_for(Why why, std::atomic<std::uint32_t> &value, std::uint32_t seen) {
    const auto from = std::chrono::steady_clock::now();
    wait(value, seen);
    g_why_us[static_cast<int>(why)].fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from).count()), std::memory_order_relaxed);
    g_why_times[static_cast<int>(why)].fetch_add(1, std::memory_order_relaxed);
}

void notify(std::atomic<std::uint32_t> &value) {
#ifdef __EMSCRIPTEN__
    emscripten_futex_wake(&value, INT_MAX);
#elif defined(__linux__) || defined(PS2_VITA)
    futex_wake(value);
#else
    value.notify_all();
#endif
}

Ring &render() { return g_render; }
Ring &vu() { return g_vu; }
#ifdef PS2_VITA
std::uint32_t g_vu_thread = 0, g_render_thread = 0, g_film_thread = 0, g_disc_thread = 0, g_sound_thread = 0, g_aside_thread = 0, g_beside_thread = 0, g_side_thread = 0;
#else
Role &role() { return g_role; }
#endif

Ring &outbox() {
    if (role() == Role::Emulation && g_vu.active()) return g_vu;
    return g_render;
}

bool active() { return g_render.active(); }
bool vu_active() { return g_vu.active(); }

void post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) {
#ifdef PS2_GPU_VU
    if (gpu_vu::active() && role() == Role::Vu) gpu_vu::flush();
#endif
    outbox().post(type, arg0, arg1, data, bytes);
}

void Ring::start(std::size_t capacity) {
    memory_ = std::make_unique<std::uint8_t[]>(capacity + 128);
    buffer_ = reinterpret_cast<std::uint8_t *>((reinterpret_cast<std::uintptr_t>(memory_.get()) + 63) & ~static_cast<std::uintptr_t>(63));
    capacity_ = static_cast<std::uint32_t>(capacity);
    if (capacity_ & (capacity_ - 1)) std::abort();
}

std::uint32_t Ring::reserve(std::uint32_t need) {
    std::uint32_t head = head_.load(std::memory_order_relaxed);
    for (;;) {
        const std::uint32_t pos = head & (capacity_ - 1);
        const std::uint32_t pad = pos + need > capacity_ ? capacity_ - pos : 0;
        if (head + pad + need - tail_seen_ <= capacity_ || head + pad + need - (tail_seen_ = tail_.load(std::memory_order_acquire)) <= capacity_) {
            if (pad) {
                const Header wrap{kWrap, 0, 0, 0};
                std::memcpy(buffer_ + pos, &wrap, sizeof wrap);
                head += pad;
            }
            return head;
        }
        const std::uint32_t seen = freed_.load(std::memory_order_acquire);
        held_ = 0;
        rouse();
        producer_waiting_.store(1);
        if (head + pad + need - tail_.load() > capacity_) wait(freed_, seen);
    }
}

#ifdef PS2_COUNT_POSTS
namespace {
struct Posts { std::atomic<std::uint64_t> calls{0}, bytes{0}; } g_posts[8][32][4];
std::uint64_t g_posts_from = 0;
}
extern "C" void memhist_on() {
    for (auto &r : g_posts) for (auto &t : r) for (Posts &p : t) p.calls = 0, p.bytes = 0;
    g_posts_from = frame_count();
}
extern "C" void memhist_off() {
    const double frames = static_cast<double>(frame_count() - g_posts_from);
    for (int r = 0; r < 8; ++r)
        for (int t = 0; t < 32; ++t)
            for (int a = 0; a < 4; ++a)
                if (const Posts &p = g_posts[r][t][a]; p.calls) std::fprintf(stderr, "[posts] role %d type %d path %d: %.1f calls, %.1f KB per frame\n", r, t, a, static_cast<double>(p.calls) / frames, static_cast<double>(p.bytes) / 1024.0 / frames);
}
#endif

void Ring::post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) {
#ifdef PS2_COUNT_POSTS
    Posts &one = g_posts[static_cast<int>(static_cast<Role>(role())) & 7][type & 31][type == kGif || type == kGifRef ? arg0 & 3 : 0];
    ++one.calls, one.bytes += bytes;
#endif
    if (open_) close();
    const std::uint32_t need = sizeof(Header) + align16(bytes), head = reserve(need);
    std::uint8_t *const at = place(head);
    const Header h{type, bytes, arg0, arg1};
    std::memcpy(at, &h, sizeof h);
    if (bytes) copy(at + sizeof h, data, bytes);
    head_.store(head + need, std::memory_order_release);
    if (patience_ && (type == kStrip || type == kGif || type == kGifRef || type == kView) && ++held_ < patience_) return;
    held_ = 0;
    rouse();
}

void Ring::append(Type type, const void *data, std::uint32_t bytes, std::uint32_t most) {
    if (open_ && (open_type_ != type || open_bytes_ + bytes > open_most_)) close();
    if (!open_) {
        open_at_ = reserve(sizeof(Header) + align16(most));
        open_ = true;
        open_type_ = type;
        open_bytes_ = 0;
        open_most_ = most;
    }
    copy(place(open_at_) + sizeof(Header) + open_bytes_, data, bytes);
    open_bytes_ += bytes;
}

void Ring::close() {
    open_ = false;
    const Header h{open_type_, open_bytes_, 0, 0};
    std::memcpy(place(open_at_), &h, sizeof h);
    head_.store(open_at_ + sizeof(Header) + align16(open_bytes_), std::memory_order_release);
    if (patience_ && ++held_ < patience_) return;
    held_ = 0;
    rouse();
}

void Ring::rouse() {
    posted_.fetch_add(1);
    if (consumer_waiting_.exchange(0)) notify(posted_);
}

void Ring::say_freed() {
    tail_.store(read_, std::memory_order_release);
    unsaid_ = 0;
    freed_.fetch_add(1);
    if (producer_waiting_.exchange(0)) notify(freed_);
}

void Ring::wake() {
    posted_.fetch_add(1);
#if !defined(__EMSCRIPTEN__) && !defined(__linux__) && !defined(PS2_VITA)
    if (consumer_waiting_.exchange(0)) {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        wake_cv_.notify_all();
    }
#else
    if (consumer_waiting_.exchange(0)) notify(posted_);
#endif
}

void Ring::wait_for_work(int timeout_ms) {
    const std::uint32_t seen = posted_.load();
    consumer_waiting_.store(1);
    if (head_.load() != tail_.load()) {
        consumer_waiting_.store(0);
        return;
    }
    const WaitTimer timer;
#ifdef __EMSCRIPTEN__
    if (emscripten_is_main_browser_thread()) ps2_wait_async(&posted_, seen, timeout_ms);
    else emscripten_futex_wait(&posted_, seen, timeout_ms);
#elif defined(__linux__) || defined(PS2_VITA)
    futex_wait(posted_, seen, timeout_ms);
#else
    std::unique_lock<std::mutex> lock(wake_mutex_);
    const auto woken = [&] { return posted_.load() != seen || head_.load() != tail_.load(); };
    if (timeout_ms < 0) wake_cv_.wait(lock, woken);
    else wake_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), woken);
    consumer_waiting_.store(0);
#endif
}

}
