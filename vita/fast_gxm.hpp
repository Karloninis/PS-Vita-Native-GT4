#pragma once

#include "gs/fast.hpp"

#include <cstdint>
#include <string>

namespace gxm {

ps2::gs::fast::Backend *make_backend(const char *folder);
struct Picture {
    const void *texture;
    float x, y, width, height;
    bool intact;
    float lines = 1;
};
bool picture(Picture &p);
struct Tag {
    std::uint64_t frame = 0;
    float field = 0;
    bool extra = false;
};
bool split();
void show_after(const Tag &tag);
bool execute(int timeout_ms, Tag &tag);
void pause();
const std::string &report();
std::uint32_t programs_made();
std::uint32_t memory_used_kb();
double waited_ms();
void start_watching(int core);
std::string gpu_times();
struct Work {
    float large = 0, small = 0, rest = 0;
    std::uint32_t looks = 0;
    static constexpr float share(float lines) { return 0.4f + 0.6f * lines; }
};
Work gpu_work();
void tell(bool yes);
void prepare_programs(void (*progress)(unsigned done, unsigned all));

}
