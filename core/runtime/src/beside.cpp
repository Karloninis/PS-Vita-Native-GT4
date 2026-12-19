#include "beside.hpp"

#include "dmac.hpp"
#include "gs/between.hpp"
#include "gs/queue.hpp"
#include "kernel.hpp"
#include "side.hpp"
#include "spans.hpp"
#include "timeline.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2/vu.hpp"

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
#include <csignal>
#include <execinfo.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ps2 {
extern std::uint8_t g_vu0_mem[4096];
}

namespace ps2::beside {

using timeline::mark;

void lists_taken();

bool g_away = false, g_no_wait = false;
std::uint32_t g_touched[kRamSize / 1024] = {}, g_sending = 0;

namespace {
std::uint32_t g_number = 0, g_number_sent = 0;
std::uint32_t g_frame_there = 0, g_frame_here = 0, g_frame_sent = 0;
void touched(std::uint32_t at) { __atomic_store_n(&g_touched[at >> 10], g_number, __ATOMIC_RELAXED); }

constexpr std::uint32_t kDrawAll = 0x00100EA0;
constexpr std::uint32_t kToDraw = 0x00617CF8;
constexpr std::uint32_t kFirstKind = 0x00659A28, kLastKind = 0x00659BA0;
constexpr std::uint32_t kDrawsRace = 0x0033D970, kDraws = 33 * 4;
constexpr std::uint32_t kBack = 0x00101414;
constexpr std::uint32_t kListsFrom = 0x006DEB00, kListsTo = 0x0081EB00;
constexpr std::int32_t kMostCycles = 60000000;
#ifdef PS2_VITA
constexpr bool kSoon = false;
constexpr bool kEarly = true;
#else
const bool kSoon = std::getenv("PS2_BESIDE_SOON");
const bool kEarly = !std::getenv("PS2_BESIDE_LATE");
#endif
const std::uint32_t kMostAtOnce = kSoon ? kNotes : (1u << 20) / kNoteSize;
const std::uint32_t kUsual = kSoon ? 2 : 20;

constexpr std::uint32_t kReach = 256;

struct Change { std::uint32_t at, old, now; };
struct Range { std::uint32_t at, bytes; };

std::uint8_t *g_second = nullptr, *g_third = nullptr;
alignas(64) std::uint8_t g_pad_before[kScratchpadSize], g_vu0[4096];
struct alignas(256) { std::uint8_t before[64]; Cpu cpu; } g_room;

std::atomic<std::uint32_t> g_asked{0}, g_done{0}, g_news{0}, g_answered{0};
std::atomic<const std::function<void()> *> g_request{nullptr};
std::vector<Range> g_noted[3], g_written;
std::vector<Range> g_fresh[3];
constexpr std::uint32_t kPiece = 1024;
constexpr std::uint32_t kNoPiece = 0x80000000u;
std::atomic<std::uint32_t> g_piece{kNoPiece};
std::atomic<std::uint32_t> g_found{0};
std::atomic<bool> g_left{false};
std::atomic<std::uint32_t> g_busy{0};
std::atomic<std::uint32_t> g_bell{0};
std::atomic<std::uint32_t> g_bytes{0};
std::vector<Change> g_changes;
bool g_run = false, g_stopped = false, g_painted = false;
bool g_endless = false, g_astray = false;
std::uint32_t g_from = 0, g_sp = 0, g_stack = 0, g_stack_end = 0;
int g_thread = 0, g_priority = 0;
bool g_stop_after = false;

int g_step = 0;
bool g_waits = false;
bool g_idle = false;
#ifdef PS2_VITA
constexpr bool kIdle = true;
#else
const bool kIdle = !std::getenv("PS2_NO_IDLE");
#endif
bool g_taken_over = false;
Cpu g_aside;
std::uint32_t g_frame_end = 0, g_race = 0, g_seen = 0;
bool g_backlog = true;
constexpr std::uint32_t kHalf = (kListsTo - kListsFrom) / 2;
bool g_there = false;
bool g_in_place = false;
std::uint32_t g_good = 0;
std::uint32_t g_half = 0;
std::vector<Range> g_lists;
std::vector<Range> g_brought;
std::uint32_t g_reading = ~0u;
int g_wanted = -1;

std::atomic<std::uint32_t> g_pictures{0}, g_back{0}, g_carried{0}, g_changed{0}, g_both{0};
std::atomic<std::uint64_t> g_build_us{0}, g_wait_us{0}, g_over_us{0};
std::atomic<std::uint32_t> g_stage_us[kStages] = {};
std::uint64_t g_stage_from = 0;
float g_way_ms[4] = {};
std::atomic<std::uint32_t> g_called{0}, g_came_us{0}, g_looked{0}, g_helped{0};
std::atomic<std::uint32_t> g_ways_us[4] = {}, g_ways[4] = {};
Totals g_totals{};
std::atomic<float> g_lately{0};
std::atomic<std::uint64_t> g_last_one{0};

std::uint64_t clock_us() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

void stage(int which) {
    const std::uint64_t now = clock_us();
    if (which >= 0) g_stage_us[which].fetch_add(static_cast<std::uint32_t>(now - g_stage_from), std::memory_order_relaxed);
    g_stage_from = now;
}

std::uint32_t word(std::uint32_t a) { return load<std::uint32_t>(g_ram + (a & (kRamSize - 4))); }

void copy(std::uint8_t *to, const std::uint8_t *from, std::uint32_t bytes) {
#ifdef PS2_FAST_FLOAT
    for (const std::uint8_t *const end = from + bytes; from != end; to += 64, from += 64) {
        __builtin_prefetch(from + 192), __builtin_prefetch(from + 224);
        const uint8x16_t a = vld1q_u8(from), b = vld1q_u8(from + 16), c = vld1q_u8(from + 32), d = vld1q_u8(from + 48);
        vst1q_u8(to, a), vst1q_u8(to + 16, b), vst1q_u8(to + 32, c), vst1q_u8(to + 48, d);
    }
#else
    std::memcpy(to, from, bytes);
#endif
}

#ifdef PS2_FAST_FLOAT
bool nothing_in(uint8x16_t a, uint8x16_t b, uint8x16_t c, uint8x16_t d) {
    const uint8x16_t all = vorrq_u8(vorrq_u8(a, b), vorrq_u8(c, d));
    return !vget_lane_u64(vreinterpret_u64_u8(vorr_u8(vget_low_u8(all), vget_high_u8(all))), 0);
}
bool same64(const std::uint8_t *one, const std::uint8_t *other) {
    __builtin_prefetch(one + 192), __builtin_prefetch(other + 192), __builtin_prefetch(one + 224), __builtin_prefetch(other + 224);
    return nothing_in(veorq_u8(vld1q_u8(one), vld1q_u8(other)), veorq_u8(vld1q_u8(one + 16), vld1q_u8(other + 16)), veorq_u8(vld1q_u8(one + 32), vld1q_u8(other + 32)), veorq_u8(vld1q_u8(one + 48), vld1q_u8(other + 48)));
}
bool empty64(const std::uint8_t *at) { return nothing_in(vld1q_u8(at), vld1q_u8(at + 16), vld1q_u8(at + 32), vld1q_u8(at + 48)); }
#else
bool same64(const std::uint8_t *one, const std::uint8_t *other) { return !std::memcmp(one, other, 64); }
bool empty64(const std::uint8_t *at) {
    const auto *const w = reinterpret_cast<const volatile std::uint64_t *>(at);
    return !(w[0] | w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]);
}
#endif

inline bool carry64(std::uint8_t *to, const std::uint8_t *from, bool stays) {
#ifdef PS2_FAST_FLOAT
    __builtin_prefetch(to + 192), __builtin_prefetch(from + 192), __builtin_prefetch(to + 224), __builtin_prefetch(from + 224);
    const uint8x16_t a = vld1q_u8(from), b = vld1q_u8(from + 16), c = vld1q_u8(from + 32), d = vld1q_u8(from + 48);
    if (nothing_in(veorq_u8(a, vld1q_u8(to)), veorq_u8(b, vld1q_u8(to + 16)), veorq_u8(c, vld1q_u8(to + 32)), veorq_u8(d, vld1q_u8(to + 48))) || stays) return true;
    vst1q_u8(to, a), vst1q_u8(to + 16, b), vst1q_u8(to + 32, c), vst1q_u8(to + 48, d);
#else
    std::uint8_t now[64];
    std::memcpy(now, from, 64);
    if (!std::memcmp(to, now, 64) || stays) return true;
    std::memcpy(to, now, 64);
#endif
    return false;
}

bool look_at_notes(std::uint8_t *const notes, std::uint32_t k, const std::uint32_t end, const std::uint32_t piece, std::vector<Range> &to, std::uint32_t &most) {
    const std::uint32_t from = piece - k;
    while (k < end) {
#ifdef PS2_FAST_FLOAT
        __builtin_prefetch(notes + k + 256), __builtin_prefetch(notes + k + 288);
#endif
        if (!(k & 63u) && k + 64 <= end && empty64(notes + k)) {
            k += 64;
            continue;
        }
        if (!*reinterpret_cast<const volatile std::uint32_t *>(notes + k)) {
            k += 4;
            continue;
        }
        for (const std::uint32_t stop = k + 4; k < stop; ++k) {
            if (!notes[k]) continue;
            if (!most) return false;
            --most;
            notes[k] = 0;
            const std::uint32_t at = (from + k) * kNoteSize, until = std::min(at + kNoteSize + kReach, kRamSize);
            if (!to.empty() && to.back().at + to.back().bytes >= at && to.back().at <= at) to.back().bytes = until - to.back().at;
            else to.push_back({at, until - at});
        }
    }
    return true;
}

void take_notes(std::uint8_t *memory, std::vector<Range> &to) {
    std::uint8_t *const notes = before(memory, kNotesBefore);
    const std::uint32_t first = note_of(memory);
    std::uint32_t most = kNotes;
    to.clear();
    look_at_notes(notes, first, kNotes, 0, to, most) && look_at_notes(notes, 0, first, kNotes - first, to, most);
}

void ring() {
    g_bell.fetch_add(1, std::memory_order_release);
    gs::queue::notify(g_bell);
}

void carry_pieces(int who) {
    std::vector<Range> &fresh = g_fresh[who], &noted = g_noted[who];
    std::uint8_t *const notes = before(g_ram, kNotesBefore);
    const std::uint32_t first = note_of(g_ram);
    std::uint32_t bytes = 0, looked = 0;
    bool came = !who;
    for (std::uint32_t n; (n = g_piece.fetch_add(1, std::memory_order_acq_rel)) < kNotes / kPiece;) {
        if (!came) came = true, g_came_us.fetch_add(static_cast<std::uint32_t>(clock_us()) - g_called.load(std::memory_order_relaxed), std::memory_order_relaxed);
        const std::uint32_t had = g_found.load(std::memory_order_relaxed), most = had < kMostAtOnce ? kMostAtOnce - had : 0;
        std::uint32_t left = most;
        noted.clear();
        const std::uint32_t from = n * kPiece, to = from + kPiece, turn = std::clamp(first, from, to);
        if (!look_at_notes(notes, from, turn, from + kNotes - first, noted, left) || !look_at_notes(notes, turn, to, turn - first, noted, left)) g_left.store(true, std::memory_order_relaxed);
        if (noted.empty()) continue;
        g_found.fetch_add(most - left, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        for (const Range &r : noted) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
            if (static const bool tell = std::getenv("PS2_BESIDE_TELL"); tell) {
                std::string lines;
                for (std::uint32_t k = 0; k < r.bytes; k += 64) lines += std::memcmp(g_second + r.at + k, g_ram + r.at + k, 64) ? 'x' : '.';
                std::fprintf(stderr, "[carried] %llu %08X %u %s\n", static_cast<unsigned long long>(frame_count()), r.at, r.bytes, lines.c_str());
            }
#endif
            looked += r.bytes;
            for (std::uint32_t at = r.at, end = r.at + r.bytes; at != end; at += 64) {
                if (carry64(g_second + at, g_ram + at, at - g_reading < kHalf)) continue;
                if (!fresh.empty() && fresh.back().at + fresh.back().bytes == at) fresh.back().bytes += 64;
                else fresh.push_back({at, 64});
                touched(at);
                bytes += 64;
            }
        }
    }
    g_bytes.fetch_add(bytes, std::memory_order_relaxed);
    g_looked.fetch_add(looked / 64, std::memory_order_relaxed);
    if (who) g_helped.fetch_add(looked / 64, std::memory_order_relaxed);
}

int whom_to_call() {
    static unsigned turn = 0;
    const int ways = side::running() ? 4 : 2;
    if (++turn % 8 == 0) return static_cast<int>(turn / 8) % ways;
    int best = 1;
    for (int k = 0; k < ways; ++k)
        if (g_way_ms[k] < g_way_ms[best]) best = k;
    return best;
}

bool carry_over() {
    if (side::g_sounds) side::join();
    stage(1);
    for (std::vector<Range> &f : g_fresh) f.clear();
    g_bytes.store(0, std::memory_order_relaxed), g_found.store(0, std::memory_order_relaxed), g_left.store(false, std::memory_order_relaxed);
    ++g_number;
    const std::uint64_t from = clock_us();
    const int way = whom_to_call();
    g_called.store(static_cast<std::uint32_t>(from), std::memory_order_relaxed);
    g_piece.store(0, std::memory_order_release);
    if (way & 2) side::ring();
    if (way & 1) ring();
    carry_pieces(0);
    stage(2);
    g_piece.store(kNoPiece);
    for (unsigned turn = 0; g_busy.load(); ++turn) side::idle(turn);
    stage(3);
    const bool all = !g_left.load(std::memory_order_relaxed);
    if (all) {
        const auto took = static_cast<std::uint32_t>(clock_us() - from);
        g_ways_us[way].fetch_add(took, std::memory_order_relaxed), g_ways[way].fetch_add(1, std::memory_order_relaxed);
        g_way_ms[way] += (static_cast<float>(took) / 1000.0f - g_way_ms[way]) * (g_way_ms[way] > 0 ? 0.2f : 1.0f);
    }
    g_carried.fetch_add(g_bytes.load(std::memory_order_relaxed) / 1024, std::memory_order_relaxed);
    mark(timeline::kGame, timeline::kCarried);
    return all;
}

void ask() {
    g_asked.fetch_add(1, std::memory_order_release);
    ring();
}

bool done() { return g_done.load(std::memory_order_acquire) == g_asked.load(std::memory_order_relaxed); }
bool answer() {
    const auto *const what = g_request.load(std::memory_order_relaxed) ? g_request.exchange(nullptr, std::memory_order_acquire) : nullptr;
    if (!what) return false;
    (*what)();
    g_answered.fetch_add(1, std::memory_order_release);
    gs::queue::notify(g_answered);
    return true;
}
void wait_until_done() {
    for (;;) {
        const std::uint32_t news = g_news.load(std::memory_order_acquire);
        if (answer()) continue;
        if (done()) return;
        const std::uint64_t from = clock_us();
        gs::queue::wait_for(Why::beside, g_news, news);
        const std::uint64_t took = clock_us() - from;
        g_wait_us.fetch_add(took, std::memory_order_relaxed);
        g_totals.waited_ms += static_cast<double>(took) / 1000.0;
    }
}

std::uint32_t *place(std::uint32_t at) { return reinterpret_cast<std::uint32_t *>(at < kRamSize ? g_ram + at : g_spr + (at - kScratchpadBase)); }

void over(std::uint64_t from) {
    const std::uint64_t took = clock_us() - from;
    g_over_us.fetch_add(took, std::memory_order_relaxed);
    g_totals.over_ms += static_cast<double>(took) / 1000.0;
}

void take_changes() {
    using Word [[gnu::may_alias]] = std::uint32_t;
    if (g_half) {
        const std::uint8_t *const notes = before(g_ram, kNotesBefore);
        static unsigned said = 0;
        for (std::uint32_t at = (g_half + kNoteSize - 1) & ~(kNoteSize - 1); at < g_half + kHalf && said < 8; at += kNoteSize)
            if (notes[note_of(g_ram + at)]) ++said, std::fprintf(stderr, "[beside] frame %llu: the game has written to %08X, where the picture had its lists\n", static_cast<unsigned long long>(frame_count()), at);
    }
    for (const Change &c : g_changes) {
        if (c.at < kRamSize) touched(c.at);
        Word *const w = reinterpret_cast<Word *>(place(c.at));
        const std::uint32_t is = *w;
        if (is == c.old) {
            *w = c.now;
            continue;
        }
        std::uint32_t mask = 0;
        for (std::uint32_t m = 0xFFu; m; m <<= 8)
            if (((c.old ^ c.now) & m) && !((c.old ^ is) & m)) mask |= m;
        static std::uint32_t told[12] = {};
        static unsigned tells = 0;
        if (tells < 12 && std::find(told, told + tells, c.at) == told + tells) {
            told[tells++] = c.at;
            std::fprintf(stderr, "[beside] frame %llu: both have changed %08X: it was %08X, the picture has made it %08X and the game %08X\n", static_cast<unsigned long long>(frame_count()), c.at, c.old, c.now, is);
        }
        *w = (is & ~mask) | (c.now & mask);
        g_both.fetch_add(1, std::memory_order_relaxed);
    }
    g_changed.fetch_add(static_cast<std::uint32_t>(g_changes.size()), std::memory_order_relaxed);
}

void compare(std::uint32_t at, std::uint32_t bytes) {
    const std::uint8_t *const now = g_second + at;
    std::uint8_t *const before = g_third + at;
    const auto words = [&](std::uint32_t k, const std::uint32_t end) {
        for (; k < end; k += 4) {
            const std::uint32_t a = load<std::uint32_t>(before + k), b = load<std::uint32_t>(now + k);
            if (a == b) continue;
            g_changes.push_back({at + k, a, b});
            store(before + k, b);
        }
    };
    const std::uint32_t whole = bytes & ~63u;
    for (std::uint32_t k = 0; k < whole; k += 64)
        if (!same64(now + k, before + k)) words(k, k + 64);
    words(whole, bytes);
}

constexpr std::uint32_t kStandsFor = kNoteSize + kReach;
constexpr std::uint32_t kEnd = 1024 + kReach;
static_assert(kEnd >= 1024 - kNoteSize + kStandsFor);
void bring(std::uint32_t at, std::uint32_t end) {
    if (!g_stopped && g_in_place) copy(g_ram + at, g_second + at, end - at);
    g_brought.push_back({at, end - at});
}
bool brought(std::uint32_t at, const std::uint32_t end) {
    while (at < end) {
        std::uint32_t next = at;
        for (const Range &r : g_brought)
            if (at - r.at < r.bytes) next = std::max(next, r.at + r.bytes);
        if (next == at) return false;
        at = next;
    }
    return true;
}
void bring_around(std::uint32_t at) {
    at &= 0x0FFFFFFFu;
    for (const Range &r : g_lists) {
        if (at - r.at >= r.bytes) continue;
        const std::uint32_t from = std::max(at & ~1023u, r.at), to = std::min((at & ~1023u) + kEnd, r.at + r.bytes);
        if (brought(from, to)) return;
        bring(from, to);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool tell = std::getenv("PS2_BESIDE_AROUND"); tell) std::fprintf(stderr, "[around] frame %llu: %08X is in the middle of %08X-%08X\n", static_cast<unsigned long long>(frame_count()), at, r.at, r.at + r.bytes);
#endif
        return;
    }
}

