#pragma once

#include "ps2/beside_steps.hpp"

#include "ps2/memory.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace ps2 { struct Cpu; }

namespace ps2::beside {

constexpr std::size_t kMemoryNeeded[2] = {0x203B000, 0x2000000};
void start(void *second, void *third);
[[noreturn]] void run_thread();

void help(int who);

void drawn_here();
const std::uint8_t *lists_for(std::uint32_t start);
std::uint32_t buffer_of(std::uint32_t start);
std::string lists_state();
void lists_read();
void bring_lists(std::uint32_t start);
bool on_its_way();
bool left_out_already(bool &answer);

extern std::uint32_t g_touched[kRamSize / 1024];
std::uint32_t number_sent();
std::uint32_t frame_sent();
extern std::uint32_t g_sending;
inline bool untouched(std::uint32_t at, std::uint32_t bytes, std::uint32_t since) {
    std::uint32_t k = at >> 10;
    const std::uint32_t last = (at + bytes - 1) >> 10;
#ifdef __ARM_NEON
    if (last - k >= 7) {
        uint32x4_t most = vdupq_n_u32(0);
        for (; k + 8 <= last + 1; k += 8) most = vmaxq_u32(most, vmaxq_u32(vld1q_u32(g_touched + k), vld1q_u32(g_touched + k + 4)));
        const uint32x2_t half = vmax_u32(vget_low_u32(most), vget_high_u32(most));
        if (vget_lane_u32(vpmax_u32(half, half), 0) > since) return false;
    }
#endif
    for (; k <= last; ++k)
        if (__atomic_load_n(&g_touched[k], __ATOMIC_RELAXED) > since) return false;
    return true;
}

constexpr int kStages = 5;
struct Counts { std::uint32_t pictures, back, carried, changed, both; double build_ms, waited_ms, over_ms, stage_ms[kStages], came_ms, looked, helped, ways_ms[4]; std::uint32_t ways[4]; };
Counts take_counts();
struct Totals { std::uint32_t pictures; double waited_ms, over_ms; };
Totals totals();
float build_ms();
std::string state();

std::uint32_t hand_back(Cpu &c, std::uint32_t pc);
bool quick_syscall(Cpu &c);
bool more_time(Cpu &c);
void about_to_paint();
void on_the_game(const std::function<void()> &what);
int thread();
int priority();
std::uint8_t *vu0_memory();
std::uint8_t *memory_of(const std::uint8_t *p);

}
namespace ps2::ee {
bool run_with(Cpu &c, std::uint8_t *memory, std::uint32_t target);
bool run_there(Cpu &c, std::uint8_t *memory, std::uint32_t (*run)(std::uint32_t));
std::uint32_t (*run_of(std::uint32_t at))(std::uint32_t);
void forget_calls(std::uint8_t *memory);
#ifndef PS2_EE_ARM
const std::uint8_t *stack_now();
#endif
void know(std::uint32_t at, std::uint32_t (*run)(std::uint32_t));
}
