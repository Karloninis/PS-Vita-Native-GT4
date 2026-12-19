#include "timeline.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

#ifdef PS2_VITA
#include <psp2/kernel/processmgr.h>
#endif

namespace ps2::timeline {

std::atomic<bool> g_on{false};
int (*g_core)() = nullptr;

namespace {
constexpr unsigned kMost = 3000;
struct Mark { std::uint32_t us; Lane lane; What what; std::int8_t core; } g_marks[kMost];
std::atomic<unsigned> g_many{0};
std::atomic<int> g_state{0};
unsigned g_left = 0;

std::uint32_t clock_us() {
#ifdef PS2_VITA
    return sceKernelGetProcessTimeLow();
#else
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

const char *const kLaneName[kLanes] = {"game", "picture", "cars", "vector unit", "drawing", "telling the GPU", "GPU", "sound chip", "second processor"};
const char *const kName[kWhats] = {"-", "+", "BLANK", "awake", "logic done", "there", "sent", "ends", "ended", "carried", "away", "none", "group", "done", "sounds", "join", "joined", "begins", "drawn", "done", "helps", "helped", "present"};
}

void add(Lane lane, What what) {
    const unsigned k = g_many.fetch_add(1, std::memory_order_relaxed);
    if (k >= kMost) return;
    g_marks[k] = {clock_us(), lane, what, static_cast<std::int8_t>(what == kWorks && (lane == kSound || lane == kSecond || lane == kHands) && g_core ? g_core() : -1)};
}

void blank() {
    if (g_state.load(std::memory_order_relaxed) == 1) g_many.store(0), g_state.store(2), g_on.store(true);
    if (g_state.load(std::memory_order_relaxed) != 2) return;
    add(kGame, kBlank);
    if (!g_left--) g_on.store(false), g_state.store(3);
}

bool record(unsigned blanks) {
    if (g_state.load() != 0) return false;
    g_left = blanks;
    g_state.store(1);
    return true;
}
bool ready() { return g_state.load() == 3; }

void read(const std::function<void(const std::string &)> &line) {
    if (!ready()) return;
    const unsigned n = std::min(g_many.load(), kMost);
    std::stable_sort(g_marks, g_marks + n, [](const Mark &a, const Mark &b) { return static_cast<std::int32_t>(a.us - b.us) < 0; });
    const std::uint32_t from = n ? g_marks[0].us : 0;
    for (int lane = 0; lane < kLanes; ++lane) {
        std::string s;
        bool waits = false;
        std::uint32_t waits_from = 0;
        for (unsigned k = 0; k < n; ++k) {
            const Mark &m = g_marks[k];
            if (m.lane != lane) continue;
            if (m.what == kWaits) {
                waits = true, waits_from = m.us;
                continue;
            }
            char t[40];
            if (waits && (m.what != kWorks || m.us - waits_from >= 40)) std::snprintf(t, sizeof t, " %.2f-", static_cast<double>(waits_from - from) / 1000.0), s += t;
            else if (m.what == kWorks && waits) {
                waits = false;
                continue;
            }
            waits = false;
            std::snprintf(t, sizeof t, " %.2f%s", static_cast<double>(m.us - from) / 1000.0, kName[m.what]), s += t;
            if (m.core >= 0) s += "@" + std::to_string(m.core);
            if (s.size() > 780) line("    " + std::string(kLaneName[lane]) + ":" + s), s.clear();
        }
        if (waits) {
            char t[40];
            std::snprintf(t, sizeof t, " %.2f-", static_cast<double>(waits_from - from) / 1000.0), s += t;
        }
        if (!s.empty()) line("    " + std::string(kLaneName[lane]) + ":" + s);
    }
    g_many.store(0);
    g_state.store(0);
}

}