void settle(std::uint32_t at, std::uint32_t end) {
    for (const auto &[from, to, list] : {std::tuple{kListsFrom, kListsTo, true}, std::tuple{g_stack, g_stack_end, false}}) {
        if (end <= from || at >= to) continue;
        if (at < from) settle(at, from), at = from;
        const std::uint32_t here = std::min(end, to);
        const std::uint32_t a = std::max(at, g_half ? g_half : from), b = std::min(here, g_half ? g_half + kHalf : to);
        if (list && a < b) {
            if (g_stopped || !g_in_place) copy(g_ram + a, g_second + a, b - a);
            g_lists.push_back({a, b - a});
            if (b - a <= 2 * kEnd) bring(a, b);
            else bring(a, a + kEnd), bring(b - kEnd, b);
        }
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        static const bool tell = std::getenv("PS2_BESIDE_TELL");
        if (tell && list) std::fprintf(stderr, "[list] %08X %u\n", at, here - at);
#endif
        if ((at = here) == end) return;
    }
    compare(at, end - at);
}

void collect() {
    g_changes.clear();
    g_lists.clear();
    g_brought.clear();
    take_notes(g_second, g_written);
    for (const Range &r : g_written) settle(r.at, r.at + r.bytes);
    const std::uint8_t *const pad = g_second - kPadBefore;
    for (std::uint32_t k = 0; k < kScratchpadSize; k += k & 63u || !same64(g_pad_before + k, pad + k) ? 4 : 64)
        if (const std::uint32_t a = load<std::uint32_t>(g_pad_before + k), b = load<std::uint32_t>(pad + k); a != b) g_changes.push_back({kScratchpadBase + k, a, b});
    const std::uint8_t *const x = pad + 0x2000;
    bring_around(load<std::uint32_t>(x + 520));
    if (const int last = static_cast<std::int8_t>(x[3773]); last >= 0 && last < 32) bring_around(load<std::uint32_t>(x + 3140 + last * 20));
}

