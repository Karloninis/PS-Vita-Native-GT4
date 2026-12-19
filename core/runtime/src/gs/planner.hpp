#pragma once

#include "fast.hpp"

#include <memory>

namespace ps2::gs::fast {

std::unique_ptr<Backend> make_planner(Backend *to);

struct Planned {
    std::uint32_t scenes = 0, left_out = 0, joined = 0, untested = 0, by_unit = 0, moved = 0, smeared = 0, unblended = 0, folded = 0, softened = 0, again = 0, glimpses = 0, sunk = 0, went_on = 0;
};
Planned take_planned();

}
