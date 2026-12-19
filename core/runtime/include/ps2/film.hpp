#pragma once

#include <cstdint>

namespace ps2::ipu::film {

struct Room {
    std::uint8_t *at = nullptr;
    std::uint32_t pictures = 0, bytes = 0;
};
void start(const Room &room);
void run_thread();
bool on();

bool send(std::uint32_t object, std::uint32_t width, std::uint32_t top, std::uint32_t bottom);
bool send_still(std::uint32_t object);

}