void check(const std::uint8_t *one, const std::uint8_t *other, const char *what) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const bool wanted = std::getenv("PS2_BESIDE_CHECK");
    if (!wanted) return;
    static std::atomic<unsigned> said{0};
    for (std::uint32_t at = 0x80000; at < kRamSize && said < 200; at += 4) {
        if (!std::memcmp(one + at, other + at, 4)) continue;
        if (kernel::on_a_stack(at) && (other == g_third || at < g_sp || at >= g_stack_end)) continue;
        if (at >= kListsFrom && at < kListsTo) continue;
        if (at >= 0xC0000 && at < 0x100000) continue;
        ++said;
        std::fprintf(stderr, "[beside] frame %llu: %08X is %08X, and %08X in the %s memory\n", static_cast<unsigned long long>(frame_count()), at, load<std::uint32_t>(one + at), load<std::uint32_t>(other + at), what);
    }
#endif
}

bool went_astray(const Cpu &c) {
    const std::uint32_t end = load<std::uint32_t>(g_second - kPadBefore + 0x2000 + 504) & 0x0FFFFFFFu;
    bool astray = g_endless || (g_half && end - g_half > kHalf);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static const unsigned every = std::getenv("PS2_BESIDE_ASTRAY") ? static_cast<unsigned>(std::atoi(std::getenv("PS2_BESIDE_ASTRAY"))) : 0;
    static unsigned count = 0;
    if (every && ++count % every == 0) astray = true;
#endif
    if (!astray) return false;
    static unsigned said = 0;
    if (said++ < 20) std::fprintf(stderr, "[beside] frame %llu: the picture lost its way (%s, at %08X from %08X, its lists %08X to %08X) and is left out\n", static_cast<unsigned long long>(frame_count()), g_endless ? "it does not end" : g_stopped ? "stopped" : "ended", static_cast<unsigned>(c.pc), static_cast<unsigned>(c.r[31].w[0]), g_half, end);
    return true;
}
void forget() {
    g_changes.clear(), g_lists.clear(), g_brought.clear();
    take_notes(g_second, g_written);
    for (const Range &r : g_written)
        for (std::uint32_t at = r.at & ~63u; at < r.at + r.bytes; at += 64)
            if (at - kListsFrom >= kListsTo - kListsFrom && at - g_stack >= g_stack_end - g_stack) copy(g_second + at, g_third + at, 64);
    g_stopped = false;
}

