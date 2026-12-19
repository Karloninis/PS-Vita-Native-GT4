#pragma once
#include "gs/fast.hpp"
#include <cstdint>
#include <memory>
#include <vector>
struct Shown { std::vector<std::uint32_t> rgba; std::uint32_t width = 0, height = 0; };
std::unique_ptr<ps2::gs::fast::Backend> make_gl_backend(Shown *shown);
void gl_exactly(bool on);
