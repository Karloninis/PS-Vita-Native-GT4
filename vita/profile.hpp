#pragma once

#include <cstdint>
#include <string>

namespace profile {

std::string start(const char *path);
void here(int which);
void mark(std::uint64_t frame);
void stop();

}