void to_third(std::vector<Range> &fresh) {
    for (const Range &r : fresh) copy(g_third + r.at, g_second + r.at, r.bytes);
    fresh.clear();
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
std::uint8_t *g_trap = nullptr;
void trapped(int, siginfo_t *info, void *) {
    const auto at = static_cast<std::uint8_t *>(info->si_addr);
    std::fprintf(stderr, "[trap] frame %llu: something is written to %08X of the second memory\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned>(at - g_second));
    void *from[40];
    backtrace_symbols_fd(from, backtrace(from, 40), 2);
    const std::uint32_t sp = static_cast<std::uint32_t>(ee::stack_now() - g_second);
    std::fprintf(stderr, "[trap] sp %08X of %08X:", sp, g_sp);
    for (std::uint32_t a = sp & ~3u; a < g_sp; a += 4) {
        const std::uint32_t to = load<std::uint32_t>(g_second + a);
        if (to < 0x100008 || to >= 0x600000 || (to & 3u)) continue;
        const std::uint32_t call = load<std::uint32_t>(g_second + to - 8);
        if (call >> 26 == 3 || ((call >> 26) == 0 && (call & 63) == 9)) std::fprintf(stderr, " %08X", to);
    }
    std::fprintf(stderr, "\n");
    if (std::FILE *const f = std::fopen("/tmp/ev/trap.second", "wb")) std::fwrite(g_second - kPadBefore, 1, kPadBefore + kRamSize, f), std::fclose(f);
    if (std::FILE *const f = std::fopen("/tmp/ev/trap.first", "wb")) std::fwrite(g_ram - kPadBefore, 1, kPadBefore + kRamSize, f), std::fclose(f);
    if (std::FILE *const f = std::fopen("/tmp/ev/trap.third", "wb")) std::fwrite(g_third, 1, kRamSize, f), std::fclose(f);
    _exit(3);
}
void trap(bool on) {
    static const char *const wanted = std::getenv("PS2_BESIDE_TRAP");
    if (!wanted) return;
    if (!g_trap) {
        g_trap = g_second + (std::strtoul(wanted, nullptr, 16) & ~4095u);
        struct sigaction a{};
        a.sa_sigaction = trapped, a.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &a, nullptr);
    }
    if (mprotect(reinterpret_cast<void *>(reinterpret_cast<std::uintptr_t>(g_trap) & ~std::uintptr_t{4095}), 4096, on ? PROT_READ : PROT_READ | PROT_WRITE)) std::perror("mprotect");
}
#else
void trap(bool) {}
#endif

void build() {
    const std::uint64_t from = clock_us();
    Cpu &c = g_room.cpu;
    mark(timeline::kPicture, timeline::kBegins);
    std::memcpy(g_pad_before, g_second - kPadBefore, kScratchpadSize);
    check(g_second, g_third, "third");
    trap(true);
    g_endless = false;
    g_stopped = !ee::run_with(c, g_second, g_from);
    trap(false);
    mark(timeline::kPicture, timeline::kDrawn);
#ifndef PS2_VITA
    static const int slow = std::getenv("PS2_BESIDE_SLOW") ? std::atoi(std::getenv("PS2_BESIDE_SLOW")) : 0;
    if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
#endif
    if ((g_astray = went_astray(c))) forget();
    else collect();
    mark(timeline::kPicture, timeline::kDone);
    g_pictures.fetch_add(1, std::memory_order_relaxed);
    const std::uint64_t took = clock_us() - from;
    g_build_us.fetch_add(took, std::memory_order_relaxed);
    const float ms = static_cast<float>(took) / 1000.0f, was = g_lately.load(std::memory_order_relaxed);
    g_lately.store(was > 0 ? was + (ms - was) * 0.1f : ms, std::memory_order_relaxed);
}

void hand_on() {
    g_run = false;
    ask();
}

bool go() {
    Cpu &c = g_room.cpu;
#ifdef PS2_FAST_FLOAT
    vu::update_flags(g_cpu.vu0);
#endif
    c = g_cpu;
    c.r[4].sd[0] = kToDraw;
    c.r[31].sd[0] = kBack;
    c.budget = kMostCycles;
#ifndef PS2_VITA
    static const int stop = std::getenv("PS2_BESIDE_STOP") ? std::atoi(std::getenv("PS2_BESIDE_STOP")) : 0;
    g_stop_after = stop > 0;
    if (stop) c.budget = stop;
#endif
    const std::uint32_t buffer = load<std::uint32_t>(g_spr + 0x2000 + 496) & 0x0FFFFFFFu;
    g_half = buffer == kListsFrom || buffer == kListsFrom + kHalf ? buffer : 0;
    if (!g_half) g_in_place = false, g_good = 0;
    g_from = kDrawAll;
    g_sp = g_cpu.r[29].w[0];
    kernel::stack_of_current(g_stack, g_stack_end);
    if (g_sp < g_stack || g_sp > g_stack_end) return hand_on(), false;
    std::memcpy(g_second + g_sp, g_ram + g_sp, g_stack_end - g_sp);
    std::memcpy(g_second - kPadBefore, g_spr, kScratchpadSize);
    std::memcpy(g_vu0, g_vu0_mem, sizeof g_vu0);
    g_thread = kernel::current_thread();
    g_priority = kernel::current_priority();
    check(g_ram, g_second, "second");
    g_run = true;
    g_away = true;
    g_last_one.store(frame_count(), std::memory_order_relaxed);
    g_frame_there = static_cast<std::uint32_t>(frame_count());
    gs::between::decided(frame_count(), true);
    kernel::trace("the picture begins", 0);
    stage(4);
    ask();
    mark(timeline::kGame, timeline::kAway);
    return true;
}

std::uint32_t race() {
    const std::uint32_t first = word(kToDraw), second = first ? word(first + 8) : 0, third = second ? word(second + 8) : 0;
    const auto kind = [](std::uint32_t node) { return word(word(node) + 100); };
    if (!third || word(third + 8) || kind(first) != kFirstKind || word(kind(second) + kDraws) != kDrawsRace || kind(third) != kLastKind) return 0;
    return word(second);
}

void note_moment() {
    static std::uint64_t last = ~0ull;
    const std::uint64_t frame = frame_count();
    if (frame == last) return;
    last = frame;
    const std::uint32_t r = race();
    if (!r || r >= kRamSize - 0x400) return;
    const std::uint32_t eye = word(r + 0x1BC), first = word(r + 0xA0);
    if (eye < 0x100000 || eye >= kRamSize - 0x200) return;
    static gs::between::Moment m;
    m.frame = frame;
    std::memcpy(m.eye, g_ram + (eye & ~3u) + 0x100, sizeof m.eye);
    m.narrow = load<float>(g_ram + (eye & ~3u) + 0x1C);
    m.cars = 0;
    const auto add = [&](std::uint32_t car) {
        if (car < 0x100000 || car >= kRamSize - 0x2000 || (car & 15u) || m.cars == gs::between::kCars) return false;
        gs::between::Moment::Car &c = m.car[m.cars];
        c.which = car;
        const std::uint32_t body = word(car + 0x18);
        if (body < 0x100000 || body >= kRamSize - 0x1000 || (body & 3u)) return false;
        std::memcpy(c.here.at, g_ram + body + 0x888, 12);
        const float turned[3] = {load<float>(g_ram + body + 0x66C), load<float>(g_ram + body + 0x674), -load<float>(g_ram + body + 0x670)};
        std::memcpy(c.here.turn, turned, 12);
        ++m.cars;
        return true;
    };
    for (std::uint32_t car = first; add(car);) car = word(car + 0xC);
    if (m.cars)
        for (std::uint32_t car = word(first + 0x10); add(car);) car = word(car + 0x10);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const char *const dump = std::getenv("PS2_MOMENT_RAM"); dump) {
        static unsigned long long from = 0, to = 0;
        static char prefix[200] = "";
        static const int got = std::sscanf(dump, "%llu %llu %199s", &from, &to, prefix);
        if (got == 3 && frame >= from && frame <= to) {
            std::FILE *const f = std::fopen((std::string(prefix) + std::to_string(frame)).c_str(), "wb");
            std::fwrite(g_ram, 1, kRamSize, f), std::fclose(f);
        }
    }
    if (static const bool tell = std::getenv("PS2_MOMENTS"); tell) {
        float at[3];
        for (int r = 0; r < 3; ++r) at[r] = -(m.eye[r][0] * m.eye[3][0] + m.eye[r][1] * m.eye[3][1] + m.eye[r][2] * m.eye[3][2]);
        std::fprintf(stderr, "[moment] %llu eye %.4f %.4f %.4f", static_cast<unsigned long long>(frame), static_cast<double>(at[0]), static_cast<double>(at[1]), static_cast<double>(at[2]));
        std::fprintf(stderr, " looks along %.5f %.5f %.5f", static_cast<double>(m.eye[0][2]), static_cast<double>(m.eye[1][2]), static_cast<double>(m.eye[2][2]));
        if (m.cars) {
            const auto on = [&](const float *at) {
                float v[3];
                for (int r = 0; r < 3; ++r) v[r] = m.eye[0][r] * at[0] + m.eye[1][r] * at[1] + m.eye[2][r] * at[2] + m.eye[3][r];
                std::fprintf(stderr, " (%.2f %.2f, %.3f away)", static_cast<double>(320 + v[0] / -v[2] * m.narrow * 320), static_cast<double>(224 - v[1] / -v[2] * m.narrow * 320), static_cast<double>(-v[2]));
            };
            on(m.car[0].here.at);
        }
        for (std::uint32_t k = 0; k < m.cars; ++k) {
            const auto &c = m.car[k];
            std::fprintf(stderr, "  car %X %.4f %.4f %.4f turns %.5f %.5f %.5f", c.which, static_cast<double>(c.here.at[0]), static_cast<double>(c.here.at[1]), static_cast<double>(c.here.at[2]), static_cast<double>(c.here.turn[0]), static_cast<double>(c.here.turn[1]), static_cast<double>(c.here.turn[2]));
        }
        std::fprintf(stderr, "\n");
    }
#endif
    gs::between::moment(m);
}

