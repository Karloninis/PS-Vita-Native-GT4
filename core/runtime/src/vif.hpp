#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::vif {

void state(ps2::state::Stream &s);

void reset();
void reset_vu_side();
void stats();
void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc);
#ifdef PS2_GPU_VU
struct ListEntry {
    std::uint32_t commands[2];
    const std::uint8_t *data;
    std::uint32_t qwc;
#ifdef PS2_CHECK_REFS
    std::uint64_t print = 0;
#endif
};
void walk(const ListEntry *e, std::uint32_t count);
void transfer_in_place(const std::uint8_t *data, std::uint32_t qwc);
void transfer_entry(const std::uint32_t *commands, const std::uint8_t *data, std::uint32_t qwc);
std::uint32_t words_needed(std::uint32_t command);
void stop_for_interrupt(std::uint32_t command);
void settle();
extern bool g_lost;
void remember();
void recover();
bool between_transfers();
void handed_over();
#endif
bool stalled(int unit);
std::size_t queued_words(int unit);
std::uint32_t read(int unit, std::uint32_t reg);
void write(int unit, std::uint32_t reg, std::uint32_t value);

}
