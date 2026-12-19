#include "ps2/cpu.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

struct Ps2Here { ps2::Cpu *cpu; std::uint8_t *ram, *hsp; };
extern constinit thread_local Ps2Here ps2_here;
namespace ps2::kernel { int current_thread(); bool in_handler(); }
namespace {
constexpr std::uint32_t kWords = (ps2::kRamSize + 16384) / 4;
struct Word { std::uint8_t how = 0; std::uint16_t reader = 0, writer = 0; };
struct Level { std::vector<Word> words = std::vector<Word>(kWords); std::vector<std::uint32_t> touched; };
struct Part { std::uint32_t id, sp; int number, parent, start; Level *level; };
std::vector<Level *> g_free;
std::unordered_map<int, std::vector<Part>> g_parts;
std::unordered_map<const char *, std::uint16_t> g_names;
std::vector<const char *> g_list{""};
int g_number = 0, g_time = 0;
bool g_on = false;
std::FILE *g_file = nullptr;

Level *level();
constexpr std::uint32_t kWindow = 0xFFFFFFF0u;
std::vector<std::uint32_t> g_inside;
Level *g_window = nullptr;
int g_window_thread = 0, g_window_start = 0, g_window_number = 0;

std::uint16_t name(const char *who) {
    auto &n = g_names[who];
    if (!n) g_list.push_back(who), n = static_cast<std::uint16_t>(g_list.size() - 1);
    return n;
}
std::uint32_t sp() { return static_cast<std::uint32_t>(ps2_here.hsp - ps2::g_ram); }
void over(Part &p, int thread) {
    const std::int32_t head[8] = {static_cast<std::int32_t>(p.id), p.number, p.parent, thread, p.start, g_time++, static_cast<std::int32_t>(p.level->touched.size()), static_cast<std::int32_t>(ps2::frame_count())};
    std::fwrite(head, 4, 8, g_file);
    for (const std::uint32_t k : p.level->touched) {
        Word &w = p.level->words[k];
        const std::uint32_t out[2] = {k << 2 | w.how, static_cast<std::uint32_t>(w.reader) << 16 | w.writer};
        std::fwrite(out, 4, 2, g_file);
        w = {};
    }
    p.level->touched.clear();
    g_free.push_back(p.level);
}
void close_window() {
    Part p{kWindow, 0, g_window_number, -1, g_window_start, g_window};
    g_window = nullptr;
    over(p, g_window_thread);
}
bool inside(const std::vector<Part> &parts) {
    for (const Part &p : parts)
        for (const std::uint32_t id : g_inside)
            if (p.id == id) return true;
    return false;
}
void note(Level &level, std::uint32_t k, std::uint16_t n, bool write) {
    Word &w = level.words[k];
    if (!w.how) level.touched.push_back(k);
    if (write) { if (!(w.how & 2)) w.how |= 2, w.writer = n; }
    else if (!w.how) w.how |= 1, w.reader = n;
}
void settle(std::vector<Part> &parts, int thread) {
    while (!parts.empty() && sp() >= parts.back().sp) over(parts.back(), thread), parts.pop_back();
}
void touch(const void *p, unsigned bytes, const char *who, bool write) {
    if (!g_on) return;
    const auto *const q = static_cast<const std::uint8_t *>(p);
    std::uint32_t at;
    if (q >= ps2::g_ram && q < ps2::g_ram + ps2::kRamSize) at = static_cast<std::uint32_t>(q - ps2::g_ram) / 4;
    else if (q >= ps2::g_spr && q < ps2::g_spr + 16384) at = ps2::kRamSize / 4 + static_cast<std::uint32_t>(q - ps2::g_spr) / 4;
    else return;
    const int thread = ps2::kernel::in_handler() ? -1 : ps2::kernel::current_thread();
    auto &parts = g_parts[thread];
    if (thread >= 0) settle(parts, thread);
    if (g_window && thread != g_window_thread) close_window();
    const bool window = g_window && !inside(parts);
    if (parts.empty() && !window) return;
    const std::uint16_t n = name(who);
    for (std::uint32_t k = at; k <= at + (bytes > 4 ? (bytes - 1) / 4 : 0); ++k) {
        for (Part &part : parts) note(*part.level, k, n, write);
        if (window) note(*g_window, k, n, write);
    }
}
Level *level() {
    if (g_free.empty()) return new Level;
    Level *const l = g_free.back();
    return g_free.pop_back(), l;
}
}
extern "C" void ps2_touch_read(const void *p, unsigned bytes, const char *who) { touch(p, bytes, who, false); }
extern "C" void ps2_touch_write(const void *p, unsigned bytes, const char *who) { touch(p, bytes, who, true); }

namespace ps2 {
void touch_part(std::uint32_t function) {
    static const char *const how = std::getenv("PS2_TOUCH");
    if (!how) return;
    static unsigned first = 0, frames = 0;
    static char file[200] = {};
    static const std::uint64_t start = (std::sscanf(how, "%u:%u:%199s", &first, &frames, file), frame_count());
    const std::uint64_t now = frame_count() - start;
    if (!g_on && now >= first && now < first + frames) {
        g_on = true, g_file = std::fopen(file, "wb");
        g_parts[-1].push_back({0xFFFFFFFF, 0, g_number++, -1, g_time++, level()});
    } else if (g_on && now >= first + frames) {
        if (g_window) close_window();
        for (auto &[thread, parts] : g_parts) while (!parts.empty()) over(parts.back(), thread), parts.pop_back();
        g_on = false, std::fclose(g_file);
        std::FILE *const names = std::fopen((std::string(file) + ".names").c_str(), "w");
        for (const char *const n : g_list) std::fprintf(names, "%s\n", n);
        std::fclose(names);
        std::fprintf(stderr, "[touch] %d parts in %s\n", g_number, file);
    }
    if (!g_on || kernel::in_handler()) return;
    const int thread = kernel::current_thread();
    auto &parts = g_parts[thread];
    settle(parts, thread);
    if (static const char *const w = std::getenv("PS2_TOUCH_WINDOW"); w && g_inside.empty())
        for (const char *p = w; p; p = std::strchr(p, ',') ? std::strchr(p, ',') + 1 : nullptr) g_inside.push_back(static_cast<std::uint32_t>(std::strtoul(p, nullptr, 16)));
    if (!g_window && std::find(g_inside.begin(), g_inside.end(), function) != g_inside.end()) g_window = level(), g_window_thread = thread, g_window_start = g_time++, g_window_number = g_number++;
    parts.push_back({function, sp(), g_number++, parts.empty() ? -1 : parts.back().number, g_time++, level()});
}
}