bool carry_piece() {
    wait_until_done();
    g_backlog = !carry_over();
    hand_on();
    return !g_backlog;
}

bool may_go() {
    if (!g_second || g_seen < kUsual || race() != g_race || kernel::in_handler()) return false;
    if (g_backlog && !carry_piece()) return false;
    g_wanted = !decide_picture || decide_picture();
    if (!g_wanted) return false;
    wait_until_done();
    if (!carry_over()) {
        g_backlog = true;
        hand_on();
        return false;
    }
    g_wanted = -1;
    return true;
}

Step take_over(std::uint32_t back) {
    const Cpu &c = g_room.cpu;
    g_aside = g_cpu;
    const std::uint32_t sp = c.r[29].w[0];
    if (sp < g_sp) std::memcpy(g_ram + sp, g_second + sp, g_sp - sp);
    std::memcpy(g_ram + g_sp - 16, &back, 4);
    const std::int32_t budget = g_cpu.budget;
    std::uint32_t cop0[32];
    std::memcpy(cop0, g_cpu.cop0, sizeof cop0);
    g_cpu = c;
    g_cpu.budget = budget;
    std::memcpy(g_cpu.cop0, cop0, sizeof cop0);
    std::memcpy(g_vu0_mem, g_vu0, sizeof g_vu0);
    g_cpu.pc = c.pc & ~kUnwind;
    g_taken_over = true;
    g_back.fetch_add(1, std::memory_order_relaxed);
    return kGoOnWithIt;
}

