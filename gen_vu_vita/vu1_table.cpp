#include "ps2/vu_ops.hpp"

namespace gen {
void vu1_4E646203BAA7FAE2(ps2::Vu0Regs &r, std::uint8_t *mem);

const ps2::vu::Program kVuPrograms[] = {
    {0x4E646203BAA7FAE2ull, vu1_4E646203BAA7FAE2},
};

}

void register_generated_vu() { ps2::vu::register_programs(gen::kVuPrograms, 1u); }
