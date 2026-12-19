#pragma once

#include "fast.hpp"

#include <functional>
#include <string>

namespace ps2::models {

struct Checked {
    std::uint32_t looks = 0;
    bool sides = false;
    bool depth = false;
    bool cuts = false;
    std::string failed;
};
Checked check(gs::fast::Backend &backend);

struct Pixels {
    unsigned wrong = 0, kinds = 0;
    std::string text;
};
Pixels check_pixels(gs::fast::Backend &backend, const std::function<void(bool)> &exactly);

}