void give_back() {
    g_taken_over = false;
    for (int r = 16; r <= 31; ++r) g_cpu.r[r] = g_aside.r[r];
    for (int f = 20; f <= 31; ++f) g_cpu.f[f] = g_aside.f[f];
}

Step next_step(std::uint32_t back, bool change) {
    switch (g_step) {
    case 0: {
        mark(timeline::kGame, timeline::kLogicDone);
        wait_until_done();
        mark(timeline::kGame, timeline::kThere);
        const std::uint64_t from = clock_us();
        stage(-1);
        take_changes();
        lists_taken();
        stage(0);
        over(from);
        ++g_totals.pictures;
        if (std::exchange(g_painted, false)) ps2::about_to_paint(g_cpu);
        g_there = !g_stopped && !g_astray;
        if (g_astray) dmac::leave_empty();
        g_step = 1;
        kernel::trace("the picture is there", 0);
        if (g_stopped) return take_over(back);
        [[fallthrough]];
    }
    case 1:
        if (g_taken_over) give_back();
        g_step = 2;
        return kWaitSent;
    case 2:
        mark(timeline::kGame, timeline::kSent);
        g_step = change ? 6 : 3;
        return kLetGo;
    case 3:
        mark(timeline::kGame, timeline::kEnds);
        g_step = 4;
        g_no_wait = kEarly;
        return kFrameEnd;
    case 4:
        g_no_wait = false;
        mark(timeline::kGame, timeline::kEnded);
        g_frame_end = g_cpu.r[2].w[0];
        g_step = 5;
        return kHold;
    case 5: g_step = 6; return kBegin;
    default:
        g_step = 0;
        g_away = false;
        return kNothing;
    }
}

}

void start(void *second, void *third) {
    g_second = reinterpret_cast<std::uint8_t *>((reinterpret_cast<std::uintptr_t>(second) + 4095) & ~std::uintptr_t{4095}) + kHead;
    g_third = static_cast<std::uint8_t *>(third);
    std::memset(g_second - kHead, 0, kHead);
#ifdef __arm__
    ee::forget_calls(g_second);
#endif
    std::memset(g_image, 1, kNotes);
    for (std::vector<Range> &n : g_noted) n.reserve(kPiece);
    for (std::vector<Range> &f : g_fresh) f.reserve(16384);
    g_written.reserve(kMostAtOnce);
    g_changes.reserve(16384);
}

void run_thread() {
    gs::queue::role() = gs::queue::Role::Beside;
    for (;;) {
        const std::uint32_t heard = g_bell.load(std::memory_order_acquire);
        help(1);
        const std::uint32_t asked = g_asked.load(std::memory_order_acquire);
        if (asked == g_done.load(std::memory_order_relaxed)) {
            gs::queue::wait(g_bell, heard);
            continue;
        }
        for (std::vector<Range> &f : g_fresh) to_third(f);
        if (g_run) build();
        g_done.store(asked, std::memory_order_release);
        g_news.fetch_add(1, std::memory_order_release);
        gs::queue::notify(g_news);
    }
}

void help(int who) {
    if (g_piece.load(std::memory_order_relaxed) >= kNoPiece) return;
    g_busy.fetch_add(1);
    mark(who == 1 ? timeline::kPicture : timeline::kCars, timeline::kHelps);
    carry_pieces(who);
    g_busy.fetch_sub(1, std::memory_order_release);
    mark(who == 1 ? timeline::kPicture : timeline::kCars, timeline::kHelped);
}

