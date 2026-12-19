#pragma once
#include "ps2/cpu.hpp"
#include <cstdint>
namespace ps2 {
std::uint64_t now();
void probe_enter(std::uint32_t function, std::uint64_t at);
void probe_leave(std::uint64_t at);
struct Probe {
    Probe(Cpu &, std::uint32_t function) { probe_enter(function, now()); }
    ~Probe() { probe_leave(now()); }
};
}
