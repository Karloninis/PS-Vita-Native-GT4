#include "units.hpp"

namespace gen {

const ps2::UnitInfo kUnits[] = {
    {0x00100000u, 16384u, &unit_0000, entries_0000},
    {0x00104000u, 16384u, &unit_0001, entries_0001},
};

}

void register_generated_code() { ps2::register_units(gen::kUnits, 2u); ps2::register_program("PS2TEST.ELF", gen::kUnits, 2u); }