std::uint32_t frame_wait() { return word(0x006186DC) ? ~0u : 0u - word(0x006186E4); }

Step before_picture() {
    if (!g_waits) note_moment();
    if (g_waits) {
        g_waits = false;
        g_frame_end = !word(0x006186DC) && g_cpu.r[2].w[0];
        return kAway;
    }
    if (g_away && !std::exchange(g_idle, false))
        if (const Step s = next_step(kBack, false); s != kNothing) return s;
    g_away = false;
    if (!g_step) mark(timeline::kGame, timeline::kLogicDone);
    const std::uint64_t from = clock_us();
    stage(-1);
    const bool gone = may_go() && go();
    if (!gone) {
        mark(timeline::kGame, timeline::kNone);
        if (g_wanted || !kEarly || !kIdle) return kDraw;
        g_wanted = -1;
        g_idle = g_away = true;
        g_waits = true;
        return kFrameWait;
    }
    over(from);
    if (!kEarly) return kAway;
    g_waits = true;
    return kFrameWait;
}

Step before_change() {
    if (!g_away) return kNothing;
    if (std::exchange(g_idle, false)) {
        dmac::leave_empty();
        gs::between::decided(frame_count(), false);
        g_step = 1;
    }
    return next_step(0x00101790, true);
}

std::uint32_t frame_end_result() { return g_frame_end; }

void drawn_here() {
    g_there = false;
    const std::uint32_t now = race();
    g_frame_here = now ? static_cast<std::uint32_t>(frame_count()) : 0;
    if (now != g_race) g_race = now, g_seen = 0;
    if (now) ++g_seen;
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
std::vector<std::uint8_t> lists_then, lists_true;
void lists_taken() {
    static const bool wanted = std::getenv("PS2_BESIDE_LISTS");
    if (!wanted) return;
    lists_then.assign(g_ram + kListsFrom, g_ram + kListsTo);
    lists_true = lists_then;
    for (const Range &r : g_lists) std::memcpy(lists_true.data() + (r.at - kListsFrom), g_second + r.at, r.bytes);
}
void lists_sent(std::uint32_t half, const std::uint8_t *from) {
    if (lists_then.empty()) return;
    static unsigned said = 0;
    unsigned wrong = 0, inside = 0;
    std::uint32_t first = 0;
    for (std::uint32_t at = half; at < half + kHalf; at += 4) {
        const std::uint32_t was = load<std::uint32_t>(lists_then.data() + (at - kListsFrom)), is = load<std::uint32_t>(g_ram + at), other = load<std::uint32_t>(lists_true.data() + (at - kListsFrom));
        const std::uint32_t right = is != was ? is : other;
        bool matters = is != was;
        for (const Range &r : g_lists) matters |= at - r.at < r.bytes;
        if (matters && load<std::uint32_t>(from + at) != right && !wrong++) first = at;
        if (is != was && was != other && !inside++ && said < 60) ++said, std::fprintf(stderr, "[lists] frame %llu: the game has written to %08X, where it did not have what the picture had written: %08X, was %08X, should have been %08X\n", static_cast<unsigned long long>(frame_count()), at, is, was, other);
    }
    if ((wrong || inside) && said < 60) {
        ++said;
        std::fprintf(stderr, "[lists] frame %llu: %u words are wrong in what is sent (in place %d), the first at %08X; %u written over what was not there; the picture's:", static_cast<unsigned long long>(frame_count()), wrong, from != g_ram, first, inside);
        for (const Range &r : g_lists) std::fprintf(stderr, " %08X-%08X", r.at, r.at + r.bytes);
        std::fprintf(stderr, "\n");
    }
    lists_then.clear();
}
#else
void lists_taken() {}
void lists_sent(std::uint32_t, const std::uint8_t *) {}
#endif

const std::uint8_t *lists_for(std::uint32_t start) {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool tell = std::getenv("PS2_LISTS_SIZE"); tell) {
        std::uint32_t end;
        std::memcpy(&end, g_there ? g_second - kPadBefore + 0x2000 + 504 : g_spr + 0x2000 + 504, 4);
        end &= 0x0FFFFFFFu;
        static std::uint32_t most = 0, count = 0;
        const std::uint32_t now = end - start;
        if (now > most) most = now;
        if (++count % 100 == 0 || now > 600 * 1024) std::fprintf(stderr, "[lists] frame %llu: from %08X to %08X, %.1f KB, at most %.1f\n", static_cast<unsigned long long>(frame_count()), start, end, now / 1024.0, most / 1024.0), most = 0;
    }
    if (static const bool tell = std::getenv("PS2_BESIDE_TELL"); tell) {
        const std::uint8_t *const notes = before(g_ram, kNotesBefore);
        std::fprintf(stderr, "[sent] %llu %08X there %d, the game has written to:", static_cast<unsigned long long>(frame_count()), start, g_there);
        for (std::uint32_t at = kListsFrom; at < kListsTo; at += kNoteSize)
            if (notes[note_of(g_ram + at)]) std::fprintf(stderr, " %08X", at);
        std::uint32_t p[2];
        std::memcpy(&p[0], g_second - kPadBefore + 0x2000 + 504, 4), std::memcpy(&p[1], g_spr + 0x2000 + 504, 4);
        std::fprintf(stderr, "; the list's end %08X, now %08X\n", p[0], p[1]);
    }
#endif
    g_number_sent = g_there ? g_number : 0;
    g_frame_sent = g_there ? g_frame_there : std::exchange(g_frame_here, 0);
    if (!std::exchange(g_there, false) || start < kListsFrom || start >= kListsTo) return g_ram;
    const std::uint32_t half = buffer_of(start);
    const std::uint8_t *const notes = before(g_ram, kNotesBefore);
    bool good = half == g_half, lost = false;
    static_assert(!(kListsFrom % kNoteSize) && !(kHalf % kNoteSize) && !(kReach % kNoteSize));
    for (std::uint32_t at = half - kReach; at < half + kHalf; at += kNoteSize) {
        if (!notes[note_of(g_ram + at)]) continue;
        const std::uint32_t from = std::max(at, half), to = std::min(at + kStandsFor, half + kHalf);
        bool here = true;
        for (const Range &r : g_lists)
            if (const std::uint32_t a = std::max(from, r.at), b = std::min(to, r.at + r.bytes); a < b) here &= brought(a, b);
        good &= here;
        if (!g_in_place) continue;
        if (here) std::memcpy(g_second + from, g_ram + from, to - from);
        else {
            lost = true;
            static unsigned said = 0;
            if (said++ < 8) std::fprintf(stderr, "[beside] frame %llu: the game has changed its lists at %08X, where nobody expected it; the picture is left out\n", static_cast<unsigned long long>(frame_count()), at);
        }
    }
    const bool in_place = std::exchange(g_in_place, (g_good = good ? g_good + 1 : 0) >= kUsual);
    if (half != g_half) return g_ram;
    if (lost) return nullptr;
    g_reading = in_place ? half : ~0u;
    lists_sent(half, in_place ? g_second : g_ram);
    return in_place ? g_second : g_ram;
}

