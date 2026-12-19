#pragma once

#include <cstdint>
#include <functional>

namespace ps2 { struct Cpu; }

namespace ps2::side {

[[noreturn]] void run_thread();
bool running();
void idle(unsigned turn);
void ring();

extern bool g_on;
void found(std::uint32_t at, std::uint32_t (*run)(std::uint32_t));
bool is(const Cpu &c);
bool alone(Cpu &c);
std::uint32_t hand_back(Cpu &c, std::uint32_t pc);
bool more_time(Cpu &c);
void on_the_game(Cpu &c, const std::function<void()> &what);

extern bool g_sounds;
void join();

constexpr int kGroups = 3;
struct Counts { std::uint32_t times, cars, helped, stopped; double ms[kGroups], waited_ms, help_ms, came_ms; std::uint32_t sounds, sounds_here; double sounds_ms, sounds_waited_ms; };
Counts take_counts();

}
