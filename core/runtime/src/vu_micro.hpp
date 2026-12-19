#pragma once

#include "ps2/cpu.hpp"

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::vu {

void state(ps2::state::Stream &s);

void reset();
void run(int unit, std::uint32_t address, Cpu *cpu = nullptr);
std::uint32_t tpc(int unit);
void set_tops(int unit, std::uint32_t top, std::uint32_t itop);
void code_changed(int unit);
Vu0Regs &regs(int unit);
std::uint64_t interpreted_calls();
std::uint64_t key_at(std::uint32_t address);
extern std::uint32_t g_generation[2];
inline std::uint32_t code_generation() { return g_generation[1]; }
void kick_registers(const std::uint8_t *data, std::uint32_t address);
std::int64_t run_routine(std::uint32_t address);

}
