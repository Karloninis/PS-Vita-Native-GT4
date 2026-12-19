#pragma once

#include "fast.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ps2 {
struct Vu0Regs;
}
namespace ps2::vif {
struct ListEntry;
}

namespace ps2::models {

inline constexpr std::uint32_t kBegin = 0x6801C0C0u;

struct Settings {
    std::uint32_t cycle, mode, mask, row[4];
};

struct Turns {
    std::uint32_t itops = 0, base = 0, ofst = 0, tops = 0, itop = 0, top = 0;
    bool dbf = false;
    void next() {
        top = tops;
        itop = itops;
        dbf = !dbf;
        tops = base + (dbf ? ofst : 0);
    }
};

void start(const gs::fast::Models &room);
bool on();
void picture_over();

std::size_t meet(const std::uint32_t *at, std::size_t left, std::uint32_t top, Settings &now);
bool meet_whole(const std::uint32_t *at, std::uint32_t words, std::uint32_t top, Settings &now);
void expect(const std::uint8_t *data);
extern std::uint32_t g_fresh_from, g_fresh_bytes;
extern bool g_learning;
void next(const std::uint32_t *at, std::uint32_t command, std::uint32_t top, const Settings &now);
void learned(const std::uint32_t *end, const Settings &now);

struct Waiting {
    const std::uint32_t *at = nullptr;
    std::size_t words = 0;
    std::uint32_t top = 0;
    Settings before;
};
extern bool g_waiting;
Waiting take();

bool program(Vu0Regs &r, std::uint8_t *mem, std::uint32_t address, std::uint32_t top, std::uint32_t itop);
std::uint32_t follow(Vu0Regs &r, std::uint8_t *mem, const vif::ListEntry *e, std::uint32_t count, Turns &turns, Settings &now);
void keep(const Vu0Regs &r, const std::uint8_t *mem, std::uint32_t address, std::uint32_t top, std::uint32_t itop);

extern bool g_ready;
inline bool touches(std::uint32_t top, std::uint32_t first, std::uint32_t count) { return first < top + 193 && first + count > top; }
bool known_code();
void written(std::uint32_t first, std::uint32_t count);
void disturbed();

bool taken_from(std::uint32_t from, std::uint32_t to);
void forget(std::uint32_t from, std::uint32_t to);

void draw_less(bool yes);
bool draws_less();
struct Counts {
    std::uint32_t drawn = 0, unseen = 0, close = 0, kept = 0, changed = 0, others = 0, views = 0;
    std::uint32_t known = 0, kb = 0;
    std::uint32_t turned = 0;
    std::uint32_t little = 0;
    std::uint32_t emptied = 0;
};
Counts take_counts();
void report();

}
