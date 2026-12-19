#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::gif {

void state(ps2::state::Stream &s);

void reset();
void stats();
void transfer(int path, const std::uint8_t *data, std::uint32_t qwc);
bool transfer_registers(const std::uint8_t *data);
void transfer_image(int path, const std::uint8_t *data, std::uint32_t qwc);
void render(int path, const std::uint8_t *data, std::uint32_t qwc);
void render_reset();
void scan_signals(int path, const std::uint8_t *data, std::uint32_t qwc);
bool list_expects(std::uint32_t qwc);
void list_data(const std::uint8_t *data, std::uint32_t qwc);
void lists_own(const std::uint8_t *from, std::uint32_t bytes);
bool busy(int path);
bool render_registers(int path, const std::uint8_t *data, std::uint32_t qwc);
std::uint32_t read(std::uint32_t a);
void write(std::uint32_t a, std::uint32_t v);
void set_path3_masked(bool masked);
#ifdef PS2_CHECK_REFS
void check_image(const std::uint8_t *data, std::uint32_t qwc, std::uint64_t print);
void refs_report();
#endif
void drop_held();
void start_over();
void vif1_idle();

}
