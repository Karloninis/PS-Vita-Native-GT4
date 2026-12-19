#pragma once

#include <cstdint>

namespace ps2::beside {

enum Step : std::uint32_t {
    kDraw,
    kAway,
    kGoOnWithIt,
    kWaitSent,
    kLetGo,
    kFrameEnd,
    kHold,
    kBegin,
    kFrameWait,
    kNothing
};
extern bool g_away;
extern bool g_no_wait;
std::uint32_t frame_wait();
Step before_picture();
Step before_change();
std::uint32_t frame_end_result();

}
