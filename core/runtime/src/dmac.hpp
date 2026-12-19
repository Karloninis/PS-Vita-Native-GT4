#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::dmac {

void state(ps2::state::Stream &s);

void reset();
void stats();
bool owns(std::uint32_t a);
std::uint32_t read(std::uint32_t a);
void write(std::uint32_t a, std::uint32_t v);
void resume(int ch);
#ifdef PS2_GPU_VU
void walk_vif1_chain(const std::uint8_t *payload);
std::uint32_t lists_waiting();
bool send_picture(std::uint32_t geometry, std::uint32_t textures);
void send_on(const std::uint8_t *payload);
void take_news();
bool awaited();
void wait_for_news();
void all_sent();
void about_to_write(std::uint32_t address, std::uint32_t bytes);
void picture_wanted(bool yes);
void leave_empty();
bool empty_frame();
bool sent_some();
bool scene();
void frame_over();
extern std::uint32_t g_ways[2];
#endif
bool ipu_pull(std::uint8_t *qword);
bool ipu_push(const std::uint8_t *qword);
std::uint32_t ipu_ahead(const std::uint8_t *&at);
std::uint32_t ipu_copy(std::uint8_t *to, std::uint32_t most);
void ipu_skip(std::uint32_t qwords);
std::uint32_t ipu_room(std::uint8_t *&to);
void ipu_wrote(std::uint32_t qwords);

}
