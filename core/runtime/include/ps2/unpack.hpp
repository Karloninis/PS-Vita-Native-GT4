#pragma once

#include <cstdint>

namespace ps2::unpack {

struct State {
    std::uint32_t low, high;
    std::uint32_t more;
    std::uint32_t from, to;
    std::uint32_t place;
};

std::int32_t run(State &s, std::uint32_t from_end, std::uint32_t to_end, std::uint32_t window, std::uint32_t literals, std::uint32_t distances, std::uint32_t literal_mask, std::uint32_t distance_mask, std::int32_t budget);

}
