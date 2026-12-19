#pragma once

#include "../spans.hpp"

#include <cstdint>

namespace ps2::iop::aside {

enum What : std::uint32_t { kCall = 1, kBlank, kBlankOver };

void run_thread();
bool here();

bool reach(std::uint64_t time, bool resting);
bool apart();
bool apart_at_need();
void send(What what, const void *data = nullptr, std::uint32_t bytes = 0);
class Hold {
public:
    Hold();
    ~Hold();
    Hold(const Hold &) = delete;
    Hold &operator=(const Hold &) = delete;
private:
    bool counts_ = false;
};

void write(std::uint32_t at, const void *from, std::uint32_t bytes, const char *who);
void packet(const void *bytes, std::uint32_t size);

extern std::uint64_t g_run;
void restart();

struct Counts {
    std::uint32_t begun = 0, in_place = 0, held = 0, waits = 0;
    std::uint64_t waited_us = 0;
};
Counts take_counts();

#ifdef PS2_VITA
inline spans::Track &track() { return here() ? spans::g_aside : spans::g_main; }
#endif

}
