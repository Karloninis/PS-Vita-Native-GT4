#pragma once

#include "ps2/cpu.hpp"

#include <cstdint>
#include <functional>

namespace ps2::state {
class Stream;
}

namespace ps2::kernel {

void state(ps2::state::Stream &s);
std::function<void()> alarm_action(int id);

void reset();
void start_main_thread(std::uint32_t entry, std::uint32_t gp, std::uint32_t argc, std::uint32_t argv);
void handle_syscall(Cpu &c, std::uint32_t pc);
bool quick_syscall(Cpu &c);
std::int32_t quick_lock(Cpu &c, std::uint8_t *memory, bool raise), quick_unlock(Cpu &c, std::uint8_t *memory, bool raise);
int current_priority();
void stack_of_current(std::uint32_t &from, std::uint32_t &to);
bool on_a_stack(std::uint32_t at);
void service(Cpu &c);
bool must_unwind();
bool in_no_hurry();
void count_busy();
unsigned busy_blanks();
bool in_handler();
bool interruptible();
int current_thread();
void on_vblank_start();
void on_hblank();
void wake_idle();
void dump();
void run_on(Cpu &with);
#ifndef PS2_VITA
void trace(const char *what, std::uint32_t at);
#else
inline void trace(const char *, std::uint32_t) {}
#endif

}
