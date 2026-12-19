#pragma once

#include <cstdint>

namespace ps2::iop::fast {

using Function = bool (*)(std::uint32_t entry);
struct Range {
    std::uint32_t start, words, digest;
};
struct Entry {
    std::uint32_t pc;
    std::uint16_t function, label;
};
struct Table {
    const Function *functions;
    const unsigned *first;
    const Range *ranges;
    const Entry *entries;
    unsigned function_count, entry_count;
};

void install(const Table &table);
void code_changed();

struct Slot {
    std::uint32_t pc = ~0u;
    std::uint16_t function = 0, label = 0;
};
extern bool g_on;
const Slot *find(std::uint32_t pc);
bool run(const Slot &slot);

extern std::int32_t g_left;
#ifdef PS2_IOP_CHECK
extern std::uint32_t g_outside;
#endif

}