std::uint32_t buffer_of(std::uint32_t start) { return start - kListsFrom < kHalf ? kListsFrom : start - kListsFrom - kHalf < kHalf ? kListsFrom + kHalf : start; }

std::string lists_state() {
    char s[400];
    int n = std::snprintf(s, sizeof s, "the last picture's lists: buffer %08X, %s%s, %u good ones; read at %08X; by the picture:", g_half, g_in_place ? "to stay in place" : "to come over", g_there ? ", not sent" : "", g_good, g_reading);
    for (std::size_t k = 0; k < g_lists.size() && k < 6 && n < 360; ++k) n += std::snprintf(s + n, sizeof s - n, " %X+%X", g_lists[k].at, g_lists[k].bytes);
    return s;
}

void lists_read() { g_reading = ~0u; }
std::uint32_t number_sent() { return g_number_sent; }
std::uint32_t frame_sent() { return g_frame_sent; }

void bring_lists(std::uint32_t start) {
    const std::uint32_t from = start < kListsFrom + kHalf ? kListsFrom : kListsFrom + kHalf;
    std::memcpy(g_ram + from, g_second + from, kHalf);
    g_reading = ~0u;
}

bool on_its_way() { return g_waits; }
bool left_out_already(bool &answer) {
    if (g_wanted < 0) return false;
    answer = !g_wanted;
    g_wanted = -1;
    return true;
}

Totals totals() { return g_totals; }

Counts take_counts() {
    Counts c{};
    c.pictures = g_pictures.exchange(0), c.back = g_back.exchange(0), c.carried = g_carried.exchange(0), c.changed = g_changed.exchange(0), c.both = g_both.exchange(0);
    c.build_ms = static_cast<double>(g_build_us.exchange(0)) / 1000.0;
    c.waited_ms = static_cast<double>(g_wait_us.exchange(0)) / 1000.0;
    c.over_ms = static_cast<double>(g_over_us.exchange(0)) / 1000.0;
    c.came_ms = g_came_us.exchange(0) / 1000.0, c.looked = g_looked.exchange(0) / 16.0, c.helped = g_helped.exchange(0) / 16.0;
    for (int k = 0; k < 4; ++k) c.ways[k] = g_ways[k].exchange(0), c.ways_ms[k] = g_ways_us[k].exchange(0) / 1000.0;
    for (int k = 0; k < kStages; ++k) c.stage_ms[k] = static_cast<double>(g_stage_us[k].exchange(0)) / 1000.0;
    return c;
}

float build_ms() { return frame_count() - g_last_one.load(std::memory_order_relaxed) < 30 ? g_lately.load(std::memory_order_relaxed) : 0.0f; }

std::string state() {
    char s[160];
    const Cpu &c = g_room.cpu;
    std::snprintf(s, sizeof s, "%s, asked %u done %u, step %d, at %08X from %08X%s", g_away ? "on its way" : "none", static_cast<unsigned>(g_asked.load()), static_cast<unsigned>(g_done.load()), g_step, static_cast<unsigned>(c.pc), static_cast<unsigned>(c.r[31].w[0]),
                  g_taken_over ? ", taken over" : "");
    return s;
}

std::uint32_t hand_back(Cpu &c, std::uint32_t pc) {
#ifndef PS2_VITA
    static unsigned said = 0;
    if (said++ < 20) {
        std::fprintf(stderr, "[beside] frame %llu: stopped at %08X (v1 %X, ra %08X, sp %08X of %08X), called from:", static_cast<unsigned long long>(frame_count()), pc, c.r[3].w[0], c.r[31].w[0], c.r[29].w[0], g_sp);
        for (std::uint32_t at = c.r[29].w[0] & ~3u; at < g_sp && at >= g_stack && at < g_stack_end; at += 4) {
            const std::uint32_t to = load<std::uint32_t>(g_second + at);
            if (to < 0x100008 || to >= 0x600000 || (to & 3u)) continue;
            const std::uint32_t call = load<std::uint32_t>(g_second + to - 8);
            if (call >> 26 == 3 || ((call >> 26) == 0 && (call & 63) == 9)) std::fprintf(stderr, " %08X (at %08X)", to, at);
        }
        std::fprintf(stderr, "\n");
        for (int r = 0; r < 32; ++r) std::fprintf(stderr, "%s%2d %08X %08X", r % 4 ? "  " : "\n[beside]  ", r, c.r[r].w[0], c.r[r].w[1]);
        std::fprintf(stderr, "\n");
    }
#endif
    c.pc = pc | kUnwind;
    return 1;
}

bool quick_syscall(Cpu &c) {
    switch (c.r[3].w[0]) {
    case 0x2F: c.r[2].sd[0] = g_thread; return true;
    case 0x64: case 0x68: c.r[2].sd[0] = 0; return true;
    default: return false;
    }
}

bool more_time(Cpu &c) {
    c.budget = kMostCycles;
    if (!g_stop_after) g_endless = true;
    return true;
}
void about_to_paint() { g_painted = true; }

void on_the_game(const std::function<void()> &what) {
    const std::uint32_t seen = g_answered.load(std::memory_order_acquire);
    g_request.store(&what, std::memory_order_release);
    g_news.fetch_add(1, std::memory_order_release);
    gs::queue::notify(g_news);
    while (g_answered.load(std::memory_order_acquire) == seen) gs::queue::wait(g_answered, seen);
}

std::uint8_t *memory_of(const std::uint8_t *p) { return g_second && p >= g_second && p < g_second + kRamSize ? g_second : nullptr; }
int thread() { return g_thread; }
int priority() { return g_priority; }
std::uint8_t *vu0_memory() { return gs::queue::role() == gs::queue::Role::Beside ? g_vu0 : g_vu0_mem; }

}
